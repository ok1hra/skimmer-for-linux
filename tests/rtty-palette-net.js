// rtty-palette-net.js — gate rtty-palette-net: the RTTY palette's DeepRTTY
// (web/drtty/deeprtty.js) in JavaScript.
//
//  A. The network against ONNX Runtime 1.32 on the model itself, through
//     the C gate's tiles (tests/drtty: real RTTY at +10 and −6 dB in 12-s
//     windows, a 4-s window, noise): the probabilities within 1e-4, the
//     same greedy path.
//  B. The palette's path on synthetic audio at the waterfall's 8 kHz (the
//     tuned frequency at a 600 Hz tone, the mark 85 Hz above it): mixed to
//     800 S/s IQ, 12-s windows every 8 s, the merger and ITA2 — the message
//     whole at +6 dB, within 5 % CER at −6 dB, a reversed station read when
//     the palette's REV is on, not read when it is off.
//
//   node rtty-palette-net.js <deeprtty.js> <deeprtty.bin> <tests/drtty>
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
const fs = require('fs'), path = require('path');
const [netJs, blob, dir] = process.argv.slice(2);
const R = require(path.resolve(netJs));
const b = fs.readFileSync(blob);
const net = R.load(b.buffer.slice(b.byteOffset, b.byteOffset + b.length));
let fail = 0;
const check = (ok, what) => { console.log(`  ${ok ? 'ok  ' : 'FAIL'} ${what}`); if (!ok) fail++; };
const f32file = (p) => { const x = fs.readFileSync(p); return new Float32Array(x.buffer.slice(x.byteOffset, x.byteOffset + x.length)); };
const argmax = (lp, t) => { let k = 0; for (let c = 1; c < R.CLASSES; c++) if (lp[t * R.CLASSES + c] > lp[t * R.CLASSES + k]) k = c; return k; };

console.log('[A] the network against ONNX Runtime');
for (const line of fs.readFileSync(path.join(dir, 'cases.txt'), 'utf8').split('\n')) {
  if (!line || line[0] === '#') continue;
  const [name, Ts, T1s] = line.split(/\s+/);
  const T = +Ts, T1 = +T1s;
  const tile = f32file(path.join(dir, `${name}.in.f32`)), want = f32file(path.join(dir, `${name}.out.f32`));
  const t0 = Date.now();
  const lp = R.run(net, tile, T);
  const ms = Date.now() - t0;
  let dp = 0, pd = 0;
  for (let i = 0; i < want.length; i++) dp = Math.max(dp, Math.abs(Math.exp(want[i]) - Math.exp(lp[i])));
  for (let t = 0; t < T1; t++) pd += argmax(lp, t) !== argmax(want, t);
  check(lp.length === want.length && dp <= 1e-4 && pd === 0,
        `${name} T ${T}: |dp| ${dp.toExponential(1)}, greedy ${pd ? `${pd} frames off` : 'same'} (${ms} ms)`);
}

console.log('[B] the palette: 8 kHz audio → IQ → windows → merger → ITA2');
const LTR = '\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV\0', FIG = '\x003\n- \x0787\r$4\',!:(5")2#6019?&\0./;\0';
function codes(text) {
  const c = [31];
  let figs = false;
  for (const ch of text) {
    if (ch === ' ') { c.push(4); figs = false; continue; }
    let k = LTR.indexOf(ch, 1);
    if (k > 0 && k !== 4) { if (figs) { c.push(31); figs = false; } c.push(k); continue; }
    k = FIG.indexOf(ch, 1);
    if (k > 0) { if (!figs) { c.push(27); figs = true; } c.push(k); }
  }
  return c;
}
let seed = 4242;
const rnd = () => { seed = (seed * 1103515245 + 12345) & 0x7fffffff; return (seed + 0.5) / 0x80000000; };
const gauss = () => Math.sqrt(-2 * Math.log(rnd())) * Math.cos(2 * Math.PI * rnd());
// FSK audio at 8 kHz: mark 685 / space 515 Hz (reversed: swapped), 1 s of mark around, noise for snr in 2500 Hz
function synth(text, snr, reversed) {
  const rate = 8000, bit = rate / 45.45, tone = [];
  for (let i = 0; i < rate; i++) tone.push(1);
  let acc = tone.length;
  for (const c of codes(text)) {
    for (let b = 0; b < 7; b++) {
      const v = b === 0 ? 0 : b === 6 ? 1 : (c >> (b - 1)) & 1;
      acc += (b === 6 ? 1.5 : 1) * bit;
      while (tone.length < Math.round(acc)) tone.push(v);
    }
  }
  for (let i = 0; i < 2 * rate; i++) tone.push(1);
  const sd = Math.sqrt(0.5 / Math.pow(10, snr / 10) * (rate / 2) / 2500);
  const x = new Float32Array(tone.length);
  let ph = 0;
  for (let i = 0; i < x.length; i++) {
    const mark = tone[i] === 1 !== reversed;
    ph += 2 * Math.PI * (mark ? 685 : 515) / rate;
    x[i] = Math.sin(ph) + sd * gauss();
  }
  return x;
}
function read(x, reversed) {
  const a = R.audio(600);
  const re = [], im = [];
  for (let i = 0; i < x.length; i += 160) {             // the waterfall's 20-ms packets
    const [r, j] = a.push(x.subarray(i, i + 160));
    re.push(...r); im.push(...j);
  }
  const m = R.merger(), d = R.ita2(), W = 24 + 6 * 1600, H = 12 * 533;   // 12 s; 7.995 s on the output grid
  let out = '';
  for (let s = 0; ; s += H) {
    const last = s + W >= re.length;
    const st = last ? Math.max(0, re.length - W) : s;
    const st12 = st - (st % 12);
    const { tile, T } = R.tileFromIq(Float32Array.from(re.slice(st12, st12 + W)), Float32Array.from(im.slice(st12, st12 + W)), 0, reversed, 1601);
    R.normalize(tile, T);
    const lp = R.run(net, tile, T), T1 = (T + 1) >> 1;
    const start = 4 * st12 + 48;
    for (const t of m.push(start, (T - 1) * 24, R.tokens(lp, T1, start))) out += d.step(t.code);
    if (last) break;
  }
  for (const t of m.finish()) out += d.step(t.code);
  return out.trim();
}
function cer(a, b) {
  const d = Array.from({ length: b.length + 1 }, (_, j) => j);
  for (let i = 1; i <= a.length; i++) {
    let p = d[0]; d[0] = i;
    for (let j = 1; j <= b.length; j++) { const t = d[j]; d[j] = Math.min(d[j] + 1, d[j - 1] + 1, p + (a[i - 1] !== b[j - 1])); p = t; }
  }
  return d[b.length] / b.length;
}
const msg = 'CQ TEST JA1ABC JA1ABC DL5XYZ 599 015 015 TU OK1HRA/P TEST';
for (const [snr, rev, take, maxCer, minCer] of [[6, false, false, 0, 0], [-6, false, false, 0.05, 0],
                                                 [6, true, true, 0, 0], [6, true, false, 1, 0.5]]) {
  const t0 = Date.now();
  const got = read(synth(msg, snr, rev), take);
  const c = cer(got, msg);
  check(c <= maxCer && c >= minCer,
        `${snr > 0 ? '+' : ''}${snr} dB${rev ? ', reversed' : ''}${rev !== take ? ' taken normal' : ''}: CER ${(100 * c).toFixed(1)} % (${Date.now() - t0} ms) "${got.slice(0, 40)}"`);
}
console.log(fail ? `${fail} failed` : 'rtty-palette-net: all passed');
process.exit(fail ? 1 : 0);
