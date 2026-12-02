// neteq.js — WebRTC's NetEq (modules/audio_coding/neteq) in plain JavaScript:
// the adaptive jitter buffer and packet-loss concealment of every WebRTC
// call, here between the waterfall's audio socket and the loudspeaker.
//
// A translation, not a re-design: the same classes, the same fixed-point
// arithmetic (int16 samples, Q14/Q15/Q30 factors, the SPL routines it calls
// — common_audio/signal_processing, WebRtcSpl_SqrtFloor from
// third_party/spl_sqrt_floor), the same thresholds and the same decision
// tree, at 8 kHz mono, so what it does can be read against upstream file by
// file (each part below names its source). Left out, as nothing here uses
// them: codecs (our payload is PCM — µ-law decoded by the page), RED, DTMF,
// comfort noise, the muted state, stereo, the other sample rates, and the
// statistics calculator (a few counters instead). The clock is NetEq's own
// TickTimer: one tick a GetAudio (10 ms of output — the sound card's clock),
// a packet arrives at the tick of the last GetAudio, so a puller that takes
// several 10 ms at once (a browser's audio callback) shows as jitter, as it
// would upstream.
//
// Upstream: https://webrtc.googlesource.com/src, commit
// 5c2114e251ee274c81be973d6fb09032e9cb83b4 (2026-12-02); the WebRTC patent
// grant in web/neteq/PATENTS, how it was checked in web/neteq/VENDOR.md.
// Checked bit for bit against the C++ (tools/neteq-ref/).
//
// Copyright (c) 2011, The WebRTC project authors. All rights reserved.
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//  * Redistributions of source code must retain the above copyright notice,
//    this list of conditions and the following disclaimer.
//  * Redistributions in binary form must reproduce the above copyright
//    notice, this list of conditions and the following disclaimer in the
//    documentation and/or other materials provided with the distribution.
//  * Neither the name of Google nor the names of its contributors may be used
//    to endorse or promote products derived from this software without
//    specific prior written permission.
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
// WebRtcSpl_SqrtFloor: Wilco Dijkstra, 1996, public domain.
//
// API:  const n = new NetEq({ minDelayMs, maxDelayMs });
//       n.insert(timestamp, samples (Float32Array ±1 or Int16Array));
//       const pcm = n.getAudio();   // Int16Array(80): the next 10 ms
//       n.stats();  n.targetDelayMs();  n.bufferMs();
//
// Runs in a page, an AudioWorklet (neteq/player-worklet.js) or node (the
// gate, tests/neteq-js.js).
//
// Part of IonoSpotter. GPL-3.0-or-later (the translated parts BSD-3-Clause).
'use strict';

const NetEq = (() => {
  // ---- integer helpers (C casts and the SPL macros) -------------------------------
  const S16 = (x) => (x << 16) >> 16;                             // (int16_t)
  const SAT16 = (x) => (x > 32767 ? 32767 : x < -32768 ? -32768 : x | 0);
  const SAT32 = (x) => (x > 2147483647 ? 2147483647 : x < -2147483648 ? -2147483648 : x);
  const INT32_MAX = 2147483647;
  const U32 = (x) => x >>> 0;
  const TRUNC = Math.trunc;
  const DIV = (a, b) => TRUNC(a / b);                             // C integer division
  const SHIFT_W32 = (x, c) => (c >= 0 ? (x << c) : (x >> -c));   // WEBRTC_SPL_SHIFT_W32
  const ABS_W32 = (x) => (x < 0 ? -x : x) | 0;

  // ---- common_audio/signal_processing (the C versions) ----------------------------
  function NormW32(a) { a |= 0; return a === 0 ? 0 : Math.clz32(a < 0 ? ~a : a) - 1; }
  function GetSizeInBits(n) { return 32 - Math.clz32(n >>> 0); }
  function MaxAbsValueW16(v, o, n) {
    let m = 0;
    for (let i = 0; i < n; i++) { const a = Math.abs(v[o + i]); if (a > m) m = a; }
    return m > 32767 ? 32767 : m;
  }
  function MaxAbsValueW32(v, o, n) {
    let m = 0;
    for (let i = 0; i < n; i++) { const a = Math.abs(v[o + i]); if (a > m) m = a; }
    return m > INT32_MAX ? INT32_MAX : m;
  }
  function MaxAbsElementW16(v, o, n) {
    let mn = 32767, mx = -32768;
    for (let i = 0; i < n; i++) { const x = v[o + i]; if (x < mn) mn = x; if (x > mx) mx = x; }
    return (mn === mx || mn < -mx) ? mn : mx;
  }
  function MaxIndex(v, o, n) {
    let idx = 0, m = -Infinity;
    for (let i = 0; i < n; i++) if (v[o + i] > m) { m = v[o + i]; idx = i; }
    return idx;
  }
  function DotProductWithScale(v1, o1, v2, o2, n, scaling) {
    let sum = 0;                                                  // int64
    for (let i = 0; i < n; i++) sum += (v1[o1 + i] * v2[o2 + i]) >> scaling;
    return SAT32(sum);
  }
  function CrossCorrelation(out, seq1, o1, seq2, o2, dimSeq, dimCc, rightShifts, step) {
    for (let i = 0; i < dimCc; i++) {
      let corr = 0;
      for (let j = 0; j < dimSeq; j++) corr = (corr + ((seq1[o1 + j] * seq2[o2 + j]) >> rightShifts)) | 0;
      o2 += step;
      out[i] = corr;
    }
  }
  function DownsampleFast(din, io, inLen, dout, oo, outLen, coef, coefLen, factor, delay) {
    const endpos = delay + factor * (outLen - 1) + 1;
    if (outLen === 0 || coefLen === 0 || inLen < endpos) return -1;
    for (let i = delay; i < endpos; i += factor) {
      let s = 2048;
      for (let j = 0; j < coefLen; j++) s += coef[j] * din[io + i - j];
      dout[oo++] = SAT16(s >> 12);
    }
    return 0;
  }
  function FilterARFastQ12(din, io, dout, oo, coef, coefLen, n) {
    for (let i = 0; i < n; i++) {
      let sum = 0;
      for (let j = coefLen - 1; j > 0; j--) sum += coef[j] * dout[oo + i - j];
      let output = coef[0] * din[io + i] - sum;
      output = output > 134215679 ? 134215679 : output < -134217728 ? -134217728 : output;
      dout[oo + i] = S16((output + 2048) >> 12);
    }
  }
  function FilterMAFastQ12(din, io, dout, oo, B, BLen, n) {
    for (let i = 0; i < n; i++) {
      let o = 0;
      for (let j = 0; j < BLen; j++) o += B[j] * din[io + i - j];
      o = o > 134215679 ? 134215679 : o < -134217728 ? -134217728 : o;
      dout[oo + i] = S16((o + 2048) >> 12);
    }
  }
  function AffineTransformVector(out, oo, vin, io, gain, add, rightShifts, n) {
    for (let i = 0; i < n; i++) out[oo + i] = SAT16(((vin[io + i] * gain + add) | 0) >> rightShifts);
  }
  function ScaleAndAddVectorsWithRound(v1, o1, s1, v2, o2, s2, rightShifts, out, oo, n) {
    const round = (1 << rightShifts) >> 1;
    for (let i = 0; i < n; i++) out[oo + i] = S16((v1[o1 + i] * s1 + v2[o2 + i] * s2 + round) >> rightShifts);
  }
  function VectorBitShiftW16(res, ro, vin, io, n, rightShifts) {
    if (rightShifts > 0) for (let i = 0; i < n; i++) res[ro + i] = vin[io + i] >> rightShifts;
    else for (let i = 0; i < n; i++) res[ro + i] = S16(vin[io + i] * (1 << -rightShifts));
  }
  function VectorBitShiftW32ToW16(out, oo, vin, io, n, rightShifts) {
    if (rightShifts >= 0) for (let i = 0; i < n; i++) out[oo + i] = SAT16(vin[io + i] >> rightShifts);
    else for (let i = 0; i < n; i++) out[oo + i] = SAT16(vin[io + i] << -rightShifts);
  }
  function SqrtFloor(value) {                       // third_party/spl_sqrt_floor
    value |= 0;
    let root = 0;
    for (let N = 15; N >= 0; N--) {
      const try1 = (root + (1 << N)) | 0;
      if (value >= (try1 << N)) { value = (value - (try1 << N)) | 0; root |= 2 << N; }
    }
    return root >> 1;
  }
  function DivW32W16(num, den) { return den !== 0 ? DIV(num | 0, den) | 0 : 0x7fffffff; }
  function DivW32HiLow(num, denHi, denLow) {
    const approx = S16(DivW32W16(0x1fffffff, denHi));
    let t = ((denHi * approx) << 1) + (((denLow * approx) >> 15) << 1);
    t = (0x7fffffff - t) | 0;
    let tmpHi = S16(t >> 16), tmpLow = S16((t - (tmpHi << 16)) >> 1);
    t = ((tmpHi * approx + ((tmpLow * approx) >> 15)) << 1) | 0;
    tmpHi = S16(t >> 16); tmpLow = S16((t - (tmpHi << 16)) >> 1);
    const numHi = S16(num >> 16), numLow = S16((num - (numHi << 16)) >> 1);
    t = (numHi * tmpHi + ((numHi * tmpLow) >> 15) + ((numLow * tmpHi) >> 15)) | 0;
    return t << 3;
  }
  // levinson_durbin.c — returns 1 for a stable filter (A in Q12), 0 if not.
  function LevinsonDurbin(R, A, K, order) {
    const Rhi = new Int16Array(21), Rlow = new Int16Array(21);
    const Ahi = new Int16Array(21), Alow = new Int16Array(21);
    const Auh = new Int16Array(21), Aul = new Int16Array(21);
    let t1, t2, t3, Khi, Klow, tmpHi, tmpLow, AlphaHi, AlphaLow, AlphaExp;
    let norm = NormW32(R[0]);
    for (let i = 0; i <= order; i++) {
      t1 = Math.imul(R[i], 1 << norm);
      Rhi[i] = t1 >> 16;
      Rlow[i] = (t1 - Rhi[i] * 65536) >> 1;
    }
    t2 = Math.imul(R[1], 1 << norm);
    t3 = ABS_W32(t2);
    t1 = DivW32HiLow(t3, Rhi[0], Rlow[0]);
    if (t2 > 0) t1 = -t1 | 0;
    Khi = S16(t1 >> 16);
    Klow = S16((t1 - Khi * 65536) >> 1);
    K[0] = Khi;
    t1 >>= 4;
    Ahi[1] = t1 >> 16;
    Alow[1] = (t1 - Ahi[1] * 65536) >> 1;
    t1 = ((((Khi * Klow) >> 14) + Khi * Khi) * 2) | 0;
    t1 = ABS_W32(t1);
    t1 = (0x7fffffff - t1) | 0;
    tmpHi = S16(t1 >> 16); tmpLow = S16((t1 - (tmpHi << 16)) >> 1);
    t1 = ((Rhi[0] * tmpHi + ((Rhi[0] * tmpLow) >> 15) + ((Rlow[0] * tmpHi) >> 15)) << 1) | 0;
    AlphaExp = NormW32(t1);
    t1 = t1 << AlphaExp;
    AlphaHi = S16(t1 >> 16); AlphaLow = S16((t1 - (AlphaHi << 16)) >> 1);
    for (let i = 2; i <= order; i++) {
      t1 = 0;
      for (let j = 1; j < i; j++) {
        t1 = (t1 + (Rhi[j] * Ahi[i - j] * 2) + ((((Rhi[j] * Alow[i - j]) >> 15) + ((Rlow[j] * Ahi[i - j]) >> 15)) * 2)) | 0;
      }
      t1 = Math.imul(t1, 16);
      t1 = (t1 + Rhi[i] * 65536 + (Rlow[i] << 1)) | 0;
      t2 = ABS_W32(t1);
      t3 = DivW32HiLow(t2, AlphaHi, AlphaLow);
      if (t1 > 0) t3 = -t3 | 0;
      norm = NormW32(t3);
      if (AlphaExp <= norm || t3 === 0) t3 = Math.imul(t3, 1 << AlphaExp);
      else t3 = t3 > 0 ? 0x7fffffff : -0x80000000;
      Khi = S16(t3 >> 16);
      Klow = S16((t3 - Khi * 65536) >> 1);
      K[i - 1] = Khi;
      if (Math.abs(Khi) > 32750) return 0;
      for (let j = 1; j < i; j++) {
        t1 = (Ahi[j] * 65536 + (Alow[j] << 1)) | 0;
        t1 = (t1 + (Khi * Ahi[i - j] + ((Khi * Alow[i - j]) >> 15) + ((Klow * Ahi[i - j]) >> 15)) * 2) | 0;
        Auh[j] = t1 >> 16;
        Aul[j] = (t1 - Auh[j] * 65536) >> 1;
      }
      t3 >>= 4;
      Auh[i] = t3 >> 16;
      Aul[i] = (t3 - Auh[i] * 65536) >> 1;
      t1 = ((((Khi * Klow) >> 14) + Khi * Khi) * 2) | 0;
      t1 = ABS_W32(t1);
      t1 = (0x7fffffff - t1) | 0;
      tmpHi = S16(t1 >> 16); tmpLow = S16((t1 - (tmpHi << 16)) >> 1);
      t1 = ((AlphaHi * tmpHi + ((AlphaHi * tmpLow) >> 15) + ((AlphaLow * tmpHi) >> 15)) << 1) | 0;
      norm = NormW32(t1);
      t1 = t1 << norm;
      AlphaHi = S16(t1 >> 16); AlphaLow = S16((t1 - (AlphaHi << 16)) >> 1);
      AlphaExp += norm;
      for (let j = 1; j <= i; j++) { Ahi[j] = Auh[j]; Alow[j] = Aul[j]; }
    }
    A[0] = 4096;
    for (let i = 1; i <= order; i++) {
      t1 = (Ahi[i] * 65536 + (Alow[i] << 1)) | 0;
      A[i] = S16((Math.imul(t1, 2) + 32768) >> 16);
    }
    return 1;
  }

  // ---- cross_correlation.cc ---------------------------------------------------------
  function CrossCorrelationWithAutoShift(s1, o1, s2, o2, s1Len, ccLen, step, out) {
    const max1 = MaxAbsElementW16(s1, o1, s1Len);
    const shift2 = step * (ccLen - 1);
    const start2 = shift2 >= 0 ? o2 : o2 + shift2;
    const max2 = MaxAbsElementW16(s2, start2, s1Len + Math.abs(shift2));
    const maxValue = Math.abs(max1 * max2) * s1Len;
    const factor = Math.floor(maxValue / 2147483648);
    const scaling = factor === 0 ? 0 : 31 - NormW32(factor);
    CrossCorrelation(out, s1, o1, s2, o2, s1Len, ccLen, scaling, step);
    return scaling;
  }

  // ---- dsp_helper.cc ----------------------------------------------------------------
  const kParabolaCoefficients = [
    [120, 32, 64], [140, 44, 75], [150, 50, 80], [160, 57, 85],
    [180, 72, 96], [200, 89, 107], [210, 98, 112], [220, 108, 117],
    [240, 128, 128], [260, 150, 139], [270, 162, 144], [280, 174, 149],
    [300, 200, 160], [320, 228, 171], [330, 242, 176], [340, 257, 181],
    [360, 288, 192]];
  const kDownsample8kHzTbl = [1229, 1638, 1229];
  const kMuteFactorStart8kHz = 27307, kMuteFactorIncrement8kHz = -5461;
  const kUnmuteFactorStart8kHz = 5461, kUnmuteFactorIncrement8kHz = 5461;

  function RampSignal(input, io, n, factor, increment, output, oo) {
    let fq20 = (factor << 6) + 32;
    for (let i = 0; i < n; i++) {
      output[oo + i] = S16((factor * input[io + i] + 8192) >> 14);
      fq20 += increment;
      fq20 = Math.max(fq20, 0);
      factor = Math.min(fq20 >> 6, 16384);
    }
    return factor;
  }
  function ParabolicFit(p, fsMult, peakIndex) {    // → [index, value]
    const fitIndex = [0, 8, 16];                    // fs_mult 1
    const num = p[0] * -3 + p[1] * 4 - p[2];
    const den = p[0] + p[1] * -2 + p[2];
    const temp = num * 120;
    let flag = 1;
    const stp = kParabolaCoefficients[fitIndex[fsMult]][0] - kParabolaCoefficients[fitIndex[fsMult - 1]][0];
    const strt = DIV(kParabolaCoefficients[fitIndex[fsMult]][0] + kParabolaCoefficients[fitIndex[fsMult - 1]][0], 2);
    let lmt, value = 0;
    if (temp < -den * strt) {
      lmt = strt - stp;
      while (flag) {
        if (flag === fsMult || temp > -den * lmt) {
          const c = kParabolaCoefficients[fitIndex[fsMult - flag]];
          value = S16(DIV(den * c[1] + num * c[2] + p[0] * 256, 256));
          peakIndex = peakIndex * 2 * fsMult - flag;
          flag = 0;
        } else { flag++; lmt -= stp; }
      }
    } else if (temp > -den * (strt + stp)) {
      lmt = strt + 2 * stp;
      while (flag) {
        if (flag === fsMult || temp < -den * lmt) {
          const c = kParabolaCoefficients[fitIndex[fsMult + flag]];
          value = S16(DIV(den * c[1] + num * c[2] + p[0] * 256, 256));
          peakIndex = peakIndex * 2 * fsMult + flag;
          flag = 0;
        } else { flag++; lmt += stp; }
      }
    } else {
      value = p[1];
      peakIndex = peakIndex * 2 * fsMult;
    }
    return [peakIndex, value];
  }
  // → { index: [...], value: [...] }; `data` is changed when numPeaks > 1.
  function PeakDetection(data, o, len, numPeaks, fsMult) {
    const index = [0, 0, 0], value = [0, 0, 0];
    if (len === 0) return { index, value };
    const single = numPeaks === 1;
    const search = single ? len : len - 1;
    const edge = search - 1;
    for (let i = 0; i < numPeaks; i++) {
      const peak = MaxIndex(data, o, search);
      const next = (single && peak === edge) ? 0 : data[o + peak + 1];
      let r;
      if (peak === 0) r = [0, data[o]];
      else if (peak === edge) {
        if (data[o + peak] > next) r = ParabolicFit([data[o + peak - 1], data[o + peak], next], fsMult, peak);
        else r = [(peak * 2 + 1) * fsMult, data[o + peak] + TRUNC((next - data[o + peak]) / 2)];   // std::midpoint
      } else r = ParabolicFit([data[o + peak - 1], data[o + peak], data[o + peak + 1]], fsMult, peak);
      index[i] = r[0]; value[i] = r[1];
      if (i !== numPeaks - 1) {
        const lo = peak > 2 ? peak - 2 : 0, hi = Math.min(len - 1, peak + 2);
        for (let k = lo; k <= hi; k++) data[o + k] = 0;
      }
    }
    return { index, value };
  }
  function MinDistortion(signal, o, minLag, maxLag, len) {      // → [index, value]
    let best = 0, min = INT32_MAX;
    for (let i = minLag; i <= maxLag; i++) {
      let sum = 0;
      for (let j = 0; j < len; j++) sum = (sum + Math.abs(signal[o + j] - signal[o + j - i])) | 0;
      if (sum < min) { min = sum; best = i; }
    }
    return [best, min];
  }
  function CrossFade(in1, o1, in2, o2, n, mixFactor, dec, out, oo) {   // → the mix factor
    let f = mixFactor, c = S16(16384 - f);
    for (let i = 0; i < n; i++) {
      out[oo + i] = S16((f * in1[o1 + i] + c * in2[o2 + i] + 8192) >> 14);
      f = S16(f - dec);
      c = S16(c + dec);
    }
    return f;
  }
  function UnmuteSignal(input, io, n, factor, increment, output, oo) {  // → the factor
    let f16 = factor & 0xffff, f32 = (f16 << 6) + 32;
    for (let i = 0; i < n; i++) {
      output[oo + i] = S16((f16 * input[io + i] + 8192) >> 14);
      f32 = Math.max(f32 + increment, 0);
      f16 = Math.min(16384, f32 >> 6);
    }
    return S16(f16);
  }
  function MuteSignal(signal, o, slope, n) {
    let f = (16384 << 6) + 32;
    for (let i = 0; i < n; i++) {
      signal[o + i] = S16(((f >> 6) * signal[o + i] + 8192) >> 14);
      f -= slope;
    }
  }
  function DownsampleTo4kHz(input, io, inLen, outLen, compensateDelay, output) {
    return DownsampleFast(input, io + 2, inLen - 2, output, 0, outLen, kDownsample8kHzTbl, 3, 2,
      compensateDelay ? 2 : 0);
  }

  // ---- audio_vector.cc / sync_buffer.cc (one channel) ---------------------------------
  class AudioVector {
    constructor(size = 0) { this.a = new Int16Array(Math.max(64, size)); this.n = size; }
    size() { return this.n; }
    reserve(m) {
      if (this.a.length >= m) return;
      let c = this.a.length;
      while (c < m) c *= 2;
      const b = new Int16Array(c);
      b.set(this.a.subarray(0, this.n));
      this.a = b;
    }
    clear() { this.n = 0; }
    pushBack(src, off, len) {
      if (len <= 0) return;
      this.reserve(this.n + len);
      this.a.set(src.subarray(off, off + len), this.n);
      this.n += len;
    }
    pushBackVector(v, len = v.n, pos = 0) { this.pushBack(v.a, pos, len); }
    pushBackFromIndex(v, index) {                // AudioMultiVector::PushBackFromIndex
      index = Math.min(index, v.n - 1);
      this.pushBack(v.a, index, v.n - index);
    }
    popFront(len) {
      len = Math.min(len, this.n);
      if (len <= 0) return;
      this.a.copyWithin(0, len, this.n);
      this.n -= len;
    }
    popBack(len) { this.n -= Math.min(Math.max(len, 0), this.n); }
    extend(len) {
      if (len <= 0) return;
      this.reserve(this.n + len);
      this.a.fill(0, this.n, this.n + len);
      this.n += len;
    }
    assertSize(m) { if (this.n < m) this.extend(m - this.n); }
    insertZerosAt(len, pos) {
      if (len <= 0) return;
      pos = Math.min(this.n, pos);
      this.reserve(this.n + len);
      this.a.copyWithin(pos + len, pos, this.n);
      this.a.fill(0, pos, pos + len);
      this.n += len;
    }
    overwriteAt(src, off, len, pos) {
      if (len <= 0) return;
      pos = Math.min(this.n, pos);
      this.reserve(Math.max(this.n, pos + len));
      this.a.set(src.subarray(off, off + len), pos);
      this.n = Math.max(this.n, pos + len);
    }
    overwriteAtVector(v, len, pos) { this.overwriteAt(v.a, 0, Math.min(len, v.n), pos); }
    copyTo(len, pos, dst, dOff) {
      len = Math.min(len, this.n - pos);
      if (len > 0) dst.set(this.a.subarray(pos, pos + len), dOff);
    }
    copyToVector(v) { v.n = 0; v.pushBack(this.a, 0, this.n); }
    crossFade(app, fadeLen) {                     // AudioVector::CrossFade
      fadeLen = Math.min(fadeLen, this.n, app.n);
      const pos = this.n - fadeLen;
      const step = DIV(16384, fadeLen + 1);
      let alpha = 16384;
      for (let i = 0; i < fadeLen; i++) {
        alpha -= step;
        this.a[pos + i] = S16((alpha * this.a[pos + i] + (16384 - alpha) * app.a[i] + 8192) >> 14);
      }
      if (app.n - fadeLen > 0) this.pushBack(app.a, fadeLen, app.n - fadeLen);
    }
  }
  class SyncBuffer extends AudioVector {
    constructor(length) { super(length); this.nextIndex = length; this.endTimestamp = 0; }
    futureLength() { return this.n - this.nextIndex; }
    pushBackSync(v) {
      const added = v.n;
      super.pushBackVector(v);
      super.popFront(added);
      this.nextIndex = added <= this.nextIndex ? this.nextIndex - added : 0;
    }
    pushFrontZeros(len) { this.insertZerosAtIndex(len, 0); }
    insertZerosAtIndex(len, pos) {
      pos = Math.min(pos, this.n);
      len = Math.min(len, this.n - pos);
      this.popBack(len);
      this.insertZerosAt(len, pos);
      if (this.nextIndex >= pos) this.setNextIndex(this.nextIndex + len);
    }
    replaceAtIndex(v, len, pos) {
      pos = Math.min(pos, this.n);
      len = Math.min(len, this.n - pos);
      this.overwriteAtVector(v, len, pos);
    }
    getNextAudio(out) {
      if (this.nextIndex + out.length > this.n) return false;
      out.set(this.a.subarray(this.nextIndex, this.nextIndex + out.length));
      this.nextIndex += out.length;
      return true;
    }
    readFromEnd(len, dst) { len = Math.min(len, this.n); dst.set(this.a.subarray(this.n - len, this.n), 0); return len; }
    increaseEndTimestamp(inc) { this.endTimestamp = U32(this.endTimestamp + inc); }
    setNextIndex(v) { this.nextIndex = Math.min(v, this.n); }
  }

  // ---- random_vector.cc -------------------------------------------------------------
  const kRandomTable = new Int16Array([
    2680, 5532, 441, 5520, 16170, -5146, -1024, -8733, 3115, 9598, -10380, -4959, -1280, -21716, 7133, -1522,
    13458, -3902, 2789, -675, 3441, 5016, -13599, -4003, -2739, 3922, -7209, 13352, -11617, -7241, 12905, -2314,
    5426, 10121, -9702, 11207, -13542, 1373, 816, -5934, -12504, 4798, 1811, 4112, -613, 201, -10367, -2960,
    -2419, 3442, 4299, -6116, -6092, 1552, -1650, -480, -1237, 18720, -11858, -8303, -8212, 865, -2890, -16968,
    12052, -5845, -5912, 9777, -5665, -6294, 5426, -4737, -6335, 1652, 761, 3832, 641, -8552, -9084, -5753,
    8146, 12156, -4915, 15086, -1231, -1869, 11749, -9319, -6403, 11407, 6232, -1683, 24340, -11166, 4017, -10448,
    3153, -2936, 6212, 2891, -866, -404, -4807, -2324, -1917, -2388, -6470, -3895, -10300, 5323, -5403, 2205,
    4640, 7022, -21186, -6244, -882, -10031, -3395, -12885, 7155, -5339, 5079, -2645, -9515, 6622, 14651, 15852,
    359, 122, 8246, -3502, -6696, -3679, -13535, -1409, -704, -7403, -4007, 1798, 279, -420, -12796, -14219,
    1141, 3359, 11434, 7049, -6684, -7473, 14283, -4115, -9123, -8969, 4152, 4117, 13792, 5742, 16168, 8661,
    -1609, -6095, 1881, 14380, -5588, 6758, -6425, -22969, -7269, 7031, 1119, -1611, -5850, -11281, 3559, -8952,
    -10146, -4667, -16251, -1538, 2062, -1012, -13073, 227, -3142, -5265, 20, 5770, -7559, 4740, -4819, 992,
    -8208, -7130, -4652, 6725, 7369, -1036, 13144, -1588, -5304, -2344, -449, -5705, -8894, 5205, -17904, -11188,
    -1022, 4852, 10101, -5255, -4200, -752, 7941, -1543, 5959, 14719, 13346, 17045, -15605, -1678, -1600, -9230,
    68, 23348, 1172, 7750, 11212, -18227, 9956, 4161, 883, 3947, 4341, 1014, -4889, -2603, 1246, -5630,
    -3596, -870, -1298, 2784, -3317, -6612, -20541, 4166, 4181, -8625, 3562, 12890, 4761, 3205, -12259, -8579]);
  class RandomVector {
    constructor() { this.reset(); }
    reset() { this.seed = 777; this.seedIncrement = 1; }
    generate(len, out, oo) {
      for (let i = 0; i < len; i++) {
        this.seed = U32(this.seed + this.seedIncrement);
        out[oo + i] = kRandomTable[this.seed & 255];
      }
    }
    increaseSeedIncrement(by) { this.seedIncrement = S16(this.seedIncrement + by) & 255; }
  }

  // ---- background_noise.cc ----------------------------------------------------------
  const kMaxLpcOrder = 8, kVecLen = 256, kLogVecLen = 8, kResidualLength = 64, kLogResidualLength = 6;
  const kThresholdIncrement = 229;
  class BackgroundNoise {
    constructor() { this.reset(); }
    reset() {
      this.initialized = false;
      this.energy = 2500;
      this.maxEnergy = 0;
      this.energyUpdateThreshold = 500000;
      this.lowEnergyUpdateThreshold = 0;
      this.filterState = new Int16Array(kMaxLpcOrder);
      this.filter = new Int16Array(kMaxLpcOrder + 1);
      this.filter[0] = 4096;
      this.muteFactor = 0;
      this.scale = 20000;
      this.scaleShift = 24;
    }
    update(sb) {
      const ac = new Int32Array(kMaxLpcOrder + 1), fo = new Int16Array(kMaxLpcOrder + kResidualLength);
      const refl = new Int16Array(kMaxLpcOrder), lpc = new Int16Array(kMaxLpcOrder + 1);
      const tmp = new Int16Array(kVecLen + kMaxLpcOrder), T = kMaxLpcOrder;
      sb.copyTo(kVecLen, sb.n - kVecLen, tmp, T);
      const scale = CrossCorrelationWithAutoShift(tmp, T, tmp, T, kVecLen, kMaxLpcOrder + 1, -1, ac);
      const sampleEnergy = ac[0] >> (kLogVecLen - scale);
      if (sampleEnergy < this.energyUpdateThreshold) {
        if (ac[0] <= 0) return false;
        this.energyUpdateThreshold = Math.max(sampleEnergy, 1);
        this.lowEnergyUpdateThreshold = 0;
        if (LevinsonDurbin(ac, lpc, refl, kMaxLpcOrder) !== 1) return false;
        FilterMAFastQ12(tmp, T + kVecLen - kResidualLength, fo, 0, lpc, kMaxLpcOrder + 1, kResidualLength);
        const residual = DotProductWithScale(fo, 0, fo, 0, kResidualLength, 0);
        if (sampleEnergy > 0 && 5 * residual >= 16 * sampleEnergy) {
          this.saveParameters(lpc, tmp, T + kVecLen - kMaxLpcOrder, sampleEnergy, residual);
          return true;
        }
      } else this.incrementEnergyThreshold(sampleEnergy);
      return false;
    }
    generate(randomVector, n, buffer) {          // GenerateBackgroundNoise; noise at buffer[8..]
      const scaled = new Int16Array(kMaxRate * 125);
      if (this.initialized) {
        buffer.set(this.filterState, 0);
        const dc = this.scaleShift > 1 ? 1 << (this.scaleShift - 1) : 0;
        AffineTransformVector(scaled, 0, randomVector, 0, this.scale, dc, this.scaleShift, n);
        FilterARFastQ12(scaled, 0, buffer, kMaxLpcOrder, this.filter, kMaxLpcOrder + 1, n);
        this.filterState.set(buffer.subarray(kMaxLpcOrder + n - kMaxLpcOrder, kMaxLpcOrder + n));
        if (this.muteFactor < 16384) {
          AffineTransformVector(buffer, kMaxLpcOrder, buffer, kMaxLpcOrder, this.muteFactor, 8192, 14, n);
        }
      } else buffer.fill(0, kMaxLpcOrder, kMaxLpcOrder + n);
    }
    incrementEnergyThreshold(sampleEnergy) {
      let t = (kThresholdIncrement * this.lowEnergyUpdateThreshold) >> 16;
      t += kThresholdIncrement * (this.energyUpdateThreshold & 0xff);
      t += (kThresholdIncrement * ((this.energyUpdateThreshold >> 8) & 0xff)) << 8;
      this.lowEnergyUpdateThreshold = (this.lowEnergyUpdateThreshold + t) | 0;
      this.energyUpdateThreshold = (this.energyUpdateThreshold + kThresholdIncrement * (this.energyUpdateThreshold >> 16)) | 0;
      this.energyUpdateThreshold = (this.energyUpdateThreshold + (this.lowEnergyUpdateThreshold >> 16)) | 0;
      this.lowEnergyUpdateThreshold &= 0xffff;
      this.maxEnergy = this.maxEnergy - (this.maxEnergy >> 10);
      if (sampleEnergy > this.maxEnergy) this.maxEnergy = sampleEnergy;
      const e = ((this.maxEnergy + 524288) | 0) >> 20;
      if (e > this.energyUpdateThreshold) this.energyUpdateThreshold = e;
    }
    saveParameters(lpc, state, so, sampleEnergy, residual) {
      this.filter.set(lpc);
      this.filterState.set(state.subarray(so, so + kMaxLpcOrder));
      this.energy = Math.max(sampleEnergy, 1);
      this.energyUpdateThreshold = this.energy;
      this.lowEnergyUpdateThreshold = 0;
      let ns = NormW32(residual) - 1;
      if (ns & 1) ns -= 1;
      residual = SHIFT_W32(residual, ns);
      this.scale = S16(SqrtFloor(residual));
      this.scaleShift = S16(13 + DIV(kLogResidualLength + ns, 2));
      this.initialized = true;
    }
  }

  // ---- expand.cc --------------------------------------------------------------------
  const kUnvoicedLpcOrder = 6, kNumCorrelationCandidates = 3, kDistortionLength = 20;
  const kLpcAnalysisLength = 160, kNumLags = 3, kMaxConsecutiveExpands = 200;
  const kMaxRate = 48000 / 8000;                   // the buffers are sized for kMaxSampleRate, as upstream's
  class Expand {
    constructor(bgn, sb, rv, fs) {
      this.bgn = bgn; this.sb = sb; this.rv = rv; this.fs = fs;
      this.fsMult = fs / 8000;
      this.overlapLength = 5 * fs / 8000;
      this.lagIndexDirection = 0; this.currentLagIndex = 0;
      this.stopMuting = false; this.expandDurationSamples = 0;
      this.expandLags = [0, 0, 0];
      this.maxLag = 0;
      this.p = {                                  // ChannelParameters
        muteFactor: 16384, arFilter: new Int16Array(kUnvoicedLpcOrder + 1),
        arFilterState: new Int16Array(kUnvoicedLpcOrder), arGain: 0, arGainScale: 0,
        voiceMixFactor: 0, currentVoiceMixFactor: 0,
        expandVector0: new AudioVector(), expandVector1: new AudioVector(),
        onset: false, muteSlope: 0,
      };
      this.randomVector = new Int16Array(kMaxRate * 120 + 30);   // kMaxSampleRate / 8000 * 120 + 30
      this.reset();
    }
    reset() {
      this.firstExpand = true;
      this.consecutiveExpands = 0;
      this.maxLag = 0;
      this.p.expandVector0.clear();
      this.p.expandVector1.clear();
    }
    muteFactor() { return this.p.muteFactor; }
    muted() { return !(this.firstExpand || this.stopMuting) && this.p.muteFactor === 0; }
    process(output) {
      const rv = this.randomVector, p = this.p, fsMult = this.fsMult, ov = this.overlapLength;
      const scaledRandom = new Int16Array(kMaxRate * 125);
      const tempData = new Int16Array(3600);       // voiced_vector_storage; voiced_vector at +overlap
      const voiced = ov;
      const mem = new Int16Array(kMaxLpcOrder + kMaxRate * 125);   // unvoiced_array_memory
      const unvoiced = kUnvoicedLpcOrder, noise = kMaxLpcOrder;
      if (this.firstExpand) {
        this.analyzeSignal(rv);
        this.firstExpand = false;
        this.expandDurationSamples = 0;
      } else {
        this.generateRandomVector(2, this.maxLag, rv);
      }
      this.updateLagIndex();
      const expansionVectorLength = this.maxLag + ov;
      const currentLag = this.expandLags[this.currentLagIndex];
      const pos = expansionVectorLength - currentLag - ov;
      const tempLen = currentLag + ov;
      if (this.currentLagIndex === 0) {
        p.expandVector0.copyTo(tempLen, pos, tempData, 0);
      } else {
        const t0 = new Int16Array(tempLen), t1 = new Int16Array(tempLen);
        p.expandVector0.copyTo(tempLen, pos, t0, 0);
        p.expandVector1.copyTo(tempLen, pos, t1, 0);
        if (this.currentLagIndex === 1) ScaleAndAddVectorsWithRound(t0, 0, 3, t1, 0, 1, 2, tempData, 0, tempLen);
        else ScaleAndAddVectorsWithRound(t0, 0, 1, t1, 0, 1, 1, tempData, 0, tempLen);
      }
      let mutingWindow = kMuteFactorStart8kHz, mutingInc = kMuteFactorIncrement8kHz;
      let unmutingWindow = kUnmuteFactorStart8kHz, unmutingInc = kUnmuteFactorIncrement8kHz;
      if (p.muteFactor > 819 && p.currentVoiceMixFactor > 8192) {
        const start = this.sb.n - ov, a = this.sb.a;
        for (let i = 0; i < ov; i++) {
          a[start + i] = S16((a[start + i] * mutingWindow + ((p.muteFactor * tempData[i]) >> 14) * unmutingWindow + 16384) >> 15);
          mutingWindow = S16(mutingWindow + mutingInc);
          unmutingWindow = S16(unmutingWindow + unmutingInc);
        }
      }
      // the unvoiced part
      mem.set(p.arFilterState, unvoiced - kUnvoicedLpcOrder);
      const addConstant = p.arGainScale > 0 ? 1 << (p.arGainScale - 1) : 0;
      AffineTransformVector(scaledRandom, 0, rv, 0, p.arGain, addConstant, p.arGainScale, currentLag);
      FilterARFastQ12(scaledRandom, 0, mem, unvoiced, p.arFilter, kUnvoicedLpcOrder + 1, currentLag);
      p.arFilterState.set(mem.subarray(unvoiced + currentLag - kUnvoicedLpcOrder, unvoiced + currentLag));
      // voiced + unvoiced
      let tempShift = (31 - NormW32(this.maxLag)) - 5;
      let mixFactorIncrement = S16(256 >> tempShift);
      if (this.stopMuting) mixFactorIncrement = 0;
      tempShift = 8 - tempShift;
      let tempLength = (p.currentVoiceMixFactor - p.voiceMixFactor) >> tempShift;
      if (tempLength < 0 || tempLength > currentLag) tempLength = currentLag;   // size_t
      p.currentVoiceMixFactor = CrossFade(tempData, voiced, mem, unvoiced, tempLength, p.currentVoiceMixFactor,
        mixFactorIncrement, tempData, 0);
      if (tempLength < currentLag) {
        if (mixFactorIncrement !== 0) p.currentVoiceMixFactor = p.voiceMixFactor;
        const tempScale = S16(16384 - p.currentVoiceMixFactor);
        ScaleAndAddVectorsWithRound(tempData, voiced + tempLength, p.currentVoiceMixFactor, mem, unvoiced + tempLength,
          tempScale, 14, tempData, tempLength, currentLag - tempLength);
      }
      if (this.consecutiveExpands === 3) p.muteSlope = Math.max(p.muteSlope, DIV(1049, fsMult));
      if (this.consecutiveExpands === 7) p.muteSlope = Math.max(p.muteSlope, DIV(2097, fsMult));
      if (this.consecutiveExpands !== 0 || !p.onset) {
        AffineTransformVector(tempData, 0, tempData, 0, p.muteFactor, 8192, 14, currentLag);
        if (!this.stopMuting) {
          MuteSignal(tempData, 0, p.muteSlope, currentLag);
          let gain = S16(16384 - ((currentLag * p.muteSlope + 8192) >> 6));
          gain = S16((gain * p.muteFactor + 8192) >> 14);
          if (this.consecutiveExpands > 3 && gain >= p.muteFactor) p.muteFactor = 0;
          else p.muteFactor = gain;
        }
      }
      // background noise
      this.bgn.generate(rv, currentLag, mem);
      for (let i = 0; i < currentLag; i++) tempData[i] = S16(tempData[i] + mem[noise + i]);
      output.clear();
      output.assertSize(currentLag);
      output.overwriteAt(tempData, 0, currentLag, 0);
      this.consecutiveExpands = this.consecutiveExpands >= kMaxConsecutiveExpands ? kMaxConsecutiveExpands : this.consecutiveExpands + 1;
      this.expandDurationSamples = Math.min(this.expandDurationSamples + output.n, this.fs * 2);
      return 0;
    }
    setParametersForNormalAfterExpand() {
      this.currentLagIndex = 0;
      this.lagIndexDirection = 0;
      this.stopMuting = true;
    }
    setParametersForMergeAfterExpand() {
      this.currentLagIndex = -1;
      this.lagIndexDirection = 1;
      this.stopMuting = true;
    }
    initializeForAnExpandPeriod() {
      this.lagIndexDirection = 1;
      this.currentLagIndex = -1;
      this.stopMuting = false;
      this.rv.seedIncrement = 1;
      this.consecutiveExpands = 0;
      this.p.currentVoiceMixFactor = 16384;
      this.p.muteFactor = 16384;
      this.bgn.muteFactor = 0;
    }
    tooManyExpands() { return this.consecutiveExpands >= kMaxConsecutiveExpands; }
    analyzeSignal(randomVector) {
      const p = this.p, fsMult = this.fsMult, ov = this.overlapLength;
      const autoCorrelation = new Int32Array(kUnvoicedLpcOrder + 1);
      const reflectionCoeff = new Int16Array(kUnvoicedLpcOrder);
      const correlationVector = new Int16Array(kMaxRate * 102);
      const bestDistortionIndex = [0, 0, 0], bestDistortionW32 = [0, 0, 0];
      const bestDistortion = new Int16Array(kNumCorrelationCandidates);
      const correlationVector2 = new Int32Array(99 * kMaxRate + 1);
      const mem = new Int16Array(kMaxLpcOrder + kMaxRate * 125);
      const unvoiced = kUnvoicedLpcOrder;
      const fsMult4 = fsMult * 4, fsMult20 = fsMult * 20, fsMult120 = fsMult * 120;
      const distLen = fsMult * kDistortionLength, lpcLen = fsMult * kLpcAnalysisLength;
      const signalLength = 256 * fsMult;
      const hist = new Int16Array(signalLength);
      this.sb.copyTo(signalLength, this.sb.n - signalLength, hist, 0);
      this.initializeForAnExpandPeriod();
      let correlationLength = 51;
      this.correlation(hist, signalLength, correlationVector);
      const pk = PeakDetection(correlationVector, 0, correlationLength, kNumCorrelationCandidates, fsMult);
      const bestCorrelationIndex = pk.index.map((x) => x + fsMult20);
      const bestCorrelation = pk.value;
      let distortionScale = 0;
      for (let i = 0; i < kNumCorrelationCandidates; i++) {
        const minIndex = Math.max(fsMult20, bestCorrelationIndex[i] - fsMult4);
        const maxIndex = Math.min(fsMult120 - 1, bestCorrelationIndex[i] + fsMult4);
        const md = MinDistortion(hist, signalLength - distLen, minIndex, maxIndex, distLen);
        bestDistortionIndex[i] = md[0]; bestDistortionW32[i] = md[1];
        distortionScale = Math.max(16 - NormW32(md[1]), distortionScale);
      }
      VectorBitShiftW32ToW16(bestDistortion, 0, bestDistortionW32, 0, kNumCorrelationCandidates, distortionScale);
      let bestRatio = -2147483648, bestIndex = -1;
      for (let i = 0; i < kNumCorrelationCandidates; i++) {
        let ratio;
        if (bestDistortion[i] > 0) ratio = DIV(bestCorrelation[i] * 65536, bestDistortion[i]) | 0;
        else if (bestCorrelation[i] === 0) ratio = 0;
        else ratio = INT32_MAX;
        if (ratio > bestRatio) { bestIndex = i; bestRatio = ratio; }
      }
      const distortionLag = bestDistortionIndex[bestIndex];
      const correlationLag = bestCorrelationIndex[bestIndex];
      this.maxLag = Math.max(distortionLag, correlationLag);
      correlationLength = Math.max(Math.min(distortionLag + 10, fsMult120), 60 * fsMult);
      const startIndex = Math.min(distortionLag, correlationLag);
      const correlationLags = Math.abs(S16(distortionLag - correlationLag)) + 1;
      // one channel
      const signalMax = MaxAbsValueW16(hist, signalLength - correlationLength - startIndex - correlationLags,
        correlationLength + startIndex + correlationLags - 1);
      let correlationScale = (31 - NormW32(signalMax * signalMax)) + (31 - NormW32(correlationLength)) - 31;
      correlationScale = Math.max(0, correlationScale);
      CrossCorrelation(correlationVector2, hist, signalLength - correlationLength,
        hist, signalLength - correlationLength - startIndex, correlationLength, correlationLags, correlationScale, -1);
      bestIndex = MaxIndex(correlationVector2, 0, correlationLags);
      let maxCorrelation = correlationVector2[bestIndex];
      bestIndex += startIndex;
      let energy1 = DotProductWithScale(hist, signalLength - correlationLength, hist, signalLength - correlationLength,
        correlationLength, correlationScale);
      let energy2 = DotProductWithScale(hist, signalLength - correlationLength - bestIndex,
        hist, signalLength - correlationLength - bestIndex, correlationLength, correlationScale);
      let corrCoefficient;
      if (energy1 > 0 && energy2 > 0) {
        let e1s = Math.max(16 - NormW32(energy1), 0), e2s = Math.max(16 - NormW32(energy2), 0);
        if ((e1s + e2s) & 1) e1s += 1;
        const se1 = energy1 >> e1s, se2 = energy2 >> e2s;
        const sqrtEnergyProduct = S16(SqrtFloor(Math.imul(se1, se2)));
        const ccShift = 14 - ((e1s + e2s) >> 1);
        maxCorrelation = SHIFT_W32(maxCorrelation, ccShift);
        corrCoefficient = DivW32W16(maxCorrelation, sqrtEnergyProduct);
        corrCoefficient = Math.min(16384, corrCoefficient);
      } else corrCoefficient = 0;
      const expansionLength = this.maxLag + ov;
      const v1 = signalLength - expansionLength, v2 = v1 - distortionLag;
      energy1 = DotProductWithScale(hist, v1, hist, v1, expansionLength, correlationScale);
      energy2 = DotProductWithScale(hist, v2, hist, v2, expansionLength, correlationScale);
      let amplitudeRatio;
      if (DIV(energy1, 4) < energy2 && energy1 > DIV(energy2, 4)) {
        const scaledEnergy2 = Math.max(16 - NormW32(energy2), 0);
        const scaledEnergy1 = scaledEnergy2 - 13;
        const energyRatio = DivW32W16(SHIFT_W32(energy1, -scaledEnergy1), S16(energy2 >> scaledEnergy2));
        amplitudeRatio = S16(SqrtFloor(energyRatio << 13));
        p.expandVector0.clear();
        p.expandVector0.pushBack(hist, v1, expansionLength);
        p.expandVector1.clear();
        p.expandVector1.extend(expansionLength);
        const t1 = new Int16Array(expansionLength);
        AffineTransformVector(t1, 0, hist, v2, amplitudeRatio, 4096, 13, expansionLength);
        p.expandVector1.overwriteAt(t1, 0, expansionLength, 0);
      } else {
        p.expandVector0.clear();
        p.expandVector0.pushBack(hist, v1, expansionLength);
        p.expandVector0.copyToVector(p.expandVector1);
        amplitudeRatio = (DIV(energy1, 4) < energy2 || energy2 === 0) ? 4096 : 16384;
      }
      if (distortionLag === correlationLag) {
        this.expandLags = [distortionLag, distortionLag, distortionLag];
      } else {
        this.expandLags[0] = distortionLag;
        this.expandLags[1] = (distortionLag + correlationLag) >> 1;
        this.expandLags[2] = distortionLag > correlationLag
          ? (distortionLag + correlationLag - 1) >> 1 : (distortionLag + correlationLag + 1) >> 1;
      }
      // LPC
      const tempIndex = signalLength - lpcLen - kUnvoicedLpcOrder;
      const tempSignal = new Int16Array(lpcLen + kUnvoicedLpcOrder);
      tempSignal.set(hist.subarray(tempIndex + kUnvoicedLpcOrder, tempIndex + kUnvoicedLpcOrder + lpcLen), kUnvoicedLpcOrder);
      CrossCorrelationWithAutoShift(tempSignal, kUnvoicedLpcOrder, tempSignal, kUnvoicedLpcOrder, lpcLen,
        kUnvoicedLpcOrder + 1, -1, autoCorrelation);
      if (autoCorrelation[0] > 0) {
        const stability = LevinsonDurbin(autoCorrelation, p.arFilter, reflectionCoeff, kUnvoicedLpcOrder);
        if (stability !== 1) { p.arFilter.fill(0); p.arFilter[0] = 4096; }
      }
      // the noise segment
      const noiseLength = distortionLag < 40 ? 2 * distortionLag + 30 : distortionLag + 30;
      if (noiseLength <= 256) randomVector.set(kRandomTable.subarray(0, noiseLength), 0);
      else {
        randomVector.set(kRandomTable, 0);
        this.rv.increaseSeedIncrement(2);
        this.rv.generate(noiseLength - 256, randomVector, 256);
      }
      p.arFilterState.set(hist.subarray(signalLength - kUnvoicedLpcOrder, signalLength));
      mem.set(hist.subarray(signalLength - 128 - kUnvoicedLpcOrder, signalLength - 128), unvoiced - kUnvoicedLpcOrder);
      FilterMAFastQ12(hist, signalLength - 128, mem, unvoiced, p.arFilter, kUnvoicedLpcOrder + 1, 128);
      let maxAbs = MaxAbsValueW16(mem, unvoiced, 128);
      if (maxAbs === 32767) maxAbs += 1;
      const unvoicedPrescale = Math.max(0, 2 * GetSizeInBits(maxAbs) - 24);
      let unvoicedEnergy = DotProductWithScale(mem, unvoiced, mem, unvoiced, 128, unvoicedPrescale);
      let unvoicedScale = S16(NormW32(unvoicedEnergy) - 3);
      unvoicedScale += ((unvoicedScale & 1) ^ 1);
      unvoicedEnergy = SHIFT_W32(unvoicedEnergy, unvoicedScale);
      const unvoicedGain = S16(SqrtFloor(unvoicedEnergy));
      p.arGainScale = S16(13 + DIV(unvoicedScale + 7 - unvoicedPrescale, 2));
      p.arGain = unvoicedGain;
      if (corrCoefficient > 7875) {
        const x1 = S16(corrCoefficient), x2 = S16((x1 * x1) >> 14), x3 = S16((x1 * x2) >> 14);
        let sum = -5179 * 16384 + 19931 * x1 - 16422 * x2 + 5776 * x3;
        p.voiceMixFactor = Math.max(S16(Math.min(DIV(sum, 4096), 16384)), 0);
      } else p.voiceMixFactor = 0;
      const slope = amplitudeRatio;
      if (slope > 12288) {
        const d = (distortionLag * slope) >> 8;
        const denom = d > 32767 ? 32767 : d < -32768 ? -32768 : d;
        const tempRatio = DivW32W16((slope - 8192) << 12, denom);
        p.muteSlope = slope > 14746 ? DIV(tempRatio + 1, 2) : DIV(tempRatio + 4, 8);
        p.onset = true;
      } else {
        p.muteSlope = DivW32W16((8192 - slope) * 128, S16(distortionLag));
        if (p.voiceMixFactor <= 13107) p.muteSlope = Math.max(DIV(5243, fsMult), p.muteSlope);
        else if (slope > 8028) p.muteSlope = 0;
        p.onset = false;
      }
    }
    correlation(input, inputLength, output) {
      const kCorrelationStartLag = 10, kNumCorrelationLags = 54, kCorrelationLength = 60;
      const kDownsampledLength = kCorrelationStartLag + kNumCorrelationLags + kCorrelationLength;
      const ds = new Int16Array(kDownsampledLength);
      DownsampleFast(input, inputLength - kDownsampledLength * 2, kDownsampledLength * 2, ds, 0,
        kDownsampledLength, kDownsample8kHzTbl, 3, 2, 0);
      const maxValue = MaxAbsValueW16(ds, 0, kDownsampledLength);
      const normShift = S16(16 - NormW32(maxValue));
      VectorBitShiftW16(ds, 0, ds, 0, kDownsampledLength, normShift);
      const corr = new Int32Array(kNumCorrelationLags);
      CrossCorrelationWithAutoShift(ds, kDownsampledLength - kCorrelationLength, ds,
        kDownsampledLength - kCorrelationLength - kCorrelationStartLag, kCorrelationLength, kNumCorrelationLags, -1, corr);
      const maxCorrelation = MaxAbsValueW32(corr, 0, kNumCorrelationLags);
      const normShift2 = Math.max(18 - NormW32(maxCorrelation), 0);
      VectorBitShiftW32ToW16(output, 0, corr, 0, kNumCorrelationLags, normShift2);
    }
    updateLagIndex() {
      this.currentLagIndex += this.lagIndexDirection;
      if (this.currentLagIndex <= 0) this.lagIndexDirection = 1;
      if (this.currentLagIndex >= kNumLags - 1) this.lagIndexDirection = -1;
    }
    generateRandomVector(seedIncrement, length, out) {
      let done = 0;
      while (done < length) {
        const n = Math.min(length - done, 256);
        this.rv.increaseSeedIncrement(seedIncrement);
        this.rv.generate(n, out, done);
        done += n;
      }
    }
  }

  // ---- merge.cc ---------------------------------------------------------------------
  const kExpandDownsampLength = 100, kInputDownsampLength = 40, kMaxCorrelationLength = 60;
  class Merge {
    constructor(fs, expand, sb) {
      this.fs = fs; this.fsMult = fs / 8000; this.timestampsPerCall = fs / 100;
      this.expand = expand; this.sb = sb;
      this.expandedDownsampled = new Int16Array(kExpandDownsampLength);
      this.inputDownsampled = new Int16Array(kInputDownsampLength);
      this.expanded = new AudioVector();
    }
    requiredFutureSamples() { return this.fs / 100; }
    process(input, inputLength, output) {           // → samples added
      if (inputLength === 0) return 0;
      const g = this.getExpandedSignal();
      const oldLength = g.oldLength, expandPeriod = g.expandPeriod, expandedLength = g.length;
      const inputChannel = new Int16Array(inputLength);
      inputChannel.set(input.subarray(0, inputLength));
      const expandedChannel = new Int16Array(expandedLength);
      this.expanded.copyTo(expandedLength, 0, expandedChannel, 0);
      const newMuteFactor = Math.min(16384, this.signalScaling(inputChannel, inputLength, expandedChannel));
      this.downsample(inputChannel, inputLength, expandedChannel, expandedLength);
      const best = this.correlateAndPeakSearch(oldLength, inputLength, expandPeriod);
      const tempData = new Int16Array(inputLength + best);
      const dec = best;                               // decoded_output = temp_data + best
      let interpolationLength = expandedLength - best;
      if (interpolationLength < 0 || interpolationLength > kMaxCorrelationLength * this.fsMult) {
        interpolationLength = kMaxCorrelationLength * this.fsMult;
      }
      interpolationLength = Math.min(interpolationLength, inputLength);
      let muteFactor = Math.max(this.expand.muteFactor(), newMuteFactor);
      if (muteFactor < 16384) {
        const back = DIV((16384 - muteFactor) << 6, inputLength);
        const increment = Math.max(DIV(4194, this.fsMult), back);
        muteFactor = S16(RampSignal(inputChannel, 0, interpolationLength, muteFactor, increment, inputChannel, 0));
        muteFactor = UnmuteSignal(inputChannel, interpolationLength, inputLength - interpolationLength, muteFactor,
          increment, tempData, dec + interpolationLength);
      } else {
        tempData.set(inputChannel.subarray(interpolationLength, inputLength), dec + interpolationLength);
      }
      const increment = S16(DIV(16384, interpolationLength + 1));
      const localMuteFactor = S16(16384 - increment);
      tempData.set(expandedChannel.subarray(0, best), 0);
      CrossFade(expandedChannel, best, inputChannel, 0, interpolationLength, localMuteFactor, increment, tempData, dec);
      const outputLength = best + inputLength;
      output.clear();
      output.assertSize(outputLength);
      output.overwriteAt(tempData, 0, outputLength, 0);
      this.sb.replaceAtIndex(output, oldLength, this.sb.nextIndex);
      output.popFront(oldLength);
      return outputLength - oldLength;
    }
    getExpandedSignal() {
      let oldLength = this.sb.futureLength();
      this.expand.setParametersForMergeAfterExpand();
      if (oldLength >= 210 * 6) {                    // 210 * kMaxSampleRate / 8000
        this.sb.insertZerosAtIndex(oldLength - 1260, this.sb.nextIndex);
        oldLength = 1260;
      }
      const expandedTemp = new AudioVector();
      this.expand.process(expandedTemp);
      const expandPeriod = expandedTemp.n;
      this.expanded.clear();
      this.expanded.pushBackFromIndex(this.sb, this.sb.nextIndex);
      const required = (120 + 80 + 2) * this.fsMult;
      if (this.expanded.n < required) {
        while (this.expanded.n < required) this.expanded.pushBackVector(expandedTemp);
        this.expanded.popBack(this.expanded.n - required);
      }
      return { oldLength, expandPeriod, length: required };
    }
    signalScaling(input, inputLength, expanded) {
      const modLen = Math.min(64 * this.fsMult, inputLength);
      const emax = MaxAbsValueW16(expanded, 0, modLen);
      let factor = DIV(emax * emax, DIV(INT32_MAX, modLen));
      const eshift = factor === 0 ? 0 : 31 - NormW32(factor);
      let energyExpanded = DotProductWithScale(expanded, 0, expanded, 0, modLen, eshift);
      const imax = MaxAbsValueW16(input, 0, modLen);
      factor = DIV(imax * imax, DIV(INT32_MAX, modLen));
      const ishift = factor === 0 ? 0 : 31 - NormW32(factor);
      let energyInput = DotProductWithScale(input, 0, input, 0, modLen, ishift);
      if (ishift > eshift) energyExpanded >>= (ishift - eshift);
      else energyInput >>= (eshift - ishift);
      if (energyInput > energyExpanded) {
        const ts = S16(NormW32(energyInput) - 17);
        energyInput = SHIFT_W32(energyInput, ts);
        energyExpanded = SHIFT_W32(energyExpanded, ts + 14);
        return S16(SqrtFloor(DIV(energyExpanded, energyInput) << 14));
      }
      return 16384;
    }
    downsample(input, inputLength, expanded, expandedLength) {
      const off = 2;                                // num_coefficients - 1
      DownsampleFast(expanded, off, expandedLength - off, this.expandedDownsampled, 0, kExpandDownsampLength,
        kDownsample8kHzTbl, 3, 2, 0);
      if (inputLength <= this.fs / 100) {
        const tempLen = inputLength > off ? inputLength - off : 0;
        const dsLen = tempLen >> 1;
        if (dsLen > 0) DownsampleFast(input, off, tempLen, this.inputDownsampled, 0, dsLen, kDownsample8kHzTbl, 3, 2, 0);
        this.inputDownsampled.fill(0, dsLen);
      } else {
        DownsampleFast(input, off, inputLength - off, this.inputDownsampled, 0, kInputDownsampLength,
          kDownsample8kHzTbl, 3, 2, 0);
      }
    }
    correlateAndPeakSearch(startPosition, inputLength, expandPeriod) {
      const stopDs = Math.min(kMaxCorrelationLength, DIV(this.expand.maxLag, this.fsMult * 2) + 1);
      const correlation = new Int32Array(kMaxCorrelationLength);
      CrossCorrelationWithAutoShift(this.inputDownsampled, 0, this.expandedDownsampled, 0, kInputDownsampLength,
        stopDs, 1, correlation);
      const pad = this.expand.overlapLength - 1;
      const c16 = new Int16Array(2 * pad + kMaxCorrelationLength + 1);
      const maxCorrelation = MaxAbsValueW32(correlation, 0, stopDs);
      const normShift = Math.max(0, 17 - NormW32(maxCorrelation));
      VectorBitShiftW32ToW16(c16, pad, correlation, 0, stopDs, normShift);
      let startIndex = this.timestampsPerCall + this.expand.overlapLength;
      startIndex = Math.max(startPosition, startIndex);
      startIndex = inputLength > startIndex ? 0 : startIndex - inputLength;
      const startDs = DIV(startIndex, this.fsMult * 2);
      let lim = kMaxCorrelationLength + pad - startDs;
      if (lim < 0) lim = stopDs;                      // size_t
      const modifiedStop = Math.min(stopDs, lim);
      const pk = PeakDetection(c16, pad + startDs, modifiedStop, 1, this.fsMult);
      let best = pk.index[0] + startIndex;
      while (best + inputLength < this.timestampsPerCall + this.expand.overlapLength ||
             best + inputLength < startPosition) best += expandPeriod;
      return best;
    }
  }

  // ---- normal.cc --------------------------------------------------------------------
  function normalCrossfade(from, to, winLength) {
    const w = Math.min(winLength, from.n, to.n);
    if (w === 0) return;
    const slope = S16(DIV(1 << 14, w));
    let up = 0;
    for (let i = 0; i < w; i++) {
      up = S16(up + slope);
      to.a[i] = S16((up * to.a[i] + ((1 << 14) - up) * from.a[i] + (1 << 13)) >> 14);
    }
  }
  class Normal {
    constructor(fs, bgn, expand) { this.fs = fs; this.bgn = bgn; this.expand = expand; this.samplesPerMs = fs / 1000; }
    process(input, length, lastMode, output) {
      output.clear();
      if (length === 0) return 0;
      output.pushBack(input, 0, length);
      const fsMult = this.fs / 8000, fsShift = 30 - NormW32(fsMult);
      if (lastMode === Mode.kExpand) {
        this.expand.setParametersForNormalAfterExpand();
        const expanded = new AudioVector();
        this.expand.process(expanded);
        this.expand.reset();
        let muteFactor = this.expand.muteFactor();
        const sig = output.a;
        const decodedMax = MaxAbsValueW16(sig, 0, length);
        const energyLength = Math.min(fsMult * 64, length);
        let scaling = 6 + fsShift - NormW32(decodedMax * decodedMax);
        scaling = Math.max(scaling, 0);
        let energy = DotProductWithScale(sig, 0, sig, 0, energyLength, scaling);
        const scaledEnergyLength = energyLength >> scaling;
        energy = scaledEnergyLength > 0 ? DIV(energy, scaledEnergyLength) : 0;
        let localMuteFactor = 16384;
        if (energy !== 0 && energy > this.bgn.energy) {
          scaling = NormW32(energy) - 16;
          const bgnEnergy = SHIFT_W32(this.bgn.energy, scaling + 14);
          const energyScaled = S16(SHIFT_W32(energy, scaling));
          const ratio = DivW32W16(bgnEnergy, energyScaled);
          localMuteFactor = Math.min(localMuteFactor, SqrtFloor(ratio << 14));
        }
        muteFactor = Math.max(muteFactor, localMuteFactor);
        const back = DIV(16384 - muteFactor, length);
        const increment = Math.max(DIV(64, fsMult), back);
        for (let i = 0; i < length; i++) {
          sig[i] = S16((sig[i] * muteFactor + 8192) >> 14);
          muteFactor = S16(Math.min(muteFactor + increment, 16384));
        }
        normalCrossfade(expanded, output, this.samplesPerMs);
      }
      return length;
    }
  }

  // ---- time_stretch.cc, accelerate.cc, preemptive_expand.cc --------------------------
  const kCorrelationLen = 50, kMinLag = 10, kMaxLag = 60, kDownsampledLen = kCorrelationLen + kMaxLag;
  const kCorrelationThreshold = 14746;            // 0.9 in Q14
  const TS = { kSuccess: 0, kSuccessLowEnergy: 1, kNoStretch: 2, kError: -1 };
  class TimeStretch {
    constructor(fs, bgn) {
      this.fs = fs; this.fsMult = fs / 8000; this.bgn = bgn;
      this.downsampled = new Int16Array(kDownsampledLen);
      this.autoCorrelation = new Int16Array(kCorrelationLen + 1);
    }
    // → [return code, length change]
    stretch(input, inputLen, fastMode, output) {
      const fsMult120 = this.fsMult * 120;
      const maxInput = MaxAbsValueW16(input, 0, inputLen);
      DownsampleTo4kHz(input, 0, inputLen, kDownsampledLen, true, this.downsampled);
      this.autoCorrelate();
      const pk = PeakDetection(this.autoCorrelation, 0, kCorrelationLen, 1, this.fsMult);
      let peakIndex = pk.index[0] + kMinLag * this.fsMult * 2;
      let scaling = 31 - NormW32(maxInput * maxInput) - NormW32(peakIndex);
      scaling = Math.max(0, scaling);
      const v1 = fsMult120 - peakIndex, v2 = fsMult120;
      const vec1Energy = DotProductWithScale(input, v1, input, v1, peakIndex, scaling);
      const vec2Energy = DotProductWithScale(input, v2, input, v2, peakIndex, scaling);
      let crossCorr = DotProductWithScale(input, v1, input, v2, peakIndex, scaling);
      const activeSpeech = this.speechDetection(vec1Energy, vec2Energy, peakIndex, scaling);
      let bestCorrelation;
      if (!activeSpeech) {
        const r = this.setParametersForPassiveSpeech(inputLen, peakIndex);
        bestCorrelation = r[0]; peakIndex = r[1];
      } else {
        let e1s = Math.max(0, 16 - NormW32(vec1Energy)), e2s = Math.max(0, 16 - NormW32(vec2Energy));
        if ((e1s + e2s) & 1) e1s += 1;
        const v1e = S16(vec1Energy >> e1s), v2e = S16(vec2Energy >> e2s);
        const sqrtEnergyProd = S16(SqrtFloor(v1e * v2e));
        const tempScale = 14 - ((e1s + e2s) >> 1);
        crossCorr = SHIFT_W32(crossCorr, tempScale);
        crossCorr = Math.max(0, crossCorr);
        bestCorrelation = S16(DivW32W16(crossCorr, sqrtEnergyProd));
        bestCorrelation = Math.min(16384, bestCorrelation);
      }
      const rc = this.checkCriteriaAndStretch(input, inputLen, peakIndex, bestCorrelation, activeSpeech, fastMode, output);
      // *length_change_samples = peak_index: Process's own (CheckCriteria's fast-mode multiple is its copy)
      return [rc, (rc === TS.kSuccess || rc === TS.kSuccessLowEnergy) ? peakIndex : 0];
    }
    autoCorrelate() {
      const ac = new Int32Array(kCorrelationLen);
      CrossCorrelationWithAutoShift(this.downsampled, kMaxLag, this.downsampled, kMaxLag - kMinLag,
        kCorrelationLen, kMaxLag - kMinLag, -1, ac);
      const maxCorr = MaxAbsValueW32(ac, 0, kCorrelationLen);
      const scaling = Math.max(0, 17 - NormW32(maxCorr));
      VectorBitShiftW32ToW16(this.autoCorrelation, 0, ac, 0, kCorrelationLen, scaling);
    }
    speechDetection(vec1Energy, vec2Energy, peakIndex, scaling) {
      let left = SAT32(TRUNC((vec1Energy + vec2Energy) / 16));
      let right = this.bgn.initialized ? this.bgn.energy : 75000;
      const rightScale = Math.max(0, 16 - NormW32(right));
      left >>= rightScale;
      right = Math.imul(peakIndex, right >> rightScale);
      if (NormW32(left) < 2 * scaling) {
        const ts = NormW32(left);
        left <<= ts;
        right >>= (2 * scaling - ts);
      } else left <<= 2 * scaling;
      return left > right;
    }
  }
  class Accelerate extends TimeStretch {
    process(input, inputLen, fastAccelerate, output) {   // → [code, samples removed]
      if (inputLen < (2 * 120 - 1) * this.fsMult) { output.pushBack(input, 0, inputLen); return [TS.kError, 0]; }
      return this.stretch(input, inputLen, fastAccelerate, output);
    }
    setParametersForPassiveSpeech(len, peakIndex) { return [0, peakIndex]; }
    checkCriteriaAndStretch(input, inputLen, peakIndex, bestCorrelation, activeSpeech, fastMode, output) {
      const threshold = fastMode ? 8192 : kCorrelationThreshold;
      if (bestCorrelation > threshold || !activeSpeech) {
        const fsMult120 = this.fsMult * 120;
        if (fastMode) peakIndex = DIV(fsMult120, peakIndex) * peakIndex;
        output.pushBack(input, 0, fsMult120);
        const temp = new AudioVector();
        temp.pushBack(input, fsMult120, peakIndex);
        output.crossFade(temp, peakIndex);
        output.pushBack(input, fsMult120 + peakIndex, inputLen - (fsMult120 + peakIndex));
        return activeSpeech ? TS.kSuccess : TS.kSuccessLowEnergy;
      }
      output.pushBack(input, 0, inputLen);
      return TS.kNoStretch;
    }
  }
  class PreemptiveExpand extends TimeStretch {
    constructor(fs, bgn, overlapSamples) { super(fs, bgn); this.overlapSamples = overlapSamples; this.oldDataLength = 0; }
    process(input, inputLen, oldDataLength, output) {   // → [code, samples added]
      this.oldDataLength = oldDataLength;
      if (inputLen < (2 * 120 - 1) * this.fsMult || oldDataLength >= inputLen - this.overlapSamples) {
        output.pushBack(input, 0, inputLen);
        return [TS.kError, 0];
      }
      return this.stretch(input, inputLen, false, output);
    }
    setParametersForPassiveSpeech(len, peakIndex) { return [0, Math.min(peakIndex, len - this.oldDataLength)]; }
    checkCriteriaAndStretch(input, inputLen, peakIndex, bestCorrelation, activeSpeech, fastMode, output) {
      const fsMult120 = this.fsMult * 120;
      if ((bestCorrelation > kCorrelationThreshold && this.oldDataLength <= fsMult120) || !activeSpeech) {
        const unmodified = Math.max(this.oldDataLength, fsMult120);
        output.pushBack(input, 0, unmodified + peakIndex);
        const temp = new AudioVector();
        temp.pushBack(input, unmodified - peakIndex, peakIndex);
        output.crossFade(temp, peakIndex);
        output.pushBack(input, unmodified, inputLen - unmodified);
        return activeSpeech ? TS.kSuccess : TS.kSuccessLowEnergy;
      }
      output.pushBack(input, 0, inputLen);
      return TS.kNoStretch;
    }
  }

  // ---- histogram.cc, underrun_optimizer.cc, reorder_optimizer.cc, delay_manager.cc ---
  class Histogram {
    constructor(numBuckets, forgetFactor, startForgetWeight) {
      this.buckets = new Array(numBuckets).fill(0);
      this.baseForgetFactor = forgetFactor;
      this.startForgetWeight = startForgetWeight;
      this.reset();
    }
    add(value) {
      const b = this.buckets;
      let sum = 0;
      for (let i = 0; i < b.length; i++) { b[i] = Math.floor(b[i] * this.forgetFactor / 32768); sum += b[i]; }
      b[value] += (32768 - this.forgetFactor) << 15;
      sum += (32768 - this.forgetFactor) << 15;
      sum -= 1 << 30;
      if (sum !== 0) {
        const flip = sum > 0 ? -1 : 1;
        for (let i = 0; i < b.length; i++) {
          const corr = flip * Math.min(Math.abs(sum), b[i] >> 4);
          b[i] += corr;
          sum += corr;
          if (sum === 0) break;
        }
      }
      this.addCount++;
      if (this.startForgetWeight != null) {
        if (this.forgetFactor !== this.baseForgetFactor) {
          const ff = TRUNC(32768 * (1 - this.startForgetWeight / (this.addCount + 1)));
          this.forgetFactor = Math.max(0, Math.min(this.baseForgetFactor, ff));
        }
      } else this.forgetFactor += (this.baseForgetFactor - this.forgetFactor + 3) >> 2;
    }
    quantile(probability) {
      const inverse = (1 << 30) - probability;
      let index = 0, sum = (1 << 30) - this.buckets[0];
      while (sum > inverse && index < this.buckets.length - 1) { index++; sum -= this.buckets[index]; }
      return index;
    }
    reset() {
      let p = 0x4002;
      for (let i = 0; i < this.buckets.length; i++) { p >>= 1; this.buckets[i] = p << 16; }
      this.forgetFactor = 0;
      this.addCount = 0;
    }
  }
  const kDelayBuckets = 100, kBucketSizeMs = 20;
  class UnderrunOptimizer {
    constructor(quantile, forgetFactor, startForgetWeight, resampleIntervalMs) {
      this.histogram = new Histogram(kDelayBuckets, forgetFactor, startForgetWeight);
      this.quantile = quantile; this.resampleIntervalMs = resampleIntervalMs;
      this.reset();
    }
    update(relativeDelayMs, nowMs) {
      let upd = null;
      if (this.resampleIntervalMs) {
        if (this.resampleStart == null) this.resampleStart = nowMs;
        if (nowMs - this.resampleStart > this.resampleIntervalMs) {
          upd = this.maxDelayInInterval;
          this.resampleStart = nowMs;
          this.maxDelayInInterval = 0;
        }
        this.maxDelayInInterval = Math.max(this.maxDelayInInterval, relativeDelayMs);
      } else upd = relativeDelayMs;
      if (upd == null) return;
      const index = DIV(upd, kBucketSizeMs);
      if (index < kDelayBuckets) this.histogram.add(index);
      this.optimalDelayMs = (1 + this.histogram.quantile(this.quantile)) * kBucketSizeMs;
    }
    reset() { this.histogram.reset(); this.resampleStart = null; this.maxDelayInInterval = 0; this.optimalDelayMs = null; }
  }
  class ReorderOptimizer {
    constructor(forgetFactor, msPerLossPercent, startForgetWeight) {
      this.histogram = new Histogram(kDelayBuckets, forgetFactor, startForgetWeight);
      this.msPerLossPercent = msPerLossPercent;
      this.optimalDelayMs = null;
    }
    update(relativeDelayMs, reordered, baseDelayMs) {
      const index = reordered ? DIV(relativeDelayMs, kBucketSizeMs) : 0;
      if (index < kDelayBuckets) this.histogram.add(index);
      this.optimalDelayMs = (1 + this.minimizeCostFunction(baseDelayMs)) * kBucketSizeMs;
    }
    reset() { this.histogram.reset(); this.optimalDelayMs = null; }
    minimizeCostFunction(baseDelayMs) {
      const b = this.histogram.buckets;
      let lossProbability = 1 << 30, minCost = Infinity, minBucket = 0;
      for (let i = 0; i < b.length; i++) {
        lossProbability -= b[i];
        const cost = Math.max(0, i * kBucketSizeMs - baseDelayMs) * 1073741824 + 100 * this.msPerLossPercent * lossProbability;
        if (cost < minCost) { minCost = cost; minBucket = i; }
        if (lossProbability === 0) break;
      }
      return minBucket;
    }
  }
  const kStartDelayMs = 80;
  class DelayManager {                             // Config: the upstream defaults
    constructor() {
      this.underrun = new UnderrunOptimizer(TRUNC((1 << 30) * 0.95), TRUNC(32768 * 0.983), 2, 500);
      this.reorder = new ReorderOptimizer(TRUNC(32768 * 0.9993), 20, 2);
      this.reset();
    }
    update(arrivalDelayMs, reordered, nowMs) {
      if (!reordered) this.underrun.update(arrivalDelayMs, nowMs);
      this.targetLevelMs = this.underrun.optimalDelayMs != null ? this.underrun.optimalDelayMs : kStartDelayMs;
      this.reorder.update(arrivalDelayMs, reordered, this.targetLevelMs);
      this.targetLevelMs = Math.max(this.targetLevelMs, this.reorder.optimalDelayMs || 0);
    }
    reset() { this.underrun.reset(); this.targetLevelMs = kStartDelayMs; this.reorder.reset(); }
  }

  // ---- delay_constraints.cc ---------------------------------------------------------
  class DelayConstraints {
    constructor(maxPacketsInBuffer, baseMinimumDelayMs) {
      this.maxPackets = maxPacketsInBuffer; this.baseMin = baseMinimumDelayMs;
      this.effectiveMin = baseMinimumDelayMs; this.minimum = 0; this.maximum = 0; this.packetLenMs = 0;
    }
    clamp(d) {
      d = Math.max(d, this.effectiveMin);
      if (this.maximum > 0) d = Math.min(d, this.maximum);
      if (this.packetLenMs > 0) d = Math.min(d, DIV(3 * this.maxPackets * this.packetLenMs, 4));
      return d;
    }
    setPacketAudioLength(ms) { if (ms > 0) this.packetLenMs = ms; }
    upperBound() {
      let q75 = DIV(this.maxPackets * this.packetLenMs * 3, 4);
      q75 = q75 > 0 ? q75 : 10000;
      return Math.min(this.maximum > 0 ? this.maximum : 10000, q75);
    }
    setMinimumDelay(ms) { if (ms < 0 || ms > this.upperBound()) return false; this.minimum = ms; this.updateEffective(); return true; }
    setMaximumDelay(ms) { if (ms !== 0 && ms < this.minimum) return false; this.maximum = ms; this.updateEffective(); return true; }
    updateEffective() {
      const base = Math.min(Math.max(this.baseMin, 0), this.upperBound());
      this.effectiveMin = Math.max(this.minimum, base);
    }
  }

  // ---- buffer_level_filter.cc -------------------------------------------------------
  class BufferLevelFilter {
    constructor() { this.reset(); }
    reset() { this.filtered = 0; this.levelFactor = 253; }
    update(bufferSizeSamples, timeStretchedSamples) {
      const f = Math.floor(this.levelFactor * this.filtered / 256) + (256 - this.levelFactor) * bufferSizeSamples;
      this.filtered = SAT32(Math.max(0, f - timeStretchedSamples * 256));
    }
    setFilteredBufferLevel(samples) { this.filtered = SAT32(samples * 256); }
    setTargetBufferLevel(ms) {
      this.levelFactor = ms <= 20 ? 251 : ms <= 60 ? 252 : ms <= 140 ? 253 : 254;
    }
    filteredCurrentLevel() { return Math.floor((this.filtered + 128) / 256); }
  }

  // ---- packet_arrival_history.cc ----------------------------------------------------
  function isNewerTimestamp(t, prev) {
    const d = U32(t - prev);
    if (d === 0x80000000) return t > prev;
    return t !== prev && d < 0x80000000;
  }
  class TimestampUnwrapper {
    constructor() { this.last = null; this.lastUnwrapped = 0; }
    peek(ts) { return this.last == null ? ts : this.lastUnwrapped + ((ts - this.last) | 0); }
    unwrap(ts) { const u = this.peek(ts); this.last = ts; this.lastUnwrapped = u; return u; }
    reset() { this.last = null; this.lastUnwrapped = 0; }
  }
  class PacketArrivalHistory {
    constructor(windowSizeMs) { this.windowSizeMs = windowSizeMs; this.khz = 8; this.unwrapper = new TimestampUnwrapper(); this.reset(); }
    reset() { this.history = []; this.minArrivals = []; this.maxArrivals = []; this.unwrapper.reset(); }
    size() { return this.history.length; }
    static key(p) { return p.arrival - p.rtp; }
    insert(rtpTimestamp, lengthSamples, nowMs) {
      const packet = { rtp: this.unwrapper.unwrap(rtpTimestamp), arrival: Math.round(nowMs * this.khz), len: lengthSamples };
      if (this.isObsolete(packet) || this.contains(packet)) return false;
      // history_ is a map by rtp timestamp
      let i = this.history.length;
      while (i > 0 && this.history[i - 1].rtp > packet.rtp) i--;
      if (i > 0 && this.history[i - 1].rtp === packet.rtp) this.history[i - 1] = packet;
      else this.history.splice(i, 0, packet);
      if (packet !== this.history[this.history.length - 1]) return true;
      while (this.isObsolete(this.history[0])) {
        if (this.history[0] === this.minArrivals[0]) this.minArrivals.shift();
        if (this.history[0] === this.maxArrivals[0]) this.maxArrivals.shift();
        this.history.shift();
      }
      const K = PacketArrivalHistory.key;
      while (this.minArrivals.length && K(packet) <= K(this.minArrivals[this.minArrivals.length - 1])) this.minArrivals.pop();
      while (this.maxArrivals.length && K(packet) >= K(this.maxArrivals[this.maxArrivals.length - 1])) this.maxArrivals.pop();
      this.minArrivals.push(packet);
      this.maxArrivals.push(packet);
      return true;
    }
    getDelayMs(rtpTimestamp, nowMs) {
      return this.arrivalDelayMs({ rtp: this.unwrapper.peek(rtpTimestamp), arrival: Math.round(nowMs * this.khz), len: 0 });
    }
    getMaxDelayMs() { return this.maxArrivals.length ? this.arrivalDelayMs(this.maxArrivals[0]) : 0; }
    isNewestRtpTimestamp(rtpTimestamp) {
      if (!this.history.length) return true;
      return this.unwrapper.peek(rtpTimestamp) === this.history[this.history.length - 1].rtp;
    }
    arrivalDelayMs(p) {
      if (!this.minArrivals.length) return 0;
      const m = this.minArrivals[0], k = this.khz;
      return Math.max(DIV(p.arrival, k) - DIV(m.arrival, k) - (DIV(p.rtp, k) - DIV(m.rtp, k)), 0);
    }
    isObsolete(p) {
      if (!this.history.length) return false;
      return p.rtp + this.windowSizeMs * this.khz < this.history[this.history.length - 1].rtp;
    }
    contains(p) {
      let i = this.history.length - 1;
      while (i >= 0 && this.history[i].rtp > p.rtp) i--;
      if (i < 0) return false;
      const h = this.history[i];
      return h.rtp <= p.rtp && h.rtp + h.len >= p.rtp + p.len;
    }
  }

  // ---- decision_logic.cc ------------------------------------------------------------
  const Mode = {
    kNormal: 0, kExpand: 1, kMerge: 2, kAccelerateSuccess: 3, kAccelerateLowEnergy: 4, kAccelerateFail: 5,
    kPreemptiveExpandSuccess: 6, kPreemptiveExpandLowEnergy: 7, kPreemptiveExpandFail: 8, kError: 9,
  };
  const Op = { kNormal: 0, kMerge: 1, kExpand: 2, kAccelerate: 3, kFastAccelerate: 4, kPreemptiveExpand: 5, kUndefined: 6 };
  const isTimestretch = (m) => m === Mode.kAccelerateSuccess || m === Mode.kAccelerateLowEnergy ||
    m === Mode.kPreemptiveExpandSuccess || m === Mode.kPreemptiveExpandLowEnergy;
  const kPostponeDecodingLevel = 50, kTargetLevelWindowMs = 100, kDelayAdjustmentGranularityMs = 20;
  const kPacketHistorySizeMs = 2000, kMinTimescaleInterval = 5;
  class DecisionLogic {
    constructor(neteq, maxPacketsInBuffer, baseMinDelayMs) {
      this.neteq = neteq;                           // its tick
      this.delayManager = new DelayManager();
      this.constraints = new DelayConstraints(maxPacketsInBuffer, baseMinDelayMs);
      this.bufferLevelFilter = new BufferLevelFilter();
      this.history = new PacketArrivalHistory(kPacketHistorySizeMs);
      this.sampleRateKhz = 8; this.outputSizeSamples = 80;
      this.packetLengthSamples = 0; this.sampleMemory = 0; this.prevTimeScale = false;
      this.bufferFlush = false;
      this.newCountdown(kMinTimescaleInterval + 1);
    }
    newCountdown(ticks) { this.countdownStart = this.neteq.tick; this.countdownTicks = ticks; }
    timescaleAllowed() { return this.neteq.tick - this.countdownStart >= this.countdownTicks; }
    softReset() {
      this.packetLengthSamples = 0; this.sampleMemory = 0; this.prevTimeScale = false;
      this.newCountdown(kMinTimescaleInterval + 1);
      this.delayManager.reset();
      this.bufferLevelFilter.reset();
      this.history.reset();
    }
    targetLevelMs() { return this.constraints.clamp(this.delayManager.targetLevelMs); }
    addSampleMemory(v) { this.sampleMemory += v; }
    setSampleMemory(v) { this.sampleMemory = v; }
    setPrevTimeScale(v) { this.prevTimeScale = v; }
    getDecision(st, nowMs) {
      this.prevTimeScale = this.prevTimeScale && isTimestretch(st.lastMode);
      if (this.prevTimeScale) this.newCountdown(kMinTimescaleInterval);
      if (st.lastMode !== Mode.kExpand) this.filterBufferLevel(st.spanSamples);
      if (st.lastMode === Mode.kError) return st.nextTs == null ? Op.kExpand : Op.kUndefined;
      if (st.nextTs == null) return Op.kExpand;                 // NoPacket
      if (this.postponeDecode(st)) return Op.kExpand;
      if (st.targetTs === st.nextTs) return this.expectedPacketAvailable(st, nowMs);
      if (!(isNewerTimestamp(st.targetTs, st.nextTs) && isNewerTimestamp(st.nextTs, U32(st.targetTs - 5000 * this.sampleRateKhz)))) {
        return this.futurePacketAvailable(st);
      }
      return Op.kUndefined;
    }
    packetArrived(fsHz, shouldUpdateStats, info, nowMs) {
      this.bufferFlush = this.bufferFlush || info.bufferFlush;
      if (!shouldUpdateStats) return null;
      if (info.packetLengthSamples > 0 && info.packetLengthSamples !== this.packetLengthSamples) {
        this.packetLengthSamples = info.packetLengthSamples;
        this.constraints.setPacketAudioLength(DIV(this.packetLengthSamples * 1000, fsHz));
      }
      const inserted = this.history.insert(info.mainTimestamp, info.packetLengthSamples, nowMs);
      if (!inserted || this.history.size() < 2) return null;
      const arrivalDelayMs = this.history.getDelayMs(info.mainTimestamp, nowMs);
      const reordered = !this.history.isNewestRtpTimestamp(info.mainTimestamp);
      this.delayManager.update(arrivalDelayMs, reordered, nowMs);
      return arrivalDelayMs;
    }
    filterBufferLevel(bufferSizeSamples) {
      this.bufferLevelFilter.setTargetBufferLevel(this.targetLevelMs());
      let ts = 0;
      if (this.prevTimeScale) ts += this.sampleMemory;
      if (this.bufferFlush) { this.bufferLevelFilter.setFilteredBufferLevel(bufferSizeSamples); this.bufferFlush = false; }
      else this.bufferLevelFilter.update(bufferSizeSamples, ts);
      this.prevTimeScale = false;
    }
    expectedPacketAvailable(st, nowMs) {
      if (st.lastMode !== Mode.kExpand) {
        const playoutDelayMs = this.history.getDelayMs(U32(st.targetTs - st.syncBufferSamples), nowMs);
        const low = this.targetLevelMs();
        const high = low + this.history.getMaxDelayMs() + kDelayAdjustmentGranularityMs;
        if (playoutDelayMs >= high * 4) return Op.kFastAccelerate;
        if (this.timescaleAllowed()) {
          if (playoutDelayMs >= high) return Op.kAccelerate;
          if (playoutDelayMs < low) return Op.kPreemptiveExpand;
        }
      }
      return Op.kNormal;
    }
    futurePacketAvailable(st) {
      const bufferDelaySamples = st.spanSamplesWaitTime;
      const bufferDelayMs = DIV(bufferDelaySamples, this.sampleRateKhz);
      const highLimit = this.targetLevelMs() + kTargetLevelWindowMs / 2;
      const aboveTargetDelay = bufferDelayMs > highLimit;
      if (this.packetTooEarly(st) && !aboveTargetDelay) return Op.kExpand;
      const leap = U32(st.nextTs - st.targetTs);
      if (leap !== st.generatedNoiseSamples) this.bufferLevelFilter.setFilteredBufferLevel(bufferDelaySamples);
      return st.lastMode === Mode.kExpand ? Op.kMerge : Op.kExpand;
    }
    postponeDecode(st) {
      const minLevel = DIV(this.targetLevelMs() * this.sampleRateKhz * kPostponeDecodingLevel, 100);
      if (st.spanSamplesWaitTime >= minLevel) return false;
      return st.lastMode === Mode.kExpand && st.expandMuteFactor < 16384 / 2;
    }
    packetTooEarly(st) { return U32(st.nextTs - st.targetTs) > st.generatedNoiseSamples; }
  }

  // ---- packet_buffer.cc (PCM frames, no priorities) ----------------------------------
  class PacketBuffer {
    constructor(maxPackets) { this.max = maxPackets; this.buf = []; }
    flush() { this.buf.length = 0; }
    empty() { return !this.buf.length; }
    peek() { return this.buf.length ? this.buf[0] : null; }
    insert(p) {                                     // → 'ok' | 'flushed'
      let rv = 'ok';
      if (this.buf.length >= this.max) { this.flush(); rv = 'flushed'; }
      let i = this.buf.length;                       // the first from the back the new one is >= of
      while (i > 0 && isNewerTimestamp(this.buf[i - 1].ts, p.ts)) i--;
      if (i > 0 && this.buf[i - 1].ts === p.ts) return rv;      // a duplicate: dropped
      this.buf.splice(i, 0, p);
      return rv;
    }
    discardOldPackets(limit, horizon) {
      this.buf = this.buf.filter((p) => !(limit !== p.ts && isNewerTimestamp(limit, p.ts) &&
        (horizon === 0 || isNewerTimestamp(p.ts, U32(limit - horizon)))));
    }
    spanSamples(lastDecodedLength, countWaitingTime, nowMs) {
      if (!this.buf.length) return 0;
      const back = this.buf[this.buf.length - 1];
      let span = U32(back.ts - this.buf[0].ts);
      if (countWaitingTime) span += (nowMs - back.insertMs) * 8;      // waiting_time->ElapsedMs()
      else span += back.data.length > 0 ? back.data.length : lastDecodedLength;
      return span;
    }
  }

  // ---- neteq_impl.cc ----------------------------------------------------------------
  const kOutputSizeMs = 10, kMaxFrameSize = 5760, kSyncBufferSize = kMaxFrameSize + 60 * 48;
  class NetEqImpl {
    constructor(cfg = {}) {
      this.fs = 8000; this.fsMult = 1;
      this.outputSize = kOutputSizeMs * 8 * this.fsMult;
      this.maxPackets = cfg.maxPacketsInBuffer || 200;
      this.enableFastAccelerate = !!cfg.enableFastAccelerate;
      this.tick = 0;
      this.controller = new DecisionLogic(this, this.maxPackets, cfg.minDelayMs || 0);
      if (cfg.maxDelayMs) this.controller.constraints.setMaximumDelay(cfg.maxDelayMs);
      this.packetBuffer = new PacketBuffer(this.maxPackets);
      this.lastMode = Mode.kNormal;
      this.playoutTimestamp = 0; this.newCodec = false; this.timestamp = 0; this.firstPacket = true;
      this.generatedNoiseStart = null;
      this.counters = { inserted: 0, output: 0, accelerated: 0, preemptive: 0, expanded: 0, flushed: 0, underrun: 0 };
      this.out = new Int16Array(this.outputSize);
      this.setSampleRate();
    }
    setSampleRate() {                               // SetSampleRateAndChannels(8000, 1)
      this.decoderFrameLength = 3 * this.outputSize;
      this.lastMode = Mode.kNormal;
      this.algorithmBuffer = new AudioVector();
      this.syncBuffer = new SyncBuffer(kSyncBufferSize * this.fsMult);
      this.bgn = new BackgroundNoise();
      this.randomVector = new RandomVector();
      this.expand = new Expand(this.bgn, this.syncBuffer, this.randomVector, this.fs);
      this.merge = new Merge(this.fs, this.expand, this.syncBuffer);
      this.syncBuffer.setNextIndex(this.syncBuffer.nextIndex - this.expand.overlapLength);
      this.normal = new Normal(this.fs, this.bgn, this.expand);
      this.accelerate = new Accelerate(this.fs, this.bgn);
      this.preemptiveExpand = new PreemptiveExpand(this.fs, this.bgn, this.expand.overlapLength);
    }
    // InsertPacket: one payload of PCM, split into frames as G.711's
    // LegacyEncodedAudioFrame::SplitBySamples does (≥ 20 ms, < 40 ms).
    insert(timestamp, samples) {
      const nowMs = this.nowMs();
      timestamp = U32(timestamp);
      let pcm = samples;
      if (!(samples instanceof Int16Array)) {
        pcm = new Int16Array(samples.length);
        for (let i = 0; i < samples.length; i++) pcm[i] = SAT16(Math.round(samples[i] * 32768));
      }
      if (!pcm.length) return -1;
      this.counters.inserted += pcm.length;
      const frames = [];
      const minChunk = 20 * 8;
      if (pcm.length <= minChunk) frames.push({ ts: timestamp, data: pcm });
      else {
        let split = pcm.length;
        while (split >= 2 * minChunk) split >>= 1;
        for (let o = 0; o < pcm.length; o += split) {
          frames.push({ ts: U32(timestamp + o), data: pcm.subarray(o, Math.min(o + split, pcm.length)) });
        }
      }
      let updateSampleRate = this.firstPacket;
      const mainTimestamp = frames[0].ts;
      if (updateSampleRate) {
        this.packetBuffer.flush();
        this.syncBuffer.increaseEndTimestamp(U32(mainTimestamp - this.timestamp));
        this.timestamp = mainTimestamp;
      }
      for (const f of frames) {
        f.insertMs = nowMs;
        const info = { packetLengthSamples: f.data.length, mainTimestamp: f.ts, bufferFlush: false };
        if (this.packetBuffer.insert(f) === 'flushed') {
          this.newCodec = true; updateSampleRate = true; info.bufferFlush = true;
          this.counters.flushed++;
        }
        this.controller.packetArrived(this.fs, !this.newCodec, info, nowMs);
      }
      if (this.firstPacket) { this.firstPacket = false; this.newCodec = true; }
      return 0;
    }
    nowMs() { return this.tick * kOutputSizeMs; }   // TickTimer: ticks × ms_per_tick
    getAudio() {                                   // GetAudio → Int16Array(80)
      const r = this.getAudioInternal();
      this.counters.output += this.outputSize;
      if (r !== 0) { this.out.fill(0); if (r === 'underrun') this.counters.underrun++; }
      return this.out;
    }
    getAudioInternal() {
      this.tick++;
      const d = this.getDecision(this.nowMs());
      if (d.error) { this.lastMode = Mode.kError; return -1; }
      let operation = d.op;
      // Decode: PCM, so the frames' samples one after the other
      let length = 0;
      let decoded = null;
      if (d.packets.length) {
        let n = 0;
        for (const p of d.packets) n += p.data.length;
        decoded = new Int16Array(Math.max(n, 240 * this.fsMult) + 240);
        for (const p of d.packets) { decoded.set(p.data, length); length += p.data.length; this.decoderFrameLength = p.data.length; }
      } else decoded = new Int16Array(240 * this.fsMult + 240);
      this.syncBuffer.increaseEndTimestamp(length);
      this.algorithmBuffer.clear();
      let rv = 0;
      switch (operation) {
        case Op.kNormal: this.doNormal(decoded, length); break;
        case Op.kMerge: this.doMerge(decoded, length); break;
        case Op.kExpand: rv = this.doExpand(); break;
        case Op.kAccelerate:
        case Op.kFastAccelerate:
          rv = this.doAccelerate(decoded, length, this.enableFastAccelerate && operation === Op.kFastAccelerate);
          break;
        case Op.kPreemptiveExpand: rv = this.doPreemptiveExpand(decoded, length); break;
        default: this.lastMode = Mode.kError; return -1;
      }
      this.lastOperation = operation;
      if (rv < 0) return rv;
      const sb = this.syncBuffer;
      sb.pushBackSync(this.algorithmBuffer);
      const got = sb.getNextAudio(this.out);
      if (sb.futureLength() < this.expand.overlapLength) {
        sb.setNextIndex(sb.nextIndex - (this.expand.overlapLength - sb.futureLength()));
      }
      if (!got) return 'underrun';
      const m = this.lastMode;
      if (m === Mode.kNormal || m === Mode.kAccelerateFail || m === Mode.kPreemptiveExpandFail) this.bgn.update(sb);
      if (m !== Mode.kExpand) {
        const t = U32(sb.endTimestamp - sb.futureLength());
        if (((t - this.playoutTimestamp) | 0) > 0) this.playoutTimestamp = t;
        this.generatedNoiseStart = null;
      } else this.playoutTimestamp = U32(this.playoutTimestamp + this.outputSize);
      return 0;
    }
    getDecision(nowMs) {
      const sb = this.syncBuffer, pb = this.packetBuffer, ctl = this.controller, out = this.outputSize;
      let endTimestamp = sb.endTimestamp;
      if (!this.newCodec) pb.discardOldPackets(endTimestamp, 5 * this.fs);
      let packet = pb.peek();
      const samplesLeft = sb.futureLength() - this.expand.overlapLength;
      if (isTimestretch(this.lastMode)) ctl.addSampleMemory(-(samplesLeft + out));
      const generatedNoiseSamples = this.generatedNoiseStart != null ? (this.tick - this.generatedNoiseStart) * out : 0;
      const status = {
        spanSamples: pb.spanSamples(this.decoderFrameLength, false, nowMs),
        spanSamplesWaitTime: pb.spanSamples(this.decoderFrameLength, true, nowMs),
        targetTs: sb.endTimestamp,
        expandMuteFactor: this.expand.muteFactor(),
        lastMode: this.lastMode,
        generatedNoiseSamples,
        syncBufferSamples: sb.futureLength(),
        nextTs: packet ? packet.ts : null,
      };
      let op = ctl.getDecision(status, nowMs);
      const packets = [];
      if (samplesLeft >= out && op !== Op.kMerge && op !== Op.kAccelerate && op !== Op.kFastAccelerate &&
          op !== Op.kPreemptiveExpand) {
        return { op: Op.kNormal, packets };
      }
      if (this.newCodec || op === Op.kUndefined) {
        if (!packet) return { error: true };
        this.timestamp = packet.ts;
        op = Op.kNormal;
        sb.increaseEndTimestamp(U32(this.timestamp - endTimestamp));
        endTimestamp = this.timestamp;
        this.newCodec = false;
        ctl.softReset();
      }
      let required = out;
      const s10 = 80 * this.fsMult, s20 = 2 * s10, s30 = 3 * s10;
      switch (op) {
        case Op.kExpand:
          this.timestamp = endTimestamp;
          return { op, packets };
        case Op.kAccelerate:
        case Op.kFastAccelerate:
          if (samplesLeft >= s30) { ctl.setSampleMemory(samplesLeft); ctl.setPrevTimeScale(true); return { op, packets }; }
          else if (samplesLeft >= s10 && this.decoderFrameLength >= s30) return { op: Op.kNormal, packets };
          else if (samplesLeft < s20 && this.decoderFrameLength < s30) { required = 2 * out; op = Op.kNormal; }
          break;
        case Op.kPreemptiveExpand:
          if (samplesLeft >= s30 || (samplesLeft >= s10 && this.decoderFrameLength >= s30)) {
            ctl.setSampleMemory(samplesLeft); ctl.setPrevTimeScale(true); return { op, packets };
          }
          if (samplesLeft < s20 && this.decoderFrameLength < s30) required = 2 * out;
          break;
        case Op.kMerge:
          required = Math.max(this.merge.requiredFutureSamples(), required);
          break;
        default:
      }
      let extracted = 0;
      if (packet) {
        sb.increaseEndTimestamp(U32(packet.ts - endTimestamp));
        extracted = this.extractPackets(required, packets);
      }
      if (op === Op.kAccelerate || op === Op.kFastAccelerate || op === Op.kPreemptiveExpand) {
        ctl.setSampleMemory(samplesLeft + extracted);
        ctl.setPrevTimeScale(true);
      }
      if ((op === Op.kAccelerate || op === Op.kFastAccelerate) && extracted + samplesLeft < s30) op = Op.kNormal;
      this.timestamp = sb.endTimestamp;
      return { op, packets };
    }
    extractPackets(required, list) {
      const pb = this.packetBuffer;
      let next = pb.peek();
      if (!next) return -1;
      const first = next.ts;
      let extracted = 0, nextAvailable = false;
      do {
        this.timestamp = next.ts;
        const p = pb.buf.shift();
        const duration = p.data.length || this.decoderFrameLength;
        extracted = U32(p.ts - first) + duration;
        next = pb.peek();
        nextAvailable = !!next && next.ts === U32(p.ts + duration);
        list.push(p);
      } while (extracted < required && nextAvailable);
      if (extracted > 0) pb.discardOldPackets(this.timestamp, 0);
      return extracted;
    }
    doNormal(decoded, length) {
      this.normal.process(decoded, length, this.lastMode, this.algorithmBuffer);
      if (length !== 0) this.lastMode = Mode.kNormal;
    }
    doMerge(decoded, length) {
      const n = this.merge.process(decoded, length, this.algorithmBuffer);
      this.counters.expanded += n - length;          // the expand length correction
      this.lastMode = Mode.kMerge;
      this.expand.reset();
    }
    doExpand() {
      const sb = this.syncBuffer;
      while (sb.futureLength() - this.expand.overlapLength < this.outputSize) {
        this.algorithmBuffer.clear();
        const r = this.expand.process(this.algorithmBuffer);
        this.counters.expanded += this.algorithmBuffer.n;
        this.lastMode = Mode.kExpand;
        if (r < 0) return r;
        sb.pushBackSync(this.algorithmBuffer);
        this.algorithmBuffer.clear();
      }
      if (this.generatedNoiseStart == null) this.generatedNoiseStart = this.tick;
      return 0;
    }
    borrow(decoded, length) {                       // the 30 ms the time stretch needs
      const required = 240 * this.fsMult;
      let borrowed = 0;
      if (length < required) {
        borrowed = required - length;
        decoded.copyWithin(borrowed, 0, length);
        const tail = new Int16Array(borrowed);
        this.syncBuffer.readFromEnd(borrowed, tail);
        decoded.set(tail, 0);
        length = required;
      }
      return [borrowed, length];
    }
    doAccelerate(decoded, length, fast) {
      let borrowed;
      [borrowed, length] = this.borrow(decoded, length);
      const [code, removed] = this.accelerate.process(decoded, length, fast, this.algorithmBuffer);
      this.counters.accelerated += removed;
      this.lastMode = code === TS.kSuccess ? Mode.kAccelerateSuccess
        : code === TS.kSuccessLowEnergy ? Mode.kAccelerateLowEnergy : Mode.kAccelerateFail;
      if (code === TS.kError) return -1;
      const sb = this.syncBuffer, ab = this.algorithmBuffer;
      if (borrowed > 0) {
        const n = ab.n;
        if (n < borrowed) {
          sb.replaceAtIndex(ab, ab.n, sb.n - borrowed);
          sb.pushFrontZeros(borrowed - n);
          ab.popFront(n);
        } else {
          sb.replaceAtIndex(ab, borrowed, sb.n - borrowed);
          ab.popFront(borrowed);
        }
      }
      this.expand.reset();
      return 0;
    }
    doPreemptiveExpand(decoded, length) {
      const sb = this.syncBuffer, ab = this.algorithmBuffer;
      const required = 240 * this.fsMult;
      let oldBorrowed = 0;
      if (length < required) {
        const b = required - length;
        oldBorrowed = b > sb.futureLength() ? b - sb.futureLength() : 0;
      }
      let borrowed;
      [borrowed, length] = this.borrow(decoded, length);
      const [code, added] = this.preemptiveExpand.process(decoded, length, oldBorrowed, ab);
      this.counters.preemptive += added;
      this.lastMode = code === TS.kSuccess ? Mode.kPreemptiveExpandSuccess
        : code === TS.kSuccessLowEnergy ? Mode.kPreemptiveExpandLowEnergy : Mode.kPreemptiveExpandFail;
      if (code === TS.kError) return -1;
      if (borrowed > 0) {
        sb.replaceAtIndex(ab, borrowed, sb.n - borrowed);
        ab.popFront(borrowed);
      }
      this.expand.reset();
      return 0;
    }
    // ---- for the page ----
    targetDelayMs() { return this.controller.targetLevelMs(); }
    filteredDelayMs() { return DIV(this.controller.bufferLevelFilter.filteredCurrentLevel(), 8); }
    bufferMs() {                                  // what waits: the packets + the sync buffer's future
      return (this.packetBuffer.spanSamples(this.decoderFrameLength, false, this.nowMs()) + this.syncBuffer.futureLength()) / 8;
    }
    stats() {
      return Object.assign({ targetMs: this.targetDelayMs(), bufferMs: this.bufferMs(), mode: this.lastMode },
        this.counters);
    }
  }

  NetEqImpl.Mode = Mode;
  NetEqImpl.Op = Op;
  // the parts, for checking them against upstream's (tests/neteq-js.js, VENDOR.md)
  NetEqImpl._parts = { AudioVector, SyncBuffer, BackgroundNoise, RandomVector, Expand, Merge, Normal, Accelerate,
    PreemptiveExpand, NormW32, SqrtFloor, LevinsonDurbin, DivW32HiLow };
  return NetEqImpl;
})();

if (typeof globalThis !== 'undefined') globalThis.NetEq = NetEq;
if (typeof module !== 'undefined' && module.exports) module.exports = NetEq;
