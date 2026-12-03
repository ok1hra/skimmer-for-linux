// iqplayer.js — the waterfall's stereo I/Q (Dan, 2026-12-02: "IQ do audio
// streamu", for a program behind a virtual sound card): the socket's
// version-5 packets (8 kHz, int16 I and Q, a timestamp each) to the sound
// card's left (I) and right (Q) channel. NetEq (player.js) would stretch
// and conceal each channel its own way and break the phase between them,
// so this is a plain jitter buffer: one read position for both channels, a
// target fill of 200 ms, and the clocks' drift taken up by a resampling
// ratio a fraction of a per cent off — the same for I and Q, so the pair
// stays coherent. A gap in the timestamps is filled with silence; an
// underrun waits for the target again.
//
// One file for both drivers: loaded into an AudioWorklet (where the page is
// a secure context) it registers 'iq-player'; on the page it defines
// IqPlayer.create(ctx) — the worklet, else a ScriptProcessorNode.
//
// API: const p = IqPlayer.create(ctx); p.push(ts, Float32Array I,Q,I,Q…);
//      p.mute(bool); p.reset(); p.stats(); p.close(); p.kind
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
/* global registerProcessor, sampleRate, AudioWorkletProcessor */

class IqPuller {
  constructor(outRate, opt = {}) {
    this.base = 8000 / outRate;                    // input frames per output frame
    this.target = (opt.targetMs || 200) * 8;       // frames
    this.cap = 8000 * 4;                           // 4 s of frames
    this.buf = new Float32Array(this.cap * 2);
    this.under = 0; this.drops = 0; this.gaps = 0;
    this.reset();
  }
  reset() {
    this.w = 0; this.r = 0; this.next = null; this.started = false; this.ratio = this.base;
  }
  level() { return this.w - this.r; }              // frames waiting
  put(i, q) {
    const k = (this.w % this.cap) * 2;
    this.buf[k] = i; this.buf[k + 1] = q;
    this.w++;
  }
  push(ts, iq) {
    ts >>>= 0;
    const n = iq.length >> 1;
    let from = 0;
    if (this.next != null) {
      const d = (ts - this.next) | 0;
      if (d < -8000 || d > 8000) this.reset();     // a new tuning, or a long gap: start anew
      else if (d > 0) { for (let k = 0; k < d; k++) this.put(0, 0); this.gaps++; }   // lost: silence
      else if (d < 0) { from = Math.min(n, -d); }  // already played
    }
    for (let k = from; k < n; k++) this.put(iq[2 * k], iq[2 * k + 1]);
    this.next = (ts + n) >>> 0;
    if (this.level() > this.cap - 800) { this.r = this.w - this.target; this.drops++; }   // far behind: catch up
  }
  fill(L, R, muted) {
    const n = L.length;
    if (!this.started) {
      if (this.level() < this.target) { L.fill(0); if (R) R.fill(0); return; }
      this.started = true;
    }
    // the drift: the fill held at the target by a ratio at most 1 % off
    const err = (this.level() - this.target) / this.target;
    this.ratio = this.base * (1 + Math.max(-0.01, Math.min(0.01, 0.02 * err)));
    for (let k = 0; k < n; k++) {
      if (this.level() < 2) {                      // ran dry: silence, then the target again
        this.started = false; this.under++;
        L.fill(0, k); if (R) R.fill(0, k);
        return;
      }
      const j = Math.floor(this.r), f = this.r - j;
      const a = (j % this.cap) * 2, b = ((j + 1) % this.cap) * 2;
      const i = this.buf[a] + (this.buf[b] - this.buf[a]) * f;
      const q = this.buf[a + 1] + (this.buf[b + 1] - this.buf[a + 1]) * f;
      L[k] = muted ? 0 : i;
      if (R) R[k] = muted ? 0 : q;
      this.r += this.ratio;
    }
  }
  stats() {
    return { bufferMs: this.level() / 8, targetMs: this.target / 8, ratio: this.ratio / this.base,
             underruns: this.under, drops: this.drops, gaps: this.gaps, output: 1 };
  }
}

if (typeof registerProcessor === 'function') {
  class IqPlayerProcessor extends AudioWorkletProcessor {
    constructor(options) {
      super();
      this.p = new IqPuller(sampleRate, (options && options.processorOptions) || {});
      this.muted = false; this.alive = true; this.since = 0;
      this.port.onmessage = (e) => {
        const m = e.data || {};
        if (m.p) this.p.push(m.p[0], m.p[1]);
        if ('mute' in m) this.muted = !!m.mute;
        if (m.reset) this.p.reset();
        if (m.stop) this.alive = false;
      };
    }
    process(inputs, outputs) {
      const o = outputs[0] || [];
      if (o[0]) this.p.fill(o[0], o[1] || null, this.muted);
      this.since += o[0] ? o[0].length : 128;
      if (this.since >= sampleRate) { this.since = 0; this.port.postMessage({ stats: this.p.stats() }); }
      return this.alive;
    }
  }
  registerProcessor('iq-player', IqPlayerProcessor);
} else {
  // eslint-disable-next-line no-unused-vars
  var IqPlayer = (() => {
    const loaded = new WeakMap();
    function create(ctx, opt = {}) {
      let node = null, puller = null, muted = false, last = null, closed = false;
      const queue = [], p = { kind: null };
      const startScript = () => {
        p.kind = 'script';
        puller = new IqPuller(ctx.sampleRate, opt);
        let bs = 256;
        while (bs < ctx.sampleRate * 0.05 && bs < 16384) bs *= 2;
        node = ctx.createScriptProcessor(bs, 0, 2);
        node.onaudioprocess = (e) => puller.fill(e.outputBuffer.getChannelData(0), e.outputBuffer.getChannelData(1), muted);
        node.connect(ctx.destination);
        for (const m of queue.splice(0)) if (m.p) puller.push(m.p[0], m.p[1]);
      };
      if (ctx.audioWorklet && typeof AudioWorkletNode !== 'undefined') {
        p.kind = 'worklet';
        if (!loaded.has(ctx)) loaded.set(ctx, ctx.audioWorklet.addModule('neteq/iqplayer.js'));
        loaded.get(ctx).then(() => {
          if (closed) return;
          node = new AudioWorkletNode(ctx, 'iq-player', {
            numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2], processorOptions: opt,
          });
          node.port.onmessage = (e) => { if (e.data && e.data.stats) last = e.data.stats; };
          node.connect(ctx.destination);
          node.port.postMessage({ mute: muted });
          for (const m of queue.splice(0)) node.port.postMessage(m, m.p ? [m.p[1].buffer] : []);
        }).catch((e) => { console.warn('I/Q worklet:', e); if (!closed) startScript(); });
      } else startScript();
      const send = (m) => {
        if (p.kind === 'worklet' && node) node.port.postMessage(m, m.p ? [m.p[1].buffer] : []);
        else if (p.kind === 'script' && puller) { if (m.p) puller.push(m.p[0], m.p[1]); if (m.reset) puller.reset(); }
        else if (m.reset) queue.length = 0; else if (m.p) queue.push(m);
      };
      p.push = (ts, iq) => send({ p: [ts >>> 0, Float32Array.from(iq)] });
      p.reset = () => { last = null; send({ reset: true }); };
      p.mute = (on) => { muted = !!on; if (p.kind === 'worklet' && node) node.port.postMessage({ mute: muted }); };
      p.stats = () => (p.kind === 'script' && puller ? puller.stats() : last);
      p.close = () => {
        closed = true;
        if (!node) return;
        if (p.kind === 'worklet') node.port.postMessage({ stop: true }); else node.onaudioprocess = null;
        node.disconnect();
        node = null;
      };
      return p;
    }
    return { create };
  })();
}
