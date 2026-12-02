// Gate neteq-js: web/neteq/neteq.js (WebRTC's NetEq in JavaScript) driven by
// synthetic arrival traces of the waterfall's audio — a 600 Hz tone (a CW
// carrier at the BFO) or noise, sent as the server does (8 kHz, a packet
// each 20 ms with whatever was demodulated, a timestamp of its first
// sample) and pulled as a browser does (10 ms at a time, in bursts).
//   1. steady, the two clocks apart by ±300 ppm for 10 min: once settled no
//      concealment, the buffer held near the target, the stretching ≈ drift;
//   2. a TCP stall of 300 ms, then the burst: concealed, the target up and
//      back down later;
//   3. a gap in the timestamps (the server dropped 200 ms): Expand + Merge;
//   4. the sound: around every stretch the tone stays a tone (energy off
//      600 ± 50 Hz below −30 dB of it), no step between samples;
//   5. the same trace twice → the same output (deterministic);
//   7. puller.js (the player's core): 8 kHz up to 44.1 / 48 kHz in the
//      worklet's 128-frame blocks — the tone clean, nothing left of its
//      image at 8 kHz − f;
//   6. the DSP parts give upstream's numbers: tests/neteq-twin.js's stream
//      has the sha256 of upstream's C++ on the same signals
//      (tools/neteq-ref/compare.sh — run it again for a new pin).
// Usage: node tests/neteq-js.js web/neteq/neteq.js
'use strict';
const path = require('path');
const NetEq = require(path.resolve(process.argv[2] || 'web/neteq/neteq.js'));

let failed = 0;
function check(ok, what) { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`); if (!ok) failed++; }

// A deterministic generator (the gate must not flake).
function rng(seed) { let s = seed >>> 0; return () => { s = (s * 1664525 + 1013904223) >>> 0; return s / 4294967296; }; }

// The run: `secs` of audio clock; the sender's clock runs (1 + ppm·1e-6)
// faster; `delay(tMs)` = the network delay of a packet sent at tMs;
// `drop(ts)` = true to leave its samples out (the timestamp still advances);
// pulls come `burst` frames at once.
function run(o) {
  const n = new NetEq({ minDelayMs: o.minDelayMs || 20, maxDelayMs: 2000 });
  const fs = 8000, rate = fs * (1 + (o.ppm || 0) * 1e-6), burst = o.burst || 3;
  const tone = o.tone !== false, R = rng(o.seed || 1);
  const hz = o.hz || 600;
  const sig = (k) => (tone ? 0.3 * Math.sin(2 * Math.PI * hz * k / fs) : (R() - 0.5) * 0.4);
  // the packets: each 20 ms of sender time what was produced since the last
  const packets = [];
  let ts = 0;
  for (let t = 20; t <= o.secs * 1000 + 3000; t += 20) {
    const upTo = Math.floor(t / 1000 * rate);
    const nS = upTo - ts;
    if (nS <= 0) continue;
    const d = new Float32Array(nS);
    for (let i = 0; i < nS; i++) d[i] = sig(ts + i);
    if (!(o.drop && o.drop(ts))) packets.push({ ts, d, at: t + (o.delay ? o.delay(t) : 5) });
    ts = upTo;
  }
  // TCP: in order, never before the one before
  for (let i = 1; i < packets.length; i++) packets[i].at = Math.max(packets[i].at, packets[i - 1].at);
  const out = new Int16Array(o.secs * fs);
  const trace = [];                               // per frame: [t, mode, bufferMs, targetMs]
  let pi = 0;
  for (let f = 0; f < o.secs * 100; f += burst) {
    const tNow = f * 10;
    // what came since the last pull goes in now (NetEq stamps it with the
    // tick of the last GetAudio)
    while (pi < packets.length && packets[pi].at <= tNow) { n.insert(packets[pi].ts, packets[pi].d); pi++; }
    for (let k = 0; k < burst && f + k < o.secs * 100; k++) {
      const pcm = n.getAudio();
      out.set(pcm, (f + k) * 80);
      trace.push([tNow + k * 10, n.lastOperation, n.bufferMs(), n.targetDelayMs()]);
    }
  }
  return { n, out, trace, stats: n.stats() };
}
const Op = NetEq.Op;
const count = (tr, from, op) => tr.filter((x) => x[0] >= from && x[1] === op).length;

// the tone's purity over a window: the least-squares sinusoid at `hz` vs
// what is left (a phase jump or a click shows as the rest)
function purity(x, o, len, hz) {
  const w = 2 * Math.PI * hz / 8000;
  let cc = 0, ss = 0, cs = 0, xc = 0, xs = 0;
  for (let i = 0; i < len; i++) {
    const c = Math.cos(w * i), s = Math.sin(w * i);
    cc += c * c; ss += s * s; cs += c * s; xc += x[o + i] * c; xs += x[o + i] * s;
  }
  const det = cc * ss - cs * cs, a = (xc * ss - xs * cs) / det, b = (xs * cc - xc * cs) / det;
  let fit = 0, rest = 0;
  for (let i = 0; i < len; i++) {
    const y = a * Math.cos(w * i) + b * Math.sin(w * i);
    fit += y * y; rest += (x[o + i] - y) * (x[o + i] - y);
  }
  return 10 * Math.log10(fit / Math.max(rest, 1e-9));
}

// 1. drift ±300 ppm
for (const ppm of [300, -300]) {
  const r = run({ secs: 600, ppm, seed: 7 });
  const settled = 30000;
  const expands = count(r.trace, settled, Op.kExpand) + count(r.trace, settled, Op.kMerge);
  const bufs = r.trace.filter((x) => x[0] >= settled).map((x) => x[2]);
  const meanBuf = bufs.reduce((a, b) => a + b, 0) / bufs.length;
  const s = r.stats;
  const stretched = (ppm > 0 ? s.accelerated : s.preemptive) / 8;            // ms over the run
  const want = Math.abs(ppm) * 1e-6 * 600 * 1000;                              // ms of drift
  console.log(`  ${ppm > 0 ? '+' : ''}${ppm} ppm: mean buffer ${meanBuf.toFixed(1)} ms (target ${r.n.targetDelayMs()}), accelerated ${(s.accelerated / 8).toFixed(0)} ms, preemptive ${(s.preemptive / 8).toFixed(0)} ms, expanded ${(s.expanded / 8).toFixed(0)} ms, drift ${want.toFixed(0)} ms`);
  check(expands === 0, `${ppm} ppm: no concealment once settled (${expands} frames)`);
  check(meanBuf < r.n.targetDelayMs() + 60, `${ppm} ppm: the buffer held near the target`);
  check(Math.abs(stretched - want) < want * 0.5 + 40, `${ppm} ppm: the stretching follows the drift`);
}

// 2. TCP stalls: 300 ms nothing every 5 s from t = 60 s to 120 s, the backlog
// at once after each — the 95th percentile learns them (one alone weighs
// 1.7 %: NetEq does not move for a single one), then forgets them
{
  const from = 60000, to = 120000, stall = 300;
  const stalled = (t) => t >= from && t < to && (t - from) % 5000 < stall;
  const r = run({ secs: 300, seed: 3, delay: (t) => 5 + (stalled(t) ? stall - (t - from) % 5000 : 0) });
  const conceal = count(r.trace, from, Op.kExpand);
  const before = r.trace.find((x) => x[0] >= from - 100)[3];
  const during = Math.max(...r.trace.filter((x) => x[0] > from && x[0] < to).map((x) => x[3]));
  const late = r.trace[r.trace.length - 1][3];
  const lastConceal = Math.max(0, ...r.trace.filter((x) => x[1] === Op.kExpand).map((x) => x[0]));
  console.log(`  stalls: ${conceal} frames concealed (the last at ${(lastConceal / 1000).toFixed(1)} s), target ${before} → ${during} → ${late} ms`);
  check(conceal > 0, 'stalls: concealed');
  check(during >= before + 200, 'stalls: the target learnt them');
  check(late <= before + 20, 'stalls: and forgot them');
  check(count(r.trace, to + 5000, Op.kExpand) === 0, 'stalls: no concealment after they stop');
}

// 3. a gap in the timestamps: 200 ms dropped by the server at t = 30 s
{
  const r = run({ secs: 60, seed: 5, drop: (ts) => ts >= 240000 && ts < 241600 });
  const ex = count(r.trace, 29000, Op.kExpand), mg = count(r.trace, 29000, Op.kMerge);
  console.log(`  gap: ${ex} expand, ${mg} merge`);
  check(ex > 0 && mg > 0, 'gap: Expand, then Merge');
}

// 4. the sound (+300 ppm: accelerate; −300: preemptive expand), a 617 Hz
// tone (not a whole number of samples a period): every 30 ms window of the
// output once settled; the worst one is where a stretch went in
for (const ppm of [300, -300]) {
  const hz = 617;
  const r = run({ secs: 120, ppm, seed: 9, hz });
  let worst = Infinity, at = 0, maxStep = 0;
  for (let o = 40000; o + 240 <= r.out.length; o += 40) {
    const p = purity(r.out, o, 240, hz);
    if (p < worst) { worst = p; at = o; }
  }
  for (let i = 40000; i < r.out.length; i++) maxStep = Math.max(maxStep, Math.abs(r.out[i] - r.out[i - 1]));
  const ideal = 0.3 * 32768 * 2 * Math.sin(Math.PI * hz / 8000);          // the tone's own largest step
  const st = ppm > 0 ? count(r.trace, 5000, Op.kAccelerate) : count(r.trace, 5000, Op.kPreemptiveExpand);
  console.log(`  ${ppm} ppm, ${hz} Hz: ${st} stretch decisions, worst window ${worst.toFixed(1)} dB at ${(at / 8000).toFixed(2)} s, largest step ${maxStep} (the tone's ${ideal.toFixed(0)})`);
  check(st > 0, `${ppm} ppm: stretched`);
  check(worst > 20, `${ppm} ppm: the tone stays a tone across every stretch (> 20 dB)`);
  check(maxStep < ideal * 1.3, `${ppm} ppm: no click`);
}

// 5. deterministic
{
  const a = run({ secs: 30, ppm: 200, seed: 11, tone: false, delay: (t) => 5 + 40 * Math.abs(Math.sin(t / 777)) });
  const b = run({ secs: 30, ppm: 200, seed: 11, tone: false, delay: (t) => 5 + 40 * Math.abs(Math.sin(t / 777)) });
  check(a.out.every((v, i) => v === b.out[i]), 'deterministic');
}

// 6. upstream's numbers
{
  const UPSTREAM_DSP_SHA256 = 'da1e0ec29c64ace2903c7f64c955aa9af0909ede7ff5d45a82f3ef4d4a928048';
  const twin = require('./neteq-twin.js');
  const got = twin.dsp(NetEq, twin.signals());
  const sha = require('crypto').createHash('sha256').update(Buffer.from(got.buffer)).digest('hex');
  check(sha === UPSTREAM_DSP_SHA256, `DSP parts bit-exact with upstream's (${got.length} values)`);
}

// 7. the puller at the card's rate
{
  const Puller = require(path.resolve(path.dirname(process.argv[2] || 'web/neteq/neteq.js'), 'puller.js'));
  for (const rate of [8000, 44100, 48000]) {
    const pl = new Puller(rate), hz = 617, out = new Float32Array(rate * 20);
    let ts = 0, o = 0;
    for (let f = 0; o < out.length; f++) {
      // a packet each 20 ms of the card's time, pulled 128 frames at a time
      while (ts < (o / rate) * 8000 + 160) {
        const d = new Float32Array(160);
        for (let i = 0; i < 160; i++) d[i] = 0.3 * Math.sin(2 * Math.PI * hz * (ts + i) / 8000);
        pl.push(ts, d); ts += 160;
      }
      const blk = out.subarray(o, Math.min(o + 128, out.length));
      pl.fill(blk, false);
      o += blk.length;
    }
    // the tone and its image (8000 − f) over the last 10 s
    const seg = out.subarray(rate * 10), N = seg.length;
    const amp = (f) => { let re = 0, im = 0; for (let i = 0; i < N; i++) { re += seg[i] * Math.cos(2 * Math.PI * f * i / rate); im += seg[i] * Math.sin(2 * Math.PI * f * i / rate); } return 2 * Math.hypot(re, im) / N; };
    const a = amp(hz), img = rate > 8000 ? amp(8000 - hz) : 0;
    const finite = out.every((x) => Number.isFinite(x));
    let worst = Infinity;
    const w = Math.round(rate * 0.03);
    for (let i = rate * 10; i + w <= out.length; i += w) worst = Math.min(worst, purity(out, i, w, hz * 8000 / rate));
    console.log(`  puller at ${rate} Hz: tone ${a.toFixed(3)}, image ${img ? (20 * Math.log10(img / a)).toFixed(1) + ' dB' : '—'}, worst 30 ms ${worst.toFixed(1)} dB`);
    check(finite && Math.abs(a - 0.3) < 0.03, `puller ${rate}: the tone at its level`);
    check(!img || img / a < 0.001, `puller ${rate}: the image under −60 dB`);
    check(worst > 30, `puller ${rate}: clean all through`);
  }
}

if (failed) { console.log(`${failed} failed`); process.exit(1); }
console.log('neteq-js: all passed');
