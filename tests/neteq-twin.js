// The JS twin of tools/neteq-ref/ref.cc: the same calls into NetEq's DSP
// parts (BackgroundNoise, Expand, Merge, Normal, Accelerate,
// PreemptiveExpand, the SyncBuffer) on the same signals, every output in
// one int16 stream — compared with upstream's C++ once per pin
// (tools/neteq-ref/compare.sh) and, by its sha256, in the gate (neteq-js).
//
// The signals are made with integers only (an LCG, a Q15 oscillator), so
// they are the same bytes in every JavaScript engine and in the C++ run.
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';

const NSIG = 6, PER = 4880;

// six signals of PER samples: a tone, tone + noise, noise, noise in a 4 Hz
// envelope (speech-like), silence, a tone clipped hard
function signals() {
  let seed = 12345;
  const rnd = () => { seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0; return (seed >>> 16) - 32768; };
  const out = new Int16Array(NSIG * PER);
  for (let k = 0; k < NSIG; k++) {
    // the magic circle at 617 Hz: k = 2 sin(π f / fs) in Q15
    let c = 32767 << 8, s = 0;
    const K = 15960;                                // 2 sin(π · 617 / 8000) · 2^15
    let env = 0, envStep = 1;
    for (let i = 0; i < PER; i++) {
      s += (c >> 15) * K >> 8; c -= (s >> 15) * K >> 8;
      const tone = s >> 8;                          // ±32767
      env += envStep; if (env >= 1000 || env <= 0) envStep = -envStep;
      let x;
      switch (k) {
        case 0: x = (tone * 3) / 10; break;
        case 1: x = (tone * 25) / 100 + rnd() / 20; break;
        case 2: x = rnd() / 5; break;
        case 3: x = (rnd() * (600 + (env * 4) / 10)) / 2500; break;
        case 4: x = 0; break;
        default: x = Math.max(-29490, Math.min(29490, (tone * 3) / 2));
      }
      out[k * PER + i] = Math.max(-32768, Math.min(32767, Math.trunc(x)));
    }
  }
  return out;
}

function dsp(NetEq, sig) {
  const P = NetEq._parts, out = [];
  const oi = (x) => { out.push((x << 16) >> 16, x >> 16); };
  const ov = (v) => { oi(v.n); for (let i = 0; i < v.n; i++) out.push(v.a[i]); };
  for (let k = 0; k < NSIG; k++) {
    let pos = k * PER;
    const take = (n) => { const p = new Int16Array(sig.subarray(pos, pos + n)); pos += n; return p; };
    const sb = new P.SyncBuffer(8640), bgn = new P.BackgroundNoise(), rv = new P.RandomVector();
    const expand = new P.Expand(bgn, sb, rv, 8000), merge = new P.Merge(8000, expand, sb);
    const normal = new P.Normal(8000, bgn, expand), acc = new P.Accelerate(8000, bgn);
    const pe = new P.PreemptiveExpand(8000, bgn, 5);
    sb.setNextIndex(sb.nextIndex - expand.overlapLength);
    // what GetAudio does after each push: read 10 ms if there is that much, keep the overlap
    const push = (v) => {
      sb.pushBackSync(v);
      if (sb.futureLength() >= 85) sb.setNextIndex(sb.nextIndex + 80);
      if (sb.futureLength() < 5) sb.setNextIndex(sb.nextIndex - (5 - sb.futureLength()));
    };
    for (let i = 0; i < 40; i++) {
      const v = new P.AudioVector(); v.pushBack(take(80), 0, 80); push(v);
      oi(bgn.update(sb) ? 1 : 0); oi(bgn.energy);
    }
    for (let i = 0; i < 7; i++) { const v = new P.AudioVector(); expand.process(v); ov(v); push(v); oi(expand.muteFactor()); }
    { const o = new P.AudioVector(); oi(merge.process(take(160), 160, o)); ov(o); push(o); expand.reset(); }
    for (let i = 0; i < 3; i++) { const v = new P.AudioVector(); expand.process(v); ov(v); push(v); }
    { const o = new P.AudioVector(); normal.process(take(80), 80, NetEq.Mode.kExpand, o); ov(o); push(o); }
    for (let fast = 0; fast < 2; fast++) {
      const o = new P.AudioVector(); const [rc, ch] = acc.process(take(240), 240, !!fast, o); oi(rc); oi(ch); ov(o);
    }
    for (const old of [0, 40, 120, 200]) {
      const o = new P.AudioVector(); const [rc, ch] = pe.process(take(240), 240, old, o); oi(rc); oi(ch); ov(o);
    }
    ov(sb);
  }
  return Int16Array.from(out);
}

module.exports = { signals, dsp, NSIG, PER };
