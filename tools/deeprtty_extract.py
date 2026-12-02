#!/usr/bin/env python3
"""deeprtty_extract.py: the DeepRTTY model's weights for IonoSpotter's C
forward pass (src/engine/drtty_kernel.c).

Reads the pinned e04/DeepRTTY model.onnx (sha256 0a77a50d...), finds each
weight's role from the graph, checks every constant the kernel hard-codes
(the shapes, epsilons, the 0.5 FFN step, the attention scale 36^-1/4 on q
and k, the conv strides, pads and groups, the QDQ zero points), and writes
the weights in the kernel's layout as a named-tensor blob. With --check it
also runs a NumPy forward pass on the blob and compares it with ONNX
Runtime on the model; --decode runs synthetic RTTY through the upstream
front end and the model (the polarity, the alphabet, LTRS/FIGS); --fixture
DIR writes the C gate's inputs and ONNX Runtime's log-probs.

    python3 deeprtty_extract.py model.onnx deeprtty.bin
    python3 deeprtty_extract.py model.onnx deeprtty.bin --check --decode
    python3 deeprtty_extract.py model.onnx --fixture tests/drtty

Needs onnx and numpy; --check, --decode and --fixture also onnxruntime.

Blob (little-endian), the layout of tools/deepcw_narrow_extract.py:
    "DRTTYNN1"            8 bytes
    u32 version = 1, u32 count
    char source_sha256[64]  the model file's sha256, hex
    count x { char name[48] (NUL-padded); u32 dtype (0 f32, 1 i8, 2 u8);
              u32 ndim; u32 dims[4]; u32 offset; u32 bytes }
    data, each tensor at a 64-byte aligned offset from the file's start

Layout: every matrix is [in][out] (out contiguous: the output channels are
the SIMD lanes), in the model's own sizes (the loader pads the heads); the
front-end conv weights stay int8 [out][in][kt][kf] with their per-channel
scale and zero point, dequantised by the loader as ONNX DequantizeLinear
does. The projection's input is the front end's [48 channels][4 bins]
flattened channel-major (c * 4 + f), as the model's permute + view.

The weights it writes are e04's: model.onnx, e04/DeepRTTY, MIT License,
Copyright (c) 2026 e04. The blob carries that notice as its "notice"
tensor (--notice prints it); keep it with every copy.

This script: part of IonoSpotter (ok1hra/ionospotter). GPL-3.0-or-later.
"""

import argparse
import hashlib
import math
import os
import struct
import sys

import numpy as np
import onnx
from onnx import numpy_helper

PINNED_SHA256 = "0a77a50dbb08f17ff62643e6c91312e153e4d2b086c79303ef79ae1581b6c8e6"
UPSTREAM = "e04/DeepRTTY 8374bf8c41babdbbcedcc92196036fc2f51f3317"
MAGIC = b"DRTTYNN1"
VERSION = 1
NAME_LEN = 48
LAYERS = 4
D = 144
FF = 288
HEADS = 4
HEAD_DIM = 36
DW_K = 15
BINS = 13
C0, C1 = 24, 48
GROUPS = 8
FEAT = C1 * 4
CLASSES = 33
BLANK = 32

# model.onnx.json (e04/DeepRTTY 8374bf8)
RATE = 3200
FFT = 128
WIN = 96
HOP = 24
OUT_HOP = 48
BIN0 = 26                       # ceil(650 / 25)
MARK_HZ, SPACE_HZ, BAUD = 715.0, 885.0, 45.45

NOTICE = """\
The weights in this file are from model.onnx, e04/DeepRTTY
(https://github.com/e04/DeepRTTY, commit 8374bf8), converted to another
layout by IonoSpotter's tools/deeprtty_extract.py.

MIT License

Copyright (c) 2026 e04

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to permit
persons to whom the Software is furnished to do so, subject to the
following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN
NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
USE OR OTHER DEALINGS IN THE SOFTWARE.
"""


class Graph:
    def __init__(self, model):
        g = model.graph
        self.nodes = list(g.node)
        self.inits = {t.name: numpy_helper.to_array(t) for t in g.initializer}
        self.producer = {}
        self.consumers = {}
        for n in self.nodes:
            for o in n.output:
                self.producer[o] = n
            for i in n.input:
                self.consumers.setdefault(i, []).append(n)

    def attrs(self, n):
        return {a.name: onnx.helper.get_attribute_value(a) for a in n.attribute}

    def of_type(self, op):
        return [n for n in self.nodes if n.op_type == op]

    def init(self, name):
        if name not in self.inits:
            raise SystemExit(f"not an initializer: {name}")
        return self.inits[name]

    def only_consumer(self, tensor, op):
        cs = [c for c in self.consumers.get(tensor, []) if c.op_type == op]
        if len(cs) != 1:
            raise SystemExit(f"{tensor}: expected one {op} consumer, found {len(cs)}")
        return cs[0]


def need(cond, what):
    if not cond:
        raise SystemExit("model.onnx is not the graph this kernel was written for: " + what)


def close(a, b, rel=1e-6):
    return abs(float(a) - float(b)) <= rel * max(1.0, abs(float(b)))


def extract(model):
    """The tensors in the kernel's layout, in a fixed order: [(name, array)]."""
    g = Graph(model)
    out = []

    def put(name, arr, dtype=np.float32):
        arr = np.ascontiguousarray(np.asarray(arr).astype(dtype))
        out.append((name, arr))

    inp = model.graph.input[0]
    dims = [d.dim_value or d.dim_param for d in inp.type.tensor_type.shape.dim]
    need(inp.name == "spectrogram" and dims[1] == 1 and dims[3] == BINS, f"input [B, 1, T, {BINS}]")

    # ---- front end: two QDQ convs, each GroupNorm (InstanceNormalization on
    # a [B, groups, -1] view, then a per-channel affine) and ReLU
    convs = [n for n in g.of_type("Conv") if n.input[0].startswith("frontend_qdq_")]
    need(len(convs) == 2, "two front-end convs")
    inorms = g.of_type("InstanceNormalization")
    need(len(inorms) == 2, "two GroupNorms")
    expect = [
        # (out ch, in ch, strides, groups)
        (C0, 1, [2, 2], GROUPS),
        (C1, C0, [1, 2], GROUPS),
    ]
    for i, (conv, inorm, (co, ci, strides, groups)) in enumerate(zip(convs, inorms, expect)):
        a = g.attrs(conv)
        need(list(a["kernel_shape"]) == [3, 3] and list(a["pads"]) == [1, 1, 1, 1] and
             list(a["strides"]) == strides and a.get("group", 1) == 1 and len(conv.input) == 2 and
             list(a.get("dilations", [1, 1])) == [1, 1], f"front-end conv {i} shape")
        p = f"frontend_qdq_{i}_"
        in_scale = g.init(p + "input_scale")
        in_zp = g.init(p + "input_zero_point")
        need(in_zp.dtype == np.uint8 and int(in_zp) == 0, f"conv {i} input zero point uint8 0")
        w = g.init(p + "weight_int8")
        ws = g.init(p + "weight_scale")
        wz = g.init(p + "weight_zero_point")
        need(w.dtype == np.int8 and w.shape == (co, ci, 3, 3), f"conv {i} int8 weight")
        need(ws.shape == (co,) and wz.shape == (co,) and wz.dtype == np.int8, f"conv {i} weight scale")
        dq = g.producer[conv.input[1]]
        need(dq.op_type == "DequantizeLinear" and g.attrs(dq).get("axis", 1) == 0, f"conv {i} weight axis")
        dqi = g.producer[conv.input[0]]
        qi = g.producer[dqi.input[0]]
        need(dqi.op_type == "DequantizeLinear" and qi.op_type == "QuantizeLinear", f"conv {i} input QDQ")
        need(qi.input[1] == p + "input_scale" and dqi.input[1] == p + "input_scale", f"conv {i} one input scale")
        rs = g.producer[inorm.input[0]]
        need(rs.op_type == "Reshape" and g.producer[rs.input[0]] is conv, f"GroupNorm {i} follows conv {i}")
        need(list(g.init(rs.input[1])) == [0, groups, -1], f"GroupNorm {i} groups")
        need(close(g.attrs(inorm)["epsilon"], np.float32(1e-5), 1e-12), f"GroupNorm {i} epsilon")
        rs2 = g.only_consumer(inorm.output[0], "Reshape")
        mul = g.only_consumer(rs2.output[0], "Mul")
        add = g.only_consumer(mul.output[0], "Add")
        relu = g.only_consumer(add.output[0], "Relu")
        gamma = g.init(mul.input[1])
        beta = g.init(add.input[1])
        need(gamma.shape == (co, 1, 1) and beta.shape == (co, 1, 1), f"GroupNorm {i} affine")
        need(g.init(inorm.input[1]).shape == (groups,), f"GroupNorm {i} scale per group")
        put(f"fe{i}.in_scale", in_scale.reshape(1))
        put(f"fe{i}.w", w, np.int8)
        put(f"fe{i}.w_scale", ws)
        put(f"fe{i}.w_zp", wz, np.int8)
        put(f"fe{i}.gn_scale", g.init(inorm.input[1]))
        put(f"fe{i}.gn_bias", g.init(inorm.input[2]))
        put(f"fe{i}.gamma", gamma.reshape(co))
        put(f"fe{i}.beta", beta.reshape(co))
        if i == 0:
            q1 = g.only_consumer(relu.output[0], "QuantizeLinear")
            need(q1.input[1] == "frontend_qdq_1_input_scale", "ReLU 0 feeds QDQ 1")
        else:
            tr = g.only_consumer(relu.output[0], "Transpose")
            need(list(g.attrs(tr)["perm"]) == [0, 2, 1, 3], "ReLU 1 -> [B, T, C, F] (c * 4 + f)")

    def matmul_by_bias(bias_name):
        adds = [n for n in g.of_type("Add") if bias_name in n.input]
        need(len(adds) == 1, f"one Add of {bias_name}")
        mm = g.producer[adds[0].input[0] if adds[0].input[1] == bias_name else adds[0].input[1]]
        need(mm.op_type == "MatMul", f"{bias_name} follows a MatMul")
        return g.init(mm.input[1]), g.init(bias_name), adds[0]

    def layernorm(prefix):
        lns = [n for n in g.of_type("LayerNormalization") if n.input[1] == prefix + ".weight"]
        need(len(lns) == 1, f"LayerNorm {prefix}")
        a = g.attrs(lns[0])
        need(a.get("axis", -1) == -1 and close(a["epsilon"], np.float32(1e-5), 1e-12),
             f"LayerNorm {prefix} axis, epsilon")
        need(lns[0].input[2] == prefix + ".bias", f"LayerNorm {prefix} bias")
        return g.init(prefix + ".weight"), g.init(prefix + ".bias")

    def put_ln(name, prefix):
        w, b = layernorm(prefix)
        need(w.shape == (D,) and b.shape == (D,), f"{prefix} shape")
        put(name + ".g", w)
        put(name + ".b", b)

    w, b, _ = matmul_by_bias("input_projection.bias")
    need(w.shape == (FEAT, D), f"input projection {FEAT} -> {D}")
    put("proj.w", w)
    put("proj.b", b)
    put_ln("proj_norm", "input_norm")

    # sinusoidal position code: pe[t, 2i] = sin(t f_i), pe[t, 2i + 1] = cos(t f_i)
    freq = g.init("exp")
    need(freq.shape == (D // 2,) and freq.dtype == np.float32, f"position frequencies [{D // 2}]")
    need(len(g.of_type("Sin")) == 1 and len(g.of_type("Cos")) == 1, "one sin/cos table")
    want = np.exp(np.arange(0, D, 2, dtype=np.float64) * (-math.log(10000.0) / D))
    need(np.abs(freq - want).max() < 1e-6, "position frequencies 10000^(-2i/D)")
    put("pe.freq", freq)

    for l in range(LAYERS):
        e = f"encoder.{l}"
        k = f"l{l}"
        for ffn in ("ffn1", "ffn2"):
            put_ln(f"{k}.{ffn}.norm", f"{e}.{ffn}.norm")
            w1, b1, a1 = matmul_by_bias(f"{e}.{ffn}.linear1.bias")
            w2, b2, a2 = matmul_by_bias(f"{e}.{ffn}.linear2.bias")
            need(w1.shape == (D, FF) and w2.shape == (FF, D), f"{e}.{ffn} {D} -> {FF} -> {D}")
            g.only_consumer(a1.output[0], "Sigmoid")
            half = g.only_consumer(a2.output[0], "Mul")
            need(close(g.init(half.input[1]), 0.5, 1e-12), f"{e}.{ffn} half step")
            put(f"{k}.{ffn}.w1", w1)
            put(f"{k}.{ffn}.b1", b1)
            put(f"{k}.{ffn}.w2", w2)
            put(f"{k}.{ffn}.b2", b2)
        put_ln(f"{k}.attn_norm", f"{e}.attn_norm")
        wq, bq, _ = matmul_by_bias(f"{e}.self_attn.in_proj_bias")
        need(wq.shape == (D, 3 * D), f"{e} in_proj {D} -> {3 * D}")
        put(f"{k}.qkv.w", wq)
        put(f"{k}.qkv.b", bq)
        gemms = [n for n in g.of_type("Gemm") if n.input[1] == f"{e}.self_attn.out_proj.weight"]
        need(len(gemms) == 1, f"{e} out_proj Gemm")
        a = g.attrs(gemms[0])
        need(a.get("transB", 0) == 1 and a.get("transA", 0) == 0 and close(a.get("alpha", 1.0), 1.0) and
             close(a.get("beta", 1.0), 1.0), f"{e} out_proj Gemm form")
        put(f"{k}.out.w", g.init(f"{e}.self_attn.out_proj.weight").T)   # [out][in] -> [in][out]
        put(f"{k}.out.b", g.init(f"{e}.self_attn.out_proj.bias"))
        put_ln(f"{k}.conv.norm", f"{e}.conv_module.norm")
        c = f"{e}.conv_module."
        pin = g.init(c + "pointwise_in.weight")
        dw = g.init(c + "depthwise.weight")
        pout = g.init(c + "pointwise_out.weight")
        need(pin.shape == (2 * D, D, 1) and dw.shape == (D, 1, DW_K) and pout.shape == (D, D, 1),
             f"{e} conv module")
        dwc = [n for n in g.of_type("Conv") if n.input[1] == c + "depthwise.weight"][0]
        a = g.attrs(dwc)
        need(a["group"] == D and list(a["pads"]) == [DW_K // 2] * 2 and list(a.get("strides", [1])) == [1] and
             list(a.get("dilations", [1])) == [1], f"{e} depthwise k{DW_K} pad {DW_K // 2}")
        put(f"{k}.pw_in.w", pin[:, :, 0].T)                               # [2D][D] -> [D][2D]
        put(f"{k}.pw_in.b", g.init(c + "pointwise_in.bias"))
        put(f"{k}.dw.w", dw[:, 0, :].T)                                   # [D][15] -> [15][D]
        put(f"{k}.dw.b", g.init(c + "depthwise.bias"))
        put(f"{k}.pw_out.w", pout[:, :, 0].T)
        put(f"{k}.pw_out.b", g.init(c + "pointwise_out.bias"))
        put_ln(f"{k}.final_norm", f"{e}.final_norm")
    put_ln("out_norm", "output_norm")
    w, b, a = matmul_by_bias("classifier.bias")
    need(w.shape == (D, CLASSES), f"classifier {D} -> {CLASSES}")
    g.only_consumer(a.output[0], "LogSoftmax")
    put("cls.w", w)
    put("cls.b", b)

    # q and k are each scaled by HEAD_DIM^-1/4 (PyTorch's sdpa split)
    sc = HEAD_DIM ** -0.25
    att = [n for n in g.of_type("Mul") if n.input[1] in g.inits and g.inits[n.input[1]].shape == (1,) and
           close(g.inits[n.input[1]][0], sc, 1e-6)]
    need(len(att) == 2 * LAYERS, f"q and k each scaled by {sc:.6f} (1/sqrt({HEAD_DIM}) split)")
    need(len(g.of_type("Softmax")) == LAYERS, "one softmax per layer")
    return out


def write_blob(path, tensors, sha):
    header = 8 + 8 + 64
    entry = NAME_LEN + 4 * 2 + 4 * 4 + 4 * 2
    off = header + entry * len(tensors)
    off = (off + 63) & ~63
    entries, chunks = [], []
    for name, arr in tensors:
        nb = name.encode()
        assert len(nb) < NAME_LEN and arr.ndim <= 4
        dt = {np.dtype(np.float32): 0, np.dtype(np.int8): 1, np.dtype(np.uint8): 2}[arr.dtype]
        dims = list(arr.shape) + [1] * (4 - arr.ndim)
        data = arr.astype({0: "<f4", 1: "i1", 2: "u1"}[dt]).tobytes()
        entries.append(nb.ljust(NAME_LEN, b"\0") + struct.pack("<II4III", dt, arr.ndim, *dims, off, len(data)))
        chunks.append((off, data))
        off = (off + len(data) + 63) & ~63
    buf = bytearray(off)
    buf[0:8] = MAGIC
    buf[8:16] = struct.pack("<II", VERSION, len(tensors))
    buf[16:80] = sha.encode()
    p = header
    for e in entries:
        buf[p:p + len(e)] = e
        p += len(e)
    for o, data in chunks:
        buf[o:o + len(data)] = data
    with open(path, "wb") as f:
        f.write(buf)
    return hashlib.sha256(buf).hexdigest()


# ---- NumPy reference on the extracted tensors (--check) ----------------------

def qdq_u8(x, scale):
    s = np.float32(scale)
    return (np.clip(np.rint(x / s), 0, 255).astype(np.float32) * s).astype(np.float32)


def conv2d(x, w, stride):
    """x [C, T, F], w [O, C, 3, 3], pad 1."""
    C, T, F = x.shape
    st, sf = stride
    xp = np.zeros((C, T + 2, F + 2), np.float32)
    xp[:, 1:-1, 1:-1] = x
    To = (T - 1) // st + 1
    Fo = (F - 1) // sf + 1
    y = np.zeros((w.shape[0], To, Fo), np.float64)
    for dt in range(3):
        for df in range(3):
            patch = xp[:, dt:dt + st * (To - 1) + 1:st, df:df + sf * (Fo - 1) + 1:sf]
            y += np.einsum("oc,ctf->otf", w[:, :, dt, df].astype(np.float64), patch.astype(np.float64))
    return y.astype(np.float32)


def group_norm(x, groups, gs, gb, gamma, beta):
    C = x.shape[0]
    xg = x.reshape(groups, -1).astype(np.float64)
    m = xg.mean(axis=1, keepdims=True)
    v = ((xg - m) ** 2).mean(axis=1, keepdims=True)
    y = (xg - m) / np.sqrt(v + np.float32(1e-5))
    y = y * gs[:, None] + gb[:, None]
    y = y.reshape(x.shape).astype(np.float32)
    return y * gamma.reshape(C, 1, 1) + beta.reshape(C, 1, 1)


def layer_norm(x, g, b):
    x64 = x.astype(np.float64)
    m = x64.mean(axis=-1, keepdims=True)
    v = ((x64 - m) ** 2).mean(axis=-1, keepdims=True)
    return (((x64 - m) / np.sqrt(v + np.float32(1e-5))).astype(np.float32) * g + b).astype(np.float32)


def silu(x):
    return (x / (np.float32(1) + np.exp(-x))).astype(np.float32)


def sigmoid(x):
    return (np.float32(1) / (np.float32(1) + np.exp(-x))).astype(np.float32)


def reference(t, tile):
    """tile [T][13] -> log-probs [T1][33]."""
    x = tile.astype(np.float32)[None]                       # [1, T, 13]
    for i, stride in ((0, (2, 2)), (1, (1, 2))):
        x = qdq_u8(x, t[f"fe{i}.in_scale"][0])
        w = ((t[f"fe{i}.w"].astype(np.int32) - t[f"fe{i}.w_zp"].astype(np.int32)[:, None, None, None])
             .astype(np.float32) * t[f"fe{i}.w_scale"][:, None, None, None]).astype(np.float32)
        x = conv2d(x, w, stride)
        x = group_norm(x, GROUPS, t[f"fe{i}.gn_scale"], t[f"fe{i}.gn_bias"], t[f"fe{i}.gamma"], t[f"fe{i}.beta"])
        x = np.maximum(x, 0)
    C, T1, F = x.shape
    h = x.transpose(1, 0, 2).reshape(T1, C * F)            # [T1, c * 4 + f]
    h = h @ t["proj.w"] + t["proj.b"]
    h = layer_norm(h, t["proj_norm.g"], t["proj_norm.b"])
    ang = (np.arange(T1, dtype=np.float32)[:, None] * t["pe.freq"][None, :]).astype(np.float32)
    pe = np.zeros((T1, D), np.float32)
    pe[:, 0::2] = np.sin(ang)
    pe[:, 1::2] = np.cos(ang)
    h = (h + pe).astype(np.float32)
    sc = np.float32(HEAD_DIM ** -0.25)

    def ffn(h, k):
        y = layer_norm(h, t[k + ".norm.g"], t[k + ".norm.b"])
        y = silu(y @ t[k + ".w1"] + t[k + ".b1"])
        y = (y @ t[k + ".w2"] + t[k + ".b2"]) * np.float32(0.5)
        return (h + y).astype(np.float32)

    for l in range(LAYERS):
        k = f"l{l}"
        h = ffn(h, k + ".ffn1")
        y = layer_norm(h, t[k + ".attn_norm.g"], t[k + ".attn_norm.b"])
        qkv = y @ t[k + ".qkv.w"] + t[k + ".qkv.b"]
        att = np.zeros((T1, D), np.float32)
        for hd in range(HEADS):
            s0, s1 = hd * HEAD_DIM, (hd + 1) * HEAD_DIM
            q = qkv[:, s0:s1] * sc
            kk = qkv[:, D + s0:D + s1] * sc
            v = qkv[:, 2 * D + s0:2 * D + s1]
            s = q @ kk.T
            s = s - s.max(axis=1, keepdims=True)
            p = np.exp(s)
            p = p / p.sum(axis=1, keepdims=True)
            att[:, s0:s1] = p @ v
        h = (h + att @ t[k + ".out.w"] + t[k + ".out.b"]).astype(np.float32)
        y = layer_norm(h, t[k + ".conv.norm.g"], t[k + ".conv.norm.b"])
        y = y @ t[k + ".pw_in.w"] + t[k + ".pw_in.b"]
        y = (y[:, :D] * sigmoid(y[:, D:])).astype(np.float32)
        pad = DW_K // 2
        yp = np.zeros((T1 + 2 * pad, D), np.float32)
        yp[pad:pad + T1] = y
        z = np.zeros((T1, D), np.float64)
        for j in range(DW_K):
            z += yp[j:j + T1].astype(np.float64) * t[k + ".dw.w"][j].astype(np.float64)
        z = silu((z + t[k + ".dw.b"]).astype(np.float32))
        h = (h + z @ t[k + ".pw_out.w"] + t[k + ".pw_out.b"]).astype(np.float32)
        h = ffn(h, k + ".ffn2")
        h = layer_norm(h, t[k + ".final_norm.g"], t[k + ".final_norm.b"])
    h = layer_norm(h, t["out_norm.g"], t["out_norm.b"])
    z = (h @ t["cls.w"] + t["cls.b"]).astype(np.float64)
    z = z - z.max(axis=1, keepdims=True)
    return (z - np.log(np.exp(z).sum(axis=1, keepdims=True))).astype(np.float32)


# ---- synthetic RTTY and the upstream front end (--decode, --fixture) ----------

LETTERS = {
    1: "E", 3: "A", 5: "S", 6: "I", 7: "U", 9: "D", 10: "R", 11: "J", 12: "N", 13: "F",
    14: "C", 15: "K", 16: "T", 17: "Z", 18: "L", 19: "W", 20: "H", 21: "Y", 22: "P",
    23: "Q", 24: "O", 25: "B", 26: "G", 28: "M", 29: "X", 30: "V",
}
FIGURES = {
    1: "3", 3: "-", 6: "8", 7: "7", 9: "$", 10: "4", 11: "'", 12: ",", 13: "!",
    14: ":", 15: "(", 16: "5", 17: '"', 18: ")", 19: "2", 20: "#", 21: "6", 22: "0",
    23: "1", 24: "9", 25: "?", 26: "&", 28: ".", 29: "/", 30: ";",
}
BOTH = {2: "\n", 4: " ", 8: "\r"}
FIGS, LTRS = 27, 31


def ita2_encode(text):
    """Text -> ITA2 codes with LTRS/FIGS as an RTTY program sends them
    (LTRS first, a shift where the case changes, unshift-on-space)."""
    lt = {v: k for k, v in LETTERS.items()}
    fg = {v: k for k, v in FIGURES.items()}
    codes, figs = [LTRS], False
    for ch in text.upper():
        if ch == " ":
            codes.append(4)
            figs = False
        elif ch in lt:
            if figs:
                codes.append(LTRS)
                figs = False
            codes.append(lt[ch])
        elif ch in fg:
            if not figs:
                codes.append(FIGS)
                figs = True
            codes.append(fg[ch])
    return codes


def ita2_decode(codes, usos=True):
    out, figs = [], False
    for c in codes:
        if c == LTRS:
            figs = False
        elif c == FIGS:
            figs = True
        elif c in BOTH:
            out.append(BOTH[c])
            if c == 4 and usos:
                figs = False
        elif c:
            out.append((FIGURES if figs else LETTERS).get(c, "?"))
    return "".join(out)


def rtty_audio(rng, codes, snr_db, lead_s=1.0, tail_s=1.0, reverse=False):
    """Continuous-phase FSK at 3200 S/s, mark 715 / space 885 Hz (mark low,
    as the model's LSB audio), 1 start, 5 data LSB first, 1.5 stop; white
    noise for SNR in 2500 Hz. Mark idles before and after."""
    bit = RATE / BAUD
    bits = []
    for c in codes:
        bits.append((0, 1.0))
        bits += [((c >> i) & 1, 1.0) for i in range(5)]
        bits.append((1, 1.5))
    n_lead, n_tail = int(lead_s * RATE), int(tail_s * RATE)
    tone = [1] * n_lead
    acc = 0.0
    for b, nbits in bits:
        acc += nbits * bit
        k = int(round(acc)) - (len(tone) - n_lead)
        tone += [b] * k
    tone += [1] * n_tail
    tone = np.array(tone)
    mark, space = (SPACE_HZ, MARK_HZ) if reverse else (MARK_HZ, SPACE_HZ)
    f = np.where(tone == 1, mark, space)
    ph = np.cumsum(2 * np.pi * f / RATE)
    sig = np.sin(ph)                                        # power 0.5
    # noise power in 2500 Hz: 0.5 / 10^(snr/10); white at fs: total = that * (fs/2) / 2500
    pn = 0.5 / 10 ** (snr_db / 10) * (RATE / 2) / 2500
    return (sig + rng.standard_normal(sig.size) * math.sqrt(pn)).astype(np.float32)


def spectrogram(audio):
    """e04's audio_to_spectrogram (examples/python/rtty_stream.py): torch.stft
    center=True reflect padding, periodic Hann 96 in 128, bins 26..38,
    noise_q25_active_log1p. [T][13]."""
    hann = (0.5 - 0.5 * np.cos(2.0 * np.pi * np.arange(WIN) / WIN)).astype(np.float32)
    window = np.zeros(FFT, np.float32)
    window[(FFT - WIN) // 2:(FFT - WIN) // 2 + WIN] = hann
    padded = np.pad(audio, (FFT // 2, FFT // 2), mode="reflect")
    frames = np.lib.stride_tricks.sliding_window_view(padded, FFT)[::HOP]
    mag = np.abs(np.fft.rfft(frames * window, axis=-1)[:, BIN0:BIN0 + BINS]).astype(np.float32)
    rank = math.floor(0.25 * (BINS - 1))
    levels = np.partition(mag, rank, axis=1)[:, rank]
    rrank = math.floor(0.9 * (levels.size - 1))
    ref = np.partition(levels, rrank)[rrank]
    flat = mag[levels >= ref * 0.01].reshape(-1)
    q = np.partition(flat, math.floor(0.25 * (flat.size - 1)))[math.floor(0.25 * (flat.size - 1))]
    noise = max(float(q) / 0.7585276164409321, float(mag.max()) * 0.001, 1e-5)
    return np.log1p(mag / noise).astype(np.float32)


def greedy(logp):
    path = logp.argmax(1)
    out, prev = [], None
    for c in path:
        c = int(c)
        if c == BLANK:
            prev = None
        elif c != prev:
            out.append(c)
            prev = c
        else:
            prev = c
    return out


def session(model_path):
    import onnxruntime as ort
    so = ort.SessionOptions()
    so.intra_op_num_threads = 1
    return ort.InferenceSession(model_path, so, providers=["CPUExecutionProvider"])


def tiles(rng):
    """(name, tile): real RTTY tiles of 12 s and shorter, and noise."""
    msg = "CQ TEST JA1ABC JA1ABC DL5XYZ 599 015 015 TU OK1HRA/P TEST"
    for snr in (10.0, -6.0):
        a = rtty_audio(rng, ita2_encode(msg), snr, 0.3, 3.0)[:12 * RATE]
        yield f"msg{int(snr):+d}", spectrogram(a)
    a = rtty_audio(rng, ita2_encode("DE OK1BR OK1BR K"), 0.0, 0.5, 0.5)[:4 * RATE]
    yield "short", spectrogram(a)
    yield "noise", spectrogram(rng.standard_normal(5 * RATE).astype(np.float32))


def check(model_path, tensors):
    t = dict(tensors)
    s = session(model_path)
    rng = np.random.default_rng(1)
    worst = 0.0
    for name, tile in tiles(rng):
        for T in sorted({tile.shape[0], tile.shape[0] - 1, min(tile.shape[0], 125), 9}, reverse=True):
            got = reference(t, tile[:T])
            want = s.run(None, {"spectrogram": tile[None, None, :T]})[0][0]
            assert got.shape == want.shape, (got.shape, want.shape)
            d = float(np.abs(got - want).max())
            same = (got.argmax(1) == want.argmax(1)).all()
            worst = max(worst, d)
            print(f"  {name:8s} T {T:5d}: max |logp - ORT| = {d:.2e}, greedy {'same' if same else 'DIFFERS'}")
    print(f"worst {worst:.2e}")
    return worst < 1e-4


def decode_check(model_path):
    """Synthetic RTTY through e04's front end and the model: the text back."""
    s = session(model_path)
    rng = np.random.default_rng(7)
    ok = True
    msg = "CQ TEST JA1ABC JA1ABC 599 015 OK1HRA/P"
    for snr, rev in ((10.0, False), (0.0, False), (-6.0, False), (-9.0, False), (10.0, True)):
        a = rtty_audio(rng, ita2_encode(msg), snr, 0.5, 1.0)
        logp = s.run(None, {"spectrogram": spectrogram(a)[None, None]})[0][0]
        text = ita2_decode(greedy(logp))
        good = text.strip() == msg
        if not rev and snr >= 0:
            ok &= good
        print(f"  snr {snr:+5.1f} dB{' reversed' if rev else ''}: {text.strip()!r}{'' if good else '  <-'}")
    return ok


def fixture(model_path, outdir):
    """The C gate's cases: DIR/<name>.in.f32 [T][13], DIR/<name>.out.f32
    [T1][33] (ONNX Runtime), DIR/cases.txt "name T T1"."""
    s = session(model_path)
    rng = np.random.default_rng(1)
    os.makedirs(outdir, exist_ok=True)
    lines = []
    for name, tile in tiles(rng):
        want = s.run(None, {"spectrogram": tile[None, None]})[0][0].astype("<f4")
        tile.astype("<f4").tofile(os.path.join(outdir, name + ".in.f32"))
        want.tofile(os.path.join(outdir, name + ".out.f32"))
        lines.append(f"{name} {tile.shape[0]} {want.shape[0]}")
        print(f"  {name}: T {tile.shape[0]}, T1 {want.shape[0]}")
    with open(os.path.join(outdir, "cases.txt"), "w") as f:
        f.write("# tools/deeprtty_extract.py --fixture: name T T1 (inputs [T][13], ORT log-probs [T1][33])\n")
        f.write("\n".join(lines) + "\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("model")
    ap.add_argument("blob", nargs="?")
    ap.add_argument("--check", action="store_true", help="NumPy forward on the blob against ONNX Runtime")
    ap.add_argument("--decode", action="store_true", help="synthetic RTTY through the model: the text back")
    ap.add_argument("--fixture", metavar="DIR", help="write the C gate's inputs and ORT's log-probs")
    ap.add_argument("--noverify", action="store_true", help="skip the sha256 pin")
    ap.add_argument("--notice", action="store_true", help="print the weights' licence notice")
    a = ap.parse_args()
    if a.notice:
        print(NOTICE, end="")
        return 0
    raw = open(a.model, "rb").read()
    sha = hashlib.sha256(raw).hexdigest()
    if sha != PINNED_SHA256 and not a.noverify:
        raise SystemExit(f"{a.model}: sha256 {sha[:8]}..., expected {PINNED_SHA256[:8]}... (model.onnx of {UPSTREAM})")
    tensors = extract(onnx.load_from_string(raw))
    n = sum(arr.size for _, arr in tensors)
    print(f"{len(tensors)} tensors, {n} values")
    rc = 0
    if a.blob:
        notice = np.frombuffer(NOTICE.encode(), np.uint8)
        bsha = write_blob(a.blob, tensors + [("notice", notice)], sha)
        print(f"{a.blob}: sha256 {bsha}")
    if a.check and not check(a.model, tensors):
        rc = 1
    if a.decode and not decode_check(a.model):
        rc = 1
    if a.fixture:
        fixture(a.model, a.fixture)
    return rc


if __name__ == "__main__":
    sys.exit(main())
