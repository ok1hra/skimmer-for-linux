// cw-palette-net.js — gate cw-palette-net: the web page's CW palette runs
// e04's DeepCW narrow network in JavaScript (web/cw/deepcw-net.js). Here
// synthetic CW at the waterfall's 8 kHz goes through the palette's own
// front end (DeepCwNet.frames: an 80 ms Hann window every 15 ms, the
// tone's 12.5 Hz bin and its neighbours) and then through both the
// JavaScript network and CW v4's C kernel (ionospotter-dcw4-ref, the
// plain-array encoder): the probabilities within 1e-4, the same greedy
// text, and a clean signal read back as keyed.
//
//   node cw-palette-net.js <deepcw-net.js> <deepcw-v4-narrow.bin> <ionospotter-dcw4-ref>
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
const fs = require('fs'), os = require('os'), path = require('path');
const { execFileSync } = require('child_process');
const [netJs, blob, ref] = process.argv.slice(2);
const N = require(path.resolve(netJs));
const b = fs.readFileSync(blob);
const net = N.load(b.buffer.slice(b.byteOffset, b.byteOffset + b.length));
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'cw-palette-net-'));

const M = { A: '.-', B: '-...', C: '-.-.', D: '-..', E: '.', F: '..-.', G: '--.', H: '....', I: '..', J: '.---',
  K: '-.-', L: '.-..', M: '--', N: '-.', O: '---', P: '.--.', Q: '--.-', R: '.-.', S: '...', T: '-', U: '..-',
  V: '...-', W: '.--', X: '-..-', Y: '-.--', Z: '--..', 0: '-----', 1: '.----', 2: '..---', 3: '...--', 4: '....-',
  5: '.....', 6: '-....', 7: '--...', 8: '---..', 9: '----.', '/': '-..-.', '?': '..--..' };
let seed = 12345;
const rnd = () => { seed = (seed * 1103515245 + 12345) & 0x7fffffff; return seed / 0x7fffffff; };
const gauss = () => Math.sqrt(-2 * Math.log(rnd() + 1e-12)) * Math.cos(2 * Math.PI * rnd());
function synth(text, wpm, amp, f, secs) {
  const rate = 8000, n = secs * rate, x = new Float32Array(n), dot = 1.2 / wpm * rate, key = new Uint8Array(n);
  let t = 0.5 * rate;
  for (const ch of text) {
    if (ch === ' ') { t += 4 * dot; continue; }
    for (const s of M[ch]) {
      const len = (s === '.' ? 1 : 3) * dot;
      for (let i = Math.round(t); i < Math.min(n, t + len); i++) key[i] = 1;
      t += len + dot;
    }
    t += 2 * dot;
  }
  let env = 0;
  for (let i = 0; i < n; i++) { env += (key[i] - env) * 0.02; x[i] = amp * env * Math.sin(2 * Math.PI * f * i / rate) + 0.3 * gauss(); }
  return x;
}

// text, WPM, amplitude (noise 0.3), tone Hz, seconds; clean = must read back as keyed
const cases = [['CQ DE OK1HRA OK1HRA K', 25, 0.5, 600, 12, true], ['TEST DL1ABC 5NN 15', 32, 0.15, 612, 10, false],
  ['R 599 TU', 18, 1.0, 590, 6, true], ['QRL?', 12, 0.02, 600, 5, false]];
let fail = 0;
for (const [text, wpm, amp, f, secs, clean] of cases) {
  const x = synth(text, wpm, amp, f, secs);
  const bin = Math.round(f / N.BIN_HZ);
  const fr = N.frames(bin - 1, bin + 1).push(x);
  const T = fr.length, tile = new Float32Array(T * 3);
  fr.forEach((m, t) => tile.set(m, t * 3));
  N.normalize(tile);
  const lp = N.run(net, tile, T);
  fs.writeFileSync(path.join(dir, 'tile.bin'), Buffer.from(tile.buffer));
  execFileSync(ref, [path.join(dir, 'tile.bin'), path.join(dir, 'lp.bin')]);
  const rb = fs.readFileSync(path.join(dir, 'lp.bin'));
  const want = new Float32Array(rb.buffer.slice(rb.byteOffset, rb.byteOffset + rb.length));
  let dp = 0;
  for (let i = 0; i < want.length; i++) dp = Math.max(dp, Math.abs(Math.exp(want[i]) - Math.exp(lp[i])));
  const T1 = (T + 1) >> 1;
  const js = N.greedy(lp, T1).map((c) => c.ch).join('').trim(), c = N.greedy(want, T1).map((ch) => ch.ch).join('').trim();
  const ok = want.length === lp.length && dp <= 1e-4 && js === c && (!clean || js === text);
  console.log(`  ${ok ? 'ok  ' : 'FAIL'} "${text}" ${wpm} WPM: JS "${js}", C "${c}", max |dp| ${dp.toExponential(1)}`);
  if (!ok) fail++;
}
fs.rmSync(dir, { recursive: true, force: true });
console.log(fail ? `${fail} failed` : 'cw-palette-net: all passed');
process.exit(fail ? 1 : 0);
