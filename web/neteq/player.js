// player.js — the waterfall's loudspeaker: NetEq (neteq.js) between the
// audio socket and the sound card, so the sound neither clicks when the
// link stalls nor drifts off when the receiver's and the card's clocks
// disagree. The page makes one with NeteqPlayer.create(ctx) and feeds it
// every audio packet: push(ts, Float32Array) — the 8 kHz sample index of
// its first sample (the socket's v3 packet) and the samples.
//
// Where the page is a secure context (https, localhost) NetEq runs on the
// audio thread (an AudioWorklet: player-worklet.js); on http from the LAN
// there is no audioWorklet, and a ScriptProcessorNode runs it on the
// page's thread instead — the same NeteqPuller (puller.js) either way.
//
// API: const p = NeteqPlayer.create(ctx, { minDelayMs, maxDelayMs });
//      p.push(ts, samples); p.mute(bool); p.reset(); p.stats(); p.close();
//      p.kind — 'worklet' | 'script'
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
/* global NeteqPuller */

const NeteqPlayer = (() => {
  const MODULES = ['neteq/neteq.js', 'neteq/puller.js', 'neteq/player-worklet.js'];
  const loaded = new WeakMap();                    // ctx → the addModule promise

  // The ScriptProcessor's block: about 50 ms at the context's rate
  function scriptBlock(rate) {
    let n = 256;
    while (n < rate * 0.05 && n < 16384) n *= 2;
    return n;
  }

  function create(ctx, opt = {}) {
    let node = null, puller = null, muted = false, last = null, closed = false;
    const queue = [];                              // packets before the worklet is up
    const p = { kind: null };
    const useWorklet = !!(ctx.audioWorklet && typeof AudioWorkletNode !== 'undefined');
    if (useWorklet) {
      p.kind = 'worklet';
      if (!loaded.has(ctx)) {
        loaded.set(ctx, MODULES.reduce((pr, m) => pr.then(() => ctx.audioWorklet.addModule(m)), Promise.resolve()));
      }
      loaded.get(ctx).then(() => {
        if (closed) return;
        node = new AudioWorkletNode(ctx, 'neteq-player', {
          numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [1], processorOptions: opt,
        });
        node.port.onmessage = (e) => { if (e.data && e.data.stats) last = e.data.stats; };
        node.connect(ctx.destination);
        node.port.postMessage({ mute: muted });
        for (const m of queue.splice(0)) node.port.postMessage(m, m.p ? [m.p[1].buffer] : []);
      }).catch((e) => {                            // a worklet refused: the page's thread then
        console.warn('NetEq worklet:', e);
        if (!closed) startScript();
      });
    } else startScript();

    function startScript() {
      p.kind = 'script';
      puller = new NeteqPuller(ctx.sampleRate, opt);
      node = ctx.createScriptProcessor(scriptBlock(ctx.sampleRate), 0, 1);
      node.onaudioprocess = (e) => puller.fill(e.outputBuffer.getChannelData(0), muted);
      node.connect(ctx.destination);
      for (const m of queue.splice(0)) if (m.p) puller.push(m.p[0], m.p[1]);
    }
    function send(m) {
      if (p.kind === 'worklet' && node) node.port.postMessage(m, m.p ? [m.p[1].buffer] : []);
      else if (p.kind === 'script' && puller) {
        if (m.p) puller.push(m.p[0], m.p[1]);
        if (m.reset) puller.reset();
      } else if (m.p || m.reset) { if (m.reset) queue.length = 0; else queue.push(m); }
    }
    p.push = (ts, samples) => send({ p: [ts >>> 0, Float32Array.from(samples)] });
    p.reset = () => { last = null; send({ reset: true }); };
    p.mute = (on) => {
      muted = !!on;
      if (p.kind === 'worklet' && node) node.port.postMessage({ mute: muted });
    };
    p.stats = () => (p.kind === 'script' && puller ? puller.stats() : last);
    p.close = () => {
      closed = true;
      if (!node) return;
      if (p.kind === 'worklet') node.port.postMessage({ stop: true });
      else node.onaudioprocess = null;
      node.disconnect();
      node = null;
    };
    return p;
  }
  return { create };
})();
