// deeprtty-worker.js — the RTTY palette's DeepRTTY network off the page's
// thread: it loads the weights once (drtty/deeprtty.bin), then takes a
// window of the palette's IQ { id, re, im (Float32Array, 800 S/s, mixed by
// the tone), centre (Hz, the AFC's offset), reversed } and answers { id, lp
// (log-probs [T1][33]), T, ms }. deeprtty.js does the work.
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
/* global DeepRtty */
importScripts('deeprtty.js');

let net = null, failed = null;
const ready = fetch('deeprtty.bin', { cache: 'force-cache' })
  .then((r) => { if (!r.ok) throw new Error(`the weights: HTTP ${r.status}`); return r.arrayBuffer(); })
  .then((b) => { net = DeepRtty.load(b); postMessage({ ready: true }); })
  .catch((e) => { failed = String(e && e.message || e); postMessage({ error: failed }); });

onmessage = async (ev) => {
  const { id, re, im, centre, reversed } = ev.data || {};
  await ready;
  if (!net) { postMessage({ id, error: failed || 'no network' }); return; }
  const t0 = performance.now();
  const { tile, T } = DeepRtty.tileFromIq(re, im, centre || 0, !!reversed, 1601);
  DeepRtty.normalize(tile, T);
  const lp = DeepRtty.run(net, tile, T);
  postMessage({ id, lp, T, ms: performance.now() - t0 }, [lp.buffer]);
};
