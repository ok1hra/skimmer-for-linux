// deepcw-worker.js — the CW palette's network off the page's thread: it
// loads the weights once (cw/deepcw-v4-narrow.bin), then takes tiles
// { id, tile: Float32Array [T][3] (normalised), T } and answers
// { id, chars: [{ ch, start, end, p }] (CTC frames, one a 2 input frames), ms }.
// deepcw-net.js does the work.
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
/* global DeepCwNet */
importScripts('deepcw-net.js');

let net = null, failed = null;
const ready = fetch('deepcw-v4-narrow.bin', { cache: 'force-cache' })
  .then((r) => { if (!r.ok) throw new Error(`the weights: HTTP ${r.status}`); return r.arrayBuffer(); })
  .then((b) => { net = DeepCwNet.load(b); postMessage({ ready: true }); })
  .catch((e) => { failed = String(e && e.message || e); postMessage({ error: failed }); });

onmessage = async (ev) => {
  const { id, tile, T } = ev.data || {};
  await ready;
  if (!net) { postMessage({ id, error: failed || 'no network' }); return; }
  const t0 = performance.now();
  const logp = DeepCwNet.run(net, tile, T);
  const chars = DeepCwNet.greedy(logp, (T + 1) >> 1);
  postMessage({ id, chars, ms: performance.now() - t0 });
};
