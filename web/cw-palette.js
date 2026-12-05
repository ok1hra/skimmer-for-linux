// cw-palette.js — the CW palette over the waterfall: the frequency heard
// decoded in the browser by e04's DeepCW network — the narrow model of
// deepcw.cc's pile-up decoder (web-deep-cw-decoder), the same weights as
// IonoSpotter's CW v4 — in plain JavaScript (web/cw/deepcw-net.js, in a
// Web Worker: web/cw/deepcw-worker.js). Dan, 2026-12-02: "a CW decoder
// palette in the waterfall, ideally the original DeepCW for the web".
//
// The audio is the waterfall's (8 kHz, the tuned frequency at a 600 Hz
// tone). e04's front end: an 80 ms Hann window every 15 ms, 12.5 Hz bins;
// the tone's bin and its two neighbours are the network's input. Every
// second the last 8 s go through the network; what lies 2 s or more
// before the window's end is written for good (its context both sides),
// the rest shows grey until the next window decides it. The tone is the
// loudest keyed bin within 100 Hz of 600 Hz; AUTOTUNE (once after each
// tuning, or the pill) moves the frequency heard so it sits on 600 Hz.
//
// Opened by CW in the waterfall's bar or a click on a CW spot (⚙: "opens
// on a CW spot"). Its settings and where it stands are this browser's
// (localStorage skcw). One audio palette at a time: it and the RTTY
// palette close each other (waterfall.js).
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';
/* global DeepCwNet, fmtKhz */

const CwPal = (() => {
  const RATE = 8000, TONE = 600, BIN_HZ = 12.5, HOP_S = 120 / RATE;
  const LO_BIN = 16, HI_BIN = 80;                    // the strip: 200 … 1000 Hz
  const NB = HI_BIN - LO_BIN + 1, TONE_BIN = TONE / BIN_HZ;
  const WIN_S = 8, MARGIN_S = 2;                     // the window; its last 2 s stay tentative
  const RING = Math.ceil(WIN_S / HOP_S) + 64;        // frames kept
  const SEARCH_HZ = 100;
  // the network reads the tone's bin ± 1 (37.5 Hz); the passband is what is
  // heard and where AUTOTUNE looks (± SEARCH_HZ): 250 Hz holds both (Dan,
  // 2026-12-05: "why 500 Hz?" — 500 let the neighbours into the sound)
  const DEF = { bandwidth: 250, autotune: true, sound: true, open_on_spot: true };
  const KEY = 'skcw', MIN_W = 360, MIN_H = 240, DEF_W = 440, DEF_H = 300, MAX_TEXT = 8000;
  const mem = (() => { try { return JSON.parse(localStorage.getItem(KEY) || '{}') || {}; } catch (e) { return {}; } })();
  const save = () => { try { localStorage.setItem(KEY, JSON.stringify(mem)); } catch (e) { /* private */ } };
  const cfg = () => ({ ...DEF, ...(mem.prefs || {}) });
  const wf = () => (typeof Wf !== 'undefined' ? Wf : null);

  let el = null, open = false, stateT = 0, runT = 0;
  let worker = null, wReady = false, wError = '', busy = false, reqId = 0, lastMs = 0;
  let fr = null;                                     // DeepCwNet.frames: the strip's bins
  const ring = new Float32Array(RING * NB);
  let fN = 0;                                        // frames seen since the last reset
  let mute = 0;                                      // samples to drop (the audio before a retune)
  let committed = 0;                                 // the first frame not yet written
  let lastCharF = -1e9;                              // the frame of the last character written
  let toneBin = TONE_BIN, steady = 0, autoDone = false, snrNow = -Infinity;
  let flash = null, flashT = 0;
  let gen = 0, pending = null;                       // gen: a reset makes a window in flight stale
  // the strip's picture
  let cv = null, g = null, rowAcc = null, rowN = 0, span = 30;

  // ---- the audio, from the waterfall ------------------------------------------------
  function samples(f32) {
    if (!open || !fr) return;
    let x = f32;
    if (mute > 0) {
      if (x.length <= mute) { mute -= x.length; return; }
      x = x.subarray(mute);
      mute = 0;
    }
    for (const m of fr.push(x)) {
      ring.set(m, (fN % RING) * NB);
      fN++;
      strip(m);
    }
  }
  function reset(gapMs) {
    gen++;
    fN = 0; committed = 0; lastCharF = -1e9;
    if (fr) fr.reset();
    mute = Math.round((gapMs || 0) / 1000 * RATE);
    toneBin = TONE_BIN; steady = 0;
    tentative('');
  }

  // The strip's bins inside the audio's passband (indices into a frame). The
  // noise is read there only: outside it the filter leaves nothing, and a
  // median over the whole strip was that nothing once the passband (250 Hz)
  // was under half of it — the noise then stood 40 dB over "the floor", the
  // strip without a station was all white and every tone read 40 dB of SNR
  // (Dan, 2026-12-05).
  function passBins() {
    const bw = cfg().bandwidth;
    const p0 = Math.max(LO_BIN, Math.ceil((TONE - bw / 2) / BIN_HZ)), p1 = Math.min(HI_BIN, Math.floor((TONE + bw / 2) / BIN_HZ));
    return [p0 - LO_BIN, Math.max(p0, p1) - LO_BIN];
  }
  function passMedian(m, frames) {                   // of `frames` frames of NB bins in m
    const [p0, p1] = passBins(), w = p1 - p0 + 1, v = new Float32Array(frames * w);
    for (let k = 0; k < frames; k++) v.set(m.subarray(k * NB + p0, k * NB + p1 + 1), k * w);
    v.sort();
    return Math.max(v[Math.floor(v.length / 2)], 1e-9);
  }

  // ---- the tone: the loudest keyed bin near 600 Hz ------------------------------------
  // per bin its keyed level (the 90th percentile over the last 3 s), against
  // the passband's median (the noise): the best within SEARCH_HZ and the passband
  function findTone() {
    const n = Math.min(fN, Math.round(3 / HOP_S));
    if (n < 40) return { bin: toneBin, snr: -Infinity };
    const half = Math.min(SEARCH_HZ, cfg().bandwidth / 2 - 25) / BIN_HZ;
    const b0 = Math.max(LO_BIN, Math.round(TONE_BIN - half)), b1 = Math.min(HI_BIN, Math.round(TONE_BIN + half));
    const all = new Float32Array(n * NB), col = new Float32Array(n);
    for (let k = 0; k < n; k++) all.set(ring.subarray(((fN - n + k) % RING) * NB, ((fN - n + k) % RING) * NB + NB), k * NB);
    const noise = passMedian(all, n);
    let best = toneBin, bestL = -1, curL = -1;
    for (let b = b0; b <= b1; b++) {
      for (let k = 0; k < n; k++) col[k] = all[k * NB + b - LO_BIN];
      col.sort();
      const l = col[Math.floor(0.9 * (n - 1))];
      if (l > bestL) { bestL = l; best = b; }
      if (b === toneBin) curL = l;
    }
    // stay unless the new one is clearly louder (3 dB)
    if (best !== toneBin && curL > 0 && bestL < curL * 1.41) best = toneBin;
    return { bin: best, snr: 20 * Math.log10(Math.max(best === toneBin && curL > 0 ? curL : bestL, 1e-9) / noise) };
  }

  // ---- the decoding loop ---------------------------------------------------------------
  function schedule() {
    clearTimeout(runT);
    if (!open) return;
    // a second, or twice what the last window took (a slow machine decodes less often)
    runT = setTimeout(tick, Math.max(1000, 2 * lastMs));
  }
  function tick() {
    if (!open) return;
    if (busy || !wReady || fN < Math.round(2 / HOP_S)) { schedule(); state(); return; }
    const t = findTone();
    snrNow = t.snr;
    if (t.bin !== toneBin) { toneBin = t.bin; steady = 0; } else steady++;
    autotuneTick();
    const T = Math.min(fN, Math.round(WIN_S / HOP_S), RING);
    const f0 = fN - T, tile = new Float32Array(T * 3);
    for (let k = 0; k < T; k++) {
      const o = ((f0 + k) % RING) * NB + toneBin - LO_BIN;
      tile[k * 3] = ring[o - 1]; tile[k * 3 + 1] = ring[o]; tile[k * 3 + 2] = ring[o + 1];
    }
    // key down / key up: between the tone bin's 20th and 95th percentile (the
    // pauses between characters and words are measured against it)
    const mid = Float32Array.from({ length: T }, (_, k) => tile[k * 3 + 1]).sort();
    const thr = Math.sqrt(Math.max(mid[Math.floor(0.2 * (T - 1))], 1e-9) * Math.max(mid[Math.floor(0.95 * (T - 1))], 1e-9));
    DeepCwNet.normalize(tile);
    busy = true;
    const id = ++reqId;
    pending = { id, f0, T, gen, bin: toneBin, thr };
    worker.postMessage({ id, tile, T }, [tile.buffer]);
    state();
  }
  function result(d) {
    if (d.ready) { wReady = true; state(); return; }
    if (d.error && d.id == null) { wError = d.error; state(); return; }
    busy = false;
    const p = pending;
    pending = null;
    if (d.error) { wError = d.error; state(); schedule(); return; }
    lastMs = d.ms || 0;
    if (!p || p.id !== d.id || !open || p.gen !== gen) { schedule(); return; }   // reset since: stale
    // absolute input frames: a CTC frame t is input frame 2t
    const chars = d.chars.map((c) => ({ ...c, a: p.f0 + 2 * c.start, b: p.f0 + 2 * c.end + 1 }));
    let cut = p.f0 + p.T - Math.round(MARGIN_S / HOP_S);
    // never through a character: the cut moves to the end of one it crosses
    for (const c of chars) if (c.a < cut && c.b > cut) cut = c.b;
    const fresh = [], tail = [];
    for (const c of chars) {
      const mid = (c.a + c.b) / 2;
      if (mid < committed) continue;                   // written by an earlier window
      (mid < cut ? fresh : tail).push(c);
    }
    if (cut > committed) committed = cut;
    for (const c of fresh) write(c, p);
    tentative(tail.map((c) => c.ch).join(''));
    schedule();
  }

  // ---- the text -------------------------------------------------------------------------
  function rxEl() { return el.querySelector('.cw-rx'); }
  // the longest run of key-up frames between two frames (the ring's, the
  // tone bin of the window that read them)
  function silence(a, b, p) {
    const from = Math.max(a, fN - RING + 1, 0);
    let run = 0, best = from > a ? Infinity : 0;
    for (let f = from; f < b; f++) {
      if (ring[(f % RING) * NB + p.bin - LO_BIN] < p.thr) { run++; if (run > best) best = run; } else run = 0;
    }
    return best * HOP_S;
  }
  function write(c, p) {
    const rx = rxEl(), body = rx.querySelector('.cw-body');
    const atEnd = rx.scrollHeight - rx.scrollTop - rx.clientHeight < 24;
    // the key up 2.5 s or longer since the last character: the next
    // transmission on a new line; 0.75 s (longer than a 5-WPM letter gap) a
    // space, if the network gave none — it has no right context for the word
    // space at a transmission's end
    const tail = body.textContent.slice(-1);
    const quiet = tail && tail !== '\n' && c.ch !== ' ' ? silence(lastCharF, c.a, p) : 0;
    if (quiet > 2.5) body.append('\n');
    else if (quiet > 0.75 && tail !== ' ') body.append(' ');
    const last = body.textContent.slice(-1);
    if (c.ch === ' ' && (!last || last === ' ' || last === '\n')) return;
    lastCharF = c.b;
    const s = document.createElement('span');
    s.textContent = c.ch;
    if (c.p < 0.8) s.className = c.p < 0.5 ? 'lo' : 'mid';   // the network unsure: dimmer
    body.append(s);
    while (body.textContent.length > MAX_TEXT && body.firstChild) body.firstChild.remove();
    if (atEnd) rx.scrollTop = rx.scrollHeight;
  }
  function tentative(t) {
    if (!el) return;
    const s = el.querySelector('.cw-tail');
    if (s.textContent !== t) s.textContent = t;
  }
  function clearText() {
    el.querySelector('.cw-body').textContent = '';
    tentative('');
  }

  // ---- tuning -----------------------------------------------------------------------------
  function retuneBy(dHz) {
    const w = wf(), st = w && w.state();
    if (!st || !st.f) return false;
    w.retune(Math.round(st.f + dHz));
    autoDone = true;
    reset(400);                                        // the audio of before is still on its way
    return true;
  }
  // the waterfall was tuned (a click, a spot, the wheel): what was heard is another station
  function tuned() {
    autoDone = false;
    if (!open) return;
    if (el && el.querySelector('.cw-body').textContent.length) el.querySelector('.cw-body').append('\n');
    reset(300);
  }
  function autotuneTick() {
    if (autoDone || !cfg().autotune) return;
    const off = toneBin - TONE_BIN;
    if (steady >= 2 && snrNow >= 10) {
      autoDone = true;
      if (off) { retuneBy(off * BIN_HZ); say(`autotune ${off > 0 ? '+' : '−'}${Math.abs(off * BIN_HZ)} Hz`); }
    }
  }
  function runAutotune() {
    const off = toneBin - TONE_BIN;
    if (!(snrNow >= 6)) { say('no keyed signal near the tone', true); return; }
    if (!off) { say('on the tone'); return; }
    if (retuneBy(off * BIN_HZ)) say(`autotune ${off > 0 ? '+' : '−'}${Math.abs(off * BIN_HZ)} Hz`);
  }

  // ---- the strip: the audio's spectrum around the tone ----------------------------------
  // the waterfall's colours (waterfall.js LUT): dark → blue → cyan → yellow → red → white
  const LUT = (() => {
    const stops = [[0, [0, 0, 12]], [0.15, [0, 24, 90]], [0.35, [0, 80, 200]], [0.55, [0, 200, 200]],
                   [0.72, [210, 225, 0]], [0.86, [255, 120, 0]], [1, [255, 255, 255]]];
    const lut = new Uint8ClampedArray(256 * 3);
    for (let i = 0; i < 256; i++) {
      const t = i / 255;
      let k = 0;
      while (k < stops.length - 2 && t > stops[k + 1][0]) k++;
      const [t0, c0] = stops[k], [t1, c1] = stops[k + 1], f = (t - t0) / (t1 - t0);
      for (let j = 0; j < 3; j++) lut[i * 3 + j] = c0[j] + (c1[j] - c0[j]) * f;
    }
    return lut;
  })();
  function strip(m) {
    if (!g) return;
    if (!rowAcc) rowAcc = new Float32Array(NB);
    for (let b = 0; b < NB; b++) rowAcc[b] = Math.max(rowAcc[b], m[b]);
    if (++rowN < 4) return;                            // a row each 60 ms
    rowN = 0;
    const W = cv.width, H = cv.height;
    g.drawImage(cv, 0, 0, W, H - 1, 0, 1, W, H - 1);   // the picture down by a row
    const row = g.createImageData(W, 1);
    let mx = 1e-9;
    const floor = passMedian(rowAcc, 1);
    for (let b = 0; b < NB; b++) mx = Math.max(mx, rowAcc[b]);
    // dB over the passband's median, 30 dB full scale — or the row's peak, so a
    // loud station's window leakage stays dim beside its line
    span = Math.max(30, span * 0.98, 20 * Math.log10(mx / floor));
    for (let x = 0; x < W; x++) {
      const b = Math.min(NB - 1, Math.floor((x / W) * NB));
      const db = 20 * Math.log10(Math.max(rowAcc[b], 1e-9) / floor);
      const v = Math.max(0, Math.min(1, (db + 6) / (span + 6)));
      const i = Math.round(v * 255) * 3;
      row.data[x * 4] = LUT[i]; row.data[x * 4 + 1] = LUT[i + 1]; row.data[x * 4 + 2] = LUT[i + 2];
      row.data[x * 4 + 3] = 255;
    }
    g.putImageData(row, 0, 0);
    rowAcc.fill(0);
    overlay();
  }
  function binX(b) { return ((b - LO_BIN + 0.5) / NB) * el.querySelector('.cw-strip').clientWidth; }
  function overlay() {
    const o = el.querySelector('.cw-ov'), box = el.querySelector('.cw-strip');
    const W = box.clientWidth, H = box.clientHeight;
    if (o.width !== W || o.height !== H) { o.width = W; o.height = H; }
    const og = o.getContext('2d');
    og.clearRect(0, 0, W, H);
    // outside the passband: shaded
    const bw = cfg().bandwidth, lo = binX((TONE - bw / 2) / BIN_HZ - 0.5), hi = binX((TONE + bw / 2) / BIN_HZ - 0.5);
    og.fillStyle = 'rgba(5,9,14,.6)';
    og.fillRect(0, 0, Math.max(0, lo), H); og.fillRect(hi, 0, Math.max(0, W - hi), H);
    // the tone (yellow) and the bin decoded (green)
    const xt = Math.round(binX(TONE_BIN)) + 0.5, xd = Math.round(binX(toneBin)) + 0.5;
    og.setLineDash([3, 3]); og.strokeStyle = '#ffc440'; og.beginPath(); og.moveTo(xt, 0); og.lineTo(xt, H); og.stroke();
    og.setLineDash([]); og.strokeStyle = '#39d98a'; og.lineWidth = 2;
    og.beginPath(); og.moveTo(xd, 0); og.lineTo(xd, 6); og.moveTo(xd, H - 6); og.lineTo(xd, H); og.stroke();
    og.lineWidth = 1;
  }

  // ---- the head ---------------------------------------------------------------------------
  function say(text, bad) {
    flash = { text, bad: !!bad };
    clearTimeout(flashT);
    flashT = setTimeout(() => { flash = null; state(); }, 3000);
    state();
  }
  function state() {
    if (!el) return;
    const w = wf(), st = w ? w.state() : null, s = el.querySelector('.cp-state');
    let text, bad = false;
    if (flash) ({ text, bad } = flash);
    else if (wError) { text = `DeepCW: ${wError}`; bad = true; }
    else if (!wReady) text = 'loading DeepCW…';
    else if (!st || !st.live) { text = 'no waterfall'; bad = true; }
    else if (!st.f) text = 'click in the waterfall to tune';
    else if (!st.on) { text = `${fmtKhz(st.f / 1000, 2)} kHz — the speaker is off`; bad = true; }
    else {
      const f = st.f + (toneBin - TONE_BIN) * BIN_HZ;
      text = `${st.band} · ${fmtKhz(f / 1000, 2)} kHz` + (Number.isFinite(snrNow) && snrNow > 0 ? ` · ${Math.round(snrNow)} dB` : '') +
        (cfg().sound ? '' : ' · silent');
    }
    if (s.textContent !== text) s.textContent = text;
    s.classList.toggle('bad', bad);
    const a = el.querySelector('.cp-auto');
    a.classList.toggle('on', toneBin === TONE_BIN && snrNow >= 10);
  }

  // ---- where it stands ---------------------------------------------------------------------
  function clampBox() {
    const vw = innerWidth, vh = innerHeight;
    mem.w = Math.max(MIN_W, Math.min(vw - 8, Math.round(mem.w || DEF_W)));
    mem.h = Math.max(MIN_H, Math.min(vh - 8, Math.round(mem.h || DEF_H)));
    if (typeof mem.x !== 'number' || typeof mem.y !== 'number') {
      const box = document.querySelector('#wf-box'), r = box ? box.getBoundingClientRect() : null;
      mem.x = r ? r.right - mem.w - 8 : vw - mem.w - 16;
      mem.y = r ? Math.max(60, r.top + 8) : 80;
    }
    mem.x = Math.max(0, Math.min(vw - mem.w, mem.x));
    mem.y = Math.max(0, Math.min(vh - mem.h, mem.y));
  }
  function place() {
    clampBox();
    el.style.left = `${mem.x}px`; el.style.top = `${mem.y}px`;
    el.style.width = `${mem.w}px`; el.style.height = `${mem.h}px`;
  }
  // at the waterfall's right half (Dan, 2026-12-04: every palette, as JS8); the
  // frequency heard goes to the left half where the view can move — the
  // view's width stays (only FT8, JS8, WSPR and JTTY zoom to their window)
  function toRight() {
    const w = wf(), r = w && w.rightHalf ? w.rightHalf() : null;
    if (w && w.leftHalf) w.leftHalf();
    if (!r || !el) return;
    // its own small size, its left edge on the waterfall's half — not
    // stretched over that half (Dan, 2026-12-04: the palette stays minimal)
    Object.assign(mem, { x: r.x, y: r.y, w: DEF_W, h: DEF_H });
    place();
    save();
  }
  function mountDrag(head) {
    let d = null;
    head.addEventListener('pointerdown', (e) => {
      if (e.target.closest('button')) return;
      d = { dx: e.clientX - el.offsetLeft, dy: e.clientY - el.offsetTop };
      try { head.setPointerCapture(e.pointerId); } catch (err) { /* not a live pointer */ }
      e.preventDefault();
    });
    head.addEventListener('pointermove', (e) => {
      if (!d) return;
      mem.x = e.clientX - d.dx; mem.y = e.clientY - d.dy;
      clampBox();
      el.style.left = `${mem.x}px`; el.style.top = `${mem.y}px`;
    });
    const end = () => { if (d) { d = null; save(); } };
    head.addEventListener('pointerup', end);
    head.addEventListener('pointercancel', end);
  }

  // ---- build -------------------------------------------------------------------------------
  function build() {
    el = document.createElement('div');
    el.className = 'rtty-pal cw-pal';
    el.hidden = true;
    el.innerHTML = `
      <div class="rp-head">
        <span class="rp-title">CW</span><span class="cp-sub" title="e04's DeepCW (deepcw.cc) narrow network, in this browser">DeepCW</span>
        <button type="button" class="rp-pill cp-auto" title="AUTOTUNE: move the frequency heard so the keyed signal sits on the 600 Hz tone (once by itself after each tuning, if ⚙ says so)">AUTOTUNE</button>
        <button type="button" class="rp-pill cp-clear" title="clear the text">CLEAR</button>
        <span class="rp-state cp-state"></span>
        <button type="button" class="rp-gear" title="the palette's settings (kept in this browser)" aria-label="settings">⚙</button>
        <button type="button" class="rp-close" title="close (the audio stays as it is)" aria-label="close">×</button>
      </div>
      <div class="rp-set" hidden>
        <label>Passband <select data-p="bandwidth">${[250, 300, 400, 500, 700, 1000].map((v) => `<option value="${v}">${v} Hz</option>`).join('')}</select></label>
        <label title="put a keyed signal on the tone once after each tuning"><input type="checkbox" data-p="autotune"> autotune</label>
        <label title="hear the audio while it decodes"><input type="checkbox" data-p="sound"> sound</label>
        <label title="a click on a CW spot (the DX cluster's speaker, a call over the waterfall) opens this palette"><input type="checkbox" data-p="open_on_spot"> opens on a CW spot</label>
        <button type="button" class="rp-pill rp-def" title="forget this browser's choices">defaults</button>
      </div>
      <div class="cw-strip" title="the audio around the 600 Hz tone (yellow), the bin decoded marked green; click to put a signal on the tone">
        <canvas width="${NB * 4}" height="56"></canvas><canvas class="cw-ov"></canvas></div>
      <div class="cw-rx" aria-live="polite"><span class="cw-body"></span><span class="cw-tail" title="not decided yet: the next window may read it differently"></span></div>`;
    document.querySelector('#tab-waterfall').appendChild(el);
    cv = el.querySelector('.cw-strip canvas');
    g = cv.getContext('2d');
    g.fillStyle = '#01030d'; g.fillRect(0, 0, cv.width, cv.height);
    fr = DeepCwNet.frames(LO_BIN, HI_BIN);

    mountDrag(el.querySelector('.rp-head'));
    el.querySelector('.rp-close').addEventListener('click', () => setOpen(false));
    el.querySelector('.cp-auto').addEventListener('click', runAutotune);
    el.querySelector('.cp-clear').addEventListener('click', clearText);
    el.querySelector('.cw-strip').addEventListener('click', (e) => {
      const r = e.currentTarget.getBoundingClientRect();
      const hz = (LO_BIN + ((e.clientX - r.left) / r.width) * NB - 0.5) * BIN_HZ;
      retuneBy(Math.round(hz - TONE));
    });
    const set = el.querySelector('.rp-set');
    const fill = () => {
      const c = cfg();
      for (const i of set.querySelectorAll('[data-p]')) {
        if (i.type === 'checkbox') i.checked = !!c[i.dataset.p]; else i.value = String(c[i.dataset.p]);
      }
    };
    el.querySelector('.rp-gear').addEventListener('click', () => { set.hidden = !set.hidden; if (!set.hidden) fill(); });
    set.addEventListener('change', (e) => {
      const i = e.target.closest('[data-p]');
      if (!i) return;
      mem.prefs = { ...(mem.prefs || {}), [i.dataset.p]: i.type === 'checkbox' ? i.checked : Number(i.value) };
      save();
      const w = wf();
      if (w && i.dataset.p === 'bandwidth') w.paletteChanged(open);   // the audio's passband follows
      overlay();
    });
    set.querySelector('.rp-def').addEventListener('click', () => {
      delete mem.prefs; save(); fill(); const w = wf(); if (w) w.paletteChanged(open); overlay();
    });
    new ResizeObserver(() => {
      if (!open) return;
      mem.w = el.offsetWidth; mem.h = el.offsetHeight;
      overlay();
      save();
    }).observe(el);
    addEventListener('resize', () => { if (open) place(); });
  }
  function startWorker() {
    if (worker) return;
    try {
      worker = new Worker('cw/deepcw-worker.js');
      worker.onmessage = (ev) => result(ev.data || {});
      worker.onerror = (e) => { wError = e.message || 'the worker failed'; busy = false; state(); };
    } catch (e) {
      wError = 'no Web Worker here';
    }
  }

  // ---- open / close -----------------------------------------------------------------------
  function setOpen(v) {
    if (!!v === open) return;
    open = !!v;
    if (open && !el) build();
    el.hidden = !open;
    if (open) {
      startWorker();
      place();
      toRight();
      reset(0);
      autoDone = false;
      overlay();
      state();
      schedule();
      stateT = setInterval(state, 500);
    } else {
      clearTimeout(runT);
      clearInterval(stateT);
    }
    const w = wf();
    if (w) w.paletteChanged(open);                     // its passband, the audio on, the button
  }

  return {
    open: () => setOpen(true),
    close: () => setOpen(false),
    toggle: () => setOpen(!open),
    isOpen: () => open,
    onSpot: () => cfg().open_on_spot,
    bandwidth: () => cfg().bandwidth,
    sound: () => cfg().sound,
    samples, tuned,
    clear: () => { if (el) clearText(); },             // a new frequency: an empty window
  };
})();
