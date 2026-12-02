// Records every controller call of three full runs of the JS NetEq (and its
// answers) for the replay into upstream's (compare.sh, ctl.cc): writes
// ctl-<case>.ev (the calls) and ctl-<case>.js.txt (the JS answers) here.
// NetEq's Mode/Operation numbers differ where the JS left values out
// (kError, kUndefined) — mapped to upstream's.
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
const NetEq = require(process.argv[2]);
const MODE = (m) => (m === 9 ? 13 : m), OP = (o) => (o === 6 ? 10 : o);
function record(o) {
  const n = new NetEq({ minDelayMs: o.minDelayMs, maxDelayMs: 2000 });
  const ctl = n.controller, ev = [], ans = [];
  const T = (ms) => ev.push(`T ${ms / 10}`);
  const gd = ctl.getDecision.bind(ctl), pa = ctl.packetArrived.bind(ctl);
  ctl.getDecision = (st, nowMs) => {
    T(nowMs);
    ev.push(`D ${st.spanSamples} ${st.spanSamplesWaitTime} ${st.targetTs} ${st.expandMuteFactor} ${MODE(st.lastMode)} ${st.generatedNoiseSamples} ${st.syncBufferSamples} ${st.nextTs == null ? -1 : st.nextTs}`);
    const r = gd(st, nowMs);
    ans.push(`D ${OP(r)} ${ctl.targetLevelMs()} ${ctl.bufferLevelFilter.filteredCurrentLevel()}`);
    return r;
  };
  ctl.packetArrived = (fs, upd, info, nowMs) => {
    T(nowMs);
    ev.push(`A ${info.mainTimestamp} ${info.packetLengthSamples} ${info.bufferFlush ? 1 : 0} ${upd ? 1 : 0}`);
    const r = pa(fs, upd, info, nowMs);
    ans.push(`A ${r == null ? -1 : r}`);
    return r;
  };
  for (const [name, tag] of [['addSampleMemory', 'M'], ['setSampleMemory', 'S']]) {
    const f = ctl[name].bind(ctl); ctl[name] = (v) => { ev.push(`${tag} ${v}`); f(v); };
  }
  { const f = ctl.setPrevTimeScale.bind(ctl); ctl.setPrevTimeScale = (v) => { ev.push(`P ${v ? 1 : 0}`); f(v); }; }
  { const f = ctl.softReset.bind(ctl); ctl.softReset = () => { ev.push('R'); f(); }; }
  // the run: drift, random jitter with stalls, a gap, pulls in bursts
  let s = o.seed >>> 0; const R = () => { s = (Math.imul(s, 1664525) + 1013904223) >>> 0; return s / 4294967296; };
  const rate = 8000 * (1 + o.ppm * 1e-6), packets = [];
  let ts = 0;
  for (let t = 20; t <= o.secs * 1000 + 2000; t += 20) {
    const up = Math.floor(t / 1000 * rate), nS = up - ts;
    const d = new Float32Array(nS);
    for (let i = 0; i < nS; i++) d[i] = 0.3 * Math.sin(2 * Math.PI * 613 * (ts + i) / 8000) + 0.02 * (R() - 0.5);
    let delay = 5 + R() * o.jitter;
    if (R() < o.stallP) delay += 100 + R() * 400;
    if (!(ts >= o.gapAt && ts < o.gapAt + 1600)) packets.push({ ts, d, at: t + delay });
    ts = up;
  }
  for (let i = 1; i < packets.length; i++) packets[i].at = Math.max(packets[i].at, packets[i - 1].at);
  let pi = 0;
  for (let f = 0; f < o.secs * 100; f += o.burst) {
    while (pi < packets.length && packets[pi].at <= f * 10) { n.insert(packets[pi].ts, packets[pi].d); pi++; }
    for (let k = 0; k < o.burst; k++) n.getAudio();
  }
  return { ev, ans, stats: n.stats() };
}
const fs = require('fs');
const cases = [
  { name: 'lan', secs: 120, ppm: 250, seed: 1, jitter: 8, stallP: 0, gapAt: 400000, burst: 2, minDelayMs: 20 },
  { name: 'net', secs: 300, ppm: -180, seed: 2, jitter: 60, stallP: 0.01, gapAt: 800000, burst: 3, minDelayMs: 20 },
  { name: 'bad', secs: 300, ppm: 400, seed: 3, jitter: 150, stallP: 0.03, gapAt: 1200000, burst: 4, minDelayMs: 0 },
];
for (const c of cases) {
  const r = record(c);
  fs.writeFileSync(`ctl-${c.name}.ev`, r.ev.join('\n') + '\n');
  fs.writeFileSync(`ctl-${c.name}.js.txt`, r.ans.join('\n') + '\n');
  console.log(c.name, r.ev.length, 'events', JSON.stringify(r.stats));
}
