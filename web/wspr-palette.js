// wspr-palette.js — the WSPR palette over the waterfall: what the skimmer
// decodes on a WSPR dial ([wspr], src/headless/wspr.c — WSJT-X's wsprd, a
// 2-minute cycle at a time), as WSJT-X's WSPR window lists it: UTC, dB, DT,
// the frequency in MHz, the drift, the call, its grid and power. It decodes
// nothing itself (/api/wspr?dial=, the last 3 h).
//
// Opening it puts the dial's window (dial + 1350 … 1650 Hz) in the left half
// of the waterfall and the palette in its right half (as the JS8 one), marks
// each cycle's start (the even minutes) and stands each sender upright on
// its trace in the middle of its cycle; closing it brings the view back. A
// band whose WSPR the skimmer does not decode now opens all the same: its
// window, "not decoded" said (Dan, 2026-11-30: every palette, decoding on or
// off). Opened by WSPR in the waterfall's bar or a click on a WSPR spot.
'use strict';

const WsprPal = (() => {
  const KEY = 'skwspr';
  const MIN_W = 380, MIN_H = 200;
  const CYCLE = 120000;                              // ms: a WSPR-2 cycle
  const KEEP_MS = 3 * 3600 * 1000;                   // what /api/wspr gives (SKIM_WSPR_DECODES_S)
  const mem = (() => { try { return JSON.parse(localStorage.getItem(KEY) || '{}') || {}; } catch (e) { return {}; } })();
  const save = () => { try { localStorage.setItem(KEY, JSON.stringify(mem)); } catch (e) { /* private */ } };
  const wf = () => (typeof Wf !== 'undefined' ? Wf : null);
  const escH = (s) => String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

  let el = null, open = false, dial = null, list = [], since = 0, pollT = 0, busy = false;
  let hl = '', stamped = new Set(), stuck = true, err = '';

  // the dials the skimmer decodes (status.json "wspr"), then the bands'
  // dials it does not decode now (Wf.idleDials)
  function decoded() {
    const w = typeof status !== 'undefined' && status && status.wspr;
    return w && w.on && w.decoder && Array.isArray(w.dials) ? w.dials.map((d) => ({ ...d, mode: 'WSPR' })) : [];
  }
  function dials() {
    const d = decoded(), w = wf();
    return [...d, ...(w && w.idleDials ? w.idleDials('wspr', d) : [])];
  }
  const keyOf = (x) => `${x.t}|${x.call}|${x.freq}`;

  // ---- where it stands -------------------------------------------------------------
  function clampBox() {
    const vw = innerWidth, vh = innerHeight;
    mem.w = Math.max(MIN_W, Math.min(vw - 8, Math.round(mem.w || 460)));
    mem.h = Math.max(MIN_H, Math.min(vh - 8, Math.round(mem.h || 340)));
    if (typeof mem.x !== 'number' || typeof mem.y !== 'number') { mem.x = vw - mem.w - 16; mem.y = 80; }
    mem.x = Math.max(0, Math.min(vw - mem.w, mem.x));
    mem.y = Math.max(0, Math.min(vh - mem.h, mem.y));
  }
  function place() {
    clampBox();
    el.style.left = `${mem.x}px`; el.style.top = `${mem.y}px`;
    el.style.width = `${mem.w}px`; el.style.height = `${mem.h}px`;
  }
  // the waterfall's right half (the dial's window stands in its left half)
  function toRight() {
    const w = wf(), r = w && w.rightHalf ? w.rightHalf() : null;
    if (!r || !el) return;
    Object.assign(mem, { x: r.x, y: r.y, w: Math.max(MIN_W, r.w), h: Math.max(MIN_H, r.h) });
    place();
    save();
  }
  function mountDrag(head) {
    let d = null;
    head.addEventListener('pointerdown', (e) => {
      if (e.target.closest('button, select')) return;
      d = { dx: e.clientX - el.offsetLeft, dy: e.clientY - el.offsetTop };
      try { head.setPointerCapture(e.pointerId); } catch (err2) { /* not a live pointer */ }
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

  // ---- build ----------------------------------------------------------------------
  function build() {
    el = document.createElement('div');
    el.className = 'ft8-pal wspr-pal';
    el.hidden = true;
    el.innerHTML = `
      <div class="fp-head">
        <span class="fp-title">WSPR</span>
        <select class="fp-dial" title="the dial shown (every one ticked is decoded all the time)"></select>
        <span class="fp-state"></span>
        <button type="button" class="fp-close" title="close (the waterfall's view comes back)" aria-label="close">×</button>
      </div>
      <div class="fp-cols"><span>UTC</span><span>dB</span><span>DT</span><span>MHz</span><span>Dr</span><span>call · grid · dBm</span></div>
      <div class="fp-list" aria-live="polite"></div>`;
    document.querySelector('#tab-waterfall').appendChild(el);
    mountDrag(el.querySelector('.fp-head'));
    el.querySelector('.fp-close').addEventListener('click', () => setOpen(false));
    el.querySelector('.fp-dial').addEventListener('change', (e) => {
      const d = dials().find((x) => String(x.dial_hz) === e.target.value);
      if (d) setDial(d);
    });
    const lst = el.querySelector('.fp-list');
    lst.addEventListener('click', (e) => {
      const c = e.target.closest('[data-call]');
      if (!c) return;
      hl = hl === c.dataset.call ? '' : c.dataset.call;
      render();
    });
    lst.addEventListener('scroll', () => { stuck = lst.scrollTop + lst.clientHeight >= lst.scrollHeight - 4; });
    new ResizeObserver(() => {
      if (!open) return;
      mem.w = el.offsetWidth; mem.h = el.offsetHeight;
      save();
    }).observe(el);
    addEventListener('resize', () => { if (open) place(); });
  }

  // ---- the dial -------------------------------------------------------------------
  function dialText(d) {
    return `${d.band} WSPR ${typeof fmtKhz === 'function' ? fmtKhz(d.dial_hz / 1000, 1) : (d.dial_hz / 1000).toFixed(1)}${d.off ? ' · not decoded' : ''}`;
  }
  function dialsUi() {
    const sel = el.querySelector('.fp-dial'), ds = dials();
    const html = ds.map((d) => `<option value="${d.dial_hz}">${escH(dialText(d))}</option>`).join('');
    if (sel.dataset.html !== html) { sel.dataset.html = html; sel.innerHTML = html; }
    if (dial) sel.value = String(dial.dial_hz);
  }
  function setDial(d) {
    dial = d;
    list = []; since = 0; stamped = new Set(); hl = ''; stuck = true;
    mem.dial = d.dial_hz; save();
    dialsUi();
    render();
    const w = wf();
    if (w) w.ft8Focus(d, true);
    toRight();
    poll();
  }

  // ---- the decodes ----------------------------------------------------------------
  async function poll() {
    if (!open || !dial || dial.off || busy) return;
    busy = true;
    try {
      const r = await fetch(`api/wspr?dial=${dial.dial_hz}&since=${since}`, { cache: 'no-store' });
      const d = await r.json();
      if (!r.ok || d.off) throw new Error(d.off ? 'WSPR is off' : (d.error || `HTTP ${r.status}`));
      err = '';
      const have = new Set(list.map(keyOf));
      for (const x of d.decodes || []) {
        if (x.dial !== dial.dial_hz || have.has(keyOf(x))) continue;
        list.push(x);
        since = Math.max(since, x.t);              // a cycle comes whole: the next ask after it
      }
      const old = (d.now || Date.now()) - KEEP_MS;
      list = list.filter((x) => x.t >= old).sort((a, b) => a.t - b.t || a.freq - b.freq);
      render();
      const w = wf();
      if (w) w.ft8Stamp();
    } catch (e) {
      err = e.message || String(e);
      state();
    } finally {
      busy = false;
    }
  }
  const p2 = (n) => String(n).padStart(2, '0');
  const hhmm = (ms) => { const d = new Date(ms); return `${p2(d.getUTCHours())}${p2(d.getUTCMinutes())}`; };
  function render() {
    if (!el) return;
    const lst = el.querySelector('.fp-list');
    if (!dial) { lst.innerHTML = '<p class="fp-empty">no WSPR dial on the bands received</p>'; state(); return; }
    if (dial.off) {
      lst.innerHTML = `<p class="fp-empty">${escH(dial.band)} WSPR is not decoded now — the waterfall shows its window. ` +
        'Settings → Bands & modes → Modes and schedules ticks it (or its schedule has it off now).</p>';
      state();
      return;
    }
    let html = '', cyc = -1;
    for (const x of list) {
      if (x.t !== cyc) {
        cyc = x.t;
        const n = list.filter((y) => y.t === cyc).length;
        html += `<div class="fp-cyc">${hhmm(cyc).replace(/(\d\d)(\d\d)/, '$1:$2')} · ${n}</div>`;
      }
      const cls = hl === x.call ? ' hl' : '';
      html += `<div class="fp-row${cls}" title="${escH(`${x.band} WSPR: ${(x.freq / 1e6).toFixed(6)} MHz, drift ${x.drift} Hz/min`)}">` +
        `<span>${hhmm(x.t)}</span><span>${x.snr}</span><span>${Number(x.dt).toFixed(1)}</span>` +
        `<span>${(x.freq / 1e6).toFixed(6)}</span><span>${x.drift}</span>` +
        `<span class="m"><b data-call="${escH(x.call)}" class="from${x.call === hl ? ' hl' : ''}">${escH(x.call)}</b> ` +
        `${escH(x.grid || '')} ${x.dbm}</span></div>`;
    }
    lst.innerHTML = html || '<p class="fp-empty">nothing decoded in the last 3 h — a cycle takes 2 minutes, its decodes come some 10 s after it</p>';
    if (stuck) lst.scrollTop = lst.scrollHeight;
    state();
  }
  function state() {
    if (!el) return;
    const s = el.querySelector('.fp-state');
    const calls = new Set(list.map((x) => x.call));
    s.textContent = err ? err : dial && dial.off ? 'not decoded' : dial ? `${list.length} in 3 h · ${calls.size} stations${hl ? ` · ${hl}` : ''}` : '';
    s.classList.toggle('bad', !!err);
  }

  // ---- on the waterfall (waterfall.js calls these) --------------------------------
  // a cycle's start (an even minute): a faint line
  function row(g, w, t, prev) {
    if (!open || !dial || !t || !prev) return;
    const p = CYCLE / 1000;
    if (Math.floor(t / p) === Math.floor(prev / p)) return;
    g.fillStyle = 'rgba(224,90,90,.5)';
    for (let x = 0; x < w; x += 6) g.fillRect(x, 0, 3, 1);
  }
  // each decode not yet in the picture: its call upright on its trace, in
  // the middle of its transmission (110.6 s from the cycle's first second)
  function stamp(g, rowTimes, xOf, w) {
    if (!open || !dial || !rowTimes.length) return;
    g.save();
    g.font = '700 11px RC, sans-serif'; g.textAlign = 'center'; g.textBaseline = 'middle';
    for (const x of list) {
      const k = keyOf(x);
      if (stamped.has(k)) continue;
      const mid = (x.t + 1000 + 55300) / 1000;
      let y = -1;
      for (let i = 0; i < rowTimes.length; i++) {
        if (!rowTimes[i]) continue;
        if (rowTimes[i] <= mid) { y = i; break; }
      }
      if (y < 0 || rowTimes[y] < mid - 2) continue;
      stamped.add(k);
      const fx = xOf(x.freq);
      if (fx < -10 || fx > w + 10) continue;
      g.save();
      g.translate(Math.round(fx) + 0.5, y);
      g.rotate(-Math.PI / 2);
      g.lineWidth = 3; g.strokeStyle = 'rgba(0,0,12,.85)'; g.strokeText(x.call, 0, 0);
      g.fillStyle = '#ffb0b0';
      g.fillText(x.call, 0, 0);
      g.restore();
    }
    g.restore();
  }
  function restamp() { stamped = new Set(); }

  // ---- open / close ---------------------------------------------------------------
  function setOpen(v, want) {
    if (!!v === open && !want) return;
    const was = open;
    // one digital palette at a time
    if (v && !was && typeof Ft8Pal !== 'undefined' && Ft8Pal.isOpen()) Ft8Pal.close();
    if (v && !was && typeof Js8Pal !== 'undefined' && Js8Pal.isOpen()) Js8Pal.close();
    if (v && !was && typeof JttyPal !== 'undefined' && JttyPal.isOpen()) JttyPal.close();
    open = !!v;
    if (open && !el) build();
    el.hidden = !open;
    const w = wf();
    if (open) {
      place();
      const ds = dials();
      const d = want || (dial && ds.find((x) => x.dial_hz === dial.dial_hz)) ||
                ds.find((x) => x.dial_hz === mem.dial) || ds[0] || null;
      if (!was && w) w.ft8Opened();
      if (d) setDial(d); else { dial = null; dialsUi(); render(); }
      clearInterval(pollT);
      pollT = setInterval(() => { if (el && !el.hidden) { dialsUi(); poll(); } }, 10000);
    } else {
      clearInterval(pollT);
      if (w) w.ft8Closed();
    }
    if (w) w.ft8Ui();
  }
  // a spot heard at hz: the dial whose window has it
  function openAt(hz) {
    const d = dials().find((x) => hz >= x.lo_hz - 50 && hz <= x.hi_hz + 50);
    if (!d) return false;
    setOpen(true, d);
    return true;
  }
  // the bar's button: the band shown's dial, else any
  function toggleOn(rx) {
    if (open) { setOpen(false); return; }
    const ds = dials();
    setOpen(true, ds.find((x) => x.rx === rx && !x.off) || ds.find((x) => x.rx === rx) || ds[0] || null);
  }

  return {
    isOpen: () => open,
    available: () => decoded().length > 0,
    dial: () => dial,
    close: () => setOpen(false),
    openAt, toggleOn, row, stamp, restamp,
  };
})();
