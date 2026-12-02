// player-worklet.js — the waterfall's loudspeaker on the audio thread: an
// AudioWorkletProcessor around NeteqPuller (puller.js, after neteq.js in
// the same worklet scope). The page posts { p: [ts, Float32Array] } for
// each audio packet, { mute }, { reset }, { stop }; the processor posts
// { stats } once a second.
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
/* global NeteqPuller, registerProcessor, sampleRate, AudioWorkletProcessor */

class NeteqPlayerProcessor extends AudioWorkletProcessor {
  constructor(options) {
    super();
    const o = (options && options.processorOptions) || {};
    this.puller = new NeteqPuller(sampleRate, o);
    this.muted = false;
    this.alive = true;
    this.sinceStats = 0;
    this.port.onmessage = (e) => {
      const m = e.data || {};
      if (m.p) this.puller.push(m.p[0], m.p[1]);
      if ('mute' in m) this.muted = !!m.mute;
      if (m.reset) this.puller.reset();
      if (m.stop) this.alive = false;
    };
  }
  process(inputs, outputs) {
    const out = outputs[0] && outputs[0][0];
    if (out) {
      this.puller.fill(out, this.muted);
      for (let c = 1; c < outputs[0].length; c++) outputs[0][c].set(out);
    }
    this.sinceStats += out ? out.length : 128;
    if (this.sinceStats >= sampleRate) { this.sinceStats = 0; this.port.postMessage({ stats: this.puller.stats() }); }
    return this.alive;
  }
}
registerProcessor('neteq-player', NeteqPlayerProcessor);
