// link.js — IonoSpotter's link to another web application in the same
// browser (docs/LINK.md; [link] in the config, Settings → Spots out).
//
// Two pages of different origins cannot read each other. What they can do
// is post messages to a window they hold: an iframe they made, a window
// they opened, the window that opened them. So the link has two shapes:
//   - the BRIDGE: the application puts this spotter's link.html into an
//     iframe (a hidden one will do). The bridge is the spotter's own page:
//     it asks for the spots as the page does and posts them to its parent.
//   - the PAGE: IonoSpotter's page and the application, one opened by the
//     other (the header's link here, window.open there). The page posts the
//     spots and the spot its user picked, and shows a frequency it is asked.
// A message is { ionospotter: 1, type, … }. The link posts "ready" to the
// windows it can see once it has loaded; the application says "hello", and
// from then on gets what it asked for. Only the origins of [link] are
// answered, and every answer is addressed to its origin alone.
//
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';

const IonoLink = (() => {
  const V = 1, POLL_MS = 10000, KEEP_S = 3600, BACK_MAX_MIN = 60, PEERS_MAX = 8;
  const MODES = ['CW', 'RTTY', 'FT8', 'FT4', 'JS8', 'WSPR', 'JTTY'];
  let role = 'page', conf = { origins: [], app: null }, hooks = {}, started = false;
  const peers = [];                     // { win, origin, want, app, back }
  const seen = new Map();               // a spot's key → its t
  let recent = [];                      // the last hour's spots as sent, oldest first
  let primed = false, pollT = 0, error = '', infoAt = 0, seatId = '';
  const info = { version: '', call: '', locator: '', bands: [] };
  const refused = new Set();

  const on = () => conf.origins.length > 0;
  const allowed = (o) => conf.origins.includes('*') || conf.origins.includes(o);
  const targets = () => (conf.origins.includes('*') ? ['*'] : conf.origins);
  const changed = () => { if (hooks.change) { try { hooks.change(); } catch (e) { /* the page's */ } } };
  // the bridge is a window of its own: its seat id with every request, as
  // app.js does for the page ([access])
  const get = (url) => fetch(url, { cache: 'no-store', headers: seatId ? { 'X-Sk-Seat': seatId } : {} });

  function post(p, type, body) {
    try {
      p.win.postMessage({ ionospotter: V, type, ...body }, p.origin === 'null' ? '*' : p.origin);
    } catch (e) { /* the window is gone: prune() finds it */ }
  }
  function prune() {
    for (let i = peers.length - 1; i >= 0; i--) {
      let gone = false;
      try { gone = !peers[i].win || peers[i].win.closed; } catch (e) { gone = true; }
      if (gone) { peers.splice(i, 1); changed(); }
    }
    if (!peers.length) { clearTimeout(pollT); pollT = 0; }
  }

  // a spot as the link sends it (docs/LINK.md) from /api/spots' row
  function spotOut(s) {
    const o = { t: s.t, call: s.call, hz: Math.round(s.khz * 1000), mode: s.mode, band: s.band || '',
                snr_db: s.snr, cq: !s.nocq };
    if (s.speed > 0) o.speed = s.speed;                // CW: WPM, RTTY: baud
    if (s.msg) o.msg = s.msg;
    if (s.src) o.source = s.src;                       // a worker's or a peer's name; none: this spotter's own
    return o;
  }
  const keyOf = (s) => `${s.t}|${s.call}|${s.khz}|${s.mode}`;

  // /api/spots' answer (newest first): what is new goes out; a peer that
  // has just said hello gets the minutes it asked for first
  function feed(d) {
    const now = d.now || Date.now() / 1000;
    info.call = d.call || info.call;
    info.locator = d.locator || info.locator;
    const fresh = [];
    for (let i = d.spots.length - 1; i >= 0; i--) {
      const s = d.spots[i], k = keyOf(s);
      if (seen.has(k)) continue;
      seen.set(k, s.t);
      const o = spotOut(s);
      recent.push(o);
      fresh.push(o);
    }
    if (fresh.length) recent.sort((a, b) => a.t - b.t);
    recent = recent.filter((s) => now - s.t <= KEEP_S);
    for (const [k, t] of seen) if (now - t > KEEP_S + 600) seen.delete(k);
    const first = !primed;
    primed = true;
    for (const p of peers) {
      if (!p.want.has('spots')) continue;
      if (p.back !== null) {
        const since = now - p.back * 60;
        post(p, 'spots', { backlog: true, spots: recent.filter((s) => s.t >= since) });
        p.back = null;
      } else if (fresh.length && !first) {
        post(p, 'spots', { spots: fresh });
      }
    }
  }

  function fail(code, text) {
    if (error === code) return;
    error = code;
    if (code) for (const p of peers) post(p, 'error', { error: code, text });
    changed();
  }
  async function poll() {
    clearTimeout(pollT);
    pollT = 0;
    prune();
    if (!peers.length) return;
    try {
      const r = await get(`api/spots?minutes=${primed ? 5 : BACK_MAX_MIN}`);
      if (r.status === 401) fail('login', 'this spotter asks its visitors to sign in: open its page and sign in there');
      else if (r.status === 429) fail('seat', 'this spotter has no free place for another window now');
      else if (!r.ok) fail('offline', `the spotter answered HTTP ${r.status}`);
      else { const was = error; fail(''); feed(await r.json()); if (was) for (const p of peers) post(p, 'spots', { spots: [] }); }
    } catch (e) {
      fail('offline', 'the spotter does not answer');
    }
    if (peers.length) pollT = setTimeout(poll, POLL_MS);
  }

  // what "hello" says of the spotter: its call, locator, version and bands (status.json)
  async function refreshInfo() {
    if (Date.now() - infoAt < 60000) return;
    infoAt = Date.now();
    try {
      const r = await get('status.json');
      if (!r.ok) return;
      const d = await r.json();
      info.version = d.version || '';
      info.call = d.call || info.call;
      info.locator = d.locator || info.locator;
      info.bands = (d.bands || []).filter((b) => b.centre_hz && b.ksps).map((b) => ({ band: b.band,
        lo_hz: Math.round(b.centre_hz - b.ksps * 500), hi_hz: Math.round(b.centre_hz + b.ksps * 500) }));
    } catch (e) { /* hello goes without them */ }
  }

  async function hello(ev) {
    const m = ev.data;
    let p = peers.find((x) => x.win === ev.source);
    if (!p) {
      prune();
      if (peers.length >= PEERS_MAX) return;
      p = { win: ev.source, origin: ev.origin };
      peers.push(p);
    }
    p.origin = ev.origin;
    p.app = typeof m.app === 'string' ? m.app.slice(0, 60) : '';
    const want = Array.isArray(m.want) ? m.want.filter((x) => x === 'spots' || x === 'click') : ['spots', 'click'];
    p.want = new Set(want);
    p.back = Math.max(0, Math.min(BACK_MAX_MIN, Number(m.minutes) || 0));
    changed();
    await refreshInfo();
    post(p, 'hello', { role, version: info.version, spotter: { call: info.call, locator: info.locator }, bands: info.bands,
                       send: role === 'page' ? ['spots', 'click'] : ['spots'], accept: role === 'page' ? ['tune'] : [] });
    if (error) post(p, 'error', { error, text: '' });
    poll();
  }

  function tune(ev) {
    const m = ev.data, p = peers.find((x) => x.win === ev.source);
    if (!p) return;                                    // hello first
    const hz = Number(m.hz), mode = MODES.includes(m.mode) ? m.mode : '';
    let why = '';
    if (!(hz >= 1e5 && hz <= 1e9)) why = 'hz: a frequency in Hz';
    else if (role !== 'page' || !hooks.tune) why = 'the bridge shows nothing: open the spotter\'s page for that';
    else { try { why = hooks.tune(hz, mode) || ''; } catch (e) { why = 'the page could not show it'; } }
    post(p, 'tuned', why ? { hz, ok: false, why } : { hz, ok: true });
  }

  function onMessage(ev) {
    const m = ev.data;
    if (!m || typeof m !== 'object' || m.ionospotter !== V || typeof m.type !== 'string' || !ev.source) return;
    if (!allowed(ev.origin)) {
      if (!refused.has(ev.origin) && refused.size < 20) {
        refused.add(ev.origin);
        console.warn(`IonoSpotter link: ${ev.origin} is not among the applications that may link ([link] origins)`);
        changed();
      }
      return;
    }
    if (m.type === 'hello') hello(ev);
    else if (m.type === 'tune') tune(ev);
    else if (m.type === 'bye') {
      const i = peers.findIndex((x) => x.win === ev.source);
      if (i >= 0) { peers.splice(i, 1); changed(); prune(); }
    }
  }

  // "ready" to a window that may hold an application: it then knows this
  // page is there and of which origin (the message's own)
  function ready(win) {
    if (!win) return;
    for (const o of targets()) {
      try { win.postMessage({ ionospotter: V, type: 'ready', role }, o); } catch (e) { /* not ours to reach */ }
    }
  }

  // o: { role: 'page' | 'bridge', tune(hz, mode) → '' or why not, change() }
  async function start(o) {
    if (started) return;
    started = true;
    role = (o && o.role) || 'page';
    hooks = o || {};
    try {
      const r = await fetch('api/link', { cache: 'no-store' });
      const c = r.ok ? await r.json() : null;
      if (c && Array.isArray(c.origins)) conf = { origins: c.origins, app: c.app || null };
    } catch (e) { /* off */ }
    changed();
    if (!on()) return;
    if (role === 'bridge') {
      const b = new Uint8Array(12);
      try { crypto.getRandomValues(b); } catch (e) { for (let i = 0; i < b.length; i++) b[i] = Math.random() * 256; }
      seatId = Array.from(b, (x) => x.toString(16).padStart(2, '0')).join('');
      window.addEventListener('pagehide', () => {
        try { navigator.sendBeacon('api/seat', new URLSearchParams({ leave: seatId })); } catch (e) { /* none */ }
      });
    }
    window.addEventListener('message', onMessage);
    if (window.parent && window.parent !== window) ready(window.parent);
    let op = null;
    try { op = window.opener; } catch (e) { /* none */ }
    ready(op);
  }

  // the page opened the application itself (the header's link): "ready"
  // until it says hello — its document loads when it loads
  function opened(win) {
    if (!win || !on()) return;
    let n = 0;
    const t = setInterval(() => {
      let gone = false;
      try { gone = win.closed; } catch (e) { gone = true; }
      if (gone || peers.some((p) => p.win === win) || ++n > 60) { clearInterval(t); return; }
      ready(win);
    }, 500);
  }

  // the page's user picked a spot: { call, hz, mode, band }
  function click(s) {
    if (!s || !(s.hz > 0)) return;
    prune();
    for (const p of peers) {
      if (p.want.has('click')) post(p, 'click', { call: s.call || '', hz: Math.round(s.hz), mode: s.mode || '', band: s.band || '' });
    }
  }

  const state = () => ({ on: on(), origins: conf.origins.slice(), app: conf.app, error, refused: [...refused],
                         peers: peers.map((p) => ({ origin: p.origin, app: p.app, want: [...p.want] })) });

  return { start, opened, click, state, version: V };
})();

// link.html: the bridge starts by itself and says what it is doing
if (typeof document !== 'undefined' && document.documentElement.dataset.link === 'bridge') {
  const say = () => {
    const el = document.getElementById('link-state'), s = IonoLink.state();
    if (!el) return;
    el.textContent = !s.on ? 'The link is off: no application is listed in this spotter\'s Settings → Spots out → Link.'
      : `${s.peers.length ? `Linked: ${s.peers.map((p) => p.app ? `${p.app} (${p.origin})` : p.origin).join(', ')}.` : 'No application has said hello yet.'}`
        + (s.error ? ` The spotter's spots do not come (${s.error}).` : '')
        + (s.refused.length ? ` Not listed, not answered: ${s.refused.join(', ')}.` : '');
  };
  IonoLink.start({ role: 'bridge', change: say });
}
