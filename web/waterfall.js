// waterfall.js — the Waterfall tab: one received band, live, as a waterfall
// the height of the page, a small frequency scale above it and, as an
// option, the spectrum's envelope above that. The calls the feed spotted
// stand upright in it where they were heard (frequency, and the row of the
// spot's time).
//
// The rows come over a WebSocket (/ws/waterfall, see src/headless/waterfall.h):
// the skimmer computes the band only while someone watches it and sends each
// viewer just its window, a byte a pixel at the rows a second it asks for;
// every row is acknowledged, so a slow link gets fewer rows, not a queue. The
// socket is open only while this tab is shown in a visible window.
// Per-viewer settings are kept in localStorage. The RTTY palette
// (rtty-palette.js) decodes the audio heard; RTTY in the bar opens it. The
// FT8 palette (ft8-palette.js) shows what the skimmer decodes on an FT8/FT4
// dial; FT8 in the bar opens it, and the view narrows to the dial's window.
'use strict';

const Wf = (() => {
  const SPANS = [0, 48000, 24000, 16000, 12000, 6000, 3000, 1500];   // 0 = the whole band
  // the DX cluster's speaker listens with the view this wide
  // around the spot (Dan, 2026-12-04)
  const LISTEN_SPAN = 16000;
  const RATES = [1, 2, 5, 10, 20];
  const DEF = { band: '', span: 0, centre: 0, rate: 5, range: 50, floor: 0, spec: true, calls: true, abw: 250,
                phaseLine: 'gain', fast: false, amode: 'cw', wbw: 2400, pitch: 600 };
  const BWS = [50, 100, 150, 200, 250, 300, 400, 500];
  // the audio's modes and passbands (Dan, 2026-12-02): CW at the pitch, SSB
  // (auto = LSB under 10 MHz, USB over it — the tuned frequency is the
  // dial), and stereo I/Q around the tuned frequency (iqplayer.js)
  const AOPTS = [...BWS.map((b) => ['cw', b, `CW ${b} Hz`]),
    ['ssb', 2400, 'SSB 2.4 kHz'], ['ssb', 2700, 'SSB 2.7 kHz'], ['usb', 2400, 'USB 2.4 kHz'], ['lsb', 2400, 'LSB 2.4 kHz'],
    ['iq', 3000, 'I/Q 3 kHz (stereo)'], ['iq', 6000, 'I/Q 6 kHz (stereo)']];
  const PITCHES = [400, 450, 500, 550, 600, 650, 700, 750, 800, 900, 1000];
  const store = (() => { try { return JSON.parse(localStorage.getItem('skwf') || '{}'); } catch (e) { return {}; } })();
  if (!store.v || store.v < 2) { store.spec = true; store.v = 2; }        // v2: the spectrum on by default
  if (store.v < 3) { store.fast = false; store.v = 3; }      // v3: the fast top off by default (Dan, 2026-11-30)
  const opt = { ...DEF, ...store };
  const save = () => { try { localStorage.setItem('skwf', JSON.stringify(opt)); } catch (e) { /* private */ } };
  const $ = (s) => document.querySelector(s);
  // the RTTY palette (rtty-palette.js): while it is open the audio has its
  // passband, it gets every packet, and the markers stand on the scale
  const pal = () => typeof RttyPal !== 'undefined' && RttyPal.isOpen();
  // the CW palette (cw-palette.js, DeepCW in the browser) the same way, its
  // own passband and every packet; one audio palette at a time (apal)
  const cwp = () => typeof CwPal !== 'undefined' && CwPal.isOpen();
  const apal = () => (pal() ? RttyPal : cwp() ? CwPal : null);
  function openAudioPal(P) {
    const other = P === RttyPal ? (typeof CwPal !== 'undefined' ? CwPal : null) : (typeof RttyPal !== 'undefined' ? RttyPal : null);
    if (other && other.isOpen()) other.close();
    P.open();
  }
  const ft8 = () => typeof Ft8Pal !== 'undefined' && Ft8Pal.isOpen();
  // the digital palette open over the picture (FT8, JS8 or WSPR, one at a
  // time): it draws its period lines and stamps the senders
  const DPALS = () => [typeof Ft8Pal !== 'undefined' ? Ft8Pal : null, typeof Js8Pal !== 'undefined' ? Js8Pal : null,
    typeof WsprPal !== 'undefined' ? WsprPal : null, typeof JttyPal !== 'undefined' ? JttyPal : null].filter(Boolean);
  const dpal = () => DPALS().find((p) => p.isOpen()) || null;
  const abw = () => (apal() ? apal().bandwidth() : (opt.amode || 'cw') === 'cw' ? opt.abw : opt.wbw);
  // what the demodulator runs: a palette always hears CW at 600 Hz (its
  // markers and its tone search stand there)
  const amode = () => {
    if (apal()) return 'cw';
    const m = opt.amode || 'cw';
    return m === 'ssb' ? (au.f && au.f < 10e6 ? 'lsb' : 'usb') : m;
  };
  const pitch = () => (apal() ? 600 : opt.pitch || 600);
  // the passband in Hz: CW and I/Q around the tuned frequency, SSB from
  // 300 Hz off the dial
  const passLH = () => {
    const m = amode(), w = abw();
    return m === 'usb' ? [au.f + 300, au.f + 300 + w] : m === 'lsb' ? [au.f - 300 - w, au.f - 300] : [au.f - w / 2, au.f + w / 2];
  };
  const aoptVal = () => `${apal() ? 'cw' : opt.amode || 'cw'}:${abw()}`;

  let ws = null, active = false, retry = 0, hello = null, band = -1, shownBand = '', leaveT = 0, away = false;
  // cv/g: the picture, a row a pixel (offscreen); vis/vg: what the page
  // shows of it (compose(): the fast top, or the picture as it is)
  let W = 0, H = 0, cv, g, vis, vg, sc, sg, sp, spg, rowCv, rowG;
  let view = { lo: 0, hi: 0 };                        // what the canvas shows now
  let floorB = null, envelope = null, rowTimes = [];
  let spots = [], spotsAt = 0, callHits = [];
  let bytes = 0, bytesAt = Date.now(), sendT = 0;
  // the latency (Dan, 2026-12-02): a ping over the socket every 2 s, its
  // round trip smoothed — beside the kB/s, with the sound's buffer while
  // listening
  const lat = { seq: 0, sent: new Map(), rtt: null };

  // ---- colours: dark → blue → cyan → yellow → red → white ----------------------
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

  // ---- the window ----------------------------------------------------------------
  function bandInfo() { return hello && band >= 0 ? hello.bands[band] : null; }
  // The monitor of a phased band (Σ | A | B beside Φ): what THIS waterfall
  // shows and plays — the combination as it is decoded, or one antenna
  // alone. Never what is decoded: IonoSpotter sends this viewer the other
  // stream (src= on the socket). mon: the choice; monHeld: the A or B key
  // held down (back at its release); monNow: what the rows coming are of.
  let mon = 's', monHeld = '', monNow = 's';
  // each band its IQ rate (the board's two IPs may run two); an older server: one
  function rateOf(b) { return (b && b.rate) || hello.rate; }
  function wanted() {
    const b = bandInfo();
    if (!b) return { lo: 0, hi: 0 };
    const half = rateOf(b) / 2;
    if (!opt.span || opt.span >= rateOf(b)) return { lo: b.centre_hz - half, hi: b.centre_hz + half };
    let c = opt.centre || b.centre_hz;
    c = Math.min(b.centre_hz + half - opt.span / 2, Math.max(b.centre_hz - half + opt.span / 2, c));
    opt.centre = c;
    return { lo: c - opt.span / 2, hi: c + opt.span / 2 };
  }
  const xOf = (hz) => ((hz - view.lo) / (view.hi - view.lo)) * W;

  // ---- the fast top (Quisk's waterfall_scroll_mode) ------------------------------
  // The newest row is drawn K pixels tall, the next K−1 … the (K−1)th 2, and
  // every older one a pixel: a new signal shows at once and slows to the
  // normal speed going down. Quisk's K is 8 (35 px); here the ramp is about
  // as deep as the spectrum above it (Dan, 2026-11-28) — K = 14, 104 px.
  // Only the view changes: the picture (cv) stays a row a pixel, so the
  // palettes' lines and stamps, the history and a zoom work on it as before.
  // Off by default (Dan, 2026-11-30); "fast top" in the bar turns it on (per
  // viewer). While it is on the skimmer sends M rows for each row of the
  // picture (M = 20 rows/s over the speed, 4 at most — fineM()): the ramp
  // draws those (the newest about 3.5 px tall, not 14 — no coarse blocks),
  // and the picture below takes their mean power, a row as before. Off, the
  // link carries the speed's rows only.
  const SPEC_H = 110;                                   // the spectrum's height
  const rampOf = (k) => ((k + 2) * (k - 1)) / 2;         // K + … + 2
  const FAST_K = (() => { let k = 2; while (Math.abs(rampOf(k + 1) - SPEC_H) < Math.abs(rampOf(k) - SPEC_H)) k++; return k; })();
  const FAST_T = rampOf(FAST_K);
  // the picture's rows the view leaves out at the bottom (the ramp shows K−1 rows in FAST_T px)
  const rowsLost = () => (opt.fast ? FAST_T - (FAST_K - 1) : 0);
  const fineM = () => (opt.fast ? Math.max(1, Math.min(4, Math.floor(20 / (opt.rate || 5)))) : 1);
  const askRate = () => (opt.rate || 5) * fineM();       // rows/s asked of IonoSpotter
  // the fine rows (the newest first, a row a pixel) and the M−1 at most
  // still waiting to become a row of the picture
  const fine = { cv: null, g: null, n: 0, M: 1, acc: null, k: 0, lo: 0, hi: 0, w: 0, t: 0 };
  function fineReset() { fine.n = 0; fine.k = 0; fine.acc = null; }
  let composeQ = 0;
  function show() { if (!composeQ && vg) composeQ = requestAnimationFrame(compose); }
  function compose() {
    composeQ = 0;
    if (!W || !H) return;
    vg.imageSmoothingEnabled = false;
    if (!opt.fast || H <= FAST_T) { vg.drawImage(cv, 0, 0); return; }
    const M = fine.M, FN = (FAST_K - 1) * M;
    let y = 0, r = 0;
    if (M > 1 && fine.n >= FN && fine.cv && fine.cv.width === W) {
      // fine row j (age j/(M·rate)): the ramp's height for that time — the
      // same ramp, K px a row at the top down to 1, in M times finer steps
      let yf = 0;
      for (let j = 0; j < FN; j++) {
        const h = (FAST_K - (j + 0.5) / M) / M, y0 = Math.round(yf), y1 = Math.round(yf + h);
        if (y1 > y0) vg.drawImage(fine.cv, 0, j, W, 1, 0, y0, W, y1 - y0);
        yf += h;
      }
      y = Math.round(yf);
      r = FAST_K - 1;
    } else {
      for (let k = FAST_K; k > 1; k--, r++) { vg.drawImage(cv, 0, r, W, 1, 0, y, W, k); y += k; }
    }
    vg.drawImage(cv, 0, r, W, H - y, 0, y, W, H - y);
  }
  const hzOf = (x) => view.lo + (x / W) * (view.hi - view.lo);

  // hist: ask for the picture so far, drawn anew at this window and width
  function send(hist) {
    if (!ws || ws.readyState !== 1 || band < 0) return;
    if (mini()) {                                      // away, listening: the pill's cut-out only
      const m = miniWin();
      miniAsked = true;
      ws.send(`band=${band}&src=${monWant()}&lo=${m.lo.toFixed(1)}&hi=${m.hi.toFixed(1)}&w=${m.w}&rate=${opt.rate}`);
      return;
    }
    const v = wanted();
    ws.send(`band=${band}&src=${monWant()}&lo=${v.lo.toFixed(1)}&hi=${v.hi.toFixed(1)}&w=${W}&rate=${askRate()}${hist ? `&hist=${H}` : ''}`);
  }
  // A new window: while the wheel or the drag goes on, the picture is moved
  // along (a preview); 200 ms after the last change the skimmer sends the
  // picture so far again, at full resolution for the new window — the
  // stretched preview is replaced by a sharp one. A new band starts clean.
  function reframe(clear) {
    const v = wanted();
    if (clear || !view.hi) {
      g.fillStyle = '#00000c'; g.fillRect(0, 0, W, H);
      rowTimes = []; envelope = null;
      for (const p of DPALS()) p.restamp();
    } else if (v.lo !== view.lo || v.hi !== view.hi) {
      const tmp = document.createElement('canvas'); tmp.width = W; tmp.height = H;
      tmp.getContext('2d').drawImage(cv, 0, 0);
      g.fillStyle = '#00000c'; g.fillRect(0, 0, W, H);
      const span = v.hi - v.lo, dx = ((view.lo - v.lo) / span) * W, dw = ((view.hi - view.lo) / span) * W;
      g.drawImage(tmp, dx, 0, dw, H);
    }
    show();
    view = v;
    drawScale();
    drawTop();
    spanUi();
    clearTimeout(sendT);
    sendT = setTimeout(() => send(true), 200);
    save();
  }

  // ---- WSPR --------------------------------------------------------------------------
  // While the skimmer decodes WSPR ([wspr], status.json "wspr"), each WSPR
  // frequency of the band shown is marked: the passband wsprd decodes
  // (dial + 1500 ± 150 Hz) dark red over the waterfall and the spectrum, and
  // "WSPR RX" where the calls stand (WSPR spots are not in the feed).
  function wsprHere() {
    const b = bandInfo(), w = typeof status !== 'undefined' && status && status.wspr;
    if (!b || !w || !w.on || !w.decoder || !w.dials) return [];
    return w.dials.filter((d) => d.band === b.name && d.lo_hz && d.hi_hz);
  }
  // [ft8] the same way, violet: each FT8/FT4 dial's window on the receiver
  // shown (status.json "ft8": dial + lo … hi Hz), "FT8 RX" / "FT4 RX"
  function ft8Here() {
    const f = typeof status !== 'undefined' && status && status.ft8;
    if (band < 0 || !f || !f.on || !f.decoder || !f.dials) return [];
    return f.dials.filter((d) => d.rx === band && d.lo_hz && d.hi_hz);
  }
  // [js8] gold: each JS8 dial's window (status.json "js8"), "JS8 RX"
  function js8Here() {
    const j = typeof status !== 'undefined' && status && status.js8;
    if (band < 0 || !j || !j.on || !j.decoder || !j.dials) return [];
    return j.dials.filter((d) => d.rx === band && d.lo_hz && d.hi_hz);
  }
  // JTTY teal: each dial's calling window (status.json "jtty"), "JTTY RX"
  function jttyHere() {
    const j = typeof status !== 'undefined' && status && status.jtty;
    if (band < 0 || !j || !j.on || !j.decoder || !j.dials) return [];
    return j.dials.filter((d) => d.rx === band).map((d) => ({ ...d, lo_hz: d.dial_hz + 1200, hi_hz: d.dial_hz + 1800 }));
  }
  const PASS = { jtty: { fill: 'rgba(20,140,120,.26)', text: '#7fe0d0', foot: '#1f9c88' }, wspr: { fill: 'rgba(120,10,10,.45)', text: '#e05a5a', foot: '#8a1414' },
                 ft8: { fill: 'rgba(90,40,150,.26)', text: '#c59bff', foot: '#6b3fb0' },
                 js8: { fill: 'rgba(160,130,20,.26)', text: '#f2d46b', foot: '#a88a12' } };
  function passes() {
    const p = dpal(), d = p && p.dial();
    const idle = d && d.off && d.rx === band
      ? [{ ...d, kind: d.mode === 'WSPR' ? 'wspr' : d.mode === 'JS8' ? 'js8' : d.mode === 'JTTY' ? 'jtty' : 'ft8', label: `${d.mode} · not decoded` }] : [];
    return [...wsprHere().map((d) => ({ ...d, kind: 'wspr', label: 'WSPR RX' })),
            ...ft8Here().map((d) => ({ ...d, kind: 'ft8', label: `${d.mode} RX` })),
            ...js8Here().map((d) => ({ ...d, kind: 'js8', label: 'JS8 RX' })),
            ...jttyHere().map((d) => ({ ...d, kind: 'jtty', label: 'JTTY RX' })), ...idle];
  }
  // A mode's dials on the bands received that the skimmer does not decode
  // now (the matrix has the mode off there, or it is off altogether): its
  // palette opens on them all the same — the view on the dial's window,
  // "not decoded" said (Dan, 2026-11-30: every palette, decoding on or
  // off). The dials as Settings knows them (app.js), inside 45 % of the
  // receiver's rate around its centre, as the decoders take them.
  function idleDials(kind, decoded) {
    if (!hello || typeof FT8_DIALS === 'undefined') return [];
    const list = kind === 'jtty' ? JTTY_DIALS.map(([, hz]) => ['JTTY', hz]) : kind === 'js8' ? JS8_DIALS.map(([, hz]) => ['JS8', hz])
      : kind === 'wspr' ? WSPR_DIALS.map(([, hz]) => ['WSPR', hz]) : FT8_DIALS.map(([, m, hz]) => [m, hz]);
    const lo = kind === 'wspr' ? 1350 : 200, hi = kind === 'wspr' ? 1650 : kind === 'jtty' ? 2800 : 3500;
    const out = [];
    hello.bands.forEach((b, rx) => {
      const edge = 0.45 * (b.rate || hello.rate);
      for (const [mode, dial] of list) {
        if (dial + lo < b.centre_hz - edge || dial + hi > b.centre_hz + edge) continue;
        if (decoded.some((d) => d.dial_hz === dial && d.mode === mode)) continue;
        out.push({ rx, band: b.name, mode, dial_hz: dial, lo_hz: dial + lo, hi_hz: dial + hi, off: true });
      }
    });
    return out;
  }
  function placeWspr() {
    const box = $('#wf-wspr');
    if (!box) return;
    const list = view.hi ? passes() : [], w = vis.clientWidth, span = view.hi - view.lo;
    while (box.children.length > list.length) box.lastChild.remove();
    while (box.children.length < list.length) box.appendChild(document.createElement('div'));
    list.forEach((d, i) => {
      const el = box.children[i];
      const x0 = ((d.lo_hz - view.lo) / span) * w, x1 = ((d.hi_hz - view.lo) / span) * w;
      el.hidden = x1 < 0 || x0 > w;
      el.className = d.kind;
      el.style.left = `${x0}px`; el.style.width = `${Math.max(2, x1 - x0)}px`;
    });
  }
  // over the strip: the passband and its label, upright like a call
  function drawWspr(w, h) {
    const list = passes();
    if (!list.length) return;
    const span = view.hi - view.lo;
    spg.font = '700 10px RC, sans-serif'; spg.textAlign = 'right'; spg.textBaseline = 'middle';
    for (const d of list) {
      const x0 = ((d.lo_hz - view.lo) / span) * w, x1 = ((d.hi_hz - view.lo) / span) * w;
      if (x1 < 0 || x0 > w) continue;
      spg.fillStyle = PASS[d.kind].fill;
      spg.fillRect(x0, 0, Math.max(2, x1 - x0), h);
      spg.fillStyle = PASS[d.kind].text;
      spg.save();
      spg.translate(Math.round((x0 + x1) / 2) + 0.5, 4);
      spg.rotate(-Math.PI / 2);
      spg.fillText(d.label, 0, 0);
      spg.restore();
    }
    spg.textAlign = 'start'; spg.textBaseline = 'alphabetic';
  }

  // ---- the scale and the spectrum --------------------------------------------------
  function drawScale() {
    const dpr = devicePixelRatio || 1, w = sc.clientWidth;
    sc.width = w * dpr; sc.height = 22 * dpr;
    sg.setTransform(dpr, 0, 0, dpr, 0, 0);
    sg.fillStyle = '#0a111a'; sg.fillRect(0, 0, w, 22);
    if (!view.hi) return;
    const span = view.hi - view.lo, px = w / span;
    const step = [50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000].find((s) => s * px >= 70) || 20000;
    sg.strokeStyle = '#4d5f76'; sg.fillStyle = '#9fb0c4'; sg.font = '11px RC, sans-serif'; sg.textAlign = 'center';
    for (let f = Math.ceil(view.lo / step) * step; f <= view.hi; f += step) {
      const x = (f - view.lo) * px;
      sg.beginPath(); sg.moveTo(x + 0.5, 15); sg.lineTo(x + 0.5, 22); sg.stroke();
      sg.fillText(fmtKhz(f / 1000, step < 100 ? 2 : step < 1000 ? 1 : 0), x, 12);   // a narrow view (WSPR): 10 Hz
    }
    for (let f = Math.ceil(view.lo / (step / 5)) * (step / 5); f <= view.hi; f += step / 5) {
      const x = (f - view.lo) * px;
      sg.beginPath(); sg.moveTo(x + 0.5, 19); sg.lineTo(x + 0.5, 22); sg.stroke();
    }
    // the audio's passband: a trapezoid, its base the passband, on the scale
    if (au.f) {
      const [plo, phi] = passLH(), x0 = (plo - view.lo) * px, x1 = (phi - view.lo) * px;
      const inset = Math.min((x1 - x0) / 4, 6);
      sg.beginPath(); sg.moveTo(x0, 22); sg.lineTo(x0 + inset, 3); sg.lineTo(x1 - inset, 3); sg.lineTo(x1, 22); sg.closePath();
      sg.fillStyle = au.on ? 'rgba(255,196,64,.35)' : 'rgba(160,170,185,.25)'; sg.fill();
      sg.strokeStyle = au.on ? '#ffc440' : '#8796a8'; sg.lineWidth = 1; sg.stroke();
      // the palette's mark (green) and space (red), where its AFC has them
      if (pal()) {
        const m = RttyPal.markers();
        for (const [hz, c] of [[m.mark, m.reverse ? '#ff6b6b' : '#5ad18a'], [m.space, m.reverse ? '#5ad18a' : '#ff6b6b']]) {
          const x = Math.round((au.f + hz - view.lo) * px) + 0.5;
          sg.beginPath(); sg.moveTo(x, 3); sg.lineTo(x, 22); sg.strokeStyle = c; sg.lineWidth = 2; sg.stroke();
        }
        sg.lineWidth = 1;
      }
    }
    // WSPR's passbands dark red along the scale's foot, FT8/FT4's violet, JS8's gold
    for (const d of passes()) {
      sg.fillStyle = PASS[d.kind].foot;
      sg.fillRect((d.lo_hz - view.lo) * px, 19, Math.max(2, (d.hi_hz - d.lo_hz) * px), 3);
    }
    placePass();
    placeWspr();
  }
  // the passband over the waterfall too (an overlay, never in the picture)
  function placePass() {
    const el = $('#wf-pass');
    if (!el) return;
    el.hidden = !au.f || !view.hi;
    if (el.hidden) return;
    const w = vis.clientWidth, span = view.hi - view.lo;
    const [plo, phi] = passLH(), x0 = ((plo - view.lo) / span) * w, x1 = ((phi - view.lo) / span) * w;
    el.style.left = `${x0}px`; el.style.width = `${Math.max(1, x1 - x0)}px`;
    el.classList.toggle('on', au.on);
  }

  // ---- the audio --------------------------------------------------------------------
  // A click in the waterfall tunes the skimmer's demodulator there; its audio
  // (µ-law, 8 kHz, ~8 kB/s, a packet each 20 ms with the timestamp of its
  // first sample) goes through WebRTC's NetEq (neteq/player.js): a jitter
  // buffer that keeps as little delay as the link allows, stretches or
  // shortens the sound by a pitch period where the clocks drift, and
  // conceals what came too late. The palettes get the samples as they came.
  // The speaker mutes: the skimmer stops.
  const au = { f: 0, on: false, ctx: null, player: null };
  // the audio context (made in a click: a browser starts audio only from
  // one) at 8 kHz where the browser allows it, and NetEq's player on it
  function audioCtx() {
    try {
      if (!au.ctx) {
        const AC = window.AudioContext || window.webkitAudioContext;
        try { au.ctx = new AC({ sampleRate: 8000 }); } catch (e) { au.ctx = new AC(); }
      }
      au.ctx.resume();
      if (!au.player && typeof NeteqPlayer !== 'undefined') au.player = NeteqPlayer.create(au.ctx, { maxDelayMs: 2000 });
    } catch (e) { /* no audio here */ }
  }
  let markT = 0;

  // ---- the S-meter ------------------------------------------------------------------
  // As an ICOM transceiver draws it: thin blocks along a scale S1 … S9, then
  // +20 … +60 dB in red. The level is the skimmer's: the passband's loudest
  // 10 ms of each audio packet, before the AGC, in dBFS (waterfall.h). dBm
  // = dBFS + SM_CAL: the Red Pitaya's ADC full scale (±1 V into 50 Ω) is
  // +10 dBm — an estimate, as a transceiver's meter is. S9 = −73 dBm, 6 dB
  // an S-unit; fast up, 12 dB/s down, the peak held a second.
  const SM_CAL = 10, SM_S0 = -127, SM_S9 = -73, SM_TOP = -13, SM_SPLIT = 0.56;
  const sm = { v: null, peak: null, peakT: 0, tipT: 0 };
  function smX(dbm, w) {
    const v = Math.max(SM_S0, Math.min(SM_TOP, dbm));
    return v <= SM_S9 ? ((v - SM_S0) / (SM_S9 - SM_S0)) * SM_SPLIT * w
      : (SM_SPLIT + ((v - SM_S9) / (SM_TOP - SM_S9)) * (1 - SM_SPLIT)) * w;
  }
  const smText = (dbm) => (dbm >= SM_S9 + 1 ? `S9+${Math.round(dbm - SM_S9)} dB` : `S${Math.max(0, Math.min(9, Math.round((dbm - SM_S0) / 6)))}`);
  function smDraw() {
    const c = $('#wf-smeter');
    if (!c) return;
    const dpr = devicePixelRatio || 1, w = c.clientWidth || 232, h = c.clientHeight || 34;
    if (c.width !== Math.round(w * dpr)) { c.width = Math.round(w * dpr); c.height = Math.round(h * dpr); }
    const x = c.getContext('2d');
    x.setTransform(dpr, 0, 0, dpr, 0, 0);
    x.fillStyle = '#05080c'; x.fillRect(0, 0, w, h);
    const L = 12, R = 22, bw = w - L - R;              // R: room for "+60dB"                  // the scale between its margins
    x.font = '700 10px RC, sans-serif'; x.textAlign = 'center'; x.textBaseline = 'alphabetic';
    x.fillStyle = '#e8eef6'; x.textAlign = 'left'; x.fillText('S', 1, 11); x.textAlign = 'center';
    for (const s of [1, 3, 5, 7, 9]) x.fillText(String(s), L + smX(SM_S0 + 6 * s, bw), 11);
    x.fillStyle = '#ff4a3d';
    for (const d of [20, 40, 60]) x.fillText(`+${d}`, L + smX(SM_S9 + d, bw), 11);
    x.textAlign = 'right'; x.font = '700 8px RC, sans-serif'; x.fillText('dB', w - 1, 11);
    // the scale's ticks: each S-unit, each 10 dB over S9
    x.fillStyle = '#7d8fa6';
    for (let s = 1; s <= 9; s++) x.fillRect(Math.round(L + smX(SM_S0 + 6 * s, bw)), 14, 1, s % 2 ? 3 : 2);
    x.fillStyle = '#a33';
    for (let d = 10; d <= 60; d += 10) x.fillRect(Math.round(L + smX(SM_S9 + d, bw)), 14, 1, d % 20 ? 2 : 3);
    // the blocks: 2 px wide, a pixel apart; lit to the level, the peak's one
    const lit = sm.v != null && au.on ? L + smX(sm.v, bw) : -1, pk = sm.peak != null && au.on ? L + smX(sm.peak, bw) : -1;
    const s9 = L + SM_SPLIT * bw;
    for (let px = L; px < L + bw - 1; px += 3) {
      const red = px >= s9, on = px < lit || (pk >= 0 && Math.abs(px - pk) < 1.5);
      x.fillStyle = on ? (red ? '#ff3b30' : '#f2f6fa') : (red ? '#3a1414' : '#1e2833');
      x.fillRect(px, 19, 2, 11);
    }
  }
  function smLevel(dbfs, n) {                        // n: the packet's samples (8 kHz)
    const dbm = dbfs + SM_CAL, now = Date.now();
    sm.v = sm.v == null || dbm > sm.v ? dbm : Math.max(dbm, sm.v - 12 * n / 8000);   // falls 12 dB a second
    if (sm.peak == null || dbm >= sm.peak || now - sm.peakT > 1000) { sm.peak = Math.max(dbm, sm.v); sm.peakT = now; }
    smDraw();
    if (now - sm.tipT > 700) {
      sm.tipT = now;
      const c = $('#wf-smeter');
      if (c) c.title = `${smText(sm.v)} · ${Math.round(sm.v)} dBm (${Math.round(sm.v - SM_CAL)} dBFS in the passband; dBm = dBFS + ${SM_CAL}, an estimate — the Red Pitaya's full scale)`;
    }
  }
  function smOff() {
    sm.v = null; sm.peak = null;
    smDraw();
    const c = $('#wf-smeter');
    if (c) c.title = 'S-meter: the level in the audio\'s passband while listening';
  }
  const ULAW = (() => {
    const t = new Float32Array(256);
    for (let i = 0; i < 256; i++) {
      const u = ~i & 0xff, m = ((u & 0x0f) << 3) + 0x84, v = (m << ((u & 0x70) >> 4)) - 0x84;
      t[i] = ((u & 0x80) ? -v : v) / 32768;
    }
    return t;
  })();
  function audioSend() {
    if (!ws || ws.readyState !== 1) return;
    ws.send(au.on && au.f ? `audio=1&af=${au.f.toFixed(1)}&bw=${abw()}&mode=${amode()}&pitch=${pitch()}` : 'audio=0');
  }
  // what NetEq does, for the speaker's tip: the delay it keeps and what it
  // had to do since the tuning (a share of the sound played)
  function neteqText() {
    const s = au.player && au.player.stats();
    if (!s || !s.output) return '';
    const pc = (x) => (100 * Math.max(0, x) / s.output).toFixed(1);
    return `\nNetEq (on the ${au.player.kind === 'worklet' ? 'audio' : "page's"} thread): ${Math.round(s.bufferMs)} ms buffered, `
      + `target ${s.targetMs} ms · sped up ${pc(s.accelerated)} %, slowed ${pc(s.preemptive)} %, concealed ${pc(s.expanded)} %`;
  }
  // the latency beside the kB/s: the round trip; listening, the sound's
  // delay = half of it + what NetEq holds
  function latText() {
    if (lat.rtt == null) return '';
    const s = au.on && (amode() === 'iq' ? au.iqp && au.iqp.stats() : au.player && au.player.stats());
    const audio = s && s.output ? ` · audio ${Math.round(lat.rtt / 2 + s.bufferMs)} ms` : '';
    return ` · ${Math.round(lat.rtt)} ms${audio}`;
  }
  function latTitle() {
    if (lat.rtt == null) return 'data from IonoSpotter to this page';
    const s = au.on && (amode() === 'iq' ? au.iqp && au.iqp.stats() : au.player && au.player.stats());
    return `data from IonoSpotter to this page, per second\n` +
      `${Math.round(lat.rtt)} ms: the round trip to IonoSpotter and back (a ping over the waterfall's socket, smoothed) — ` +
      `a row or a sound packet takes about half of it to get here` +
      (s && s.output ? `\naudio ${Math.round(lat.rtt / 2 + s.bufferMs)} ms: that half + ${Math.round(s.bufferMs)} ms ${amode() === "iq" ? "the I/Q player" : "NetEq"} holds ` +
        `(target ${s.targetMs} ms) — from the receiver's IQ to the speaker add the sound card's own buffer` : '');
  }
  function audioTitle() {
    $('#wf-audio').title = au.on ? `listening on ${fmtKhz(au.f / 1000, 2)} kHz — click to mute${neteqText()}`
      : (au.f ? 'muted — click to listen' : 'click in the waterfall to listen there');
  }
  function audioUi() {
    recUi();
    const b = $('#wf-audio');
    b.classList.toggle('on', au.on);
    rttyUi();                                      // the passband's list, its tip, the pitch
    audioTitle();
    const fi = $('#wf-freq');
    if (fi && document.activeElement !== fi) fi.value = au.f ? fmtKhz(au.f / 1000, 2) : '';
    if (fi) fi.classList.toggle('on', au.on);
    drawScale();
  }
  function audioTune(f) {
    // a new frequency (a click, a spot — not AUTOTUNE or AFC, which go
    // through retune): the CW/RTTY palette's window starts empty (Dan, 2026-12-05)
    if (apal() && (!au.f || Math.abs(f - au.f) > 50)) apal().clear();
    au.f = f;
    au.on = true;
    if (panelOpen) phaseFetch();                   // the phasor follows the tuning
    if (apal()) apal().tuned();
    audioCtx();
    if (au.player) au.player.reset();               // a new stream: NetEq starts afresh
    if (au.iqp) au.iqp.reset();
    audioSend();
    audioUi();
  }
  // Tuning the frequency heard without a click (the wheel over the spectrum):
  // the marker moves, a listening demodulator follows a moment later (one
  // retune for a burst of notches), a muted one stays muted.
  let tuneT = 0;
  function audioMove(f) {
    au.f = f;
    if (apal()) apal().tuned();
    if (au.on) { clearTimeout(tuneT); tuneT = setTimeout(audioSend, 60); }
    follow(f);
    audioUi();
  }
  // zoomed in, the view moves along when the frequency nears its edge
  function follow(f) {
    if (!opt.span || !view.hi) return;
    const m = (view.hi - view.lo) * 0.05;
    if (f < view.lo + m || f > view.hi - m) { opt.centre = f; reframe(false); }
  }
  // the palette moves the frequency heard (its click, AUTOTUNE)
  function retune(f) {
    const b = bandInfo();
    if (!b || !f) return;
    const half = rateOf(b) / 2;
    au.f = Math.max(b.centre_hz - half + 100, Math.min(b.centre_hz + half - 100, f));
    if (au.on) audioSend();
    if (mini()) { send(); awayUi(); }                  // the cut-out follows it
    follow(au.f);
    audioUi();
  }
  function state() {
    const b = bandInfo();
    return { band: b ? b.name : '', f: au.f, on: au.on, live: !!(ws && ws.readyState === 1 && hello) };
  }
  // opened: its passband, the audio on where it was tuned; closed: the
  // passband chosen here again
  function paletteChanged(open) {
    if (open && au.f && !au.on) audioTune(au.f);
    else if (au.on) audioSend();
    rttyUi();
    audioUi();
  }
  // ---- the FT8 palette's view -----------------------------------------------------
  // Opened: the view as it was is kept; a dial shown narrows it to the
  // dial's window on its receiver; closed: the view comes back.
  let ft8Prev = null;
  function ft8Opened() {
    ft8Prev = { band: opt.band, span: opt.span, centre: opt.centre };
  }
  // left: the dial's window in the left half of the waterfall, the right half
  // for the palette (JS8, WSPR — Dan, 2026-11-30); else the window fills it
  function ft8Focus(d, left) {
    if (!hello || !hello.bands[d.rx]) return;
    const w = d.hi_hz - d.lo_hz;
    const span = Math.round(w * (left ? 2.16 : 1.08));
    const centre = left ? d.lo_hz - w * 0.04 + span / 2 : (d.lo_hz + d.hi_hz) / 2;
    if (d.rx !== band) {
      audioOff(true);
      band = d.rx;
      opt.band = hello.bands[band].name;
      shownBand = opt.band;
      $('#wf-band').value = String(band);
      opt.span = span; opt.centre = centre;
      bar();
      reframe(true);
    } else {
      opt.span = span; opt.centre = centre;
      bar();
      reframe(false);
    }
  }
  function ft8Closed() {
    const p = ft8Prev;
    ft8Prev = null;
    if (!p || !hello) return;
    const i = hello.bands.findIndex((b) => b.name === p.band);
    opt.span = p.span; opt.centre = p.centre;
    if (i >= 0 && i !== band) {
      band = i; opt.band = p.band; shownBand = p.band;
      $('#wf-band').value = String(band);
      bar();
      reframe(true);
    } else {
      bar();
      reframe(false);
    }
  }
  // every palette's button is there whatever the band decodes (Dan,
  // 2026-11-30 — they followed the matrix before): RTTY decodes the audio in
  // the browser anyway; FT8, JS8 and WSPR open on a dial the skimmer does not
  // decode with the view on its window and "not decoded" said. An open
  // palette's button is lit (a click closes it).
  function ft8Ui() {
    for (const [id, P] of [['#wf-ft8', typeof Ft8Pal !== 'undefined' ? Ft8Pal : null],
                           ['#wf-js8', typeof Js8Pal !== 'undefined' ? Js8Pal : null],
                           ['#wf-wsprp', typeof WsprPal !== 'undefined' ? WsprPal : null],
                           ['#wf-jtty', typeof JttyPal !== 'undefined' ? JttyPal : null]]) {
      const b = $(id);
      if (!b) continue;
      b.hidden = !P;
      b.classList.toggle('on', !!P && P.isOpen());
    }
  }
  function ft8Stamp() { const p = dpal(); if (p && g) { p.stamp(g, rowTimes, xOf, W); show(); } }
  function rttyUi() {
    const b = $('#wf-rtty'), bw = $('#wf-bw');
    if (!b) return;
    b.classList.toggle('on', pal());
    if ($('#wf-cw')) $('#wf-cw').classList.toggle('on', cwp());
    // while it is open the list shows the palette's passband (one of its own if need be)
    const own = bw.querySelector('option[data-pal]');
    if (own) own.remove();
    if (apal() && !BWS.includes(abw())) bw.insertAdjacentHTML('beforeend', `<option data-pal value="cw:${abw()}">CW ${abw()} Hz</option>`);
    bw.value = aoptVal();
    bw.disabled = !!apal();
    bw.title = pal() ? `the RTTY palette's passband, ${abw()} Hz (its ⚙)` : cwp() ? `the CW palette's passband, ${abw()} Hz (its ⚙)`
      : amode() === 'usb' || amode() === 'lsb' ? `${amode().toUpperCase()}: the frequency heard is the dial, the passband ${abw() / 1000} kHz from 300 Hz ${amode() === 'usb' ? 'above' : 'below'} it${(opt.amode || 'cw') === 'ssb' ? ' (SSB: LSB under 10 MHz, USB over it)' : ''}`
      : amode() === 'iq' ? `stereo I/Q: the ${abw() / 1000} kHz around the frequency heard as I (left) and Q (right), 8 kHz int16 — for a program behind a virtual sound card; no NetEq, one jitter buffer for both channels`
      : "the audio's passband";
    const pt = $('#wf-pitch');
    if (pt) {
      pt.hidden = amode() !== 'cw';
      pt.disabled = !!apal();
      pt.value = String(pitch());
      pt.title = apal() ? 'the palette hears CW at 600 Hz' : 'CW pitch: the tone a carrier is heard at';
    }
  }
  function audioOff(forget) {
    recStop();                                     // the recording ends with the audio
    if (au.on) { au.on = false; audioSend(); }
    if (au.player) au.player.reset();               // nothing left to play
    if (au.iqp) au.iqp.reset();
    smOff();
    if (forget) au.f = 0;
    audioUi();
    if (away) { awayUi(); clearTimeout(leaveT); leaveT = setTimeout(close, 30000); }   // muted away: stop as away does
  }
  // ---- recording what is heard (Dan, 2026-12-04) ------------------------------------
  // REC beside the S-meter while listening: the packets as they come (8 kHz,
  // before NetEq — no stretching, no concealment) into a WAV this browser
  // saves: mono 16-bit, or I and Q in stereo in the I/Q mode. Each sample
  // lands where its timestamp says; a gap up to 2 s becomes silence, a longer
  // one (a retuning, a stall) is simply joined. It stops with the audio, the
  // band, a change between mono and I/Q, or after an hour, and saves then.
  const REC_RATE = 8000, REC_MAX_S = 3600;
  let rec = null;
  function recUi() {
    const b = $('#wf-rec');
    if (!b) return;
    b.disabled = !rec && !au.on;
    b.classList.toggle('on', !!rec);
    const s = rec ? Math.floor(rec.n / REC_RATE) : 0;
    $('#wf-rec-t').textContent = rec ? `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}` : 'REC';
    b.title = rec ? `recording ${rec.ch === 2 ? 'I/Q' : 'the audio'} since ${fmtKhz(rec.f / 1000, 2)} kHz — click to stop and save the WAV`
      : 'record what is heard to a WAV file (while listening; 8 kHz, as it arrives, before the jitter buffer)';
  }
  function recStart() {
    if (!au.on || !au.f) return;
    const b = bandInfo();
    rec = { ch: amode() === 'iq' ? 2 : 1, next: null, chunks: [], n: 0, f: au.f, band: b ? b.name : '',
      mode: amode(), t0: new Date() };
    recUi();
  }
  function recStop() {
    const r = rec;
    rec = null;
    recUi();
    if (!r || !r.n) return;
    const bytes = r.n * r.ch * 2, h = new DataView(new ArrayBuffer(44));
    const str = (o, t) => { for (let i = 0; i < t.length; i++) h.setUint8(o + i, t.charCodeAt(i)); };
    str(0, 'RIFF'); h.setUint32(4, 36 + bytes, true); str(8, 'WAVE'); str(12, 'fmt ');
    h.setUint32(16, 16, true); h.setUint16(20, 1, true); h.setUint16(22, r.ch, true);
    h.setUint32(24, REC_RATE, true); h.setUint32(28, REC_RATE * r.ch * 2, true);
    h.setUint16(32, r.ch * 2, true); h.setUint16(34, 16, true); str(36, 'data'); h.setUint32(40, bytes, true);
    const t = r.t0.toISOString().replace(/[-:]/g, '').slice(0, 15);
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([h, ...r.chunks], { type: 'audio/wav' }));
    a.download = `ionospotter-${t}Z-${r.band}-${(r.f / 1000).toFixed(2)}kHz-${r.mode}.wav`;
    document.body.appendChild(a); a.click(); a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 60000);
  }
  // one packet's samples (interleaved when ch = 2), from its 8 kHz timestamp
  function recPush(ch, ts, d) {
    if (!rec) return;
    if (rec.ch !== ch) { recStop(); return; }       // mono ↔ I/Q: that file ends
    let from = 0;
    if (rec.next !== null) {
      const gap = (ts - rec.next) | 0;
      if (gap > 0 && gap <= 2 * REC_RATE) {          // lost packets: silence in their place
        rec.chunks.push(new Int16Array(gap * ch)); rec.n += gap;
      } else if (gap < 0 && -gap < d.length / ch) from = -gap * ch;   // heard already: the rest only
      else if (gap < 0 && -gap <= 2 * REC_RATE) return;
    }
    const out = new Int16Array(d.length - from);
    for (let i = from; i < d.length; i++) out[i - from] = Math.max(-32768, Math.min(32767, Math.round(d[i] * 32768)));
    rec.chunks.push(out);
    rec.n += out.length / ch;
    rec.next = (ts + d.length / ch) >>> 0;
    if (rec.n >= REC_MAX_S * REC_RATE) recStop();
    else if (rec.n % REC_RATE < d.length / ch) recUi();   // the time, once a second
  }

  let titleT = 0;
  function onAudio(buf) {                          // waterfall.h: u8 4, band, u16 n, u32 seq, u32 ts, n µ-law, f32
    if (!au.on) return;
    const dv = new DataView(buf), n = dv.getUint16(2, true);
    if (dv.getUint8(1) !== band || !n) return;
    const ts = dv.getUint32(8, true);
    if (buf.byteLength >= 12 + n + 4) smLevel(dv.getFloat32(12 + n, true), n);   // the S-meter
    const u = new Uint8Array(buf, 12, n), d = new Float32Array(n);
    for (let i = 0; i < n; i++) d[i] = ULAW[u[i]];
    bytes += buf.byteLength;
    recPush(1, ts, d);
    if (pal()) {
      RttyPal.samples(d);
      const t = Date.now();                            // its markers follow the AFC
      if (t - markT > 400) { markT = t; drawScale(); }
    } else if (cwp()) CwPal.samples(d);
    if (au.iqp) au.iqp.reset();                     // back from I/Q: its buffer empty
    if (!au.player) return;
    au.player.mute(!!(apal() && !apal().sound()));  // muted, NetEq still runs: its buffer stays right
    au.player.push(ts, d);
    const t = Date.now();
    if (t - titleT > 1000) { titleT = t; audioTitle(); }
  }
  // stereo I/Q (version 5): int16 I, Q at 8 kHz — to iqplayer.js, NetEq quiet
  function onAudioIq(buf) {
    if (!au.on) return;
    const dv = new DataView(buf), n = dv.getUint16(2, true);
    if (dv.getUint8(1) !== band || !n) return;
    const ts = dv.getUint32(8, true);
    if (buf.byteLength >= 12 + 4 * n + 4) smLevel(dv.getFloat32(12 + 4 * n, true), n);
    const d = new Float32Array(2 * n);
    for (let i = 0; i < 2 * n; i++) d[i] = dv.getInt16(12 + 2 * i, true) / 32768;
    bytes += buf.byteLength;
    recPush(2, ts, d);
    if (!au.iqp && au.ctx && typeof IqPlayer !== 'undefined') au.iqp = IqPlayer.create(au.ctx);
    if (au.player) au.player.reset();
    if (au.iqp) au.iqp.push(ts, d);
    const t = Date.now();
    if (t - titleT > 1000) { titleT = t; audioTitle(); }
  }
  // The strip over the scale: the spectrum's envelope (an option) and the
  // calls spotted on the band while the picture below was drawn (at most
  // 15 minutes), small, upright at their frequency, hanging from the top edge
  // (each fades and goes when its last spot leaves the picture). Shown while
  // either is on.
  let lastFloor = -130;
  function topShown() { return opt.spec || opt.calls || !!(opt.phaseLine && phaseOf()); }

  // ---- phasing (docs/PHASING.md) -----------------------------------------------------
  // A phased band (both antennas): Φ in the bar is one number — what
  // combining gives over the better antenna, measured on the decoders' own
  // marks (green: it pays, grey: nothing either way, red: it costs) — and
  // opens the panel; Σ | A | B beside it is this viewer's monitor. The line
  // over the spectrum: per channel what phasing gives — the gain over the
  // better antenna where a station is, the interference taken off the
  // floor, or the deepest null the coherence allows (dB).
  let phaseData = null, panelOpen = false, ppT = 0;
  function phaseOf() {
    const b = bandInfo(), bs = typeof status !== 'undefined' && status && status.bands;
    if (!b || !bs) return null;
    const e = bs.find((x) => x.band === b.name);
    return e && e.phase ? e.phase : null;
  }
  const manager = () => !!document.getElementById('hdr-update');
  const MN = { auto: 'AUTO', mrc: 'MRC', mvdr: 'MVDR', fixed: 'FIXED', a: 'A', b: 'B' };
  const sgn = (x, d = 1) => (x == null ? '—' : `${x > 0 ? '+' : x < 0 ? '−' : ''}${Math.abs(x).toFixed(d)}`);
  const inCol = (k) => (typeof IN_COL !== 'undefined' ? IN_COL : ['#18b0c9', '#ffb21f'])[k];
  const antShort = (k) => antName(k) || `IN${k + 1}`;
  function monWant() {
    const ph = phaseOf();
    return ph && !ph.b_missing ? (monHeld || mon) : 's';
  }
  function monSend() {
    if (ws && ws.readyState === 1 && band >= 0) ws.send(`src=${monWant()}`);
    monUi();
  }
  function monUi() {
    const box = $('#wf-mon'), ph = phaseOf();
    if (!box) return;
    if (!ph) { mon = 's'; monHeld = ''; monNow = 's'; }
    const w = monWant();
    for (const b of box.children) {
      const k = b.dataset.src, i = k === 'b' ? 1 : 0;
      b.classList.toggle('on', k === w);
      b.disabled = !ph || !!ph.b_missing;
      if (k !== 's') b.style.setProperty('--c', inCol(i));
      b.title = k === 's'
        ? 'Σ — the band as it is decoded: both antennas combined (what the spots come from)'
        : `${k.toUpperCase()} — ${antAB(i)} alone: this waterfall's picture and sound only, the decoding stays on Σ. Hold the ${k.toUpperCase()} key for a quick listen.`;
    }
    const ant = $('#wf-phase-ant'), badge = $('#wf-mon-badge');
    const i = monNow === 'b' ? 1 : 0;
    ant.textContent = w === 's' ? '' : `${w.toUpperCase()} · ${antShort(w === 'b' ? 1 : 0)}`;
    ant.style.color = w === 's' ? '' : inCol(w === 'b' ? 1 : 0);
    ant.title = w === 's' ? '' : 'what this waterfall shows and plays — picture and sound only; the decoding hears Σ';
    if (badge) {
      badge.hidden = monNow === 's';
      badge.textContent = monNow === 's' ? '' : `${monNow.toUpperCase()} · ${antShort(i)} alone — this picture and sound only; decoded: Σ`;
      badge.style.borderColor = badge.style.color = monNow === 's' ? '' : inCol(i);
    }
  }
  // the measured gain, smoothed across the status polls (a second's median jumps)
  const phSm = { band: '', v: null, u: -1 };
  // the line that can show something now: no null steered, no interference line
  function noNull(ph) { return !!ph && (ph.mode === 'mrc' || (ph.mode === 'auto' && !(ph.corr > 0))); }
  function lineNow() {
    const l = opt.phaseLine;
    return l === 'drop' && noNull(phaseOf()) ? 'gain' : l;
  }
  function phaseUi() {
    const ctl = $('#wf-phase-ctl'), btn = $('#wf-phase'), ph = phaseOf();
    if (!ctl) return;
    ctl.hidden = !ph;
    monUi();
    if (!ph) { phaseData = null; if (panelOpen) panelUi(); return; }
    const bi = bandInfo(), name = bi ? bi.name : '';
    const one = ph.mode === 'a' || ph.mode === 'b' || ph.b_missing, wd = ph.watchdog;
    if (phSm.band !== name) { phSm.band = name; phSm.v = null; phSm.u = -1; }
    if (ph.updates !== phSm.u) {
      phSm.u = ph.updates;
      if (one) phSm.v = null;
      else if (ph.meas_db != null && ph.meas_n >= 3) phSm.v = phSm.v == null ? ph.meas_db : phSm.v + 0.3 * (ph.meas_db - phSm.v);
    }
    const v = phSm.v;
    let txt, cls;
    if (ph.b_missing) { txt = 'Φ —'; cls = 'off'; }
    else if (wd) { txt = `Φ → ${wd.ant === 'b' ? 'B' : 'A'}`; cls = 'warn'; }
    else if (one) { txt = `Φ ${MN[ph.mode] || ph.mode}`; cls = 'off'; }
    else if (v == null) { txt = `Φ ${MN[ph.mode] || ph.mode}`; cls = 'flat'; }
    else { txt = `Φ ${sgn(v)} dB`; cls = v >= 0.5 ? 'good' : v <= -0.5 ? 'bad' : 'flat'; }
    btn.innerHTML = esc(txt) + (ph.live ? '<span class="wf-try">try</span>' : '')
      + (ph.manual ? `<span class="wf-man">✎${ph.manual}</span>` : '');
    btn.className = `wf-auto wf-phase ${cls}${panelOpen ? ' open' : ''}`;
    const until = wd ? new Date(wd.until * 1000).toISOString().slice(11, 16) : '';
    const tip = [`phasing: ${name} from both antennas (${antIn(0)} + ${antIn(1)}), ${MN[ph.mode] || ph.mode}`
      + (ph.live ? ` — a try from this panel (the setting: ${MN[ph.preset] || ph.preset})` : '')];
    if (ph.b_missing) tip.push(`${antIn(1)} does not come — ${antAB(0)} alone`);
    else if (wd) tip.push(`the watchdog: phasing measured ${sgn(wd.gain_db)} dB against the better antenna over 10 min of stations — `
      + `${name} runs on ${antAB(wd.ant === 'b' ? 1 : 0)} alone until ${until} UTC, then phased again`);
    else if (!one && ph.meas_db != null && ph.meas_n) tip.push(`measured on ${ph.meas_n} station${ph.meas_n > 1 ? 's' : ''} now (their own keying): `
      + `${sgn(ph.meas_db)} dB over the better antenna — ${sgn(ph.meas_a_db)} over ${antIn(0)} alone, ${sgn(ph.meas_b_db)} over ${antIn(1)} alone`);
    else if (!one) tip.push('no station measured now (the CW stations a decoder holds)');
    if (!one && ph.ref_b != null) tip.push(`where no station is held, and for FT8 and the other digital modes, the band listens on `
      + (ph.ref_b >= 0.95 ? antIn(1) : ph.ref_b <= 0.05 ? antIn(0) : `${antIn(1)} in ${Math.round(ph.ref_b * 100)} % of it, ${antIn(0)} in the rest`)
      + ' — the antenna its stations are better on');
    if (!one && ph.corr > 0) tip.push(`a null is steered in ${Math.round(ph.corr * 100)} % of the band (a steady interferer both antennas hear)`);
    if (ph.manual) tip.push(`✎ ${ph.manual} channel${ph.manual > 1 ? 's' : ''} with a weight set by hand`);
    tip.push('click: the phasing panel');
    btn.title = tip.join('\n');
    const sel = $('#wf-phase-line'), dropOpt = sel.querySelector('option[value="drop"]');
    if (dropOpt) dropOpt.disabled = noNull(ph);
    sel.value = lineNow();
  }
  async function phaseFetch() {
    const b = bandInfo();
    if (!b || !(opt.phaseLine || panelOpen) || !phaseOf()) { phaseData = null; panelUi(); return; }
    try {
      const hz = panelOpen && au.f ? `&hz=${Math.round(au.f)}` : '';   // the tuned channel
      const r = await fetch(`api/phase?band=${encodeURIComponent(b.name)}${hz}`, { cache: 'no-store' });
      const j = await r.json();
      phaseData = j && j.phased && j.band === b.name ? j : null;
    } catch (e) { phaseData = null; }
    bar();
    drawTop();
    panelUi();
  }
  // ---- the phasing panel, a palette over the waterfall, in three layers: for
  // everyone the tuned station on A, on B and combined; for a manager a
  // try on this band; folded, the expert's fixed weight, memories and phasor
  const MODES = [['auto', 'Auto', 'the most signal from both antennas, and a null only where a steady interferer sits — the setting to leave on'],
                 ['mrc', 'MRC', 'always the most signal, never a null'],
                 ['mvdr', 'MVDR', 'nulls what both antennas hear alike, everywhere — costs signal where the noise is diffuse']];
  // the three bars: the tuned station's SNR (dB in 500 Hz, as the spots') on
  // antenna A, on antenna B and in the combination
  function barsUi(d) {
    const el = $('#pp-bars'), c = d && d.chan;
    const fk = (hz) => fmtKhz(hz / 1000, 2);
    if (!au.f) { el.innerHTML = '<span class="mut">Click a signal in the waterfall: these bars show it on each antenna and combined.</span>'; return; }
    if (!c) { el.innerHTML = `<span class="mut">${esc(fk(au.f))} kHz: outside this band's phased channels.</span>`; return; }
    let a = null, b = null, y = null, how = '';
    if (c.meas) {
      a = c.meas.a; b = c.meas.b; y = c.meas.y;
      how = 'measured on its own keying';
    } else if (c.steered && c.sig_a > 0 && c.sig_b > 0 && c.noise_a > 0 && c.noise_b > 0) {
      const k = d.enbw_hz > 0 ? 10 * Math.log10(d.enbw_hz / 500) : 0;
      a = 10 * Math.log10(c.sig_a / c.noise_a) + k;
      b = 10 * Math.log10(c.sig_b / c.noise_b) + k;
      y = Math.max(a, b) + (c.gain_db || 0);
      how = 'estimated — no keyed station is decoded here';
    }
    if (a == null) {
      el.innerHTML = `<span class="mut">${esc(fk(c.hz))} kHz: no station held here — the band listens on ${esc(antIn(c.ref_b ? 1 : 0))}. Tune onto a signal.</span>`;
      return;
    }
    const lo = -5, hi = Math.max(30, Math.ceil(Math.max(a, b, y) / 5) * 5 + 5);
    const pct = (v) => Math.max(1.5, Math.min(100, (v - lo) / (hi - lo) * 100)).toFixed(1);
    const g = y - Math.max(a, b), cls = g >= 0.5 ? 'good' : g <= -0.5 ? 'bad' : 'flat';
    const row = (lab, v, col) => `<div class="pp-bar"><span class="pp-bar-l" style="color:${col}">${esc(lab)}</span>`
      + `<span class="pp-bar-t"><span class="pp-bar-f" style="width:${pct(v)}%;background:${col}"></span></span>`
      + `<span class="pp-bar-v">${sgn(v)} dB</span></div>`;
    const better = a >= b ? 0 : 1;
    el.innerHTML = `<div class="pp-bars-h"><b>${esc(fk(c.hz))} kHz</b> <span class="mut">SNR in 500 Hz · ${esc(how)}${c.guard ? ' · held on one antenna: combining measured worse here' : ''}</span></div>`
      + row(`A · ${antShort(0)}`, a, inCol(0))
      + row(`B · ${antShort(1)}`, b, inCol(1))
      + row('Σ combined', y, '#ffd24a')
      + `<div class="pp-bars-g">combined: <b class="pp-g ${cls}">${sgn(g)} dB</b> over the better antenna here (${esc(antShort(better))})</div>`;
  }
  function panelUi() {
    const p = $('#wf-phase-panel'), ph = phaseOf();
    if (!p) return;
    p.hidden = !panelOpen || !ph;
    if (p.hidden) { const ed = $('#pp-edit'); if (ed) ed.checked = false; return; }
    const d = phaseData, may = manager(), mode = (d && d.mode) || ph.mode;
    const bi = bandInfo(), name = bi ? bi.name : 'this band';
    $('#pp-band').textContent = `· ${name}`;
    $('#pp-try').hidden = !ph.live;
    $('#pp-try').title = `a try: ${name} runs ${MN[mode] || mode} instead of ${MN[ph.preset] || ph.preset}, for decoding too — back 15 s after nobody watches ${name} here`;
    barsUi(d);
    // the band, in one line
    {
      const one = mode === 'a' || mode === 'b' || ph.b_missing, wd = ph.watchdog;
      const parts = [];
      if (ph.b_missing) parts.push(`${antIn(1)} does not come — ${antAB(0)} alone`);
      else if (wd) parts.push(`<b class="warn">watchdog</b>: phasing measured ${sgn(wd.gain_db)} dB against the better antenna — on ${esc(antAB(wd.ant === 'b' ? 1 : 0))} alone until ${new Date(wd.until * 1000).toISOString().slice(11, 16)} UTC`);
      else if (one) parts.push(`${esc(antAB(mode === 'b' ? 1 : 0))} alone, not combined`);
      else if (ph.meas_db != null && ph.meas_n) parts.push(`<b>${esc(name)} now: ${sgn(phSm.v != null ? phSm.v : ph.meas_db)} dB</b> over the better antenna on ${ph.meas_n} station${ph.meas_n > 1 ? 's' : ''} `
        + `(${sgn(ph.meas_a_db)} over ${esc(antShort(0))}, ${sgn(ph.meas_b_db)} over ${esc(antShort(1))})`);
      else parts.push(`${esc(name)}: no station measured now`);
      if (!one && !wd && ph.ref_b != null) parts.push(`no station held: listens on ${esc(ph.ref_b >= 0.5 ? antShort(1) : antShort(0))}`);
      if (!one && !wd && ph.corr > 0) parts.push(`a null in ${Math.round(ph.corr * 100)} % of the band`);
      $('#pp-now').innerHTML = parts.join(' · ');
    }
    // layer 2: a manager's try
    $('#pp-try-sec').hidden = !may;
    const box = $('#pp-modes');
    if (!box.children.length) {
      box.innerHTML = MODES.map(([k, t, x]) => `<button type="button" data-mode="${k}" title="${esc(x)}">${t}</button>`).join('');
    }
    for (const b of box.children) { b.classList.toggle('on', b.dataset.mode === mode); b.disabled = !may; }
    {
      const pre = MN[ph.preset] || ph.preset || '', link = '<a href="#" id="pp-goto">Settings → Bands &amp; modes</a>';
      const fixed = mode === 'fixed' ? ' Fixed is one weight for every frequency of the band (below, under Expert).' : '';
      $('#pp-scope').innerHTML = ph.live
        ? `<b class="pp-try">TRY</b> ${esc(name)} runs <b>${esc(MN[mode] || mode)}</b> instead of ${esc(pre)} — its CW and RTTY decoding too, not only this picture.${fixed} `
          + `It goes back to ${esc(pre)} 15 s after nobody watches ${esc(name)} here. The setting for every band: ${link}.`
        : `${esc(name)} runs <b>${esc(MN[mode] || mode)}</b>, the setting for every phased band (${link}). A choice here is a try on ${esc(name)} alone: `
          + `it changes how ${esc(name)} is decoded while someone watches it here, then goes back.${fixed} To hear one antenna without touching the decoding: Σ | A | B in the bar.`;
    }
    // layer 3: the expert's
    const gi = $('#pp-gain'), pi = $('#pp-phase');
    if (d && document.activeElement !== gi && !ppT) gi.value = d.fixed_gain_db.toFixed(1);
    if (d && document.activeElement !== pi && !ppT) pi.value = d.fixed_phase_deg.toFixed(1);
    for (const el of p.querySelectorAll('#pp-fixed button, #pp-fixed input, #pp-save, #pp-store, #pp-edit')) el.disabled = !may;
    $('#pp-fixed').classList.toggle('on', mode === 'fixed');
    const nullOk = !!d && d.adapt_gain_db != null && d.adapt_coh >= 0.3;
    $('#pp-adapt').disabled = !may || !nullOk;
    $('#pp-adapt').title = nullOk
      ? `the one weight that takes the most out of the band's noise now — ${d.adapt_gain_db.toFixed(1)} dB, ${d.adapt_phase_deg.toFixed(1)}° (coherence ${d.adapt_coh.toFixed(2)}) — as the fixed one: mode Fixed with it`
      : d && d.adapt_coh != null ? `nothing to null: the noise is not one source both antennas hear (coherence ${d.adapt_coh.toFixed(2)}, 0.3 at least)`
        : 'the weight that nulls the band\'s interference — none learnt yet';
    const mem = (d && d.mem) || [null, null, null];
    for (const b of p.querySelectorAll('.pp-m')) {
      const m = mem[Number(b.dataset.m)];
      b.classList.toggle('empty', !m);
      b.title = m ? `${m[0].toFixed(1)} dB, ${m[1].toFixed(1)}° — click: recall (store ticked: overwrite)` : 'empty — tick store and click to keep the fixed weight here';
      b.disabled = !may || (!m && !$('#pp-store').checked);
    }
    if ($('#pp-expert').open) drawVec();
  }
  // ---- the phasor: the tuned channel's station on A, on B, and the sum
  // (Dan, 2026-12-04: "vizualizace na způsob osciloskopu nebo vektoru …
  // ladit i klepnutím do obrazce"). Units: the station's amplitude, A along
  // +x; B turned by its phase against A; B' = (cb/ca)·B what the weight adds;
  // Y = A + B'. A click puts Y's tip there: that channel's own weight,
  // y = a + g·e^{jφ}·b, g·e^{jφ} = (P − A)/B.
  let vecGeo = null, vecPend = null;
  const cx = (re, im) => ({ re, im });
  const cmul = (a, b) => cx(a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re);
  const cdiv = (a, b) => { const d = b.re * b.re + b.im * b.im; return cx((a.re * b.re + a.im * b.im) / d, (a.im * b.re - a.re * b.im) / d); };
  const cabs = (a) => Math.hypot(a.re, a.im);
  const db10 = (x) => (x > 0 ? 10 * Math.log10(x) : null);
  function drawVec() {
    const cv = $('#pp-vec');
    if (!cv) return;
    const dpr = devicePixelRatio || 1, W = 220, H = 220;
    if (cv.width !== W * dpr) { cv.width = W * dpr; cv.height = H * dpr; }
    const g = cv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.fillStyle = '#05090e'; g.fillRect(0, 0, W, H);
    const d = phaseData, c = d && d.chan, info = $('#pp-vec-info');
    const col = typeof IN_COL !== 'undefined' ? IN_COL : ['#18b0c9', '#ffb21f'];
    const fk = (hz) => fmtKhz(hz / 1000, 2);
    vecGeo = null;
    $('#pp-chan-auto').disabled = !manager() || !c || !c.manual;
    $('#pp-chan-all').disabled = !manager() || !(phaseOf() && phaseOf().manual);
    if (!au.f) { info.textContent = 'Click in the waterfall to tune: the phasor shows the channel you listen to.'; cv.classList.add('off'); return; }
    if (!c) { info.textContent = `${fk(au.f)} kHz: not in this band's phased channels (yet).`; cv.classList.add('off'); return; }
    const head = `channel ${fk(c.hz)} kHz (±${Math.round(d.spacing_hz / 2)} Hz)`;
    if (!c.steered || c.sig_a == null || c.sig_b == null || !(c.sig_a > 0)) {
      g.fillStyle = '#7d8fa6'; g.font = '12px RC, sans-serif'; g.textAlign = 'center';
      g.fillText('no station held here', W / 2, H / 2 - 6);
      g.fillText('tune onto a signal', W / 2, H / 2 + 10);
      info.textContent = `${head}: no station the combiner holds in it — the weight here is the noise's (`
        + `interference ${c.drop_db == null ? '—' : `${c.drop_db.toFixed(1)} dB`} off the floor). Tune onto a signal for the phasor.`
        + (c.manual ? ` Its own weight: ${c.manual[0] > 0 ? '+' : ''}${c.manual[0].toFixed(1)} dB, ${c.manual[1].toFixed(0)}°.` : '');
      cv.classList.add('off');
      return;
    }
    const ph = (c.sig_deg || 0) * Math.PI / 180;
    const A = cx(Math.sqrt(c.sig_a), 0), B = cx(Math.sqrt(c.sig_b) * Math.cos(ph), Math.sqrt(c.sig_b) * Math.sin(ph));
    const ca = cx(c.ca[0], c.ca[1]), cb = cx(c.cb[0], c.cb[1]);
    // the weight as "A plus B turned" (B's weight against A's) — or, where
    // it rests on B (the reference antenna B, or B alone), as "B plus A
    // turned": the same picture with the antennas' parts swapped
    const onB = cabs(ca) < 0.3 * cabs(cb);
    const cr = onB ? cdiv(ca, cb) : cabs(ca) > 1e-9 ? cdiv(cb, ca) : cx(0, 0);
    const base = onB ? B : A, add = onB ? A : B;
    const Bw = cmul(cr, add), Y = cx(base.re + Bw.re, base.im + Bw.im);
    const R = 1.15 * Math.max(cabs(A) + cabs(B), cabs(Y), cabs(base) + cabs(Bw), 1e-12);
    const s = (W / 2 - 8) / R, ox = W / 2, oy = H / 2;
    const X = (p) => ox + p.re * s, Yp = (p) => oy - p.im * s;
    vecGeo = { A, B, s, ox, oy, hz: c.hz };
    // the circle the B arm can reach at its present length, and A's level
    g.strokeStyle = 'rgba(200,210,230,.12)'; g.lineWidth = 1;
    g.beginPath(); g.moveTo(0, oy + 0.5); g.lineTo(W, oy + 0.5); g.moveTo(ox + 0.5, 0); g.lineTo(ox + 0.5, H); g.stroke();
    g.setLineDash([3, 3]);
    g.strokeStyle = 'rgba(24,176,201,.35)';
    g.beginPath(); g.arc(ox, oy, cabs(A) * s, 0, 2 * Math.PI); g.stroke();
    g.strokeStyle = 'rgba(255,178,31,.30)';
    g.beginPath(); g.arc(X(A), Yp(A), cabs(B) * s, 0, 2 * Math.PI); g.stroke();
    g.setLineDash([]);
    const arrow = (p0, p1, colr, w) => {
      const x0 = X(p0), y0 = Yp(p0), x1 = X(p1), y1 = Yp(p1), a = Math.atan2(y1 - y0, x1 - x0);
      g.strokeStyle = g.fillStyle = colr; g.lineWidth = w;
      g.beginPath(); g.moveTo(x0, y0); g.lineTo(x1, y1); g.stroke();
      if (Math.hypot(x1 - x0, y1 - y0) > 6) {
        g.beginPath(); g.moveTo(x1, y1); g.lineTo(x1 - 8 * Math.cos(a - 0.4), y1 - 8 * Math.sin(a - 0.4));
        g.lineTo(x1 - 8 * Math.cos(a + 0.4), y1 - 8 * Math.sin(a + 0.4)); g.closePath(); g.fill();
      }
    };
    const O = cx(0, 0);
    // Max-SNR weights (MRC, MVDR on weakly coherent noise) co-phase B onto
    // A by their nature: B' lies along A nearly always and says little. What
    // phasing does is the turn from B as received to B' — drawn as an arc
    // (Dan, 2026-12-05: "silná šipka barvy B na třech hodinách").
    g.setLineDash([4, 3]);
    arrow(base, Y, onB ? 'rgba(24,176,201,.6)' : 'rgba(255,178,31,.55)', 1.5);   // what the weight adds of the other antenna
    g.setLineDash([]);
    arrow(O, A, col[0], 2.5);                             // A
    arrow(O, B, col[1], 2.5);                             // B as received (its phase against A)
    arrow(O, Y, '#ffd24a', 3);                            // the sum
    const angB = Math.atan2(add.im, add.re), turn = Math.atan2(cr.im, cr.re);
    if (cabs(Bw) > 1e-12 && Math.abs(turn) > 2 * Math.PI / 180) {
      // the weight's turn: from the added antenna's direction to its turned one's, around the origin
      const ra = Math.max(14, Math.min(cabs(add), cabs(Bw) || cabs(add)) * s * 0.45);
      const a0 = -angB, a1 = -(angB + turn);              // canvas angles (y down)
      g.strokeStyle = g.fillStyle = '#e6e9ef'; g.lineWidth = 1.2;
      g.beginPath(); g.arc(ox, oy, ra, a0, a1, turn > 0); g.stroke();
      const hx = ox + ra * Math.cos(a1), hy = oy + ra * Math.sin(a1);
      const tx = -Math.sin(a1) * (turn > 0 ? -1 : 1), ty = Math.cos(a1) * (turn > 0 ? -1 : 1);
      g.beginPath(); g.moveTo(hx, hy);
      g.lineTo(hx - 7 * tx + 3 * Math.cos(a1), hy - 7 * ty + 3 * Math.sin(a1));
      g.lineTo(hx - 7 * tx - 3 * Math.cos(a1), hy - 7 * ty - 3 * Math.sin(a1)); g.closePath(); g.fill();
      const am = (a0 + a1) / 2, rl = ra + 12;
      g.font = '700 11px RC, sans-serif'; g.textAlign = 'center'; g.textBaseline = 'middle';
      g.fillText(`${turn > 0 ? '+' : ''}${Math.round(turn * 180 / Math.PI)}°`, ox + rl * Math.cos(am), oy + rl * Math.sin(am));
    }
    // each arrow's SNR in dB at its tip (the lengths stay amplitudes: a click
    // puts Σ's tip where it lands)
    const snrA0 = db10(c.sig_a / c.noise_a), snrB0 = db10(c.sig_b / c.noise_b);
    const tag = (p, txt, colr, below) => {
      if (txt == null) return;
      const x = X(p), y = Yp(p), dx = x - ox, dy = y - oy, L = Math.hypot(dx, dy) || 1;
      let tx = x + 10 * dx / L, ty = y + 10 * dy / L;
      if (below) { tx = x; ty = y + 12; }                // A's tip: Σ runs on past it
      g.font = '700 10px RC, sans-serif'; g.textAlign = 'center'; g.textBaseline = 'middle';
      const hw = (g.measureText(txt).width || 40) / 2 + 2;
      tx = Math.max(hw, Math.min(W - hw, tx)); ty = Math.max(8, Math.min(H - 8, ty));
      g.fillStyle = colr; g.fillText(txt, tx, ty);
    };
    const dbs = (x) => (x == null ? null : `${x > 0 ? '+' : ''}${x.toFixed(1)} dB`);
    tag(A, dbs(snrA0), col[0], true);
    tag(B, dbs(snrB0), col[1]);
    tag(Y, c.gain_db == null ? null : `Σ ${dbs(c.gain_db)}`, '#ffd24a');
    if (vecPend) {                                        // a click on its way (next update ≈ 1 s)
      g.strokeStyle = '#ffd24a'; g.lineWidth = 1.5;
      g.beginPath(); g.arc(ox + vecPend.re * s, oy - vecPend.im * s, 6, 0, 2 * Math.PI); g.stroke();
    }
    g.font = '700 11px RC, sans-serif'; g.textAlign = 'left'; g.textBaseline = 'top';
    g.fillStyle = col[0]; g.fillText(`A ${antName(0) || 'IN1'}`, 4, 4);
    g.fillStyle = col[1]; g.fillText(`B ${antName(1) || 'IN2'}`, 4, 18);
    g.fillStyle = '#ffd24a'; g.fillText('Σ', 4, 32);
    g.fillStyle = onB ? 'rgba(24,176,201,.8)' : 'rgba(255,178,31,.7)'; g.fillText(`${onB ? 'A' : 'B'}′ - - what the weight adds`, 4, 46);
    const snrA = db10(c.sig_a / c.noise_a), snrB = db10(c.sig_b / c.noise_b);
    const sg = (x) => (x == null ? '—' : `${x > 0 ? '+' : ''}${x.toFixed(1)}`);
    const w = c.manual ? `its own weight: B ×${Math.pow(10, c.manual[0] / 20).toFixed(2)} (${sg(c.manual[0])} dB), ${c.manual[1].toFixed(0)}°`
      : `the mode's weight (${(d.mode || '').toUpperCase()}${c.layer2 ? ', steered by the decoder' : ''}${c.guard ? ', held on one antenna: measured worse combined' : ''}): ${onB ? 'B, and A' : 'A, and B'} ×${cabs(cr).toFixed(2)}, ${(Math.atan2(cr.im, cr.re) * 180 / Math.PI).toFixed(0)}°`;
    info.innerHTML = `<b>${esc(head)}</b><br>`
      + `<span style="color:${col[0]}">A</span> ${sg(snrA)} dB, <span style="color:${col[1]}">B</span> ${sg(snrB)} dB over each one's noise; `
      + `B ${Math.round(c.sig_deg || 0)}° against A<br>`
      + `${esc(w)}<br>`
      + `<b style="color:#ffd24a">Σ ${sg(c.gain_db)} dB</b> over the better antenna, by the combiner's estimate`
      + (c.meas ? ` — <b>${sg(c.meas.gain_db)} dB measured</b> on the station's keying` : '')
      + (c.manual && c.gain_est_db != null ? ` (${(d.mode || '').toUpperCase()} would give ${sg(c.gain_est_db)} dB)` : '')
      + `<br><span class="mut">${manager() ? 'With <i>edit by a click</i> ticked, a click in the picture puts Σ there — this channel alone takes that weight, for decoding and for listening. '
        + 'The dashed arrow is the other antenna as the weight makes it: its length the gain, the arc the weight\'s turn. '
        + 'The arrows\' length is the signal only; the dB at their tips are each one\'s SNR, Σ\'s over the better antenna.'
        : 'A manager can set a channel\'s weight here by a click.'}</span>`;
    cv.classList.toggle('off', !editOn());
  }
  const editOn = () => manager() && !!$('#pp-edit') && $('#pp-edit').checked;
  async function vecClick(e) {
    if (!vecGeo || !manager()) return;
    if (!editOn()) { $('#pp-msg').textContent = 'tick "edit by a click" first: a click then sets this channel\'s own weight'; return; }
    const b = bandInfo();
    if (!b) return;
    const r = e.currentTarget.getBoundingClientRect();
    const P = cx((e.clientX - r.left - vecGeo.ox) / vecGeo.s, -(e.clientY - r.top - vecGeo.oy) / vecGeo.s);
    if (cabs(vecGeo.B) < 1e-12) return;
    const cr = cdiv(cx(P.re - vecGeo.A.re, P.im - vecGeo.A.im), vecGeo.B);
    const gdb = Math.max(-40, Math.min(40, 20 * Math.log10(Math.max(1e-4, cabs(cr)))));
    const pdeg = Math.atan2(cr.im, cr.re) * 180 / Math.PI;
    vecPend = P;
    drawVec();
    try {
      await post('api/phase', new URLSearchParams({ band: b.name, chan: 'set', hz: String(vecGeo.hz),
        gain_db: gdb.toFixed(2), phase_deg: pdeg.toFixed(1) }));
      $('#pp-msg').textContent = `${fmtKhz(vecGeo.hz / 1000, 2)} kHz: its own weight ${gdb > 0 ? '+' : ''}${gdb.toFixed(1)} dB, ${pdeg.toFixed(0)}°`;
    } catch (err) { $('#pp-msg').textContent = err.message; }
    setTimeout(() => { vecPend = null; phaseFetch(); }, 1300);
  }
  async function vecAuto(all) {
    const b = bandInfo(), c = phaseData && phaseData.chan;
    if (!b || !manager()) return;
    try {
      await post('api/phase', new URLSearchParams(all ? { band: b.name, chan: 'clear_all' }
        : { band: b.name, chan: 'clear', hz: String(c ? c.hz : au.f) }));
      $('#pp-msg').textContent = all ? 'every channel: the mode\'s weight' : 'this channel: the mode\'s weight';
    } catch (err) { $('#pp-msg').textContent = err.message; }
    setTimeout(phaseFetch, 1300);
  }
  async function phaseSend(fields, msg) {
    const b = bandInfo();
    if (!b || !manager()) return;
    const d = phaseData || {};
    const body = new URLSearchParams({ band: b.name, mode: fields.mode || d.mode || 'auto',
      gain_db: String(fields.gain_db ?? Number($('#pp-gain').value)),
      phase_deg: String(fields.phase_deg ?? Number($('#pp-phase').value)) });
    for (const k of ['m1', 'm2', 'm3', 'action']) if (fields[k] != null) body.set(k, fields[k]);
    try {
      const j = await post('api/phase', body);
      $('#pp-msg').textContent = msg || (j.saved ? 'saved to the config' : '');
      if (phaseData) Object.assign(phaseData, { mode: body.get('mode'), fixed_gain_db: Number(body.get('gain_db')),
                                                 fixed_phase_deg: Number(body.get('phase_deg')) });
    } catch (e) { $('#pp-msg').textContent = e.message; }
    setTimeout(phaseFetch, 1200);
  }
  // a fixed weight typed or nudged: mode Fixed, sent a moment later
  function fixedChanged() {
    const wrap = (x) => ((x + 180) % 360 + 360) % 360 - 180;
    const gi = $('#pp-gain'), pi = $('#pp-phase');
    gi.value = Math.max(-40, Math.min(40, Number(gi.value) || 0)).toFixed(1);
    pi.value = wrap(Number(pi.value) || 0).toFixed(1);
    clearTimeout(ppT);
    ppT = setTimeout(() => { ppT = 0; phaseSend({ mode: 'fixed' }); }, 200);
  }
  // the line: 0 dB dashed; the scale fitted to what the view shows (Dan,
  // 2026-12-04: on a fixed +40 … −10 dB a few dB of gain hugged the 0 line,
  // every line looked like the spectrum) — the 2nd … 98th percentile of the
  // visible channels, 0 always in, at least 4 dB tall; the label names it,
  // so the numbers stay true while the picture is stretched
  function drawPhase(w, h) {
    const d = phaseData, line = lineNow();
    if (!d || !line || !d[line] || !view.hi) return;
    const v = d[line], span = view.hi - view.lo;
    // the gain: measured on the station's keying (thick) or the combiner's estimate (thin)
    const ms = line === 'gain' && d.meas ? d.meas : null;
    const seg = [];
    for (let i = 0; i < v.length; i++) {
      if (v[i] === -128) continue;
      const fc = d.centre_hz + d.first_hz + i * d.spacing_hz;
      const x0 = ((fc - d.spacing_hz / 2 - view.lo) / span) * w, x1 = ((fc + d.spacing_hz / 2 - view.lo) / span) * w;
      if (x1 < 0 || x0 > w) continue;
      seg.push([x0, x1, v[i] / 4, !ms || (i < ms.length && ms[i] !== -128)]);
    }
    if (!seg.length) return;
    const srt = seg.map((q) => q[2]).sort((a, b) => a - b);
    const pc = (p) => srt[Math.min(srt.length - 1, Math.floor(p * srt.length))];
    let bot = Math.min(0, pc(0.02)), top = Math.max(0, pc(0.98));
    if (top - bot < 4) { const m = (top + bot) / 2; top = Math.max(top, m + 2); bot = Math.min(bot, m - 2); }
    const pad = 0.08 * (top - bot);
    top += pad; bot -= pad;
    const y = (db) => h - ((Math.max(bot, Math.min(top, db)) - bot) / (top - bot)) * h;
    const y0 = y(0);
    const blue = line === 'dmax';
    spg.setLineDash([3, 3]); spg.strokeStyle = 'rgba(200,210,230,.45)'; spg.lineWidth = 1;
    spg.beginPath(); spg.moveTo(0, y0 + 0.5); spg.lineTo(w, y0 + 0.5); spg.stroke();
    spg.setLineDash([]);
    for (const [x0, x1, db, m] of seg) {          // the area from 0, then the line
      spg.globalAlpha = m ? 1 : 0.45;
      spg.fillStyle = blue ? 'rgba(111,183,255,.30)' : db >= 0 ? 'rgba(255,210,74,.30)' : 'rgba(255,90,90,.35)';
      const yy = y(db);
      spg.fillRect(x0, Math.min(yy, y0), Math.max(1, x1 - x0), Math.abs(yy - y0));
    }
    for (const [x0, x1, db, m] of seg) {
      spg.globalAlpha = m ? 1 : 0.6;
      spg.lineWidth = m ? 2.5 : 1;
      spg.strokeStyle = blue ? '#6fb7ff' : db >= 0 ? '#ffd24a' : '#ff5a5a';
      spg.beginPath(); spg.moveTo(x0, y(db)); spg.lineTo(x1, y(db)); spg.stroke();
    }
    spg.globalAlpha = 1;
    const name = { gain: ms ? 'gain over the better antenna (thick: measured, thin: estimated)' : 'gain over the better antenna',
                   drop: 'interference off the floor', dmax: 'deepest null (coherence)' }[line];
    const sg = (x) => `${x > 0 ? '+' : x < 0 ? '−' : ''}${Math.abs(x).toFixed(1)}`;
    spg.font = '700 10px RC, sans-serif'; spg.textAlign = 'right'; spg.textBaseline = 'top';
    spg.fillStyle = blue ? '#6fb7ff' : '#ffd24a';
    spg.fillText(`Φ ${name}${d.est ? ' (would give)' : ''}, dB: ${sg(top)} top, ${sg(bot)} bottom (fitted to the view)`, w - 4, 2);
  }
  function drawTop(dbFloor) {
    if (dbFloor != null) lastFloor = dbFloor;
    if (!topShown()) return;
    const dpr = devicePixelRatio || 1, w = sp.clientWidth, h = opt.spec ? SPEC_H : 64;
    if (sp.width !== Math.round(w * dpr) || sp.height !== Math.round(h * dpr)) {
      sp.width = Math.round(w * dpr); sp.height = Math.round(h * dpr); sp.style.height = `${h}px`;
    }
    spg.setTransform(dpr, 0, 0, dpr, 0, 0);
    spg.fillStyle = '#05090e'; spg.fillRect(0, 0, w, h);
    if (opt.spec && envelope) {
      const lo = lastFloor - 10, hi = lastFloor + opt.range + 10, y = (db) => h - ((db - lo) / (hi - lo)) * h;
      spg.strokeStyle = '#1a283a'; spg.fillStyle = '#6a7d96'; spg.font = '10px RC, sans-serif'; spg.lineWidth = 1;
      for (let db = Math.ceil(lo / 10) * 10; db < hi; db += 10) {
        spg.beginPath(); spg.moveTo(0, y(db) + 0.5); spg.lineTo(w, y(db) + 0.5); spg.stroke();
        spg.fillText(`${db}`, 2, y(db) - 2);
      }
      // the envelope keeps the window it was made for: drawn where that
      // lies in the view now, it follows a zoom at once and never stops
      const ev = envelope.v, n = ev.length, es = (envelope.hi - envelope.lo) / n;
      const path = () => {
        spg.beginPath();
        for (let i = 0; i < n; i++) {
          const x = ((envelope.lo + (i + 0.5) * es - view.lo) / (view.hi - view.lo)) * w;
          if (i) spg.lineTo(x, y(ev[i])); else spg.moveTo(x, y(ev[i]));
        }
      };
      const xa = ((envelope.lo - view.lo) / (view.hi - view.lo)) * w, xb = ((envelope.hi - view.lo) / (view.hi - view.lo)) * w;
      path(); spg.lineTo(xb, h); spg.lineTo(xa, h); spg.closePath();
      spg.fillStyle = 'rgba(57,217,138,.18)'; spg.fill();
      path(); spg.strokeStyle = '#39d98a'; spg.lineWidth = 1.2; spg.stroke();
    }
    drawPhase(w, h);
    drawWspr(w, h);
    if (opt.calls) drawCalls(w);
    placeWspr();
  }

  // ---- a row -------------------------------------------------------------------
  // one row's bytes as colours (dB over the floor, the range wide)
  function rowImage(px, w) {
    if (rowCv.width !== w) rowCv.width = w;
    const dbFloor = (floorB || 0) / 2 - 160 - 3 + Number(opt.floor), scale = 255 / opt.range;
    const img = rowG.createImageData(w, 1), d = img.data;
    for (let i = 0; i < w; i++) {
      const c = px[i] ? Math.max(0, Math.min(255, Math.round((px[i] / 2 - 160 - dbFloor) * scale))) : 0;
      d[i * 4] = LUT[c * 3]; d[i * 4 + 1] = LUT[c * 3 + 1]; d[i * 4 + 2] = LUT[c * 3 + 2]; d[i * 4 + 3] = 255;
    }
    rowG.putImageData(img, 0, 0);
    return dbFloor;
  }
  function putRow(w, lo, hi, y) {
    g.imageSmoothingEnabled = false;
    g.drawImage(rowCv, 0, 0, w, 1, xOf(lo), y, xOf(hi) - xOf(lo), 1);
  }
  // the floor: a row's 20th percentile, smoothed
  function noteFloor(px) {
    const sorted = Array.from(px).filter((v) => v > 0).sort((a, b) => a - b);
    if (!sorted.length) return;
    const p20 = sorted[Math.floor(sorted.length * 0.2)];
    floorB = floorB == null ? p20 : floorB * 0.92 + p20 * 0.08;
  }
  function onRow(buf) {
    const dv = new DataView(buf), w = dv.getUint16(2, true), seq = dv.getUint32(4, true);
    const t = dv.getFloat64(8, true), lo = dv.getFloat64(16, true), hi = dv.getFloat64(24, true);
    if (ws && ws.readyState === 1) ws.send(`a=${seq}`);
    if (dv.getUint8(1) !== band) return;               // a row of the band left
    const px = new Uint8Array(buf, 32, w);
    if (mini()) { miniRow(px, w, lo, hi); bytes += buf.byteLength; return; }
    if (Math.abs((hi - lo) - MINI_SPAN) < 1 && Math.abs((hi - lo) - (view.hi - view.lo)) > 1) return;   // the cut-out's, late
    bytes += buf.byteLength;
    const M = fineM();
    if (M > 1) {
      // the fast top's fine row: into the ramp's rows, and its power toward
      // the picture's next row (M of them, a new window starts anew)
      if (fine.M !== M || fine.lo !== lo || fine.hi !== hi || fine.w !== w) {
        fine.M = M; fine.lo = lo; fine.hi = hi; fine.w = w;
        fineReset();
      }
      if (!fine.cv) { fine.cv = document.createElement('canvas'); fine.g = fine.cv.getContext('2d'); }
      const FN = (FAST_K - 1) * M;
      if (fine.cv.width !== W || fine.cv.height !== FN) { fine.cv.width = W; fine.cv.height = FN; fine.n = 0; }
      fine.g.imageSmoothingEnabled = false;
      fine.g.drawImage(fine.cv, 0, 0, W, FN - 1, 0, 1, W, FN - 1);
      fine.g.fillStyle = '#00000c'; fine.g.fillRect(0, 0, W, 1);
      rowImage(px, w);
      fine.g.drawImage(rowCv, 0, 0, w, 1, xOf(lo), 0, xOf(hi) - xOf(lo), 1);
      fine.n = Math.min(FN, fine.n + 1);
      if (!fine.acc || fine.acc.length !== w) { fine.acc = new Float64Array(w); fine.k = 0; }
      for (let i = 0; i < w; i++) fine.acc[i] += px[i] ? POW[px[i]] : 0;
      fine.t = t;
      if (++fine.k < M) { show(); return; }
      const avg = new Uint8Array(w);
      for (let i = 0; i < w; i++) {
        const p = fine.acc[i] / M;
        avg[i] = p > 0 ? Math.max(1, Math.min(255, Math.round((10 * Math.log10(p) + 160) * 2))) : 0;
      }
      fine.acc.fill(0); fine.k = 0;
      coarseRow(avg, w, lo, hi, t);
      return;
    }
    fine.M = 1;
    coarseRow(px, w, lo, hi, t);
  }
  // a byte (0.5 dB from −160 dBFS) as power, for the fast top's mean
  const POW = Float64Array.from({ length: 256 }, (_, b) => (b ? 10 ** ((b / 2 - 160) / 10) : 0));
  // a row of the picture: one pixel down, the spectrum, the palettes' lines
  function coarseRow(px, w, lo, hi, t) {
    noteFloor(px);
    g.drawImage(cv, 0, 0, W, H - 1, 0, 1, W, H - 1);       // everything one row down
    g.fillStyle = '#00000c'; g.fillRect(0, 0, W, 1);
    const dbFloor = rowImage(px, w);
    putRow(w, lo, hi, 0);
    if (monNow !== 's') {                             // one antenna alone: its colour down the edge
      g.fillStyle = (typeof IN_COL !== 'undefined' ? IN_COL : ['#18b0c9', '#ffb21f'])[monNow === 'b' ? 1 : 0];
      g.fillRect(0, 0, 4, 1);
    }
    rowTimes.unshift(t);
    if (rowTimes.length > H) rowTimes.length = H;
    if (dpal()) dpal().row(g, W, t, rowTimes[1]);     // a cycle's start: a faint line
    // the envelope: its window's rows smoothed; a new window starts it anew
    if (opt.spec) {
      if (!envelope || envelope.lo !== lo || envelope.hi !== hi || envelope.v.length !== w) {
        envelope = { lo, hi, v: Array.from(px, (x) => x / 2 - 160) };
      } else {
        for (let i = 0; i < w; i++) envelope.v[i] = envelope.v[i] * 0.6 + (px[i] / 2 - 160) * 0.4;
      }
    }
    drawTop(dbFloor);
    show();
  }
  // The picture so far, from the skimmer's history at this window: each row
  // of the canvas takes the history row nearest its time (a row a 1/rate s,
  // the history a row a 0.2 s); a time with no history stays dark.
  function onHistory(buf) {
    const dv = new DataView(buf), w = dv.getUint16(2, true), count = dv.getUint32(4, true);
    const lo = dv.getFloat64(8, true), hi = dv.getFloat64(16, true);
    if (dv.getUint8(1) !== band || !count) return;
    const rows = [];
    for (let i = 0; i < count; i++) {
      const off = 24 + i * (8 + w);
      rows.push({ t: dv.getFloat64(off, true), px: new Uint8Array(buf, off + 8, w) });
    }
    g.fillStyle = '#00000c'; g.fillRect(0, 0, W, H);
    const t0 = rows[0].t;
    rowTimes = [];
    let k = 0;
    for (let y = 0; y < H; y++) {
      const ty = t0 - y / opt.rate;
      while (k + 1 < rows.length && Math.abs(rows[k + 1].t - ty) <= Math.abs(rows[k].t - ty)) k++;
      rowTimes.push(ty);
      if (Math.abs(rows[k].t - ty) > 0.35) continue;      // nothing then
      if (rows[k].img !== true) { rowImage(rows[k].px, w); rows[k].img = true; rows[k].cv = cloneRow(w); }
      g.imageSmoothingEnabled = false;
      g.drawImage(rows[k].cv, 0, 0, w, 1, xOf(lo), y, xOf(hi) - xOf(lo), 1);
    }
    if (dpal()) { dpal().restamp(); dpal().stamp(g, rowTimes, xOf, W); }   // the labels anew
    show();
    bytes += buf.byteLength;
  }
  function cloneRow(w) {
    const c = document.createElement('canvas'); c.width = w; c.height = 1;
    c.getContext('2d').drawImage(rowCv, 0, 0);
    return c;
  }

  // ---- the calls ------------------------------------------------------------------
  const CALL_KEEP_S = 15 * 60;                       // fetched; shown: what the picture covers
  // how far back the picture reaches: its oldest row once it is full (a slow
  // link brings fewer rows, so more time), else its height at the rows a
  // second asked for; a minute at least, 15 at most
  function shownS(now) {
    let old = 0;
    const n = H - rowsLost();                      // the fast top shows fewer rows
    if (rowTimes.length >= n) for (let k = n - 1; k >= 0 && !old; k--) old = rowTimes[k];
    const s = old ? now - old : n / (opt.rate || 5);
    return Math.min(CALL_KEEP_S, Math.max(60, s));
  }
  let skew = 0;                                      // IonoSpotter's clock − ours (s)
  async function fetchSpots(force) {
    if (!force && Date.now() - spotsAt < 5000) return;
    spotsAt = Date.now();
    try {
      const r = await fetch(`api/spots?minutes=${CALL_KEEP_S / 60}`, { cache: 'no-store' });
      const d = await r.json();
      skew = d.now - Date.now() / 1000;
      spots = d.spots;
      drawTop();
    } catch (e) { /* the next try */ }
  }
  // the band's calls heard within the time the picture shows (each call a
  // trace still on screen), the newest spot of each, left to right, fading
  // with age; a call too close to its neighbour moves right of it (a tick
  // marks its true frequency)
  function drawCalls(w) {
    const b = bandInfo();
    if (!b || !view.hi) return;
    const now = Date.now() / 1000 + skew, last = new Map(), keep = shownS(now);
    for (const s of spots) {
      if (s.band !== b.name || now - s.t > keep) continue;
      const k = s.call;
      if (!last.has(k) || last.get(k).t < s.t) last.set(k, s);
    }
    const list = [...last.values()].map((s) => ({ s, x: ((s.khz * 1000 - view.lo) / (view.hi - view.lo)) * w }))
      .filter((c) => c.x >= 0 && c.x <= w).sort((a, b) => a.x - b.x);
    spg.font = '600 10px RC, sans-serif'; spg.textAlign = 'right'; spg.textBaseline = 'middle';
    let prev = -100;
    callHits = [];
    for (const c of list) {
      const x = Math.max(c.x, prev + 11);
      if (x > w - 4) break;
      prev = x;
      callHits.push({ x, s: c.s });
      spg.globalAlpha = 1 - 0.6 * Math.min(1, (now - c.s.t) / keep);
      spg.fillStyle = c.s.mode === 'RTTY' ? '#ffb88a' : c.s.mode === 'FT8' || c.s.mode === 'FT4' ? '#c59bff'
        : c.s.mode === 'JS8' ? '#f2d46b' : c.s.mode === 'WSPR' ? '#ff8a96' : c.s.mode === 'JTTY' ? '#7fe0d0' : '#e8eef6';
      spg.fillRect(Math.round(c.x), 0, 1, 3);           // its frequency
      spg.save();
      spg.translate(Math.round(x) + 0.5, 4);
      spg.rotate(-Math.PI / 2);                         // reading upward, its end at the top edge
      spg.fillText(c.s.call, 0, 0);
      spg.restore();
    }
    spg.globalAlpha = 1; spg.textAlign = 'start'; spg.textBaseline = 'alphabetic';
  }

  // The tip at the mouse over the waterfall: the calls spotted near the
  // cursor's frequency in the last 15 min (the newest first — a trace still
  // on screen may be older than its last spot), WSPR RX inside a WSPR
  // passband, and the frequency there, small.
  function tip(e, f) {
    const el = $('#wf-tip'), b = bandInfo();
    if (!el) return;
    if (!b || !view.hi) { el.hidden = true; return; }
    const now = Date.now() / 1000 + skew, keep = CALL_KEEP_S;
    const tol = Math.max(60, ((view.hi - view.lo) / W) * 4), last = new Map();
    for (const s of spots) {
      if (s.band !== b.name || now - s.t > keep || Math.abs(s.khz * 1000 - f) >= tol) continue;
      if (!last.has(s.call) || last.get(s.call).t < s.t) last.set(s.call, s);
    }
    const near = [...last.values()].sort((a, c) => c.t - a.t);
    const wsprIn = wsprHere().some((d) => f >= d.lo_hz && f <= d.hi_hz);
    const ft8In = ft8Here().filter((d) => f >= d.lo_hz && f <= d.hi_hz).map((d) => `${d.mode} RX`);
    const js8In = js8Here().some((d) => f >= d.lo_hz && f <= d.hi_hz);
    el.innerHTML = near.slice(0, 4).map((s) =>
      `<b class="${s.mode === 'RTTY' ? 'rtty' : s.mode === 'FT8' || s.mode === 'FT4' ? 'ft8' : s.mode === 'JS8' ? 'js8' : s.mode === 'WSPR' ? 'wspr' : s.mode === 'JTTY' ? 'jtty' : ''}">${esc(s.call)}</b>`).join('') +
      (near.length > 4 ? `<span class="mut">+${near.length - 4}</span>` : '') +
      (wsprIn ? '<b class="wspr">WSPR RX</b>' : '') +
      ft8In.map((l) => `<b class="ft8">${l}</b>`).join('') +
      (js8In ? '<b class="js8">JS8 RX</b>' : '') +
      `<span class="f">${fmtKhz(f / 1000, 2)}</span>`;
    el.hidden = false;
    const box = $('#wf-box').getBoundingClientRect();
    let x = e.clientX - box.left + 14, y = e.clientY - box.top + 16;
    if (x + el.offsetWidth > box.width - 4) x = e.clientX - box.left - el.offsetWidth - 10;
    if (y + el.offsetHeight > box.height - 4) y = e.clientY - box.top - el.offsetHeight - 10;
    el.style.left = `${Math.max(0, x)}px`; el.style.top = `${Math.max(0, y)}px`;
  }

  // ---- the socket -----------------------------------------------------------------
  function netStatus(text, bad) {
    const el = $('#wf-net');
    el.textContent = text;
    el.classList.toggle('bad', !!bad);
  }
  function connect() {
    if (!active || ws) return;
    const url = `${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}${location.pathname.replace(/[^/]*$/, '')}ws/waterfall` +
      (typeof seat !== 'undefined' ? `?seat=${seat.id}` : '');
    ws = new WebSocket(url);
    ws.binaryType = 'arraybuffer';
    netStatus('connecting…');
    ws.onmessage = (e) => {
      if (typeof e.data !== 'string') {
        const kind = new DataView(e.data).getUint8(0);
        if (kind === 4) onAudio(e.data); else if (kind === 5) onAudioIq(e.data); else if (kind === 3) onHistory(e.data); else if (kind === 1) onRow(e.data);
        return;
      }
      let m = null;
      try { m = JSON.parse(e.data); } catch (err) { return; }
      if (m.type === 'audio' && m.error) { audioOff(false); netStatus(m.error, true); return; }
      if (m.type === 'pong') {
        const t0 = lat.sent.get(m.p);
        lat.sent.delete(m.p);
        if (t0 != null) {
          const r = performance.now() - t0;
          lat.rtt = lat.rtt == null ? r : lat.rtt + 0.3 * (r - lat.rtt);
        }
        return;
      }
      if (m.type === 'src') { monNow = m.src || 's'; monUi(); return; }   // the rows from here on
      if (m.type !== 'hello') return;
      hello = m;
      retry = 0;
      const sel = $('#wf-band');
      // the highest band on top, 160 m at the bottom, as every band list here
      sel.innerHTML = m.bands.map((b, i) => [b, i]).sort(([a], [b]) => b.centre_hz - a.centre_hz)
        .map(([b, i]) => `<option value="${i}">${b.name} · ${fmtKhz(b.centre_hz / 1000, 0)} (${Math.round(rateOf(b) / 1000)} kHz)</option>`).join('');
      const pi = pending ? m.bands.findIndex((b) => b.name === pending.name) : -1;
      if (pi >= 0) { opt.band = pending.name; if (pending.zoom) opt.span = LISTEN_SPAN; if (opt.span) opt.centre = pending.hz; }
      const i = m.bands.findIndex((b) => b.name === opt.band);
      band = i >= 0 ? i : 0;
      sel.value = String(band);
      opt.band = m.bands[band] ? m.bands[band].name : '';
      // back after a pause: the picture stays, a line marks the gap
      const same = view.hi && shownBand === opt.band;
      reframe(!same);
      if (same) { g.fillStyle = 'rgba(125,143,166,.6)'; g.fillRect(0, 0, W, 1); rowTimes.unshift(0); show(); }
      shownBand = opt.band;
      send(true);                                        // whatever IonoSpotter still keeps
      phaseUi();                                         // a phased band: Φ at once
      phaseFetch();
      if (au.on) audioSend();                           // back: listening again
      if (pending) applyPending();                      // a row of the DX cluster sent us here
    };
    ws.onclose = (e) => {
      ws = null;
      lat.sent.clear(); lat.rtt = null;
      if (!active) { netStatus(''); return; }
      // no seat for this window ([access]): the page says why, and comes back
      if (/^seat:/.test(e.reason || '') && typeof access !== 'undefined') {
        netStatus('');
        if (typeof status !== 'undefined' && status && status.access) accessShow({ ...status.access, why: e.reason.slice(5) });
        else accessShow({ why: e.reason.slice(5) });
        return;
      }
      netStatus(e.reason ? `closed: ${e.reason}` : 'reconnecting…', true);
      retry = Math.min(retry + 1, 6);
      setTimeout(connect, 1000 * retry);
    };
  }

  // ---- sizes and the bar ------------------------------------------------------------
  function size() {
    const box = $('#wf-box');
    if (!box.clientWidth) return false;               // the tab is not shown
    const w = Math.min(hello && hello.max_w ? hello.max_w : 2048, Math.max(200, Math.round(box.clientWidth)));
    // the page exactly as tall as the window (Dan, 2026-12-05: it scrolled):
    // the picture takes what the window leaves after everything above it and
    // what flows below it — the rest of the tab (the note), main's padding,
    // the page's foot; not the palettes floating over it
    const r = box.getBoundingClientRect(), sec = box.closest('section'), main = box.closest('main');
    const foot = document.querySelector('body > footer');
    const outer = (e) => { if (!e) return 0; const cs = getComputedStyle(e); return e.offsetHeight + parseFloat(cs.marginTop) + parseFloat(cs.marginBottom); };
    const last = sec && sec.lastElementChild;           // its margin falls through the section
    const below = (sec ? Math.max(0, sec.getBoundingClientRect().bottom - r.bottom) : 0) +
                  (last && last !== box ? parseFloat(getComputedStyle(last).marginBottom) || 0 : 0) +
                  (main ? parseFloat(getComputedStyle(main).paddingBottom) || 0 : 0) + outer(foot);
    const h = Math.max(200, Math.floor(innerHeight - (r.top + scrollY) - below - 4));
    if (w === W && h === H) return false;
    const keep = W ? (() => { const t = document.createElement('canvas'); t.width = W; t.height = H; t.getContext('2d').drawImage(cv, 0, 0); return t; })() : null;
    W = w; H = h;
    cv.width = W; cv.height = H;
    vis.width = W; vis.height = H; vis.style.height = `${H}px`;
    g.fillStyle = '#00000c'; g.fillRect(0, 0, W, H);
    if (keep) g.drawImage(keep, 0, 0, W, keep.height);
    if (rowTimes.length > H) rowTimes.length = H;
    compose();                                        // a resized canvas is blank until then
    return true;
  }
  // the span list: its steps, and the span the wheel left between them
  function spanUi() {
    const sel = $('#wf-span');
    if (!sel) return;
    const fmtS = (s) => (s ? `${fmtKhz(s / 1000, s < 10000 ? 1 : 0)} kHz` : 'whole band');
    const list = SPANS.includes(opt.span) ? SPANS : [...SPANS, opt.span].sort((a, b) => (a && b ? b - a : a ? 1 : -1));
    const html = list.map((s) => `<option value="${s}">${fmtS(s)}</option>`).join('');
    if (sel.dataset.html !== html) { sel.dataset.html = html; sel.innerHTML = html; }
    sel.value = String(opt.span);
  }
  function bar() {
    spanUi();
    $('#wf-rate').value = String(opt.rate);
    $('#wf-range').value = String(opt.range);
    $('#wf-floor').value = String(opt.floor);
    $('#wf-auto').classList.toggle('on', opt.range === DEF.range && opt.floor === DEF.floor);
    $('#wf-spec').checked = opt.spec;
    $('#wf-calls').checked = opt.calls;
    $('#wf-fast').checked = opt.fast;
    $('#wf-spec-cv').hidden = !topShown();
  }
  // another band: its own audio, the picture anew (centre: where to look)
  function setBand(i, centre) {
    audioOff(true);                                    // the audio stays with its band
    mon = 's'; monHeld = '';                           // another band: as it is decoded
    band = i;
    opt.band = hello.bands[band].name; opt.centre = centre || 0;
    shownBand = opt.band;
    $('#wf-band').value = String(band);
    reframe(true);
    phaseData = null;                                  // the other band's
    phaseUi();                                         // Φ at once, not at the next tick
    phaseFetch();
  }
  // Listen to hz on the band named (a row of the DX cluster, or the field):
  // that band, the view on it, the audio on. Before the hello it waits for it.
  let pending = null;
  function applyPending() {
    const p = pending;
    pending = null;
    if (!p || !hello) return;
    const i = hello.bands.findIndex((b) => b.name === p.name);
    if (i < 0) { netStatus(`${p.name} is not on this waterfall`, true); return; }
    // a spot opens its own decoder: every palette open before closes first
    // (Dan, 2026-12-05) — the RTTY and CW ones and the digital ones
    for (const P of [typeof RttyPal !== 'undefined' ? RttyPal : null, typeof CwPal !== 'undefined' ? CwPal : null, ...DPALS()]) {
      if (P && P.isOpen()) P.close();
    }
    // an FT8/FT4 spot: the FT8 palette on its dial (no audio: WSJT-X's tones)
    if ((p.mode === 'FT8' || p.mode === 'FT4') && typeof Ft8Pal !== 'undefined' && Ft8Pal.openAt(p.hz, p.mode)) return;
    // a JS8 spot: the JS8 palette on its dial (what the frames say)
    if (p.mode === 'JS8' && typeof Js8Pal !== 'undefined' && Js8Pal.openAt(p.hz)) return;
    // a WSPR spot: the WSPR palette on its dial
    if (p.mode === 'WSPR' && typeof WsprPal !== 'undefined' && WsprPal.openAt(p.hz)) return;
    // a JTTY spot: the JTTY palette on its dial, and its sound (Dan,
    // 2026-12-05: nothing was heard — the palette returned before the audio)
    if (p.mode === 'JTTY' && typeof JttyPal !== 'undefined' && JttyPal.openAt(p.hz)) { audioTune(p.hz); return; }
    if (p.zoom) opt.span = LISTEN_SPAN;                // the spot in the middle of 16 kHz
    if (i !== band) { setBand(i, p.hz); send(false); }   // the band first, then the audio in it
    else if (p.zoom) { opt.centre = p.hz; reframe(false); }
    else follow(p.hz);
    audioTune(p.hz);
    // an RTTY spot: the palette decodes it
    if (p.mode === 'RTTY' && typeof RttyPal !== 'undefined' && RttyPal.onSpot()) { openAudioPal(RttyPal); RttyPal.clear(); }
    // a CW spot: DeepCW decodes it in the browser
    if (p.mode === 'CW' && typeof CwPal !== 'undefined' && CwPal.onSpot()) { openAudioPal(CwPal); CwPal.clear(); }
    if (apal()) leftHalf();                            // an open palette covers the right half
  }
  function listen(name, hz, mode) {
    mount();
    // made now, in the click: a browser lets the audio start only from one
    try {
      audioCtx();
    } catch (e) { /* no audio here */ }
    // a palette's mode (FT8/FT4, JS8, WSPR, JTTY) frames its dial itself
    const zoom = !['FT8', 'FT4', 'JS8', 'WSPR', 'JTTY'].includes(mode || '');
    pending = { name, hz: Math.round(hz), mode: mode || '', zoom };
    if (hello && ws && ws.readyState === 1) applyPending();
  }
  // the field: kHz as shown; a number under 100 is MHz, from 100 000 Hz
  function parseFreq(text) {
    const v = Number(String(text).replace(/[\s\u00a0]/g, '').replace(',', '.'));
    if (!Number.isFinite(v) || v <= 0) return 0;
    return v < 100 ? v * 1e6 : v < 100000 ? v * 1000 : v;
  }
  function freqEntered(fi) {
    const hz = Math.round(parseFreq(fi.value));
    if (!hello || !hz) { fi.classList.add('bad'); return; }
    const inBand = (b) => Math.abs(hz - b.centre_hz) < rateOf(b) / 2;
    const i = bandInfo() && inBand(bandInfo()) ? band : hello.bands.findIndex(inBand);
    if (i < 0) { fi.classList.add('bad'); netStatus(`${fmtKhz(hz / 1000, 2)} kHz is in no band here`, true); return; }
    fi.classList.remove('bad');
    pending = { name: hello.bands[i].name, hz };
    applyPending();
    fi.value = fmtKhz(hz / 1000, 2);
  }

  let mounted = false;
  function mount() {
    if (mounted) return;
    mounted = true;
    vis = $('#wf-cv'); vg = vis.getContext('2d');
    cv = document.createElement('canvas'); g = cv.getContext('2d');
    sc = $('#wf-scale'); sg = sc.getContext('2d');
    sp = $('#wf-spec-cv'); spg = sp.getContext('2d');
    rowCv = document.createElement('canvas'); rowCv.height = 1; rowG = rowCv.getContext('2d');
    spanUi();
    $('#wf-rate').innerHTML = RATES.map((r) => `<option value="${r}">${r} rows/s</option>`).join('');
    $('#wf-bw').innerHTML = AOPTS.map(([m, b, l]) => `<option value="${m}:${b}">${l}</option>`).join('');
    $('#wf-bw').value = aoptVal();
    $('#wf-pitch').innerHTML = PITCHES.map((p) => `<option value="${p}">pitch ${p} Hz</option>`).join('');
    $('#wf-pitch').value = String(opt.pitch || 600);
    audioUi();
    smOff();
    bar();
    $('#wf-band').addEventListener('change', (e) => setBand(Number(e.target.value), 0));
    $('#wf-span').addEventListener('change', (e) => { opt.span = Number(e.target.value); reframe(false); });
    $('#wf-rate').addEventListener('change', (e) => { opt.rate = Number(e.target.value); save(); send(); });
    $('#wf-range').addEventListener('input', (e) => { opt.range = Number(e.target.value); save(); bar(); });
    $('#wf-floor').addEventListener('input', (e) => { opt.floor = Number(e.target.value); save(); bar(); });
    // auto: back to the default — 50 dB from black to white, the floor on the noise
    $('#wf-auto').addEventListener('click', () => { opt.range = DEF.range; opt.floor = DEF.floor; save(); bar(); });
    $('#wf-spec').addEventListener('change', (e) => {
      opt.spec = e.target.checked; envelope = null; save(); bar(); size(); drawTop(); send();
    });
    $('#wf-calls').addEventListener('change', (e) => { opt.calls = e.target.checked; save(); bar(); size(); drawTop(); });
    $('#wf-fast').addEventListener('change', (e) => { opt.fast = e.target.checked; save(); fineReset(); send(); bar(); show(); drawTop(); });
    // the wheel zooms around the cursor, a drag pans, a double click centres
    const zoomAt = (x, dir) => {
      const b = bandInfo();
      if (!b) return;
      // smoothly: a notch of the wheel is a quarter in or out, 1 kHz at the least
      const f = hzOf(x), cur = opt.span || rateOf(b);
      const span = Math.max(1000, Math.min(rateOf(b), Math.round(cur * (dir > 0 ? 0.8 : 1.25))));
      opt.span = span >= rateOf(b) ? 0 : span;
      opt.centre = f - (x / W - 0.5) * span;          // the cursor's frequency stays put
      bar();
      reframe(false);
    };
    const xIn = (e) => ((e.clientX - vis.getBoundingClientRect().left) / vis.clientWidth) * W;
    for (const el of [vis, sc]) {
      el.addEventListener('wheel', (e) => { e.preventDefault(); zoomAt(xIn(e), e.deltaY < 0 ? 1 : -1); }, { passive: false });
    }
    // the wheel over the spectrum tunes: a notch a step of 10–100 Hz (finer
    // the closer the zoom), Shift 10 Hz; up is higher. Nothing tuned yet: it
    // starts at the cursor. A touchpad's small moves add up to a notch.
    let tuneAcc = 0;
    sp.addEventListener('wheel', (e) => {
      e.preventDefault();
      const b = bandInfo();
      if (!b || !view.hi) return;
      const d = e.deltaY || e.deltaX;                  // Shift turns the wheel sideways
      tuneAcc += e.deltaMode ? d * 33 : d;
      if (Math.abs(tuneAcc) < 30) return;
      const dir = tuneAcc < 0 ? 1 : -1;
      tuneAcc = 0;
      const hzPx = (view.hi - view.lo) / (sp.clientWidth || W);
      const step = e.shiftKey ? 10 : [10, 20, 50, 100].find((s) => s >= hzPx * 2) || 100;
      const x = ((e.clientX - sp.getBoundingClientRect().left) / sp.clientWidth) * W;
      const f = au.f ? Math.round((au.f + dir * step) / step) * step : Math.round(hzOf(x) / step) * step;
      const half = rateOf(b) / 2;
      audioMove(Math.max(b.centre_hz - half + 100, Math.min(b.centre_hz + half - 100, f)));
    }, { passive: false });
    const fi = $('#wf-freq');
    fi.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') { e.preventDefault(); freqEntered(fi); }
      if (e.key === 'Escape') { fi.classList.remove('bad'); fi.blur(); }
    });
    fi.addEventListener('focus', () => fi.select());
    fi.addEventListener('blur', () => { fi.classList.remove('bad'); audioUi(); });
    let drag = null;
    let down = null;                                   // a press: a click, or the start of a drag
    vis.addEventListener('pointerdown', (e) => {
      down = { x: xIn(e) };
      if (opt.span) drag = { x: xIn(e), c: opt.centre };
      try { vis.setPointerCapture(e.pointerId); } catch (err) { /* not a live pointer */ }
    });
    vis.addEventListener('pointermove', (e) => {
      const x = xIn(e);
      tip(e, hzOf(x));
      if (!drag) return;
      opt.centre = drag.c - ((x - drag.x) / W) * (view.hi - view.lo);
      reframe(false);
    });
    // a click (no drag): listen there
    vis.addEventListener('pointerup', (e) => {
      if (down && Math.abs(xIn(e) - down.x) < 4) audioTune(Math.round(hzOf(xIn(e))));
      down = null; drag = null;
    });
    vis.addEventListener('pointercancel', () => { down = null; drag = null; });
    vis.addEventListener('pointerleave', () => { $('#wf-tip').hidden = true; });
    $('#wf-rtty').addEventListener('click', () => {
      if (typeof RttyPal === 'undefined') return;
      // made in the click: a browser lets the audio start only from one
      try {
        audioCtx();
      } catch (e) { /* no audio here */ }
      if (pal()) RttyPal.close(); else openAudioPal(RttyPal);
    });
    $('#wf-cw').addEventListener('click', () => {
      if (typeof CwPal === 'undefined') return;
      try {                                            // the audio may start only from a click
        audioCtx();
      } catch (e) { /* no audio here */ }
      if (cwp()) CwPal.close(); else openAudioPal(CwPal);
    });
    rttyUi();
    $('#wf-ft8').addEventListener('click', () => { if (typeof Ft8Pal !== 'undefined') Ft8Pal.toggleOn(band); });
    $('#wf-js8').addEventListener('click', () => { if (typeof Js8Pal !== 'undefined') Js8Pal.toggleOn(band); });
    $('#wf-wsprp').addEventListener('click', () => { if (typeof WsprPal !== 'undefined') WsprPal.toggleOn(band); });
    $('#wf-jtty').addEventListener('click', () => { if (typeof JttyPal !== 'undefined') JttyPal.toggleOn(band); });
    ft8Ui();
    const panelToggle = () => { panelOpen = !panelOpen; panelUi(); phaseUi(); phaseFetch(); };
    $('#wf-phase').addEventListener('click', panelToggle);
    $('#pp-close').addEventListener('click', panelToggle);
    // the palette moves by its head (within the tab), and stays where it was put
    {
      const p = $('#wf-phase-panel'), head = $('#pp-head');
      let drag = null;
      head.addEventListener('pointerdown', (e) => {
        if (e.target.closest('button')) return;
        const host = p.offsetParent || document.body, hr = host.getBoundingClientRect(), r = p.getBoundingClientRect();
        drag = { dx: e.clientX - r.left, dy: e.clientY - r.top, hr };
        head.setPointerCapture(e.pointerId);
      });
      head.addEventListener('pointermove', (e) => {
        if (!drag) return;
        const x = Math.max(0, Math.min(drag.hr.width - 60, e.clientX - drag.hr.left - drag.dx));
        const y = Math.max(0, e.clientY - drag.hr.top - drag.dy);
        p.style.left = `${x}px`; p.style.top = `${y}px`; p.style.right = 'auto';
      });
      const drop = () => { drag = null; };
      head.addEventListener('pointerup', drop);
      head.addEventListener('pointercancel', drop);
    }
    $('#pp-expert').addEventListener('toggle', () => { if ($('#pp-expert').open) drawVec(); });
    $('#pp-edit').addEventListener('change', drawVec);
    $('#pp-scope').addEventListener('click', (e) => {
      if (e.target.id !== 'pp-goto') return;
      e.preventDefault();
      // the page's own (app.js) — show() here is this picture's redraw
      if (typeof window.show === 'function') window.show('settings');
      if (typeof window.showPane === 'function') window.showPane('bands');
    });
    // the monitor: a click stays, the A or B key held down is a quick listen
    $('#wf-mon').addEventListener('click', (e) => {
      const k = e.target.dataset && e.target.dataset.src;
      if (!k || e.target.disabled) return;
      mon = k; monHeld = '';
      monSend();
    });
    const typing = (t) => !!t && (t.isContentEditable || /^(INPUT|TEXTAREA|SELECT)$/.test(t.tagName));
    document.addEventListener('keydown', (e) => {
      if (!active || away || e.repeat || e.ctrlKey || e.metaKey || e.altKey || typing(e.target)) return;
      const k = e.key.toLowerCase();
      if ((k !== 'a' && k !== 'b') || !phaseOf() || phaseOf().b_missing || monHeld === k) return;
      monHeld = k;
      monSend();
    });
    const monRelease = (e) => {
      if (!monHeld || (e && e.key && e.key.toLowerCase() !== monHeld)) return;
      monHeld = '';
      monSend();
    };
    document.addEventListener('keyup', monRelease);
    window.addEventListener('blur', () => monRelease());
    // the wheel over the fixed weight's fields: a step (Shift: ten of them)
    for (const [id, st] of [['#pp-gain', 0.1], ['#pp-phase', 1]]) {
      $(id).addEventListener('wheel', (e) => {
        if ($(id).disabled) return;
        e.preventDefault();
        $(id).value = (Number($(id).value) + (e.deltaY < 0 ? 1 : -1) * st * (e.shiftKey ? 10 : 1)).toFixed(1);
        fixedChanged();
      }, { passive: false });
    }
    // the picture's own settings, under ⚙
    {
      const btn = $('#wf-view-more'), pop = $('#wf-view-pop');
      const set = (on) => { pop.hidden = !on; btn.setAttribute('aria-expanded', String(on)); btn.classList.toggle('on', on); };
      btn.addEventListener('click', (e) => { e.stopPropagation(); set(pop.hidden); });
      document.addEventListener('click', (e) => { if (!pop.hidden && !pop.contains(e.target)) set(false); });
      document.addEventListener('keydown', (e) => { if (e.key === 'Escape') set(false); });
    }
    // the first look: what the mouse does here, once
    {
      const hint = $('#wf-hint'), box = $('#wf-box');
      let seen = false;
      try { seen = !!localStorage.getItem('skwfhint'); } catch (e) { seen = true; }
      if (!seen) {
        hint.hidden = false;
        const done = () => {
          if (hint.hidden) return;
          hint.hidden = true;
          try { localStorage.setItem('skwfhint', '1'); } catch (e) { /* private mode */ }
        };
        $('#wf-hint-ok').addEventListener('click', (e) => { e.stopPropagation(); done(); });
        box.addEventListener('pointerdown', done);
        box.addEventListener('wheel', done, { passive: true });
      }
    }
    $('#pp-vec').addEventListener('click', vecClick);
    $('#pp-chan-auto').addEventListener('click', () => vecAuto(false));
    $('#pp-chan-all').addEventListener('click', () => vecAuto(true));
    $('#pp-modes').addEventListener('click', (e) => { const m = e.target.dataset && e.target.dataset.mode; if (m) phaseSend({ mode: m }); });
    $('#pp-fixed').addEventListener('click', (e) => {
      const t = e.target.dataset || {};
      if (t.g) { $('#pp-gain').value = (Number($('#pp-gain').value) + Number(t.g)).toFixed(1); fixedChanged(); }
      if (t.p) { $('#pp-phase').value = (Number($('#pp-phase').value) + Number(t.p)).toFixed(1); fixedChanged(); }
    });
    $('#pp-gain').addEventListener('change', fixedChanged);
    $('#pp-phase').addEventListener('change', fixedChanged);
    $('#pp-adapt').addEventListener('click', () => {
      const d = phaseData;
      if (!d || d.adapt_gain_db == null) return;
      $('#pp-gain').value = d.adapt_gain_db.toFixed(1);
      $('#pp-phase').value = d.adapt_phase_deg.toFixed(1);
      phaseSend({ mode: 'fixed', gain_db: d.adapt_gain_db, phase_deg: d.adapt_phase_deg }, 'the null\'s weight, now fixed for the band');
    });
    $('#pp-store').addEventListener('change', panelUi);
    for (const b of document.querySelectorAll('.pp-m')) {
      b.addEventListener('click', () => {
        const k = Number(b.dataset.m), mem = (phaseData && phaseData.mem) || [];
        if ($('#pp-store').checked) {
          phaseSend({ [`m${k + 1}`]: `${Number($('#pp-gain').value)},${Number($('#pp-phase').value)}` }, `stored in M${k + 1}`);
          $('#pp-store').checked = false;
        } else if (mem[k]) {
          $('#pp-gain').value = mem[k][0].toFixed(1);
          $('#pp-phase').value = mem[k][1].toFixed(1);
          phaseSend({ mode: 'fixed', gain_db: mem[k][0], phase_deg: mem[k][1] }, `M${k + 1} recalled`);
        }
      });
    }
    $('#pp-save').addEventListener('click', () => phaseSend({ action: 'save' }));
    $('#wf-phase-line').addEventListener('change', (e) => { opt.phaseLine = e.target.value; save(); phaseFetch(); });
    phaseUi();
    // a click on a call over the waterfall: listen there (RTTY: the palette too)
    sp.addEventListener('click', (e) => {
      const x = e.clientX - sp.getBoundingClientRect().left;
      let best = null;
      for (const h of callHits) if (Math.abs(h.x - x) <= 6 && (!best || Math.abs(h.x - x) < Math.abs(best.x - x))) best = h;
      if (!best || !opt.calls) return;
      pending = { name: best.s.band, hz: Math.round(best.s.khz * 1000), mode: best.s.mode };
      applyPending();
    });
    sp.addEventListener('mousemove', (e) => {
      const x = e.clientX - sp.getBoundingClientRect().left;
      sp.style.cursor = opt.calls && callHits.some((h) => Math.abs(h.x - x) <= 6) ? 'pointer' : '';
    });
    $('#wf-audio').addEventListener('click', () => {
      if (au.on) audioOff(false); else if (au.f) audioTune(au.f);
    });
    $('#wf-rec').addEventListener('click', () => { if (rec) recStop(); else recStart(); });
    $('#wf-bw').addEventListener('change', (e) => {
      const [m, b] = e.target.value.split(':');
      opt.amode = m;
      if (m === 'cw') opt.abw = Number(b); else opt.wbw = Number(b);
      save();
      if (au.on) audioSend();
      audioUi();
    });
    $('#wf-pitch').addEventListener('change', (e) => {
      opt.pitch = Number(e.target.value); save();
      if (au.on) audioSend();
      audioUi();
    });
    vis.addEventListener('dblclick', (e) => { if (opt.span) { opt.centre = hzOf(xIn(e)); reframe(false); } });
    addEventListener('resize', () => { if (active && size()) { drawScale(); send(); } });
    // the page's own layout moving (the picture over it folding, a line of
    // the bar wrapping) changes the room too, without a resize of the window
    new ResizeObserver(() => { if (active && size()) { drawScale(); send(); } }).observe(document.body);
    setInterval(() => {                              // kB/s, the spots
      if (!active) return;
      const now = Date.now();
      if (ws && ws.readyState === 1) {
        netStatus(`${((bytes / 1024) / ((now - bytesAt) / 1000)).toFixed(1)} kB/s${latText()}`);
        $('#wf-net').title = latTitle();
        // the next ping; one lost (never answered) is forgotten after 10 s
        for (const [k, t] of lat.sent) if (performance.now() - t > 10000) lat.sent.delete(k);
        lat.sent.set(++lat.seq, performance.now());
        ws.send(`p=${lat.seq}`);
      }
      bytes = 0; bytesAt = now;
      if (opt.calls) fetchSpots();
      ft8Ui();                                       // [ft8] on or off: the status says
      phaseUi();                                     // a phased band: Φ, its line, its panel
      phaseFetch();
    }, 2000);
  }

  // Away (another tab, a hidden window) the stream stops after 30 s — the
  // skimmer then computes nothing for this page; back sooner, nothing stopped.
  // Not while listening: the station stays on the air until muted (a pill
  // in the corner says what is heard, mutes it, leads back), then 30 s.
  // Over the pill, a live cut-out of the waterfall: the frequency heard in
  // the middle, 1 kHz either side, two lines at the passband's edges — no
  // spectrum. Meanwhile the socket asks for this window alone (small, the
  // speed chosen); back on the tab, the full picture comes again, history
  // and all.
  const MINI_SPAN = 2000, MINI_H = 80;
  let miniAsked = false, miniFloor = null, mcv = null, mg = null;
  const mini = () => away && au.on && !!au.f;
  function miniWin() {
    const w = Math.max(120, Math.min(600, Math.round((mcv && mcv.clientWidth) || 260)));
    return { lo: au.f - MINI_SPAN / 2, hi: au.f + MINI_SPAN / 2, w };
  }
  function miniRow(px, w, lo, hi) {
    const m = miniWin();
    if (!mg || Math.abs(lo - m.lo) > 1 || Math.abs(hi - m.hi) > 1) return;   // another window's, late
    if (mcv.width !== m.w) { mcv.width = m.w; mcv.height = MINI_H; mg.fillStyle = '#00000c'; mg.fillRect(0, 0, m.w, MINI_H); }
    const sorted = Array.from(px).filter((v) => v > 0).sort((a, b) => a - b);
    if (sorted.length) { const p = sorted[Math.floor(sorted.length * 0.2)]; miniFloor = miniFloor == null ? p : miniFloor * 0.9 + p * 0.1; }
    const dbFloor = (miniFloor || 0) / 2 - 160 - 3 + Number(opt.floor), scale = 255 / opt.range;
    const img = mg.createImageData(w, 1), d = img.data;
    for (let i = 0; i < w; i++) {
      const c = px[i] ? Math.max(0, Math.min(255, Math.round((px[i] / 2 - 160 - dbFloor) * scale))) : 0;
      d[i * 4] = LUT[c * 3]; d[i * 4 + 1] = LUT[c * 3 + 1]; d[i * 4 + 2] = LUT[c * 3 + 2]; d[i * 4 + 3] = 255;
    }
    mg.drawImage(mcv, 0, 0, mcv.width, MINI_H - 1, 0, 1, mcv.width, MINI_H - 1);   // one row down
    const tmp = miniRow.cv || (miniRow.cv = document.createElement('canvas'));
    tmp.width = w; tmp.height = 1;
    tmp.getContext('2d').putImageData(img, 0, 0);
    mg.imageSmoothingEnabled = false;
    mg.drawImage(tmp, 0, 0, w, 1, 0, 0, mcv.width, 1);
  }
  // the cut-out starts with what the waterfall already shows of its 2 kHz
  // (Dan, 2026-12-05: it filled slowly from black): the picture's newest
  // rows, the window's columns, stretched to the cut-out's width
  function miniSeed() {
    if (!mg) return;
    const m = miniWin();
    mcv.width = m.w; mcv.height = MINI_H;
    mg.fillStyle = '#00000c'; mg.fillRect(0, 0, m.w, MINI_H);
    if (!cv || !W || !(view.hi > view.lo)) return;
    const x0 = xOf(m.lo), x1 = xOf(m.hi);
    const s0 = Math.max(0, x0), s1 = Math.min(W, x1);
    if (!(s1 - s0 >= 1)) return;
    const k = m.w / (x1 - x0);                        // cut-out px per picture px
    mg.imageSmoothingEnabled = false;
    mg.drawImage(cv, s0, 0, s1 - s0, Math.min(MINI_H, H), (s0 - x0) * k, 0, (s1 - s0) * k, Math.min(MINI_H, H));
  }
  function awayUi() {
    let el = $('#wf-away');
    if (!el) {
      el = document.createElement('div');
      el.id = 'wf-away';
      el.innerHTML = '<div class="wf-away-mini" title="the frequency heard in the middle, 1 kHz either side; the lines: the passband">' +
        '<canvas height="80"></canvas><i class="pb l"></i><i class="pb r"></i><i class="mid"></i>' +
        '<span class="lo">−1 kHz</span><span class="hi">+1 kHz</span></div>' +
        '<div class="wf-away-btns"><button type="button" class="wf-away-go" title="back to the waterfall"></button>' +
        '<button type="button" class="wf-away-mute" title="stop listening">mute</button></div>';
      el.querySelector('.wf-away-go').addEventListener('click', () => show('waterfall'));
      el.querySelector('.wf-away-mute').addEventListener('click', () => audioOff(false));
      document.body.appendChild(el);
      mcv = el.querySelector('canvas'); mg = mcv.getContext('2d');
    }
    el.hidden = !(away && au.on);
    const b = bandInfo();
    el.querySelector('.wf-away-go').textContent = `listening ${b ? `${b.name} · ` : ''}${fmtKhz(au.f / 1000, 2)} kHz`;
    // the passband's edges, in the cut-out's 2 kHz
    const [plo, phi] = passLH(), at = (f) => Math.max(0, Math.min(100, 50 + ((f - au.f) / MINI_SPAN) * 100));
    el.querySelector('.pb.l').style.left = `${at(plo)}%`;
    el.querySelector('.pb.r').style.left = `${at(phi)}%`;
  }
  function enter() {
    mount();
    const back = miniAsked;                           // the pill's cut-out was streaming
    miniAsked = false;
    away = false;
    awayUi();
    clearTimeout(leaveT);
    active = true;
    size();
    drawScale();
    fetchSpots(true);                                // the last 15 min at once
    connect();
    if (ws && ws.readyState === 1) send(back);        // after the cut-out: the picture so far again
  }
  function close() {
    away = false;
    active = false;
    audioOff(false);
    if (ws) { const s = ws; ws = null; s.close(1000, 'away'); }
  }
  function leave() {
    away = true;
    clearTimeout(leaveT);
    if (au.on) {
      awayUi();
      miniFloor = null;
      miniSeed();
      send();                                          // the cut-out's window
      return;
    }
    leaveT = setTimeout(close, 30000);
  }
  // an audio palette (RTTY, CW) in the right half: the frequency heard moved
  // into the left half when the view is narrower than the band — moved, not
  // zoomed (Dan, 2026-12-04)
  function leftHalf() {
    const f = au.f, b = bandInfo();
    if (!f || !b || !view.hi || !opt.span || opt.span >= rateOf(b)) return;
    const w = view.hi - view.lo;
    if (f > view.lo + w * 0.05 && f < view.lo + w * 0.45) return;
    opt.centre = f + w / 4;
    reframe(false);
  }
  // the palettes' place: the right half of the waterfall (every palette)
  function rightHalf() {
    const r = $('#wf-box') && $('#wf-box').getBoundingClientRect();
    if (!r || !r.width) return null;
    const top = Math.max(r.top, 56) + 8;
    return { x: Math.round(r.left + r.width / 2 + 4), y: Math.round(top), w: Math.round(r.width / 2 - 12),
             h: Math.round(Math.min(r.bottom, innerHeight) - top - 8) };
  }
  return { enter, leave, listen, retune, state, paletteChanged, ft8Opened, ft8Focus, ft8Closed, ft8Ui, ft8Stamp,
           idleDials, rightHalf, leftHalf };
})();
