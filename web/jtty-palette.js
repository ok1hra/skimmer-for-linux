// jtty-palette.js — the JTTY palette over the waterfall: what the skimmer
// decodes on a JTTY dial (ionospotter-jttyd — WSJT-X 3.3's own receiver, every
// message of the calling window, 1200–1800 Hz above the dial), shown with
// WIFILT's receive log (web/jtty/jtty-rxlog.js, unchanged): a line a message
// — UTC, SNR, audio Hz, text — growing in place while its frames arrive.
//
// Opening it puts the dial's window in the waterfall's left half and the
// palette in its right half (as JS8 and WSPR), and stands each sender
// upright on its trace; closing it brings the view back. A band where JTTY
// is not decoded now opens all the same: its window, "not decoded" said.
// Opened by JTTY in the waterfall's bar or a click on a JTTY spot.
'use strict';

const JttyPal = (() => {
  const KEY = 'skjtty';
  const MIN_W = 380, MIN_H = 200;
  const mem = (() => { try { return JSON.parse(localStorage.getItem(KEY) || '{}') || {}; } catch (e) { return {}; } })();
  const save = () => { try { localStorage.setItem(KEY, JSON.stringify(mem)); } catch (e) { /* private */ } };
  const wf = () => (typeof Wf !== 'undefined' ? Wf : null);
  const escH = (s) => String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

  let el = null, open = false, dial = null, since = 0, pollT = 0, busy = false, err = '';
  let store = null, view = null, stamped = new Set();

  function decoded() {
    const j = typeof status !== 'undefined' && status && status.jtty;
    return j && j.on && j.decoder && Array.isArray(j.dials) ? j.dials : [];
  }
  function dials() {
    const d = decoded(), w = wf();
    return [...d, ...(w && w.idleDials ? w.idleDials('jtty', d) : [])];
  }

  // ---- where it stands -------------------------------------------------------------
  function clampBox() {
    const vw = innerWidth, vh = innerHeight;
    mem.w = Math.max(MIN_W, Math.min(vw - 8, Math.round(mem.w || 480)));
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
    el.className = 'ft8-pal jtty-pal';
    el.hidden = true;
    el.innerHTML = `
      <div class="fp-head">
        <span class="fp-title">JTTY</span>
        <select class="fp-dial" title="the dial shown (every one ticked is decoded all the time)"></select>
        <span class="fp-state"></span>
        <button type="button" class="fp-close" title="close (the waterfall's view comes back)" aria-label="close">×</button>
      </div>
      <div class="fp-cols jt-cols"><span>UTC</span><span>dB</span><span>Hz</span><span>message</span></div>
      <div class="fp-list jtty-rx" aria-live="polite"></div>`;
    document.querySelector('#tab-waterfall').appendChild(el);
    mountDrag(el.querySelector('.fp-head'));
    el.querySelector('.fp-close').addEventListener('click', () => setOpen(false));
    el.querySelector('.fp-dial').addEventListener('change', (e) => {
      const d = dials().find((x) => String(x.dial_hz) === e.target.value);
      if (d) setDial(d);
    });
    new ResizeObserver(() => {
      if (!open) return;
      mem.w = el.offsetWidth; mem.h = el.offsetHeight;
      save();
    }).observe(el);
    addEventListener('resize', () => { if (open) place(); });
  }
  function freshLog() {
    if (typeof JttyRxLog === 'undefined') { store = null; view = null; return; }
    const lst = el.querySelector('.fp-list');
    lst.innerHTML = '';
    store = JttyRxLog.createStore();
    view = JttyRxLog.createView({ el: lst, placeholder: 'nothing decoded yet — a frame takes 1.9 s, a message grows frame by frame',
      // a word: a call in the message marked, again to clear it
      onToken: (w) => { el.querySelectorAll('.jtty-tok').forEach((t) => t.classList.toggle('hl', t.textContent === w && !t.classList.contains('hl'))); } });
  }

  // ---- the dial -------------------------------------------------------------------
  function dialText(d) {
    return `${d.band} JTTY ${typeof fmtKhz === 'function' ? fmtKhz(d.dial_hz / 1000, 1) : (d.dial_hz / 1000).toFixed(1)}${d.off ? ' · not decoded' : ''}`;
  }
  function dialsUi() {
    const sel = el.querySelector('.fp-dial'), ds = dials();
    const html = ds.map((d) => `<option value="${d.dial_hz}">${escH(dialText(d))}</option>`).join('');
    if (sel.dataset.html !== html) { sel.dataset.html = html; sel.innerHTML = html; }
    if (dial) sel.value = String(dial.dial_hz);
  }
  function setDial(d) {
    dial = d;
    since = 0; stamped = new Set(); err = '';
    mem.dial = d.dial_hz; save();
    dialsUi();
    freshLog();
    render();
    const w = wf();
    if (w) w.ft8Focus(d, true);
    toRight();
    poll();
  }

  // ---- the messages ---------------------------------------------------------------
  async function poll() {
    if (!open || !dial || dial.off || busy) return;
    busy = true;
    try {
      const r = await fetch(`api/jtty?dial=${dial.dial_hz}&since=${since}`, { cache: 'no-store' });
      const d = await r.json();
      if (!r.ok || d.off) throw new Error(d.off ? 'JTTY is off' : (d.error || `HTTP ${r.status}`));
      err = '';
      const ups = [];
      for (const m of d.messages || []) {
        if (m.dial !== dial.dial_hz) continue;
        since = Math.max(since, m.updated);
        // the receive log's update: WSJT-X's fields, the time it began
        ups.push({ id: m.id, audioHz: m.audioHz, snr: m.snr, text: m.text, complete: m.complete, status: m.status,
                   firstSeenMs: m.startT, latestT: m.latestT, call: m.call });
      }
      if (store && ups.length) {
        for (const m of store.apply(ups)) { m.firstSeenMs = m.startT || m.firstSeenMs; view.upsert(m); }
      }
      state();
      const w = wf();
      if (w && ups.length) w.ft8Stamp();
    } catch (e) {
      err = e.message || String(e);
      state();
    } finally {
      busy = false;
    }
  }
  function render() {
    if (!el) return;
    const lst = el.querySelector('.fp-list');
    if (!dial) { lst.innerHTML = '<p class="fp-empty">no JTTY dial on the bands received</p>'; state(); return; }
    if (dial.off) {
      lst.innerHTML = `<p class="fp-empty">${escH(dial.band)} JTTY is not decoded now — the waterfall shows its window. ` +
        'Settings → Bands & modes → Modes and schedules ticks it (or its schedule has it off now).</p>';
      state();
      return;
    }
    if (!store) lst.innerHTML = '<p class="fp-empty">the JTTY receive log module is missing</p>';
    state();
  }
  function state() {
    if (!el) return;
    const s = el.querySelector('.fp-state');
    const all = store ? store.all() : [];
    const calls = new Set(all.map((m) => m.call).filter(Boolean));
    s.textContent = err ? err : dial && dial.off ? 'not decoded' : dial ? `${all.length} messages · ${calls.size} stations in 15 min` : '';
    s.classList.toggle('bad', !!err);
  }

  // ---- on the waterfall -----------------------------------------------------------
  function row() { /* JTTY has no cycles: no period lines */ }
  // each message with a sender, once: its call upright on its trace where it began
  function stamp(g, rowTimes, xOf, w) {
    if (!open || !dial || !store || !rowTimes.length) return;
    g.save();
    g.font = '700 11px RC, sans-serif'; g.textAlign = 'center'; g.textBaseline = 'middle';
    for (const m of store.all()) {
      if (!m.call || stamped.has(m.id)) continue;
      const at = (m.firstSeenMs + 1000) / 1000;
      let y = -1;
      for (let i = 0; i < rowTimes.length; i++) {
        if (!rowTimes[i]) continue;
        if (rowTimes[i] <= at) { y = i; break; }
      }
      if (y < 0 || rowTimes[y] < at - 2) continue;
      stamped.add(m.id);
      const fx = xOf(dial.dial_hz + m.audioHz + 47);
      if (fx < -10 || fx > w + 10) continue;
      g.save();
      g.translate(Math.round(fx) + 0.5, y);
      g.rotate(-Math.PI / 2);
      g.lineWidth = 3; g.strokeStyle = 'rgba(0,0,12,.85)'; g.strokeText(m.call, 0, 0);
      g.fillStyle = '#9ff5e6';
      g.fillText(m.call, 0, 0);
      g.restore();
    }
    g.restore();
  }
  function restamp() { stamped = new Set(); }

  // ---- open / close ---------------------------------------------------------------
  function setOpen(v, want) {
    if (!!v === open && !want) return;
    const was = open;
    for (const P of [typeof Ft8Pal !== 'undefined' ? Ft8Pal : null, typeof Js8Pal !== 'undefined' ? Js8Pal : null,
      typeof WsprPal !== 'undefined' ? WsprPal : null]) { if (v && !was && P && P.isOpen()) P.close(); }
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
      pollT = setInterval(() => { if (el && !el.hidden) { dialsUi(); poll(); } }, 2000);
    } else {
      clearInterval(pollT);
      if (w) w.ft8Closed();
    }
    if (w) w.ft8Ui();
  }
  function openAt(hz) {
    const d = dials().find((x) => hz >= x.lo_hz - 50 && hz <= x.hi_hz + 50);
    if (!d) return false;
    setOpen(true, d);
    return true;
  }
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
