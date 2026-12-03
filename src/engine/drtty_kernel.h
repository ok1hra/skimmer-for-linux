/* drtty_kernel.h — e04's DeepRTTY model (e04/DeepRTTY model.onnx, 1.3 M
 * parameters, MIT) as one hand-written forward pass on the CPU: no ONNX
 * Runtime, no GPU. The network behind the DeepRTTY engine (rtty:deep).
 *
 * The weights come from a blob that tools/deeprtty_extract.py writes from
 * the pinned model file (sha256 0a77a50d…, e04/DeepRTTY 8374bf8); the blob
 * is pinned too (SKIM_DRTTY_BLOB_SHA256), records the model's sha256, and
 * is built into the engine as a GResource (weights/drtty.gresource.xml).
 * The forward pass reproduces the model node for node:
 *  - the front end's QDQ: the input and the first ReLU quantised to uint8
 *    (zero point 0) and back, the conv weights int8 with per-channel scales,
 *    dequantised as ONNX DequantizeLinear does;
 *  - conv 1 → 24 stride (2, 2), GroupNorm 8, ReLU; conv 24 → 48 stride
 *    (1, 2), GroupNorm 8, ReLU: 13 bins → 7 → 4, 48 × 4 features a frame;
 *  - the projection to 144, LayerNorm, the sinusoidal position code;
 *  - 4 macaron Conformer blocks at d 144 (4 heads of 36, FFN 288, a
 *    depthwise k15 conv module) and the log-softmax head.
 * The encoder is conformer.inc, shared with CW v4's network; it runs on
 * AVX2 + FMA where the CPU has them, else on SSE2 (x86-64), else on plain
 * arrays (gate drtty-kernel holds every one to ONNX Runtime's answers).
 *
 * Input: a tile [T][13] — per 7.5 ms frame (24 samples at 3200 S/s) the
 * magnitudes of the 13 bins of 25 Hz around the pair's centre (650–950 Hz
 * of the model's audio: mark 715, space 885), normalised as the model was
 * trained (skim_drtty_normalize). Output: [ceil(T / 2)][33]
 * log-probabilities, one CTC frame per 15 ms; class k < 32 is ITA2 code k
 * (0 NUL, 2 LF, 4 space, 8 CR, 27 FIGS, 31 LTRS), 32 the blank.
 *
 * The weights are e04's (MIT, Copyright (c) 2026 e04):
 * weights/deeprtty.NOTICE, and the blob's own "notice".
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

#include "dcw4_kernel.h"            /* SkimDcw4Isa: the instruction sets */

G_BEGIN_DECLS

#define SKIM_DRTTY_BLOB_SHA256  "f40416f1ffe6c14c8fddeafe19b8d02c05334727286b59e7953c391a740bab81"
#define SKIM_DRTTY_MODEL_SHA256 "0a77a50dbb08f17ff62643e6c91312e153e4d2b086c79303ef79ae1581b6c8e6"
#define SKIM_DRTTY_BINS     13
#define SKIM_DRTTY_CLASSES  33
#define SKIM_DRTTY_BLANK    32
#define SKIM_DRTTY_RATE     3200      /* the model's audio, S/s             */
#define SKIM_DRTTY_HOP      24        /* input frame, samples (7.5 ms)      */
#define SKIM_DRTTY_OUT_HOP  48        /* output frame, samples (15 ms)      */
/* ITA2 codes the decoders act on */
#define SKIM_DRTTY_NUL      0
#define SKIM_DRTTY_LF       2
#define SKIM_DRTTY_SPACE    4
#define SKIM_DRTTY_CR       8
#define SKIM_DRTTY_FIGS     27
#define SKIM_DRTTY_LTRS     31

typedef struct _SkimDrttyNet SkimDrttyNet;

/* The blob (verify: against SKIM_DRTTY_BLOB_SHA256); NULL + error when it is
 * not this model's or isa does not run here. The blob is copied. */
SkimDrttyNet *skim_drtty_net_new(const guint8 *blob, gsize len, gboolean verify,
                                 SkimDcw4Isa isa, GError **error);
/* The built-in blob (always verified). */
SkimDrttyNet *skim_drtty_net_new_builtin(SkimDcw4Isa isa, GError **error);
/* The process's one built-in net on the best ISA (SKIM_DRTTY_ISA, else
 * auto), loaded on first use; NULL + *error (static text) if it cannot be.
 * Thread-safe. */
const SkimDrttyNet *skim_drtty_net_shared(const char **error);
void          skim_drtty_net_free(SkimDrttyNet *net);

/* The encoder skim_drtty_net_run takes when not told otherwise. */
SkimDcw4Isa   skim_drtty_net_isa(const SkimDrttyNet *net);

/* Output frames for T input frames (stride 2). */
static inline guint skim_drtty_output_frames(guint T) { return (T + 1) / 2; }

/* tile [T][13] -> logp [skim_drtty_output_frames(T)][33]. Thread-safe: each
 * thread keeps its own scratch. force: an encoder for this run (a bench, the
 * gate), AUTO = the net's own. */
void skim_drtty_net_run(const SkimDrttyNet *net, const float *tile, guint T, float *logp,
                        SkimDcw4Isa force);

/* e04's normalisation (noise_q25_active_log1p) of a window's magnitudes in
 * place, x [T][13]: each frame's level = its 4th smallest bin (q25 of 13);
 * the frames at least 1 % of the q90 of those levels are active; the noise
 * = q25 of the active frames' magnitudes / 0.7585 (Rayleigh), at least
 * 1e-3 of the peak and 1e-5; x = log1p(x / noise). */
void skim_drtty_normalize(float *x, guint T);

G_END_DECLS
