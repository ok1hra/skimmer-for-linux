// ionospotter web page — status, statistics, settings, log.
// Plain JS, no libraries: the page is served by the skimmer itself and must
// work on a LAN with no internet. Everything it shows comes from JSON
// (/status.json, /stats.json, /api/log, /api/config).
'use strict';

const $ = (sel) => document.querySelector(sel);
// a listener on an element that may not be on the page (Settings and Log are
// served only to the addresses that may change settings)
const on = (sel, ev, fn, o) => { const e = document.querySelector(sel); if (e) e.addEventListener(ev, fn, o); };
const esc = (s) => String(s).replace(/[&<>"']/g,
  (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
// ---- this window's seat ([access], Dan 2026-12-04) -------------------------------
// Each window of the page has its own id (kept over a reload, sessionStorage)
// and sends it with every request to this server: a visitor from outside
// holds a seat with it, the waterfall's socket too (?seat=). Closing the
// window gives the seat back at once (a beacon).
const seat = { id: '' };
seat.fresh = () => {
  const b = new Uint8Array(12);
  try { crypto.getRandomValues(b); } catch (e) { for (let i = 0; i < b.length; i++) b[i] = Math.random() * 256; }
  seat.id = Array.from(b, (x) => x.toString(16).padStart(2, '0')).join('');
  try { sessionStorage.setItem('skseat', seat.id); } catch (e) { /* private */ }
};
try { seat.id = sessionStorage.getItem('skseat') || ''; } catch (e) { /* private */ }
if (!/^[0-9a-f]{24}$/.test(seat.id)) seat.fresh();
{
  const f0 = window.fetch.bind(window);
  window.fetch = (url, o = {}) => {
    if (typeof url === 'string' && !/^[a-z]+:/i.test(url)) {
      const h = new Headers(o.headers || {});
      h.set('X-Sk-Seat', seat.id);
      o = { ...o, headers: h };
    }
    return f0(url, o);
  };
}
window.addEventListener('pagehide', () => {
  try { navigator.sendBeacon('api/seat', new URLSearchParams({ leave: seat.id })); } catch (e) { /* none */ }
});
const fmt = (v, d = 0) => (v === undefined || v === null || Number.isNaN(v)) ? '–'
  : Number(v).toLocaleString('en-US', { minimumFractionDigits: d, maximumFractionDigits: d });

// A frequency in kHz the way the shack reads it: a space after the MHz
// ("14 025.3"), everywhere on the page (map.js and dxc.js use it too).
// sep: a no-break space for display, a plain one for an input to edit.
function fmtKhz(khz, d = 1, sep = '\u00a0') {
  if (khz === undefined || khz === null || !Number.isFinite(Number(khz))) return '–';
  const [i, f] = (d === null ? String(Number(khz)) : Number(khz).toFixed(d)).split('.');
  return `${i.replace(/\B(?=(\d{3})+(?!\d))/g, sep)}${f !== undefined ? `.${f}` : ''}`;
}

async function getJSON(url) {
  const r = await fetch(url, { cache: 'no-store' });
  if (r.status === 401 && url !== 'api/visitor') {           // a visitor from outside: sign in first
    visitor.need = true;
    visitor.call = null;
    showVisitor();
    throw new Error('sign in first');
  }
  if (r.status === 429) {                                     // no seat for this window ([access])
    let j = {};
    try { j = await r.json(); } catch (e) { /* none */ }
    if (j.error === 'seat') { accessShow(j); throw new Error('no seat'); }
  }
  if (!r.ok) throw new Error(`${url}: HTTP ${r.status}`);
  return r.json();
}

// ---- visitors from outside the LAN sign in with their call (visitors.h) ----------
// need: this browser must sign in before it gets any data; call: as whom it
// is signed in (null for a client on the LAN, who needs none)
const visitor = { need: false, call: null };
async function visitorCheck() {
  try {
    const v = await getJSON('api/visitor');
    visitor.need = !!v.need;
    visitor.call = v.call || null;
  } catch (e) { /* an old IonoSpotter: no sign-in */ }
  showVisitor();
}
function showVisitor() {
  const box = $('#signin'), was = box.hidden;
  box.hidden = !visitor.need;
  if (visitor.need && was) setTimeout(() => $('#signin-call').focus(), 0);
  const el = $('#visitor');
  el.hidden = !visitor.call;
  el.innerHTML = visitor.call ? `you: <b>${esc(visitor.call)}</b><button type="button" id="visitor-out" ` +
    'title="sign out, or in with another call">change</button>' : '';
}
async function visitorPost(fields) {
  const r = await fetch('api/visitor', { method: 'POST', body: new URLSearchParams(fields),
    headers: { 'Content-Type': 'application/x-www-form-urlencoded' } });
  let j = {};
  try { j = await r.json(); } catch (e) { /* none */ }
  return { ok: r.ok, ...j };
}
on('#signin-form', 'submit', async (e) => {
  e.preventDefault();
  const err = $('#signin-err');
  // the skimmer checks the call (and logs a refusal) — the page only shows why
  const r = await visitorPost({ call: $('#signin-call').value });
  if (!r.ok) {
    err.hidden = false;
    err.textContent = r.error === 'no callsign entered' || /callsign has|not a callsign/.test(r.error || '')
      ? `That is not a callsign — ${r.error}.` : (r.error || 'not signed in');
    $('#signin-call').select();
    return;
  }
  err.hidden = true;
  visitor.need = !!r.need;
  visitor.call = r.call || null;
  showVisitor();
  poll();
  if (tab !== 'status' && tabs[tab] && tabs[tab].enter) tabs[tab].enter();
});
on('#visitor', 'click', async (e) => {
  if (e.target.id !== 'visitor-out') return;
  const r = await visitorPost({ logout: '1' });
  visitor.call = null;
  visitor.need = !!r.need;
  $('#signin-call').value = '';
  showVisitor();
});

// ---- the page's picture (Dan, 2026-11-30) ---------------------------------------
// Unfolded over the top of the page (at most 2/3 of the window — plainly
// something to fold away) and behind the sign-in: the picture a manager
// uploaded in Settings → Station → The page, else the block diagram; the
// words over it are [page] banner_text. Folded or not: this browser's choice.
const banner = { d: null, folded: (() => { try { return localStorage.getItem('skbanner') === 'folded'; } catch (e) { return false; } })() };
async function bannerLoad() {
  try {
    const r = await fetch('api/banner', { cache: 'no-store' });
    banner.d = r.ok ? await r.json() : null;
  } catch (e) { banner.d = null; }
  bannerShow();
  bannerAuto();
}
// the page's words: the first line a title, the lines after it smaller
// (Dan, 2026-12-04); text nodes only — the words are the manager's, not HTML
function bannerWords(el, text) {
  el.textContent = '';
  const t = String(text).replace(/^\s+|\s+$/g, '');
  if (!t) return;
  const nl = t.indexOf('\n'), head = document.createElement('span'), rest = t.slice(nl + 1).replace(/^\s+/, '');
  head.className = 'bw-title';
  head.textContent = nl < 0 ? t : t.slice(0, nl);
  el.appendChild(head);
  if (nl >= 0 && rest) {
    const r = document.createElement('span');
    r.className = 'bw-rest';
    r.textContent = rest;
    el.appendChild(r);
  }
}
function bannerShow() {
  const d = banner.d, url = d ? `url("banner.img?v=${Number(d.v) || 0}")` : 'none';
  for (const el of [$('#banner'), $('#signin'), $('#offline'), $('#bn-prev')]) {
    if (!el) continue;
    el.style.setProperty('--pic', url);
    el.classList.toggle('diagram', !!d && !d.own);    // the diagram whole; a photo fills
  }
  // the unfolded top keeps the photo whole: its height from the photo's aspect
  const bn = $('#banner');
  bn.classList.toggle('photo', !!d && !!d.own);
  if (d && d.own && banner.arFor !== url) {
    banner.arFor = url;
    const im = new Image();
    im.onload = () => {
      if (im.naturalWidth && im.naturalHeight) bn.style.setProperty('--ar', (im.naturalWidth / im.naturalHeight).toFixed(4));
      if (typeof SkMap !== 'undefined' && SkMap.redraw) SkMap.redraw();
    };
    im.src = `banner.img?v=${Number(d.v) || 0}`;
  }
  $('#signin').classList.toggle('pic', !!d);
  $('#offline').classList.toggle('pic', !!d);
  bannerWords($('#banner-text'), (d && d.text) || '');
  $('#banner').hidden = !d || banner.folded;
  // the header's arrow stays while unfolded, turned up (Dan, 2026-12-04)
  const bo = $('#banner-open');
  bo.hidden = !d;
  document.querySelector('header').classList.toggle('has-banner', !!d);
  bo.classList.toggle('up', !banner.folded);
  bo.title = banner.folded ? "unfold the page's top: its picture and its words" : 'fold the picture away (this browser remembers it)';
  bo.setAttribute('aria-label', banner.folded ? 'unfold the picture' : 'fold the picture away');
  if ($('#bn-del')) $('#bn-del').hidden = !(d && d.own);
}
// folding rolls the picture up slowly (its height to 0), never a jump; keep
// = this browser's choice saved (the arrow), else only for this page
function bannerFold(folded, keep = true) {
  clearTimeout(banner.auto);
  if (keep) { try { localStorage.setItem('skbanner', folded ? 'folded' : 'open'); } catch (e) { /* private */ } }
  const bn = $('#banner');
  const done = () => {
    bn.classList.remove('rolling');
    bn.style.height = '';
    banner.folded = folded;
    bannerShow();
    if (typeof SkMap !== 'undefined' && SkMap.redraw) SkMap.redraw();
  };
  if (!folded || bn.hidden || window.matchMedia('(prefers-reduced-motion: reduce)').matches) {
    done();
    if (!folded) bannerAuto();
    return;
  }
  bn.style.height = `${bn.getBoundingClientRect().height}px`;
  void bn.offsetHeight;                             // the height above is where it starts
  bn.classList.add('rolling');
  bn.style.height = '0px';
  let fin = false;
  const end = () => { if (!fin) { fin = true; done(); } };
  bn.addEventListener('transitionend', (e) => { if (e.propertyName === 'height') end(); }, { once: true });
  setTimeout(end, 2500);                            // a transition that never ends (a hidden tab)
}
// unfolded — at the page's first look or by the arrow — it rolls itself up
// after 5 s (Dan, 2026-12-04), not while the mouse is over it; that fold is
// not remembered: the next visit shows the picture again
function bannerAuto() {
  clearTimeout(banner.auto);
  if (banner.folded || !banner.d) return;
  banner.auto = setTimeout(() => {
    if ($('#banner').matches(':hover')) { bannerAuto(); return; }
    bannerFold(true, false);
  }, 5000);
}
on('#banner-close', 'click', () => bannerFold(true));
on('#banner-open', 'click', () => {
  if (!banner.folded) { bannerFold(true); return; }
  bannerFold(false); window.scrollTo({ top: 0 });
});
// the call shows the logo's card as the logo does; anywhere else on the top
// bar but a link, a button or the menu folds/unfolds the picture as the
// arrow (Dan, 2026-12-04)
function brandCard(e) {
  e.preventDefault();
  e.stopPropagation();
  const d = $('#brand-card');
  if (!d || d.open) return;
  if (!d.dataset.filled) {                     /* the small tip's words, as they are */
    $('#brand-card-text').innerHTML = $('#brand-tip').innerHTML;
    d.dataset.filled = '1';
  }
  document.activeElement && document.activeElement.blur && document.activeElement.blur();
  d.showModal();
}
on('#call', 'click', brandCard);
on('.brand', 'click', (e) => { if (!e.target.closest('a')) brandCard(e); });
on('.brand', 'keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') brandCard(e); });
on('#brand-card', 'click', (e) => { if (e.target.id === 'brand-card' || !e.target.closest('a')) $('#brand-card').close(); });
on('header', 'click', (e) => {
  if (e.target.closest('a, button, input, select, label, nav, .brand, #call, #visitor')) return;
  const bo = $('#banner-open');
  if (bo && !bo.hidden) bo.click();
});
// Settings: upload (it takes effect at once — not part of Save), remove
async function bannerPost(body, q = '') {
  const msg = $('#bn-msg');
  msg.textContent = body ? 'uploading…' : '';
  try {
    const r = await fetch(`api/banner${q}`, { method: 'POST', body: body || '' });
    const j = await r.json();
    if (!r.ok) throw new Error(j.error || `HTTP ${r.status}`);
    banner.d = j;
    msg.textContent = q ? 'removed — the block diagram again' : 'uploaded — the page shows it now';
    msg.classList.remove('bad');
  } catch (e) {
    msg.textContent = e.message;
    msg.classList.add('bad');
  }
  bannerShow();
}
on('#bn-up', 'click', () => $('#bn-file').click());
on('#bn-file', 'change', (e) => {
  const f = e.target.files && e.target.files[0];
  e.target.value = '';
  if (!f) return;
  if (banner.d && banner.d.max && f.size > banner.d.max) { $('#bn-msg').textContent = 'larger than 4 MB'; $('#bn-msg').classList.add('bad'); return; }
  bannerPost(f);
});
on('#bn-del', 'click', () => bannerPost(null, '?remove=1'));

// ---- tabs ------------------------------------------------------------------------
const tabs = {};
let tab = 'status';
// the receiver offline (offlineShow, below): want = the card is due
const offline = { fails: 0, dismissed: false, lastSeen: 0, want: false };
function show(name) {
  if (tab !== name && tabs[tab] && tabs[tab].leave) tabs[tab].leave();
  tab = name;
  for (const b of document.querySelectorAll('nav button')) b.classList.toggle('on', b.dataset.tab === name);
  for (const s of document.querySelectorAll('main > section')) s.hidden = s.id !== `tab-${name}`;
  try { sessionStorage.setItem('ionospotter-tab', name); } catch (e) { /* private window */ }
  if (tabs[name] && tabs[name].enter) tabs[name].enter();
  if (typeof Tour !== 'undefined') Tour.sync();         // the "?" on the pages with a tour
  offlineApply();                                       // the offline card never over Settings
}
for (const b of document.querySelectorAll('nav button[data-tab]')) b.addEventListener('click', () => show(b.dataset.tab));
// About: a palette over whatever tab is open (Esc or a click beside it closes it)
on('#about-open', 'click', () => {
  const d = $('#about');
  $('#about-ver').textContent = status && status.version ? `v${status.version}` : '';
  if (!d.open) d.showModal();
});
on('#about-close', 'click', () => $('#about').close());
on('#about', 'click', (e) => { if (e.target === e.currentTarget) e.currentTarget.close(); });

// ---- status ----------------------------------------------------------------------
function age(s) {
  return s < 60 ? `${s} s` : s < 3600 ? `${Math.floor(s / 60)} min` : `${Math.floor(s / 3600)} h`;
}
function uptime(s) {
  const d = Math.floor(s / 86400), h = Math.floor(s / 3600) % 24, m = Math.floor(s / 60) % 60;
  return d ? `${d} d ${h} h` : `${h}:${String(m).padStart(2, '0')}`;
}
function tile(k, v, unit = '') {
  return `<div class="tile"><div class="k">${esc(k)}</div><div class="v">${v}${unit ? ` <small>${esc(unit)}</small>` : ''}</div></div>`;
}

// The bands as decoded, low band first (Settings may list them in any
// order): a band a worker decodes ("worker") is shown with that worker's own
// numbers (its status comes with the hub's), or as waiting.
function bandsDecoded(d) {
  const workers = (d.hub && d.hub.workers) || [];
  return [...d.bands].sort((a, b) => a.centre_hz - b.centre_hz).map((b) => {
    if (!b.worker) return b;
    const w = workers.find((x) => x.name === b.worker);
    const wb = w && w.status && (w.status.bands || []).find((x) => x.band === b.band);
    if (wb) return { ...wb, centre_hz: b.centre_hz, ksps: b.ksps, worker: b.worker };
    const empty = { decoders: 0, active: 0, stations: 0, drops: 0, recent: [], engine: '' };
    return { ...empty, band: b.band, centre_hz: b.centre_hz, ksps: b.ksps, worker: b.worker,
             waiting: true, cw: b.worker_cw, spots: b.remote_spots,
             rtty: b.worker_rtty ? { ...empty, spots: b.remote_spots_rtty } : null };
  });
}

// A band the eye in the ladder leaves out: the DX cluster's band filter
// (one filter for the page: the map, the cluster, the counts, the heat map).
const bandOn = (b) => typeof Dxc === 'undefined' || Dxc.bandOn(b);
const EYE_SVG = (cross) => '<svg viewBox="0 0 24 24" width="17" height="17" aria-hidden="true" fill="none" stroke="currentColor" ' +
  'stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M2 12s3.6-7 10-7 10 7 10 7-3.6 7-10 7S2 12 2 12z"/>' +
  `<circle cx="12" cy="12" r="3"/>${cross ? '<path d="M4 4l16 16"/>' : ''}</svg>`;
const EYE_ON = EYE_SVG(false), EYE_OFF = EYE_SVG(true);

// the CPU temperature's colour: fine, warm, hot
const tempClass = (c) => (c >= 85 ? 'hot' : c >= 70 ? 'warm' : 'cool');

// [feed] address in the header: host:port → a telnet:// link; a URL as it is
// (the server lets telnet://, http:// and https:// through only)
function renderFeedAddress(a) {
  const el = $('#feed-address');
  el.hidden = !a;
  if (!a || el.dataset.a === a) return;
  el.dataset.a = a;
  const url = /^(telnet|https?):\/\//i.test(a) ? a : `telnet://${a}`;
  el.href = url;
  el.innerHTML = `<span class="mut">telnet</span> ${esc(a.replace(/^telnet:\/\//i, ''))}`;
}

// The modes of the band ladder, in its bars' order, each with its colour
// class (m-cw …); whether one is counted is the page's one mode filter,
// kept by dxc.js with the DX cluster's Mode column. The keyboard modes
// first, then the beacons and FT8/FT4 (Dan, 2026-12-05)
const LADDER_MODES = [['CW', 'cw'], ['RTTY', 'rtty'], ['JTTY', 'jtty'], ['JS8', 'js8'], ['WSPR', 'wspr'], ['FT8', 'ft8'], ['FT4', 'ft4']];
const modeOn = (m) => typeof Dxc === 'undefined' || Dxc.modeOn(m);
// a continent the eye over the heat map leaves out (the DX cluster keeps it,
// beside its Country filter): out of the counts, the heat map, the map, the cluster
const contOn = (c) => typeof Dxc === 'undefined' || Dxc.contOn(c);
// the age the map, the ladder and the heat map show (5, 10, 15 or 30 min)
const ladderAgeS = () => (typeof Dxc === 'undefined' ? 30 : Dxc.age()) * 60;
let status = null;
// The antennas on the Red Pitaya's inputs as the user names them ([rp]
// in1_name, in2_name; status.antennas): "IN1 · Beverage NE", or just "IN1";
// a phased band's antenna A is IN1, B is IN2.
const antName = (k) => (status && status.antennas && status.antennas[k]) || '';
const antIn = (k) => (antName(k) ? `IN${k + 1} · ${antName(k)}` : `IN${k + 1}`);
const antAB = (k) => `antenna ${k ? 'B' : 'A'} (${antIn(k)})`;

// the header's CW engine: the default, and any other one with its bands
// ("cw-v3.1 · cw-v4.1 40m 20m") — a band's own engine (cw:v4) is not the default
function engines(d) {
  const other = new Map();
  for (const b of d.bands || []) {
    if (b.cw === false || !b.engine || b.engine === d.engine) continue;
    if (!other.has(b.engine)) other.set(b.engine, []);
    other.get(b.engine).push(b.band);
  }
  return [esc(d.engine || ''), ...[...other].map(([e, bs]) => `${esc(e)} ${bs.map(esc).join(' ')}`)].filter(Boolean).join(' · ');
}
// The CPU load in the header: status.json's cpu_pct is the percent of ONE
// core ("724 %" read as a fault) — shown as the share of the whole machine
// where the status carries its CPU count (cpus), else as cores busy. With
// the helper programs' load in it (cpu_helpers_pct, v0.11.2: the FT8, JS8,
// WSPR and JTTY decoders run beside the spotter's own process — Dan,
// 2026-12-05: "CPU 16 %, 87 °C" was that process alone, the helpers another
// 9 cores); the tip says the two apart. worker: a worker's status in the
// hub's table — the same figure of the worker's machine.
function cpuLoad(d, worker = false) {
  if (d.cpu_pct == null) return null;
  const own = d.cpu_pct, help = d.cpu_helpers_pct > 0 ? d.cpu_helpers_pct : 0, all = own + help;
  const cores = (v) => { const t = fmt(v / 100, 1); return `${t} core${t === '1.0' || t === '1' ? '' : 's'}`; };
  // no reading of the helpers: the first seconds, or a worker older than 0.11.2
  const parts = d.cpu_helpers_pct != null
    ? ` — the spotter's own threads ${cores(own)}, its helper decoders (FT8, JS8, WSPR, JTTY) ${cores(help)} over the last half minute`
    : ' — its own process; the helper decoders (FT8, JS8, WSPR, JTTY) are not in this figure';
  if (d.cpus > 0) {
    return { text: `${fmt(all / d.cpus)} %`,
             tip: `IonoSpotter's load: ${fmt(all / d.cpus)} % of ${worker ? "the worker's" : "this PC's"} ${d.cpus} CPU${d.cpus === 1 ? '' : 's'} (${cores(all)} busy)${parts}` };
  }
  return { text: `${fmt(all / 100, 1)} cores`,
           tip: `IonoSpotter's load on ${worker ? 'the worker' : 'this PC'}: ${cores(all)} busy${parts}` };
}
// The receiver's state in the header, in plain words: "receiving 8 bands",
// or why it does not (status.json offline.why, as the offline card's).
const RADIO_OFF = { busy: 'receiver busy — another program has it', silent: 'receiver does not answer',
  lost: 'stream lost — reconnecting', search: 'looking for the receiver…', hub: 'waiting for the hub\'s signal' };
function radioShort(d) {
  const n = (d.bands || []).length;
  if (d.streaming) return `receiving ${n === 1 ? '1 band' : `${n} bands`}`;
  return (d.offline && RADIO_OFF[d.offline.why]) || 'receiver offline';
}
// A call's country (the map's DXCC), for the readouts' count
const countryOf = (() => {
  const seen = new Map();
  return (call) => {
    if (!seen.has(call)) {
      if (seen.size > 5000) seen.clear();
      const w = typeof SkMap !== 'undefined' && SkMap.locate ? SkMap.locate(call) : null;
      seen.set(call, w ? w.name : '');
    }
    return seen.get(call);
  };
})();
// One sentence of what this page is, for a visitor's first look (Dan,
// 2026-12-05): who runs it, how many bands, which modes — not for a manager
// (Settings is on the page), gone for good on its × (this browser).
const whatIs = { off: (() => { try { return localStorage.getItem('skwhat') === '1'; } catch (e) { return false; } })() };
function renderWhatIs(d, modes) {
  const el = $('#whatis');
  if (!el) return;
  const show = !whatIs.off && !document.getElementById('tab-settings');
  el.hidden = !show;
  if (!show) return;
  const n = (d.bands || []).length;
  const list = modes.length > 1 ? `${modes.slice(0, -1).join(', ')} and ${modes[modes.length - 1]}` : modes[0] || '';
  const html = `<b>IonoSpotter</b>${d.call ? ` at <b>${esc(d.call)}</b>` : ''}${d.locator ? ` (${esc(d.locator)})` : ''}: a receiver that ` +
    `listens to ${n === 1 ? 'one band' : `${n} bands at once`}${list ? ` and decodes ${esc(list)}` : ''} — ` +
    'the map and the list show who it hears right now.';
  if (el.dataset.t !== html) { $('#whatis-text').innerHTML = html; el.dataset.t = html; }
}
on('#whatis-more', 'click', brandCard);            // the logo's card: what it is, whose it is
on('#whatis-close', 'click', () => {
  whatIs.off = true;
  try { localStorage.setItem('skwhat', '1'); } catch (e) { /* private */ }
  $('#whatis').hidden = true;
});
function renderStatus(d) {
  status = d;
  $('#call').textContent = d.call || 'IONOSPOTTER';
  $('#version').textContent = d.locator || (d.version ? `v${d.version}` : '');
  renderFeedAddress(d.feed_address);
  // the VOACAP prediction (voacap.js; the map's layer, the DX cluster's wheel) and its line in Settings → System
  if (typeof Voacap !== 'undefined') Voacap.setStatus(d.voacap, d.locator);
  const vs = $('#voa-state'), vo = d.voacap;
  if (vs) {
    vs.textContent = !vo ? '' : vo.busy ? `computing: ${vo.done} of ${vo.n} DXCC`
      : vo.on ? `the prediction of ${vo.month}: SSN ${vo.ssn} (${vo.ssn_from === 'config' ? 'set here' : vo.ssn_from === 'builtin' ? 'NOAA SWPC, built in — NOAA not reached' : 'NOAA SWPC'}), made ${new Date(vo.made * 1000).toISOString().slice(0, 16).replace('T', ' ')} UTC${vo.why ? ` — ${vo.why}` : ''}`
      : vo.why || 'off';
  }
  // the CPU load and IQ lost come to the LAN only; the temperature to everyone
  const tC = d.cpu_temp_c != null ? `<b class="temp ${tempClass(d.cpu_temp_c)}" title="the hottest CPU sensor: under 70 °C fine, 70–85 °C warm, 85 °C and more hot">${fmt(d.cpu_temp_c)} °C</b>` : '';
  const cpu = cpuLoad(d);
  const nTel = d.feed_port ? d.feed_clients || 0 : 0;
  $('#hdr-stats').innerHTML = (cpu ? `<span title="${esc(cpu.tip)}">CPU <b>${cpu.text}</b>${tC ? ` ${tC}` : ''}</span> `
    : tC ? `<span>CPU ${tC}</span> ` : '') +
    (d.lost_pct != null ? `<span title="IQ packets from the receiver lost on the network, in the last seconds">lost <b>${fmt(d.lost_pct, 3)}%</b></span> ` : '') +
    `<span title="${d.feed_port ? `${fmt(nTel)} client${nTel === 1 ? '' : 's'} on the telnet feed` : 'the telnet feed is off'}">telnet <b>${d.feed_port ? fmt(nTel) : 'off'}</b></span> ` +
    `<span title="the CW decoder">${engines(d)}</span> <span title="IonoSpotter's version">v${esc(d.version || '')}</span>`;
  document.title = `${d.call ? `${d.call} · ` : ''}IonoSpotter`;
  const dot = $('#radio .dot');
  dot.className = `dot ${d.streaming ? 'ok' : 'bad'}`;
  // the receiver in a few words for everyone; the source's own line (its
  // board, streams, clock) in the tip and under Details
  $('#radio-text').textContent = radioShort(d);
  $('#radio').title = d.radio || '';
  // a band's modes: its CW at the top level (when it decodes CW), its RTTY in .rtty
  const modes = bandsDecoded(d).flatMap((b) => [
    ...(b.cw !== false ? [{ ...b, mode: 'CW' }] : []),
    ...(b.rtty ? [{ ...b.rtty, band: b.band, centre_hz: b.centre_hz, ksps: b.ksps, mode: 'RTTY',
                    worker: b.worker, waiting: b.waiting }] : []),
  ]);
  const spots = modes.reduce((a, b) => a + b.spots, 0);
  const workers = (d.hub && d.hub.workers) || [];
  // beside the map: the bands as a ladder — two stacked bars a band, each
  // mode its part in its colour (the legend in the head, in the bars'
  // order): the spots of the age the map shows (CW, RTTY, FT8, FT4, JS8 from
  // the spots list; WSPR its stations decoded), and how busy the decoders are
  // now (CW and RTTY channel decoders reading a signal; FT8/FT4 and JS8 the
  // senders of the last minute; WSPR the stations of its newest cycle) — then where
  // the band goes: a heatmap of the continents heard. A mode whose eye is
  // shut stays in the bar, grey, and leaves the numbers, the heat map, the
  // map and the DX cluster (one filter: dxc.js keeps it).
  const decoded = bandsDecoded(d);
  const ageS = ladderAgeS(), ageMin = ageS / 60;
  const now = Date.now() / 1000;
  // the band's spots that pass the page's filters (the DX cluster's: call,
  // distance, bearing, dB, speed, country, who made it, the age) — the mode
  // and the band left out show their own way: grey in the bars, a shut eye
  const keepMB = new Set(['mode', 'band']);
  const passes = (s, skip) => typeof Dxc === 'undefined' || Dxc.passes(s, skip);
  const per = (band) => window.spots ? window.spots.list.filter((s) => s.band === band && s.age <= ageS && passes(s, keepMB)) : [];
  // a WSPR station: the same filters, less those of a spot (its dB, speed, source)
  const keepW = new Set(['mode', 'band', 'age', 'db', 'speed', 'src']);
  // WSPR, while its decoder runs; FT8/FT4 while theirs does, each mode with a dial
  const wsprOn = !!(d.wspr && d.wspr.on && d.wspr.decoder);
  const wsprRx = new Map(wsprOn ? (d.wspr.rx || []).map((r) => [r.band, r]) : []);
  if (wsprOn) wsprFetch();
  const ft8On = !!(d.ft8 && d.ft8.on && d.ft8.decoder && (d.ft8.dials || []).length);
  const ft8Rx = new Map(ft8On ? (d.ft8.rx || []).map((r) => [r.band, r]) : []);
  const dialModes = new Set(ft8On ? d.ft8.dials.map((x) => x.mode) : []);
  // JS8 while its decoder runs a dial (every submode in one count)
  const js8On = !!(d.js8 && d.js8.on && d.js8.decoder && (d.js8.dials || []).length);
  const js8Rx = new Map(js8On ? (d.js8.rx || []).map((r) => [r.band, r]) : []);
  // JTTY while its decoder runs a dial: active = the senders of 30 min
  const jtOn = !!(d.jtty && d.jtty.on && d.jtty.decoder && (d.jtty.dials || []).length);
  const jtBand = (band) => (jtOn ? d.jtty.dials.some((x) => x.band === band) : false);
  const jtRecent = (band) => (jtOn ? new Set((d.jtty.recent || []).filter((x) => x.band === band).map((x) => x.call)).size : 0);
  const present = LADDER_MODES.filter(([m]) => (m === 'CW' ? decoded.some((b) => b.cw !== false)
    : m === 'RTTY' ? decoded.some((b) => b.rtty) : m === 'WSPR' ? wsprOn : m === 'JS8' ? js8On : m === 'JTTY' ? jtOn : dialModes.has(m)));
  renderWhatIs(d, present.map(([m]) => m));
  const wsprSeen = (band) => (wsprOn && wspr.data && wspr.data.stations
    ? wspr.data.stations.filter((x) => x.seen && now - x.seen[band] <= ageS && passes(x, keepW)).length : 0);
  // per band, per mode: [spots, active]; null = the mode does not run there
  const rows = decoded.map((b) => {
    const sp = per(b.band), rt = b.rtty, fr = ft8Rx.get(b.band), jr = js8Rx.get(b.band), wr = wsprRx.get(b.band);
    const n = (m) => sp.filter((x) => x.mode === m).length;
    const v = {
      CW: b.cw !== false ? [n('CW'), b.paused ? 0 : b.active] : null,
      RTTY: rt ? [n('RTTY'), rt.paused ? 0 : rt.active] : null,
      FT8: fr || n('FT8') ? [n('FT8'), fr ? fr.active_ft8 || 0 : 0] : null,
      FT4: fr || n('FT4') ? [n('FT4'), fr ? fr.active_ft4 || 0 : 0] : null,
      JS8: jr || n('JS8') ? [n('JS8'), jr ? jr.active_js8 || 0 : 0] : null,
      WSPR: wr ? [wsprSeen(b.band), wr.active || 0] : null,
      JTTY: jtBand(b.band) || n('JTTY') ? [n('JTTY'), jtRecent(b.band)] : null,
    };
    return { b, v };
  });
  const total = (v, k) => present.reduce((a, [m]) => a + (v[m] ? v[m][k] : 0), 0);
  const maxSpots = Math.max(1, ...rows.map((r) => total(r.v, 0)));
  const maxAct = Math.max(1, ...rows.map((r) => total(r.v, 1)));
  // the heat map: the modes counted, the bands shown
  // (WSPR's spots — on the map and in the DX cluster since 2026-11-28 — are
  // counted here as its stations, below: not twice)
  const heat = heatByBand(decoded.map((b) => b.band).filter(bandOn), (band) => per(band).filter((x) => x.mode !== 'WSPR' && modeOn(x.mode)),
                          wsprOn && modeOn('WSPR') && wspr.data && wspr.data.stations ? { stations: wspr.data.stations.filter((x) => passes(x, keepW)) } : null, ageS);
  const heatRows = [];
  // the stacked bar and its number (the modes counted); its tip, mode by mode
  const stack = (v, k, max, what, pausedOf) => {
    let counted = 0, all = 0;
    const tip = [], segs = [];
    for (const [m, cls] of present) {
      const x = v[m];
      if (!x) continue;
      const on = modeOn(m), val = x[k], why = pausedOf(m);
      if (on) counted += val;
      all += val;
      tip.push(`${m} ${why ? `OFF ${pausedShort(why)}` : fmt(val)}${on ? '' : ' (left out)'}`);
      if (val) segs.push(`<i class="m-${cls}${on ? '' : ' x'}" style="width:${(100 * val / max).toFixed(1)}%"></i>`);
    }
    const t = esc(`${what}: ${tip.join(' · ') || 'none'}`);
    const of = all !== counted ? `<span class="all">(${fmt(all)})</span>` : '';
    // the active decoders muted, so the spots lead the eye (Dan, 2026-11-27)
    return `<td class="n${k ? ' act' : ' sp'}" title="${t}">${fmt(counted)}${of}</td><td class="bar stack${k ? ' act' : ''}" title="${t}"><span>${segs.join('')}</span></td>`;
  };
  // the head: the columns, and over them the legend — each mode in its
  // colour, in the bars' order, its eye counting it in or out. A mode left
  // out says so under itself, in its own column: "hidden ×", the × (the
  // whole tag) brings it back (v0.11.2 — Dan, 2026-12-05: "filtry (WSPR
  // hidden) a dalsi dej pod wspr s ocickem, at jsou zarovnane"; of three
  // drawn designs he took this one)
  const legend = present.map(([m, cls]) => {
    const on = modeOn(m);
    return `<span class="lg-col"><button type="button" class="lg${on ? '' : ' x'}" data-mode="${m}" aria-pressed="${on}" aria-haspopup="menu" title="${m} ${on
      ? 'counted' : 'left out'} — click: OFF/ON, ONLY ${m}, or ALL the modes (the bands, the heat map, the map and the DX cluster)">${on ? EYE_ON : EYE_OFF}<i class="m-${cls}"></i>${m}</button>` +
      (on ? '' : `<button type="button" class="lg-tag" data-unchip="mode:${m}" aria-label="${m} is hidden: show it again" ` +
        `title="${m} is left out of the map, the bands' counts and the DX cluster — click brings it back">hidden<b>×</b></button>`) + '</span>';
  }).join('');
  const anyModeOff = present.some(([m]) => !modeOn(m));
  const nCols = 2 + 4 + CONT.length + 2 + 1;
  // What else is filtered now, in words, beside the legend (Dan, 2026-12-05:
  // a first look leaves FT8, FT4 and WSPR out, and an eye or a column filter
  // can empty the page without saying why): a chip a restriction, its ×
  // lifts just that one; at their end every filter of the page off at once
  // (Dan, 2026-11-30: the modes, the bands, the continents, the age, the DX
  // cluster's columns). Nothing filtered = nothing there. The legend's own
  // modes say "hidden" under themselves; a chip names only a mode the legend
  // has not — one this spotter does not decode, but its spots carry (a peer's).
  const chipModes = [...new Set(window.spots ? window.spots.list.map((x) => x.mode) : [])].filter((m) => !present.some(([p]) => p === m));
  const chipList = typeof Dxc !== 'undefined' && Dxc.chips ? Dxc.chips(chipModes, true) : [];
  const chips = chipList.length || anyModeOff ? '<div class="lad-chips" role="group" aria-label="the filters on now">' +
    (chipList.length ? `<span class="lc-h">${anyModeOff ? 'also' : 'filtered'}:</span>` : '') +
    chipList.map((c) => `<span class="fchip" title="${esc(c.tip)}">${esc(c.text)}<button type="button" data-unchip="${esc(c.id)}" ` +
      `aria-label="${esc(`remove this filter: ${c.text}`)}">×</button></span>`).join('') +
    '<button type="button" class="small lad-clear" title="every filter off: the modes, the bands, the continents, the age (back to 30 min) and the DX ' +
    'cluster\'s columns — the map, the bands and the cluster show everything again">clear all</button></div>' : '';
  $('#ladder').innerHTML =
    `<tr class="head-row legend-row"><th colspan="2"></th><th colspan="${nCols - 2}" class="l"><div class="lad-top"><div class="lad-legend">${legend}</div>${chips}</div></th></tr>` +
    '<tr class="head-row"><th title="on the map"></th><th class="l">band</th>' +
    `<th colspan="2" class="l" title="the spots of the last ${ageMin} min, mode by mode (WSPR: its stations decoded) — the age is the map's">spots ${ageMin} min</th>` +
    '<th colspan="2" class="l" title="now: CW and RTTY channel decoders reading a signal, FT8/FT4 and JS8 the senders of the last minute, WSPR the stations of its newest cycle">active decoders</th>' +
    '<th class="hm-pad"></th>' + CONT.map((c) => {
      const on = contOn(c);
      return `<th class="hm${on ? '' : ' x'}"><button type="button" data-cont="${c}" aria-pressed="${on}" aria-haspopup="menu" title="${CONT_NAME[c]}: ${on
        ? `the stations heard on the band in the last ${ageMin} min — the modes counted, each call once` : 'left out'}. ` +
        `Click: OFF/ON, ONLY ${CONT_NAME[c]}, or ALL the continents (the bands, the heat map, the map and the DX cluster)">${on ? EYE_ON : EYE_OFF}<span>${c}</span></button></th>`;
    }).join('') + '<th class="hm-pad"></th>' +
    '<th class="l" title="what the band does besides decoding: a worker decodes it, the thermal guard tests it, a mode is paused">status</th></tr>' +
    ladderOrder(rows.map((r) => r.b)).map((b) => {
    const { v } = rows.find((r) => r.b === b);
    // the thermal guard testing this paused band in place of the quietest one
    const pr = d.thermal && d.thermal.probe && d.thermal.probe.band === b.band ? d.thermal.probe : null;
    const cwOn = b.cw !== false, rt = b.rtty;
    const col = typeof SkMap !== 'undefined' ? SkMap.bandColor(b.band) : '';   // the band's own colour
    const pausedOf = (m) => (m === 'CW' ? (cwOn && b.paused) || null : m === 'RTTY' ? (rt && rt.paused) || null : null);
    const off = !bandOn(b.band);
    // a band with every mode paused is grey all along its row — its spots are from before the pause
    const allOff = (cwOn || !!rt) && (!cwOn || !!b.paused) && (!rt || !!rt.paused);
    const trCls = [off ? 'off-map' : '', allOff ? 'paused' : ''].filter(Boolean).join(' ');
    // the status: a worker, the thermal guard's test, a mode paused by the
    // guards (adaptive RTTY's pause is every band's: the readouts say it)
    const st = [];
    if (b.worker) st.push(`${b.waiting ? 'waiting for ' : 'on '}${esc(b.worker)}`);
    if (b.phase && b.phase.b_missing) {
      st.push(`<span class="off-hot" title="phased, but ${esc(antIn(1))} does not come — another program holds IP B (Settings → Bands & modes: both antennas Φ keeps both antennas on IP A); the band decodes ${esc(antIn(0))} alone">Φ off · IN2 missing</span>`);
    } else if (b.phase && b.phase.mode) {
      // the phasing mode now, quietly (Dan, 2026-12-04: "nevýrazným textem,
      // např. ΦMRC"), and what it gives over the better antenna, measured on
      // the stations' own keying; changed in the waterfall = a star, back to
      // the preset once nobody watches the band there; the watchdog's hold
      const PH = { auto: 'Auto', mrc: 'MRC', mvdr: 'MVDR', fixed: 'Fixed', a: 'A', b: 'B' };
      const PHT = { auto: 'Auto: the two antennas added for the most signal, a null only where a steady interferer sits',
        mrc: 'MRC: the two antennas added for the most signal', mvdr: 'MVDR: the station kept, interference nulled',
        fixed: 'Fixed: one weight for the whole band', a: `${antIn(0)} alone, unphased`, b: `${antIn(1)} alone, unphased` };
      const p = b.phase, m = p.mode, one = m === 'a' || m === 'b', wd = p.watchdog;
      const sg = (x) => (x == null ? '—' : `${x > 0 ? '+' : x < 0 ? '−' : ''}${Math.abs(x).toFixed(1)}`);
      if (wd) {
        st.push(`<span class="warn" title="${esc(`the phasing watchdog: over 10 min of stations the combination measured ${sg(wd.gain_db)} dB against the better antenna — `
          + `${b.band} runs on ${antIn(wd.ant === 'b' ? 1 : 0)} alone until ${new Date(wd.until * 1000).toISOString().slice(11, 16)} UTC, then phased again `
          + `(${PH[p.preset] || p.preset})`)}">Φ → ${esc(antIn(wd.ant === 'b' ? 1 : 0))} alone</span>`);
      } else {
        const has = !one && p.meas_db != null && p.meas_n >= 3;
        const cls = has && p.meas_db >= 0.5 ? 'good' : has && p.meas_db <= -0.5 ? 'bad' : '';
        const tip = `phasing: ${PHT[m] || m}` + (p.live
          ? ` — changed in the waterfall; back to ${PH[p.preset] || p.preset} 15 s after nobody watches ${b.band} there`
          : ' (set in Settings → Bands & modes)')
          + (has ? `\nmeasured on ${p.meas_n} stations now: ${sg(p.meas_db)} dB over the better antenna (${sg(p.meas_a_db)} over ${antIn(0)}, ${sg(p.meas_b_db)} over ${antIn(1)})`
            : one ? '' : '\nno station measured now')
          + (!one && p.ref_b != null ? `\nwhere no station is held, and for the digital modes: ${p.ref_b >= 0.5 ? antIn(1) : antIn(0)}` : '');
        st.push(`<span class="ph-mode" title="${esc(tip)}">Φ${PH[m] || esc(m)}${p.live ? '*' : ''}${has ? ` <b class="${cls}">${sg(p.meas_db)} dB</b>` : ''}</span>`);
      }
    }
    if (pr) {
      st.push(`<span class="off-hot" title="paused by the thermal guard; on for ${d.thermal.probe_min} min in place of ` +
        `${esc(pr.vs)} (the band with the fewest spots${pr.vs_rate != null ? `, ${fmt(pr.vs_rate, 1)} a minute` : ''}) until ` +
        `${hmUtc(pr.until)} UTC — with at least 2 spots and more a minute than ${esc(pr.vs)} it stays on, else it is paused again">` +
        `thermal test till ${hmUtc(pr.until)} · ${fmt(pr.spots)} spot${pr.spots === 1 ? '' : 's'}</span>`);
    }
    for (const [m, why] of [['CW', pausedOf('CW')], ['RTTY', pausedOf('RTTY')]]) {
      if (why && why !== 'rtty-adaptive' && !pr) {
        st.push(`<span class="${offClass(why)}" title="${esc(pausedText(why))}">${m} off ${esc(pausedShort(why))}</span>`);
      }
    }
    return `<tr${trCls ? ` class="${trCls}"` : ''}><td class="eye"><button type="button" data-band="${esc(b.band)}" ` +
      `title="${esc(b.band)} ${off ? 'left out' : 'shown'} — click: OFF/ON, ONLY ${esc(b.band)}, or ALL the bands (the map, the DX cluster, the heat map)" ` +
      `aria-pressed="${off ? 'false' : 'true'}" aria-haspopup="menu">${off ? EYE_OFF : EYE_ON}</button></td>` +
      `<td class="b" style="color:${col}">${esc(b.band)}</td>` +
      stack(v, 0, maxSpots, `spots in ${ageMin} min`, () => null) +
      stack(v, 1, maxAct, 'active now', pausedOf) +
      '<td class="hm-pad"></td>' + heatCells(heat.get(b.band), heatRows, allOff, ageMin) + '<td class="hm-pad"></td>' +
      `<td class="w mut">${st.join(' · ')}</td></tr>`;
  }).join('');
  ladderHeat.rows = heatRows;
  drawLadderHeat();
  $('#wspr-link').hidden = !wsprOn;
  // [feed] pskreporter on: the spotter's own reports on PSK Reporter's map —
  // its call, the azimuthal map centred on its square, framed as Dan's link
  // (2026-12-02) frames JO60: the view 27° south and 20° east of the station
  const pk = d.pskreporter, pkOn = !!(pk && pk.on && pk.call);
  if (pkOn) {
    const ll = typeof SkMap !== 'undefined' && SkMap.locToLL ? SkMap.locToLL(pk.locator) : null;
    const q = [`callsign=${encodeURIComponent(pk.call)}`, 'txrx=rx', 'hideunrec=1', 'hidelight=1', 'showsnr=1',
      'monitorfreq=1', 'showlines=1'];
    if (ll) {
      q.push(`azcenter=${encodeURIComponent(String(pk.locator).toLowerCase())}`);
      q.push(`mapCenter=${Math.min(45, Math.max(-45, ll.lat - 27.44)).toFixed(4)},${(((ll.lon + 20.1 + 540) % 360) - 180).toFixed(4)},2.31`);
    }
    $('#pskr-href').href = `https://pskreporter.info/pskmap#preset&${q.join('&')}`;
    $('#pskr-href').title = `PSK Reporter: what ${pk.call} reported (receive side), live`;
  }
  $('#pskr-link').hidden = !pkOn;
  $('#map-links').hidden = !wsprOn && !pkOn;
  const sumDec = (f) => decoded.reduce((a, b) => a + (f(b) || 0), 0);
  const ro = (k, v, tip) => `<span${tip ? ` title="${esc(tip)}"` : ''}>${k} <b>${v}</b></span>`;
  const anyRtty = decoded.some((b) => b.rtty);
  const inAge = rows.reduce((a, r) => a + (!bandOn(r.b.band) ? 0 : present.reduce((x, [m]) => x + (m !== 'WSPR' && modeOn(m) && r.v[m] ? r.v[m][0] : 0), 0)), 0);
  // Under the bands, what a visitor reads (Dan, 2026-12-05): the spots of the
  // age shown, the stations and the countries heard in it — what the page's
  // filters leave, as the map and the DX cluster — and a guard only while it
  // holds something off (it is why a band is grey). The engine room's numbers
  // (decoders, packets, MASTER.SCP, the counts since the start, the telnet
  // feed, the RBN port) are the owner's: under Details, below.
  const heard = window.spots ? window.spots.list.filter((x) => x.age <= ageS && passes(x)) : [];
  const nCalls = new Set(heard.map((x) => x.call)).size;
  const nCountries = new Set(heard.map((x) => countryOf(x.call)).filter(Boolean)).size;
  const th = d.thermal, thActs = !!th && (th.state === 'hot' || (th.shed || []).length > 0);
  $('#readouts').innerHTML = [
    ro(`spots in ${ageMin} min`, fmt(inAge), `the spots of the last ${ageMin} min the filters leave — the modes and bands counted`),
    ro('stations', fmt(nCalls), `the different calls heard in the last ${ageMin} min — the dots on the map`),
    ro('countries', fmt(nCountries), `the DXCC countries those stations are in`),
    ...(d.rtty_adaptive ? [ro('adaptive RTTY', rttyAdaptiveText(d.rtty_adaptive))] : []),
    ...(thActs ? [ro('thermal guard', thermalText(th))] : []),
  ].join('');
  const engineRoom =
    `<dt>receiver</dt><dd>${esc(d.radio || '')}</dd>` +
    `<dt>decoders now</dt><dd>${fmt(sumDec((b) => (b.cw !== false ? b.decoders : 0)))} CW` +
      `${anyRtty ? ` · ${fmt(sumDec((b) => (b.rtty ? b.rtty.decoders : 0)))} RTTY` : ''}</dd>` +
    `<dt>since the start</dt><dd>${uptime(d.uptime_s)} ago · ${fmt(spots)} spots` +
      `${d.feed_port ? ` · ${fmt(d.feed_lines)} telnet lines out` : ''}</dd>` +
    (d.feed_port ? `<dt>telnet now</dt><dd>${fmt(d.feed_clients)} client${d.feed_clients === 1 ? '' : 's'} on :${d.feed_port}</dd>` : '') +
    (d.rbn ? `<dt>RBN now</dt><dd>${fmt(d.rbn.clients)} on :${d.rbn.port} · ${fmt(d.rbn.lines)} sent since the start${d.rbn.delay_s ? ` · held ${d.rbn.delay_s} s` : ''}</dd>` : '') +
    (d.packets_per_s != null ? `<dt>packets</dt><dd>${fmt(d.packets_per_s)}/s</dd>` : '') +
    (d.dict_calls != null ? `<dt>MASTER.SCP</dt><dd>${fmt(d.dict_calls)} calls</dd>` : '') +
    (th ? `<dt>thermal guard</dt><dd>${thermalText(th)}</dd>` : '');

  const head = '<tr><th>band</th><th class="l">mode</th><th>centre kHz</th><th>engine</th><th>decoders</th><th>active</th><th>stations</th><th>spots</th><th>drops</th><th>kS/s</th></tr>';
  // a band that asks for DeepCW and runs v2 (no model or no runtime) says so
  const dc = d.deepcw || {};
  const engineCell = (b) => b.worker
    ? `<td class="${b.waiting ? 'bad' : ''}" title="decoded by the worker ${esc(b.worker)}">` +
      `${b.waiting ? 'waiting for' : `${esc(b.engine)} · on`} <b>${esc(b.worker)}</b></td>`
    : b.mode === 'CW' && b.engine_wanted === 'deepcw' && b.engine !== 'deepcw'
    ? `<td class="bad" title="DeepCW v1 not available: ${esc(dc.fallback || '')}">${esc(b.engine)} · DeepCW v1 not available</td>`
    : b.mode === 'CW' && b.engine_wanted === 'v4' && !String(b.engine || '').startsWith('cw-v4')
    ? `<td class="bad" title="CW v4 not available: ${esc((d.v4 && d.v4.error) || '')}">${esc(b.engine)} · v4 not available</td>`
    : b.paused
    ? `<td class="${offClass(b.paused)}" title="${esc(pausedText(b.paused))}">${esc(b.engine || d.engine)} · OFF ${esc(pausedShort(b.paused))}</td>`
    : `<td>${esc(b.engine || d.engine)}</td>`;
  // a paused mode decodes nothing now: OFF over its live counters (its spots
  // and drops since the start stay — they happened)
  const live = (b, v) => b.paused ? `<td class="${offClass(b.paused)}" title="${esc(pausedText(b.paused))}">OFF</td>` : `<td>${fmt(v)}</td>`;
  // the decoders and, past one, the threads their channels share ([decode] engine_threads)
  const decCell = (b) => b.paused || !(b.threads > 1) ? live(b, b.decoders)
    : `<td title="its channels on ${b.threads} threads ([decode] engine_threads)">${fmt(b.decoders)} <small>×${b.threads}</small></td>`;
  $('#bands').innerHTML = head + ladderOrder(modes).map((b) =>
    `<tr><td>${esc(b.band)}</td><td class="l">${b.mode}</td><td>${fmtKhz(b.centre_hz / 1000, 1)}</td>${engineCell(b)}` +
    `${decCell(b)}${live(b, b.active)}${live(b, b.stations)}` +
    `<td>${fmt(b.spots)}</td><td>${fmt(b.drops)}</td><td>${fmt(b.ksps)}</td></tr>`).join('');

  $('#workers-box').hidden = !workers.length;
  if (workers.length) {
    $('#workers').innerHTML = '<tr><th>worker</th><th class="l">address</th><th class="l">bands</th><th>Mb/s</th>' +
      '<th>dropped</th><th>spots in</th><th>CPU</th></tr>' + workers.map((w) =>
        `<tr><td>${esc(w.name)}</td><td class="l">${esc(w.addr)}</td><td class="l">${w.assigned
          ? esc(w.bands.map((i) => d.bands[i] ? d.bands[i].band : `#${i}`).join(', '))
          : '<span class="mut">none assigned — Settings → Bands & modes → decoded by</span>'}</td>` +
        `<td>${fmt(w.mbps, 1)}</td><td class="${w.dropped ? 'bad' : ''}">${fmt(w.dropped)}</td><td>${fmt(w.spots)}</td>` +
        `${((c) => c ? `<td title="${esc(c.tip)}">${c.text}</td>` : '<td>–</td>')(w.status && cpuLoad(w.status, true))}</tr>`).join('');
  }
  const peers = d.peers || [];
  $('#peers-box').hidden = !peers.length;
  if (peers.length) {
    $('#peers').innerHTML = '<tr><th>feed</th><th class="l">state</th><th>CQ spots in</th><th>lines</th></tr>' +
      peers.map((p) => `<tr><td>${esc(p.host)}</td><td class="l ${p.connected ? 'ok' : 'bad'}">${esc(p.state)}</td>` +
        `<td>${fmt(p.spots)}</td><td>${fmt(p.lines)}</td></tr>`).join('') +
      `<tr><td colspan="4" class="mut">${fmt(d.external_dups)} of their spots dropped as duplicates of what the feed sent already</td></tr>`;
  }

  const p = d.feed_policy, g = d.feed_gate;
  const sw = Object.entries(d.switches || {});
  $('#policy').innerHTML = '<dl class="kv">' + engineRoom +
    `<dt>feed policy</dt><dd>score ≥ ${fmt(p.min_score, 2)}, read ${p.min_hearings}×, settle ${fmt(p.settle_s)} s ` +
    `(unknown calls ${fmt(p.settle_nodict_s)} s), fresh ${fmt(p.fresh_s)} s, fold ${fmt(p.fold_s)} s — ${fmt(p.folded)} folded` +
    `${d.bands.some((b) => b.rtty) ? `; RTTY ${d.feed_rtty ? 'on the feed too' : 'kept off the feed'}` : ''}</dd>` +
    (d.bands.some((b) => b.rtty && b.cw !== false)
      ? `<dt>CW on RTTY</dt><dd>${d.suppress_cw_on_rtty
        ? `kept off the RTTY stations copied now (${fmt(d.bands.reduce((a, b) => a + (b.rtty ? b.rtty.pairs : 0), 0))}) — ` +
          `${fmt(d.bands.reduce((a, b) => a + (b.rtty_suppressed || 0), 0))} CW decodes dropped`
        : `decoded as anywhere else (${fmt(d.bands.reduce((a, b) => a + (b.rtty ? b.rtty.pairs : 0), 0))} RTTY stations copied now)`}</dd>`
      : '') +
    `<dt>learned gate</dt><dd>${g ? `${esc(g.id)} · ${esc(g.mode)} · threshold ${fmt(g.threshold, 2)} · ` +
      `${fmt(g.below)} of ${fmt(g.spots)} below · CW only` : 'off'}</dd>` +
    `<dt>switches</dt><dd>${sw.length ? sw.map(([k, v]) => `${esc(k)}=${esc(v)}`).join('<br>') : 'none'}</dd>` +
    '</dl>';
  $('#updated').textContent = `updated ${d.time}`;

  // the UDP receive buffer (net.core.rmem_max): this PC's users only — the
  // public status carries null; a Red Pitaya's streams want 16 MB
  const rw = $('#rmem-warn');
  const rlow = Number.isFinite(d.rmem_max) && d.rmem_max >= 0 && d.rmem_min && d.rmem_max < d.rmem_min;
  rw.hidden = !rlow;
  if (rlow) {
    rw.innerHTML = `<b class="bad">The UDP buffer is too small for the Red Pitaya</b> — the kernel lets a program buffer ` +
      `${Math.round(d.rmem_max / 1024)} kB (net.core.rmem_max), its streams want ${d.rmem_want >> 20} MB: a short hiccup ` +
      `of this PC loses IQ. Run once as root (it holds at every boot), then restart IonoSpotter:` +
      `<br><code>${esc(d.rmem_command || '')}</code>`;
  }

  const fb = d.bands.filter((b) => b.cw !== false && b.engine_wanted === 'deepcw' && b.engine !== 'deepcw');
  const warn = $('#dcw-warn');
  warn.hidden = !fb.length;
  if (fb.length) {
    warn.innerHTML = `<b class="bad">DeepCW v1 not available</b> — ${fb.map((b) => esc(b.band)).join(', ')} ` +
      `${fb.length === 1 ? 'runs' : 'run'} the v2 decoder instead: ${esc(dc.fallback || '')}. ` +
      (dc.model_ok ? 'The model is in place now — a restart puts it to work.'
                   : 'The model can be fetched under Settings → Decoders.');
  }
  renderDcw(dc);
  renderV4(d.v4);
  renderArchive(d.archive);
  if (tab === 'stats') renderStatsSummary();
}

// The spot archive (Settings): where today's spots go, what was written.
function renderArchive(a) {
  const box = $('#archive-state');
  if (!box) return;
  box.innerHTML = !a ? '<span class="mut">off</span>'
    : !a.dir ? `<span class="bad">not writing: ${esc(a.error || '')}</span>`
    : `<span class="${a.error ? 'bad' : 'ok'}">${a.error ? 'not writing' : 'writing'}</span> ` +
      `<span class="mut">${esc(a.dir)}/</span><b>${esc(a.file)}</b>` +
      `<small class="mut"> · ${fmt(a.written)} spots written since the start${a.waiting ? ` · ${fmt(a.waiting)} waiting` : ''}</small>` +
      (a.error ? `<div class="bad">${esc(a.error)}</div>` : '');
}

// CW v4's compute check (Settings → Decoders): what this machine carries
// (keyed channels in real time from the measured windows/s), what the
// bands asked of it this week, the verdict, a new measurement.
const V4_VERDICT = {
  ok: ['ok', 'enough compute for v4'],
  tight: ['warn', 'v4 fits, with little room — under load the governor pauses the quietest band'],
  short: ['bad', 'not enough compute for v4 on all these bands — the governor will pause bands'],
  unknown: ['mut', 'not measured yet'],
};
function v4Short() { return status && status.v4 && status.v4.verdict === 'short'; }
function v4Chosen() {
  const f = $('#settings');
  if (!f || !f.elements['decode.engine']) return false;
  if (f.elements['decode.engine'].value === 'v4') return true;
  return readBands().some((b) => b.on && b.cw && b.engine === 'v4');
}
function renderV4(v) {
  const box = $('#v4');
  if (!box) return;
  if (!v) { box.innerHTML = ''; box.dataset.html = ''; return; }
  const may = cfg.data && cfg.data.may_change;
  const [cls, say] = V4_VERDICT[v.verdict] || V4_VERDICT.unknown;
  let html = '<div class="k">v4.1 DeepCW · compute check</div>';
  if (v.error) {
    html += `<div class="bad">not available: ${esc(v.error)}</div>`;
  } else {
    html += `<div><b class="${cls}">${esc(say)}</b></div>`;
    if (v.bench_wps > 0) {
      html += `<small>this machine: ${fmt(v.bench_wps)} windows/s on ${fmt(v.bench_threads)} thread${v.bench_threads === 1 ? '' : 's'} ` +
        `(${esc(v.bench_isa)}) = about <b>${fmt(v.capacity)}</b> keyed channels in real time · ` +
        `needed: about <b>${fmt(v.need)}</b> (${v.peak_active == null ? 'no history yet: 150 per CW band'
          : `this week's most CW decoders at once ${fmt(v.peak_active)}, × 1.5`})</small>`;
    }
    if (v.running) {
      const share = v.ticks ? (100 * v.skipped) / v.ticks : 0;
      html += `<small class="mut">running on ${esc(v.runtime || '')} · ${fmt(v.windows)} windows, ` +
        `${fmt(share, 1)} % of them late · ${fmt(v.cpu_s)} s CPU since the start</small>`;
    }
  }
  html += `<div><button type="button" class="small" id="v4-bench"${may && v.bench_state !== 'running' ? '' : ' disabled'}>` +
    `${v.bench_state === 'running' ? 'measuring…' : 'Measure again'}</button></div>`;
  if (box.dataset.html === html) return;
  box.dataset.html = html;
  box.innerHTML = html;
  const go = $('#v4-bench');
  if (go) {
    go.addEventListener('click', async () => {
      go.disabled = true;
      go.textContent = 'measuring…';
      try { await post('api/v4bench', new URLSearchParams()); } catch (err) { go.textContent = err.message; }
    });
  }
}

// The DeepCW model (Settings → Decoders): installed or not, the runtime,
// a fetch with its progress, and the restart that puts a new model to work.
function renderDcw(dc) {
  const box = $('#dcw');
  if (!box || !dc || dc.model === undefined) return;
  const may = cfg.data && cfg.data.may_change;
  const f = dc.fetch || {};
  const short = (dc.commit || '').slice(0, 7);
  let html = '<div class="k">DeepCW v1 model <span class="warn">· not tested with this spotter</span></div>';
  if (f.state === 'running') {
    const pct = f.total ? Math.floor((100 * f.got) / f.total) : 0;
    html += `<div>fetching… ${pct} % <span class="mut">(${fmt(f.got / 1e6, 1)} of ${fmt(f.total / 1e6, 1)} MB)</span></div>` +
      `<progress max="100" value="${pct}"></progress>`;
  } else if (dc.model_ok) {
    html += `<div><span class="ok">installed</span> <span class="mut">· e04/deepcw-engine ${esc(short)} · AGPL-3.0</span></div>`;
    if (dc.wanted && dc.fallback) {
      html += `<div>the bands that ask for it still run v2 — <button type="button" class="small" id="dcw-restart"${may ? '' : ' disabled'}>Restart</button></div>`;
    }
  } else {
    html += `<div><span class="${dc.wanted ? 'bad' : 'mut'}">not installed</span> ` +
      `<button type="button" class="small" id="dcw-fetch"${may ? '' : ' disabled'}>Download (15 MB)</button></div>` +
      `<small>by e04, AGPL-3.0, from <a href="https://github.com/e04/deepcw-engine" target="_blank" rel="noopener">github.com/e04/deepcw-engine</a> ` +
      `at ${esc(short)}, checked against its sha256 · without it a band set to DeepCW runs v2</small>`;
    if (f.state === 'failed') html += `<div class="bad">download failed: ${esc(f.error || '')}</div>`;
  }
  html += `<small class="mut">runtime: ${dc.runtime ? esc(dc.runtime) : (dc.wanted && dc.model_ok && dc.fallback ? esc(dc.fallback) : 'loaded when a band uses DeepCW')}</small>`;
  if (box.dataset.html === html) return;          // no flicker, keep focus
  box.dataset.html = html;
  box.innerHTML = html;
  const go = $('#dcw-fetch');
  if (go) {
    go.addEventListener('click', async () => {
      go.disabled = true;
      try { renderDcw({ ...dc, fetch: { state: 'running', got: 0, total: 0 } }); await post('api/deepcw', new URLSearchParams()); }
      catch (err) { renderDcw({ ...dc, fetch: { state: 'failed', error: err.message } }); }
    });
  }
  const rs = $('#dcw-restart');
  if (rs) rs.addEventListener('click', () => $('#set-restart').click());
}

// Updates (Settings → System → Updates): what runs, the latest release, a version
// downloaded and checked, the file kept from before — and the header's note.
let upd = null, updPoll = 0;
// a unix s as HH:MM UTC
const hmUtc = (t) => { const x = new Date(t * 1000); return `${String(x.getUTCHours()).padStart(2, '0')}:${String(x.getUTCMinutes()).padStart(2, '0')}`; };
const utcMin = (t) => new Date(t * 1000).toISOString().replace('T', ' ').slice(0, 16) + ' UTC';

function updBadge(u) {
  const a = $('#hdr-update');
  if (!a) return;
  const text = u && u.ready ? `update ${u.ready} ready` : u && u.newer && u.latest && u.latest !== u.skip ? `${u.latest} is out` : '';
  a.hidden = !text;
  a.textContent = text;
}

function renderUpd(u) {
  upd = u;
  updBadge(u);
  const box = $('#upd');
  if (!box || !u) return;
  const may = cfg.data && cfg.data.may_change;
  const rows = [];
  rows.push(`<div><span class="k">running</span> <b>${esc(u.version)}${esc(u.build || '')}</b>` +
    (u.appimage ? ` <small class="mut">${esc(u.appimage)}</small>` : '') + '</div>');
  if (u.latest) {
    const page = u.latest_url ? `<a href="${esc(u.latest_url)}" target="_blank" rel="noopener">${esc(u.latest)} ↗</a>` : esc(u.latest);
    rows.push(`<div><span class="k">latest release</span> ${page}` +
      (u.latest_published ? ` <small class="mut">${esc(u.latest_published.slice(0, 10))}</small>` : '') +
      ` ${u.newer ? '<span class="warn">newer</span>' : '<span class="ok">up to date</span>'}</div>`);
  }
  if (u.ready) {
    rows.push(`<div class="ok">${esc(u.ready)} is downloaded and checked — ` +
      (u.mode === 'auto' && !u.why_not ? `goes in at ${String(u.hour_utc).padStart(2, '0')}:00 UTC, or now:` : 'Install now puts it in:') + '</div>');
  }
  if (u.skip && u.skip === u.latest) rows.push(`<div class="warn">${esc(u.skip)} went back here once — not tried again; the next release is</div>`);
  if (u.pending) rows.push(`<div class="mut">updated from ${esc(u.pending)} ${u.installed_at ? utcMin(u.installed_at) : ''} — kept once it has run 15 min</div>`);
  if (u.why_not) rows.push(`<div class="warn">${esc(u.why_not)}</div>`);
  if (u.busy) rows.push('<div>checking…</div>');
  else if (u.result) rows.push(`<div><small class="mut">${u.result_at ? esc(utcMin(u.result_at)) + ': ' : ''}</small>${esc(u.result)}</div>`);
  if (!u.busy && u.mode !== 'off' && u.next_check) rows.push(`<small class="mut">next look ${esc(utcMin(u.next_check))}</small>`);
  if (u.mode === 'off') rows.push('<small class="mut">off: the releases are not looked at (Check now still does)</small>');
  const canInstall = !u.why_not && (u.ready || (u.newer && u.latest !== u.skip));
  rows.push('<div class="upd-btns">' +
    `<button type="button" class="small" id="upd-check"${may && !u.busy ? '' : ' disabled'}>Check now</button>` +
    `<button type="button" class="small primary" id="upd-install"${may && !u.busy && canInstall ? '' : ' disabled'}>Install now</button>` +
    (u.prev ? `<button type="button" class="small" id="upd-back"${may && !u.busy ? '' : ' disabled'}>Back to ${esc(u.prev)}</button>` : '') +
    ' <span id="upd-msg" class="mut"></span></div>');
  const html = rows.join('');
  if (box.dataset.html === html) return;
  box.dataset.html = html;
  box.innerHTML = html;
  on('#upd-check', 'click', () => updAction('check'));
  on('#upd-install', 'click', () => {
    if (cfg.dirty && !confirm('Install and restart without the unsaved changes in the form? They are lost.')) return;
    updAction('install');
  });
  on('#upd-back', 'click', () => {
    if (!confirm(`Put ${u.prev} back in place of ${u.version} and restart? ${u.version} is then not installed again — the next release is.`)) return;
    updAction('rollback');
  });
}

async function loadUpd() {
  if (!$('#hdr-update')) return;                 // not a manager: no such page
  try { renderUpd(await getJSON('api/update')); } catch (e) { /* the next look */ }
  clearTimeout(updPoll);
  if (upd && upd.busy) updPoll = setTimeout(loadUpd, 2000);
}

async function updAction(action) {
  const before = upd ? upd.installed_at : 0;
  try { await post('api/update', new URLSearchParams({ action })); }
  catch (err) { const m = $('#upd-msg'); if (m) m.textContent = err.message; return; }
  if (action === 'rollback') { setDirty(false); await waitRestart('Back to the earlier version'); return; }
  if (action === 'check') { setTimeout(loadUpd, 300); return; }
  // install: at once when staged, else after the download and its checks
  for (let i = 0; i < 600; i++) {
    let u;
    try { u = await getJSON('api/update'); } catch (e) { setDirty(false); await waitRestart('Update'); return; }
    if (u.installed_at !== before) { setDirty(false); await waitRestart('Update'); return; }
    renderUpd(u);
    if (!u.busy) return;                         // landed without an install: the result says why
    await new Promise((r) => setTimeout(r, 1000));
  }
}
on('#hdr-update', 'click', (e) => { e.preventDefault(); show('settings'); setTimeout(() => $('#upd') && $('#upd').scrollIntoView({ block: 'center' }), 200); });
loadUpd();
setInterval(loadUpd, 10 * 60 * 1000);

// The map (and the DX cluster): the spots the feed sent in the last half hour,
// fetched every 10 s while the status page is open. Their age runs on between
// fetches (on the skimmer's clock), and a spot older than 30 min leaves the
// map, the cluster and the ladder at the next poll — also when a fetch fails
// or the page was in another tab for a while.
const SPOT_MAX_AGE_S = 30 * 60;
// centre: the map's (/api/spots: the locator whole on the LAN, a cell of
// 3 × 3 subsquares from outside — the locator's text is its square there)
const spots = { raw: [], list: [], at: 0, skew: 0, locator: '', call: '', centre: null };
window.spots = spots;
let mapMounted = false;
function ageSpots(fresh) {
  const now = Date.now() / 1000 + spots.skew;
  const n = spots.list.length;
  spots.list = spots.raw.map((s) => ({ ...s, age: now - s.t })).filter((s) => s.age <= SPOT_MAX_AGE_S);
  if (fresh || spots.list.length !== n) renderSpots();
}
async function refreshSpots(force) {
  if (!force && Date.now() - spots.at < 10000) { ageSpots(false); return; }
  spots.at = Date.now();
  const d = await getJSON(`api/spots?minutes=${SPOT_MAX_AGE_S / 60}`);
  spots.locator = d.locator;
  spots.centre = d.centre || null;
  spots.call = d.call;
  spots.skew = d.now - Date.now() / 1000;
  spots.raw = d.spots;
  ageSpots(true);
  if (status) renderStatus(status);   // the ladder and readouts count these spots
}
// The DX cluster filters the spots; the map draws what the filters leave, the
// row clicked marked on it.
// The DX cluster: under the band ladder beside the map on a wide page, under
// the map on a narrow one.
const wideDxc = matchMedia('(min-width: 1400px)');
function placeDxc() {
  const el = $('#dxc'), side = $('.st-side'), top = $('.st-top');
  if (wideDxc.matches) {
    if (el.parentNode !== side) { side.appendChild(el); el.classList.remove('pad'); el.classList.add('side'); }
  } else if (el.parentNode === side) {
    top.after(el); el.classList.add('pad'); el.classList.remove('side');
  }
}
wideDxc.addEventListener('change', placeDxc);
placeDxc();

// The line between the map and the rest: dragged, it sets the map's width
// (kept in the browser).
(() => {
  const top = $('.st-top'), handle = $('#st-split');
  const set = (px) => {
    const w = Math.round(Math.max(300, Math.min(top.clientWidth - 360, px)));
    top.style.gridTemplateColumns = `${w}px 1fr`;
    return w;
  };
  let kept = 0;
  try { kept = Number(localStorage.getItem('ionospotter-mapw')) || 0; } catch (e) { /* private */ }
  if (kept) set(kept);
  let dragging = false, raf = 0;
  handle.addEventListener('pointerdown', (e) => { dragging = true; handle.classList.add('on'); handle.setPointerCapture(e.pointerId); e.preventDefault(); });
  handle.addEventListener('pointermove', (e) => {
    if (!dragging) return;
    const w = set(e.clientX - top.getBoundingClientRect().left);
    cancelAnimationFrame(raf);
    raf = requestAnimationFrame(() => { if (typeof SkMap !== 'undefined') SkMap.redraw(); toTop(); });
    try { localStorage.setItem('ionospotter-mapw', String(w)); } catch (err) { /* private */ }
  });
  const end = () => { dragging = false; handle.classList.remove('on'); };
  handle.addEventListener('pointerup', end);
  handle.addEventListener('pointercancel', end);
  handle.addEventListener('dblclick', () => {                   // back to the default
    top.style.gridTemplateColumns = '';
    try { localStorage.removeItem('ionospotter-mapw'); } catch (err) { /* private */ }
    if (typeof SkMap !== 'undefined') SkMap.redraw();
  });
})();

// Back to the top (Dan, 2026-11-28): once the Status page is scrolled, an
// arrow on the line between the map and the bands, at the window's bottom
// edge — it stays there over the DX cluster below, so the way up is always
// at hand; one column (a narrow window, no line): at the right.
const toTop = (() => {
  const btn = $('#to-top'), map = $('.st-map');
  let raf = 0;
  const place = () => {
    raf = 0;
    if (!btn || !map) return;
    const show = tab === 'status' && window.scrollY > 120;
    btn.hidden = !show;
    if (!show) return;
    const r = map.getBoundingClientRect(), one = getComputedStyle(map).borderRightStyle === 'none' || r.right > innerWidth - 40;
    btn.classList.toggle('one', one);
    btn.style.left = one ? '' : `${Math.round(r.right - 0.5)}px`;
  };
  const ask = () => { if (!raf) raf = requestAnimationFrame(place); };
  addEventListener('scroll', ask, { passive: true });
  addEventListener('resize', ask);
  if (btn) btn.addEventListener('click', () => { window.scrollTo({ top: 0, behavior: 'smooth' }); btn.blur(); });
  return ask;
})();

// What the DX cluster shows goes to the map (its filters are the page's: the
// ladder's eyes and legend, the map's age buttons, the cluster's menus).
const mapShown = { list: [], marked: null };
function mapDraw() {
  if (typeof SkMap === 'undefined') return;
  // a call the feed spotted again (on the same band or another) is one
  // station on the map — at its newest spot; the DX cluster keeps every row
  const last = new Map();
  for (const s of mapShown.list) {
    const o = last.get(s.call);
    if (!o || (s.t != null && o.t != null ? s.t > o.t : s.age < o.age)) last.set(s.call, s);
  }
  SkMap.update([...last.values()].map((s) => ({ ...s, hi: s.call === mapShown.marked, watch: Dxc.watched(s.call) })),
               { locator: spots.locator, centre: spots.centre, call: spots.call, visitor: visitor.call });
}
// A click on an eye (a mode in the legend, a band, a continent over the heat
// map) opens a small menu by it (Dan, 2026-11-28): OFF — this one out (ON
// while it is out), ONLY — this one alone, the rest of its group out, ALL —
// the whole group back. The menu lives in <body>: the ladder is redrawn
// with every status.
const EYE_KIND = {
  mode: { is: (k) => Dxc.modeOn(k), set: (k, v) => Dxc.setMode(k, v), name: (k) => k, all: 'every mode' },
  band: { is: (k) => Dxc.bandOn(k), set: (k, v) => Dxc.setBand(k, v), name: (k) => k, all: 'every band' },
  cont: { is: (k) => Dxc.contOn(k), set: (k, v) => Dxc.setCont(k, v), name: (k) => CONT_NAME[k] || k, all: 'every continent' },
};
let eyeMenu = null;
function closeEyeMenu() { if (eyeMenu) { eyeMenu.remove(); eyeMenu = null; } }
function openEyeMenu(btn, kind, key) {
  closeEyeMenu();
  const K = EYE_KIND[kind], on = K.is(key), name = K.name(key);
  // the group as the ladder shows it: is this one alone, is every one on
  const keys = [...document.querySelectorAll(`#ladder button[data-${kind}]`)].map((b) => b.dataset[kind]);
  const only = on && keys.every((k) => k === key || !K.is(k)), all = keys.every((k) => K.is(k));
  const where = 'the bands, the heat map, the map and the DX cluster';
  eyeMenu = document.createElement('div');
  eyeMenu.className = 'fmenu eyemenu';
  eyeMenu.dataset.kind = kind;
  eyeMenu.dataset.key = key;
  eyeMenu.innerHTML = `<div class="fm-t">${esc(name)}</div><div class="fm-act">` +
    `<button type="button" data-eye="toggle" title="${esc(on ? `leave ${name} out of ${where}` : `count ${name} again`)}">${on ? 'OFF' : 'ON'}</button>` +
    `<button type="button" data-eye="only"${only ? ' class="on"' : ''} title="${esc(`${name} alone: ${K.all} else left out`)}">ONLY</button>` +
    `<button type="button" data-eye="all"${all ? ' class="on"' : ''} title="${esc(`${K.all} counted`)}">ALL</button></div>`;
  document.body.appendChild(eyeMenu);
  const r = btn.getBoundingClientRect();
  eyeMenu.style.left = `${Math.max(8, Math.min(innerWidth - eyeMenu.offsetWidth - 8, r.left + scrollX))}px`;
  eyeMenu.style.top = `${r.bottom + scrollY + 4}px`;
  eyeMenu.querySelector('button').focus({ preventScroll: true });
}
on('#ladder', 'click', (e) => {
  if (e.target.closest('.lad-clear') && typeof Dxc !== 'undefined') { closeEyeMenu(); Dxc.clear(); return; }
  const chip = e.target.closest('button[data-unchip]');
  if (chip && typeof Dxc !== 'undefined') { closeEyeMenu(); Dxc.unchip(chip.dataset.unchip); return; }
  const btn = e.target.closest('button[data-mode], button[data-cont], button[data-band]');
  if (!btn || typeof Dxc === 'undefined') return;
  coachDone('eye');                                 // the eye's tip: the eye is found
  const kind = btn.dataset.mode ? 'mode' : btn.dataset.cont ? 'cont' : 'band', key = btn.dataset[kind];
  if (eyeMenu && eyeMenu.dataset.kind === kind && eyeMenu.dataset.key === key) closeEyeMenu();   // the same eye again
  else openEyeMenu(btn, kind, key);
});
document.addEventListener('click', (e) => {
  if (!eyeMenu) return;
  const t = e.target.closest('button[data-eye]');
  if (t && eyeMenu.contains(t)) {
    const { kind, key } = eyeMenu.dataset, K = EYE_KIND[kind];
    closeEyeMenu();
    if (t.dataset.eye === 'toggle') K.set(key, !K.is(key));       // 'sk-filter' redraws
    else if (t.dataset.eye === 'only') Dxc.setOnly(kind, key);
    else Dxc.setAll(kind);
    return;
  }
  if (!eyeMenu.contains(e.target) && !e.target.closest('#ladder button[data-mode], #ladder button[data-cont], #ladder button[data-band]')) closeEyeMenu();
});
document.addEventListener('keydown', (e) => { if (e.key === 'Escape') closeEyeMenu(); });
// the age the map shows: its buttons, the DX cluster's UTC filter — one setting
function renderAge() {
  const a = typeof Dxc === 'undefined' ? 30 : Dxc.age();
  for (const btn of document.querySelectorAll('#map-age button')) btn.classList.toggle('on', Number(btn.dataset.age) === a);
  const h = $('#ladder-sub');
  if (h) h.textContent = `spots in ${a} min · active decoders · where from`;
}
on('#map-age', 'click', (e) => {
  const btn = e.target.closest('button[data-age]');
  if (btn && typeof Dxc !== 'undefined') Dxc.setAge(Number(btn.dataset.age));
});
// a filter changed (the legend, the age buttons, the DX cluster's menus)
window.addEventListener('sk-filter', () => { renderAge(); if (status) renderStatus(status); });
function renderSpots() {
  if (typeof SkMap === 'undefined' || typeof Dxc === 'undefined') return;
  if (!mapMounted) {
    SkMap.mount($('#skmap'));
    Dxc.mount($('#dxc'), (shown, marked) => {
      mapShown.list = shown; mapShown.marked = marked; mapDraw();
      renderAge();
    });
    mapMounted = true;
    SkMap.update([], { locator: spots.locator, centre: spots.centre, call: spots.call, visitor: visitor.call });   // the centre before the rows
  }
  const bands = status ? topDown(status.bands.map((b) => b.band)) : [];
  const workers = status && status.hub ? status.hub.workers.map((w) => w.name) : [];
  Dxc.update(spots.list, bands, workers);
}

tabs.status = {
  enter() { toTop(); if (status) refreshSpots(true).catch(() => ageSpots(false)); },
  leave() { toTop(); },
  async refresh() {
    renderStatus(await getJSON('status.json'));
    if (tab === 'status') refreshSpots().catch(() => ageSpots(false));
  },
};

// ---- statistics ------------------------------------------------------------------
const stats = { hours: 24, data: null, at: 0, end: null };   // end: unix s, null = now
// the spots chart's y-axis, linear or log (kept in the browser)
stats.logY = (() => { try { return localStorage.getItem('ionospotter-spots-y') === 'log'; } catch (e) { return false; } })();
// … and smoothed (averaged, round areas) or as it is, column by column
stats.smooth = (() => { try { return localStorage.getItem('ionospotter-spots-smooth') !== 'off'; } catch (e) { return true; } })();
function spotsYButtons() {
  for (const b of document.querySelectorAll('#spots-y button')) b.classList.toggle('on', (b.dataset.y === 'log') === stats.logY);
  $('#spots-smooth').classList.toggle('on', stats.smooth);
}
on('#spots-smooth', 'click', () => {
  stats.smooth = !stats.smooth;
  try { localStorage.setItem('ionospotter-spots-smooth', stats.smooth ? 'on' : 'off'); } catch (err) { /* private window */ }
  spotsYButtons();
  renderStats();
});
spotsYButtons();
// the night under the charts (the grey line at the station), on unless turned off
// (charts.js loads deferred, after this file: handed over in renderStats)
stats.night = (() => { try { return localStorage.getItem('ionospotter-stats-night') !== 'off'; } catch (e) { return true; } })();
$('#stats-night').classList.toggle('on', stats.night);
on('#stats-night', 'click', () => {
  stats.night = !stats.night;
  $('#stats-night').classList.toggle('on', stats.night);
  try { localStorage.setItem('ionospotter-stats-night', stats.night ? 'on' : 'off'); } catch (err) { /* private */ }
  renderStats();
});
on('#spots-y', 'click', (e) => {
  const y = e.target.dataset && e.target.dataset.y;
  if (!y) return;
  stats.logY = y === 'log';
  try { localStorage.setItem('ionospotter-spots-y', y); } catch (err) { /* private window */ }
  spotsYButtons();
  renderStats();
});

// Statistics' summary (Dan, 2026-11-28: the tiles were a column of numbers
// each, hard to read): a row a mode — what it does now (live, the status),
// its spots and the calls it decoded in the range (the history); the
// station beside it; and what the decoders let go in the range, so a
// decoder that cannot keep up shows. A paused mode (adaptive RTTY, the
// thermal guard) gets no IQ: its decoders are not counted, the small line
// says how many bands are off and why; every band of a mode off is OFF.
function renderStatsSummary(dd) {
  const d = dd || stats.data, st = status;
  if (!d || !$('#stats-modes')) return;
  const hrs = (d.n * d.step_min) / 60, span = hrs < 48 ? `${fmt(hrs)} h` : `${fmt(hrs / 24)} days`;
  const all = (mm, k) => (mm ? d.bands.reduce((a, b) => a + sum(mm[k][b] || []), 0) : null);
  // now (live): CW and RTTY the channel decoders reading a signal, of those
  // running, the bands and why some are off; FT8/FT4 and JS8 the senders of
  // the last minute; WSPR the stations of its newest cycle
  const live = st ? bandsDecoded(st) : [];
  const cwrt = (list, f) => {
    if (!list.length) return '–';
    const on = list.filter((b) => !f(b).paused), off = list.filter((b) => f(b).paused);
    const whys = [...new Set(off.map((b) => f(b).paused))];
    const offTxt = whys.map((w) => `${off.filter((b) => f(b).paused === w).length} off ${pausedShort(w)}`).join(' · ');
    const n = (g) => on.reduce((a, b) => a + (g(b) || 0), 0);
    const num = on.length ? fmt(n((b) => f(b).active)) : `<span class="${offClass(whys.includes('thermal') ? 'thermal' : whys[0])}">OFF</span>`;
    return `<b>${num}</b><small>${[on.length ? `of ${fmt(n((b) => f(b).decoders))} decoders` : '',
      `${on.length} of ${list.length} band${list.length === 1 ? '' : 's'}`, offTxt].filter(Boolean).join(' · ')}</small>`;
  };
  const rxSum = (o, k) => (o && o.on && o.rx ? o.rx.reduce((a, r) => a + (k(r) || 0), 0) : null);
  const ft8Now = rxSum(st && st.ft8, (r) => (r.active_ft8 || 0) + (r.active_ft4 || 0));
  const js8Now = rxSum(st && st.js8, (r) => r.active_js8);
  const wsNow = rxSum(st && st.wspr, (r) => r.active);
  const w24 = wspr.data && st && st.wspr && st.wspr.on ? wspr.data : null;
  const rows = [
    ['CW', 'cw', live.some((b) => b.cw !== false) || d.cw, cwrt(live.filter((b) => b.cw !== false), (b) => b), d.cw,
      'channel decoders reading running text (not noise) now, of all those running'],
    ['RTTY', 'rtty', live.some((b) => b.rtty) || d.rtty, cwrt(live.filter((b) => b.rtty), (b) => b.rtty), d.rtty,
      'channel decoders reading running text now, of all those running'],
    ['FT8', 'ft8', ft8Now != null || d.ft8, ft8Now == null ? '–' : `<b>${fmt(ft8Now)}</b><small>senders in the last minute</small>`, d.ft8,
      'FT8 and FT4: the stations heard sending in the last minute'],
    ['JS8', 'js8', js8Now != null || d.js8, js8Now == null ? '–' : `<b>${fmt(js8Now)}</b><small>senders in the last minute</small>`, d.js8,
      'JS8, every submode: the stations heard sending in the last minute'],
    ['WSPR', 'wspr', wsNow != null, wsNow == null ? '–' : `<b>${fmt(wsNow)}</b><small>stations, its newest cycle</small>`, null,
      'WSPR: the stations its newest 2-minute cycle decoded'],
  ].filter((r) => r[2]);
  const cell = (mm, k, mode) => {
    if (mode === 'WSPR') {                     // its own list, of 24 h
      if (!w24) return '–';
      const v = k === 'spots' ? w24.spots : (w24.stations || []).length;
      return `${fmt(v)}<small>24 h</small>`;
    }
    const v = all(mm, k);
    return v == null ? '–' : fmt(v);
  };
  $('#stats-modes').innerHTML = `<thead><tr><th>mode</th><th style="text-align:left">now</th>` +
    `<th title="spots sent in the range (FT8, JS8: the stations spotted; WSPR: its decodes of 24 h)">spots, ${span}</th>` +
    `<th title="calls that came into a band's station list in the range — every call read and validated, spotted or not (heard again after it dropped out: again); FT8, JS8: the senders that appeared, none from the band in the 10 min before; WSPR: its stations of 24 h">calls decoded, ${span}</th></tr></thead><tbody>` +
    rows.map(([m, cls, , now, mm, tip]) => `<tr class="${cls}"><td class="m"><i class="m-${cls}"></i>${m}</td>` +
      `<td class="now" title="${esc(tip)}">${now}</td><td>${cell(mm, 'spots', m)}</td><td>${cell(mm, 'stations', m)}</td></tr>`).join('') +
    '</tbody>';
  // the station: the telnet feed's clients (now, and over the range), the radio
  const cl = d.global.clients.filter((v) => v != null), streamed = mean(d.global.streaming);
  const clNow = st && st.feed_port ? st.feed_clients : null;
  const kv = (k, v, cls = '', tip = '') => `<span${tip ? ` title="${esc(tip)}"` : ''}>${esc(k)}</span><b class="${cls}">${v}</b>`;
  $('#stats-station').innerHTML = '<div class="k">Station</div><div class="sum-kv">' +
    kv('telnet clients now', clNow == null ? '<small>feed off</small>' : fmt(clNow)) +
    kv(`… mean · busiest, ${span}`, cl.length ? `${fmt(mean(cl), 1)} · ${fmt(Math.max(...cl), 1)}` : '–') +
    (st && st.rbn ? kv('RBN Aggregator now', fmt(st.rbn.clients)) : '') +
    kv('radio streamed', streamed == null ? '–' : `${fmt(100 * streamed)}<small>% of the time</small>`) +
    '</div>';
  renderLossSummary();
}
// What the decoders let go (Dan, 2026-11-28) in the last hour and the last
// 24 h, whatever range the charts show (Dan, 2026-11-30): a decoder that
// cannot keep up shows here — 0 everywhere is a machine that keeps up. Two
// small questions of their own (5-minute and hourly buckets); from outside
// the LAN the series come empty, and then nothing more is asked. A share
// (%) is of the column's whole time — the mean of its minutes (Dan,
// 2026-12-02), its worst minute in the value's tip; a count is the sum, and
// over zero it stands with what it is a part of — "12 / 34.6k" (Dan,
// 2026-12-05: "samotné číslo nevypovídá, zda jde o polovinu nebo promile"):
// the row's total series (stats v12: blocks, cycles, periods handed over; the
// board's packets), where the whole column has it.
const lossH = { at: 0, h1: null, h24: null, busy: false };
function fetchLoss(force) {
  const g = stats.data && stats.data.global;
  if (!g || g.lost === null || lossH.busy || (!force && Date.now() - lossH.at < 30000)) return;
  lossH.busy = true;
  getJSON('stats.json?hours=1&step=5')
    .then((a) => getJSON('stats.json?hours=24&step=60').then((b) => { lossH.h1 = a; lossH.h24 = b; lossH.at = Date.now(); }))
    .catch(() => {})
    .finally(() => { lossH.busy = false; renderLossSummary(); });
}
// a total too long for its cell, short: 34 560 → "34.6k", 2 880 000 → "2.88M"
const fmtBig = (v) => {
  if (v < 10000) return fmt(v);
  const [d, u] = v < 999500 ? [1e3, 'k'] : v < 999.5e6 ? [1e6, 'M'] : [1e9, 'G'];
  const x = v / d;
  return `${x < 9.995 ? x.toFixed(2) : x < 99.95 ? x.toFixed(1) : x.toFixed(0)}${u}`;
};
// a part of a whole in %, with the digits its size needs
const fmtShare = (p) => (p >= 10 ? `${fmt(p)} %` : p >= 1 ? `${fmt(p, 1)} %` : p >= 0.01 ? `${fmt(p, 2)} %`
  : p >= 0.001 ? `${fmt(p, 3)} %` : 'under 0.001 %');
// one cell of the Losses table: the value and what it says, for its tip
function lossCell(d, row, span) {
  const g = d.global, a = g[row.key];
  const idx = (a || []).map((v, i) => [v, i]).filter(([v]) => v != null);
  if (!idx.length) return null;
  // the bucket the worst of it fell in, in words
  const at = (i) => {
    const t = d.t0 + i * d.step_min * 60;
    return d.step_min >= 60 ? `in the hour from ${hmUtc(t)} UTC` : `in the ${d.step_min} min from ${hmUtc(t)} UTC`;
  };
  const [wv, wi] = idx.reduce((m, x) => (x[0] > m[0] ? x : m));
  const lines = [row.tip, ''];
  let v, of = null;
  if (row.pct) {
    const mm = (g[`${row.key}_mean`] || []).filter((x) => x != null);
    v = mm.length ? mean(mm) : wv;                     // an older build: the worst minute
    lines.push(`${span}: ${fmt(v, row.dp)} % of the time${mm.length ? ' (the mean of its minutes)' : ' — the worst minute'}`);
    if (wv > 0) lines.push(`the worst minute: ${fmt(wv, row.dp)} % (${at(wi)})`);
  } else {
    v = sum(idx.map(([x]) => x));
    // of how many: the total over the same buckets — only where each of them
    // has one (a history from before v0.11.2 has none: the bare count then)
    const tt = row.total && g[row.total];
    if (tt && idx.every(([, i]) => tt[i] != null)) {
      const t = sum(idx.map(([, i]) => tt[i]));
      if (t > 0 && t >= v) of = t;
    }
    lines.push(of == null ? `${span}: ${fmt(v)} ${row.unit} in all`
      : row.beside ? `${span}: ${fmt(v)} ${row.unit} while ${row.beside.replace('%', fmtBig(of))}`
      : `${span}: ${fmt(v)} of ${fmtBig(of)} ${row.unit}${v > 0 ? ` — ${fmtShare(100 * v / of)}` : ''}`);
    if (of == null && v > 0 && row.total) lines.push('of how many: counted from v0.11.2 on — shown once this whole column has it');
    if (wv > 0 && wv < v) lines.push(`the most: ${fmt(wv)} ${at(wi)}`);
    else if (wv > 0) lines.push(`all of it ${at(wi)}`);
  }
  if (v > 0 && row.why) lines.push('', row.why);
  return { v, of, tip: lines.join('\n') };
}
function renderLossSummary() {
  const box = $('#stats-losses');
  if (!box || !stats.data) return;
  if (stats.data.global.lost === null) {
    box.innerHTML = '<div class="k">Losses</div><div class="mut small">the machine\'s readings are shown on the LAN only</div>';
    return;
  }
  const ROWS = [
    { label: 'IQ lost on the wire', key: 'lost', pct: true, dp: 3,
      tip: 'IQ frames lost between the radio and this PC, % of all frames',
      why: 'the network, the PC\'s UDP receive buffer (net.core.rmem_max) or a stall of the receiving thread' },
    { label: 'FT8/JS8/WSPR front ends dropped', key: 'digi_drop', pct: true, dp: 2,
      tip: 'IQ the FT8, JS8 and WSPR front ends could not take — their queue more than 2 s behind; % of their IQ (the worst front end of each minute)',
      why: 'the PC was too busy to filter the digital dials in time' },
    { label: 'CW/RTTY decoders dropped', key: 'pipe_drop', unit: 'blocks', total: 'pipe_blocks',
      tip: 'IQ blocks the CW and RTTY pipelines dropped because their thread was behind — a gap in that band\'s decoding',
      why: 'a wide band\'s threads were behind (more of them: Settings → Decoders → Threads per band, [decode] engine_threads — the Status table shows each band\'s), or the PC too busy (other programs, or too many bands and modes for its CPU)' },
    { label: 'CW v4 windows late', key: 'v4_late', pct: true, dp: 1,
      tip: 'CW v4 windows its workers could not run in time and skipped, % of all windows; the CW v4 guard pauses the quietest band when it lasts',
      why: 'more CW signals than the v4 workers manage ([decode] v4_workers), or the CPU busy with something else' },
    { label: 'FT8/FT4 cycles skipped', key: 'ft8_skip', unit: 'cycles', total: 'ft8_cycles',
      tip: 'FT8/FT4 cycles not decoded: the next one was ready while it still waited for a decoder',
      why: 'more FT8/FT4 dials than the decoders keep up with — [ft8] threads, or fewer dials (FT4) in Settings → Bands & modes' },
    { label: 'JS8 periods skipped', key: 'js8_skip', unit: 'periods', total: 'js8_periods',
      tip: 'JS8 periods not decoded: the next one was ready while it still waited for a decoder',
      why: 'the JS8 helpers behind — the CPU busy' },
    { label: 'Red Pitaya FIFO overflows', key: 'rp_ovf', unit: 'overflows', total: 'rp_pkts', beside: 'the board sent % packets',
      tip: 'the board\'s FIFO ran over: it could not send the IQ in time (an overflow loses a FIFO\'s worth of IQ, not one packet — the packets sent say how rare it is)',
      why: 'the board\'s CPU or its network link' },
  ];
  const a = lossH.h1, b = lossH.h24;
  if (!a || !b) {
    box.innerHTML = '<div class="k">Losses <small>the last hour · 24 h</small></div><div class="mut small">…</div>';
    fetchLoss(true);
    return;
  }
  const rows = ROWS.map((r) => [r, lossCell(a, r, 'the last hour'), lossCell(b, r, 'the last 24 h')])
    .filter(([, x, y]) => x || y);
  // a share too small for its digits says so ("< 0.01"), not "0.00" in amber
  // (Dan, 2026-12-04: a zero that is not green looked like a mistake)
  const tiny = (r, v) => v > 0 && v < Math.pow(10, -r.dp);
  // a count over zero: "/ of how many" after it (the total short: 34.6k, 2.88M)
  const show = (r, v, of) => (r.pct ? `${v === 0 ? '0' : tiny(r, v) ? `&lt;&#8202;${fmt(Math.pow(10, -r.dp), r.dp)}` : fmt(v, v < 0.1 ? r.dp : 1)}<small>%</small>`
    : `${fmt(v)}${v > 0 && of != null ? `<small class="of">/&#8202;${fmtBig(of)}</small>` : ''}${r.unit === 'blocks' ? '<small>blocks</small>' : ''}`);
  const cell = (r, c) => (c
    ? `<b class="${c.v === 0 ? 'ok' : 'warn'}" title="${esc(c.tip)}">${show(r, c.v, c.of)}</b>`
    : '<b title="nothing recorded in this time">–</b>');
  const clean = rows.every(([, x, y]) => !(x && x.v) && !(y && y.v));
  box.innerHTML = '<div class="k">Losses</div>' + (rows.length
    ? '<div class="sum-kv sum-kv3"><i></i><em title="the last 60 minutes">1 h</em><em title="the last 24 hours">24 h</em>' +
      rows.map(([r, x, y]) => `<span title="${esc(r.tip)}">${esc(r.label)}</span>${cell(r, x)}${cell(r, y)}`).join('') + '</div>' +
      (clean ? '<div class="small ok">nothing let go — the machine keeps up</div>'
        : '<div class="small mut">a share (%) is of the column\'s whole time, a count stands as “let go / of how many”; the worst minute is in its tip</div>')
    : '<div class="mut small">nothing recorded yet</div>');
}
// the ladder's rows: the highest band on top, 160 m at the bottom (as a
// band map stands); a band without a centre keeps its place at the end
function ladderOrder(bands) {
  return bands.map((b, i) => [b, i])
    .sort(([a, i], [b, j]) => (b.centre_hz || -1) - (a.centre_hz || -1) || i - j).map(([b]) => b);
}
// Every list of bands on the page stands as the ladder does: the highest
// band on top, 160 m at the bottom (Dan, 2026-11-30). A band by its name:
// its centre from the status, else what the name says (160m → 1.875 MHz,
// 70cm, 80m-2 just above 80m); a name that says nothing goes to the end.
function bandFreq(name) {
  const b = status && (status.bands || []).find((x) => x.band === name);
  if (b && b.centre_hz) return b.centre_hz;
  const m = /^(\d+(?:\.\d+)?)\s*(cm|m)(?:-(\d+))?$/i.exec(String(name || '').trim());
  if (!m) return -1;
  return 3e8 / (Number(m[1]) / (m[2].toLowerCase() === 'cm' ? 100 : 1)) + (m[3] ? Number(m[3]) : 0);
}
const topDown = (list, name = (x) => x) => list.map((v, i) => [v, i, bandFreq(name(v))])
  .sort((a, b) => b[2] - a[2] || a[1] - b[1]).map(([v]) => v);
// The heatmap beside the bands: per band, per continent, the calls heard in
// 30 min — spotted (CW, RTTY: the spots list) or decoded by WSPR (its
// stations' newest decode on the band); each call once, at its strongest.
// A call's weight is how loud it came in (as the map's heat: 0.5 at 0 dB,
// 1.5 at 40 dB and more; WSPR's dB in 2500 Hz from −30 to +10).
const CONT = ['EU', 'NA', 'SA', 'AS', 'AF', 'OC'];
const CONT_NAME = { EU: 'Europe', AS: 'Asia', AF: 'Africa', NA: 'North America', SA: 'South America', OC: 'Oceania' };
function heatByBand(bands, per, w, ageS) {
  const now = Date.now() / 1000, out = new Map();
  const add = (band, call, how, w, db) => {
    const m = out.get(band), c = typeof Cont !== 'undefined' ? Cont.of(call) : '';
    if (!m || !c) return;
    const x = m.get(c);
    x.calls.add(call);
    x[how].add(call);
    if (!(x.w.get(call) >= w)) x.w.set(call, w);
    if (db != null && !(x.top && x.top.w >= w)) x.top = { call, db, how, w };
  };
  const wt = (db) => 0.5 + Math.max(0, Math.min(40, Number(db) || 0)) / 40;
  for (const b of bands) {
    out.set(b, new Map(CONT.map((c) => [c, { calls: new Set(), cw: new Set(), rtty: new Set(), ft8: new Set(), js8: new Set(), wspr: new Set(), w: new Map(), top: null }])));
    for (const s of per(b)) {
      // FT8/FT4's and JS8's SNR are in 2500 Hz (down to −24 and −28 dB): weighed as WSPR's
      const js8 = s.mode === 'JS8', digi = js8 || s.mode === 'FT8' || s.mode === 'FT4';
      add(b, s.call, s.mode === 'RTTY' ? 'rtty' : js8 ? 'js8' : digi ? 'ft8' : 'cw', digi ? wt(Number(s.snr) + 30) : wt(s.snr), s.snr);
    }
  }
  for (const s of (w && w.stations) || []) {
    for (const [band, t] of Object.entries(s.seen || {})) {
      if (now - t > ageS) continue;
      const db = s.band === band ? s.snr : s.best;          // its newest there, else its best
      add(band, s.call, 'wspr', wt(Number(db) + 30), db);
    }
  }
  return out;
}
// a band's cells: empty, each with its tip; how open the band is to each
// continent goes to rows[] for the heat map drawn over them. Open, not how
// busy: two loud stations through say the band is open (there is just no
// one else on), so it saturates fast and does not scale to the busiest
// cell — 1 − e^(−Σweight/1.5): one weak station ~0.3, two loud ~0.85.
function heatCells(m, rows, dim, ageMin) {
  const t = [];
  const cells = CONT.map((c) => {
    const x = m && m.get(c), n = x ? x.calls.size : 0;
    const sw = x ? [...x.w.values()].reduce((a, v) => a + v, 0) : 0;
    t.push(n ? 1 - Math.exp(-sw / 1.5) : 0);
    if (!contOn(c)) return `<td class="hm x" title="${CONT_NAME[c]}: left out (the eye over the column)"></td>`;
    if (!n) return `<td class="hm" title="${CONT_NAME[c]}: none in ${ageMin} min"></td>`;
    const parts = [['CW', x.cw], ['RTTY', x.rtty], ['FT8/FT4', x.ft8], ['JS8', x.js8], ['WSPR', x.wspr]].filter(([, s]) => s.size)
      .map(([k, s]) => `${k} ${s.size}`).join(', ');
    const some = [...x.calls].slice(0, 12).join(' ') + (n > 12 ? ' …' : '');
    const top = x.top ? ` · loudest ${esc(x.top.call)} ${x.top.db} dB${x.top.how === 'wspr' ? ' (WSPR)' : x.top.how === 'ft8' ? ' (FT8/FT4)' : x.top.how === 'js8' ? ' (JS8)' : ''}` : '';
    return `<td class="hm" title="${CONT_NAME[c]}: ${n} station${n > 1 ? 's' : ''} in ${ageMin} min (${parts})${top} — ${esc(some)}"></td>`;
  }).join('');
  rows.push({ t, dim });
  return cells;
}
// The heat map over the continents' cells: a round blob at each cell's
// centre, the strongest one at a point wins (no sum: neighbours do not
// brighten each other), so it runs smooth from cell to cell; the map's
// colours (SkMap.heatColor: blue, green, yellow, red). A band paused: half.
const ladderHeat = { rows: [], cv: null };
function drawLadderHeat() {
  const tab = $('#ladder'), side = tab && tab.parentElement;
  if (!side) return;
  let cv = ladderHeat.cv;
  if (!cv) { cv = ladderHeat.cv = document.createElement('canvas'); cv.className = 'ladder-heat'; side.appendChild(cv); }
  const cells = [...tab.querySelectorAll('tr:not(.head-row)')].map((tr) => [...tr.querySelectorAll('td.hm')]);
  const color = typeof SkMap !== 'undefined' && SkMap.heatColor;
  if (!cells.length || !cells[0].length || !color) { cv.hidden = true; return; }
  const sr = side.getBoundingClientRect(), a = cells[0][0].getBoundingClientRect();
  const z = cells[cells.length - 1], b = z[z.length - 1].getBoundingClientRect();
  // the canvas reaches past the cells — into the pad columns either side
  // and a little over the head and under the last row — and fades out there
  const pad = tab.querySelector('td.hm-pad'), px0 = pad ? pad.getBoundingClientRect().width : 0, py0 = 10;
  const iw = b.right - a.left, ih = b.bottom - a.top;
  const W = Math.round(iw + 2 * px0), H = Math.round(ih + 2 * py0);
  if (iw <= 0 || ih <= 0) { cv.hidden = true; return; }
  cv.hidden = false;
  Object.assign(cv.style, { left: `${a.left - px0 - sr.left}px`, top: `${a.top - py0 - sr.top}px`, width: `${W}px`, height: `${H}px` });
  // the blobs: each cell's centre and share, in the canvas's px
  const blobs = [];
  cells.forEach((row, j) => row.forEach((td, i) => {
    const r = ladderHeat.rows[j], t = r ? r.t[i] : 0;
    if (!t) return;
    const c = td.getBoundingClientRect();
    blobs.push({ x: (c.left + c.right) / 2 - a.left + px0, y: (c.top + c.bottom) / 2 - a.top + py0, t, dim: r.dim });
  }));
  const cw = a.width, ch = cells.length > 1 ? (b.bottom - a.top) / cells.length : a.height;
  // wide enough that neighbours meet halfway, narrow enough that a strong
  // cell does not cover the next (an ellipse in a tall cell)
  const sx = 0.38 * cw, sy = 0.38 * ch, kx = 1 / (2 * sx * sx), ky = 1 / (2 * sy * sy), rx = 3 * sx, ry = 3 * sy;
  const step = 2, w = Math.ceil(W / step), h = Math.ceil(H / step);
  cv.width = w; cv.height = h;
  const g = cv.getContext('2d'), img = g.createImageData(w, h);
  // 1 over the cells, down to 0 at the canvas's edge (smoothstep)
  const edge = (p, lo, hi, m) => {
    const d = p < lo ? (lo - p) / m : p > hi ? (p - hi) / m : 0;
    const u = Math.max(0, 1 - d);
    return u * u * (3 - 2 * u);
  };
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const px = (x + 0.5) * step, py = (y + 0.5) * step;
      const fade = (px0 ? edge(px, px0, px0 + iw, px0) : 1) * edge(py, py0, py0 + ih, py0);
      if (!fade) continue;
      let best = 0, dim = false;
      for (const o of blobs) {
        const dx = px - o.x, dy = py - o.y;
        if (dx > rx || dx < -rx || dy > ry || dy < -ry) continue;
        const v = o.t * Math.exp(-dx * dx * kx - dy * dy * ky);
        if (v > best) { best = v; dim = o.dim; }
      }
      if (best < 0.02) continue;
      const [r, gg, bb] = color(best);
      const al = Math.min(0.85, 0.25 + 0.6 * best) * Math.min(1, best / 0.08) * (dim ? 0.5 : 1) * fade;
      img.data.set([r, gg, bb, Math.round(255 * al)], (y * w + x) * 4);
    }
  }
  g.putImageData(img, 0, 0);
}
window.addEventListener('resize', () => drawLadderHeat());
// why the skimmer paused a band's mode on its own (status.json "paused")
function pausedText(why) {
  return why === 'rtty-adaptive' ? 'off: adaptive RTTY found no contest — on again for a test at the next full hour'
    : why === 'thermal' ? 'off: the CPU runs hot — the band with the fewest spots is paused until it cools'
    : why === 'v4-load' ? 'off: CW v4 cannot keep up — the v4 band with the fewest spots is paused until it can'
    : why === 'idle' ? 'off: no spot for a long time — parked (Settings → System → Closed bands), tested now and then; its slots off on IonoSpotter\'s own bitstream'
    : why === 'fpga-hot' ? 'off: the Red Pitaya\'s FPGA runs hot — the band with the fewest spots is paused (its slots off) until it cools'
    : why === 'schedule' ? 'off: outside its schedule (Settings → Bands & modes → Modes and schedules) — on IonoSpotter\'s own bitstream its slots are off too'
    : `paused (${why})`;
}
// a pause in a few words (the bands table) and its cell's class: the thermal
// guard's in amber — it is what the operator must see — adaptive RTTY's grey
function pausedShort(why) {
  return why === 'thermal' ? '(CPU hot)' : why === 'rtty-adaptive' ? '(no contest)'
    : why === 'v4-load' ? '(v4 load)' : why === 'schedule' ? '(schedule)' : why === 'fpga-hot' ? '(FPGA hot)' : why === 'idle' ? '(closed)' : `(${why})`;
}
function offClass(why) { return why === 'thermal' || why === 'v4-load' || why === 'fpga-hot' ? 'off-hot' : 'mut'; }
// a band's mode paused right now (status.json), for the Statistics table
function pausedNow(band, mode) {
  const b = status && (status.bands || []).find((x) => x.band === band);
  if (!b) return null;
  // FT8 and JS8 are off with the band only when the thermal guard has it off
  if (mode === 'FT8' || mode === 'JS8') return [b.paused, b.rtty && b.rtty.paused].find((p) => p === 'thermal') || null;
  return mode === 'CW' ? (b.cw !== false ? b.paused : null) : (b.rtty ? b.rtty.paused : null);
}
// the thermal guard, one line: the mean against the limit, the bands paused
// (each with the drop its pause brought and the mean it waits for)
function thermalText(t) {
  if (t.limit_c == null) {           // from outside: no temperatures, what it did
    const off = (t.shed || []).map((s) => esc(t.probe && t.probe.band === s.band ? t.probe.vs : s.band)).join(', ');
    return `on${t.state === 'hot' ? ' — the CPU runs hot' : ''}${off ? ` · paused: ${off}` : ''}`;
  }
  const m = t.mean_c == null ? '–' : `${fmt(t.mean_c, 1)} °C`;
  const pr = t.probe;
  const shed = (t.shed || []).map((s) => (pr && pr.band === s.band
    ? `${esc(s.band)} on test in place of ${esc(pr.vs)} till ${hmUtc(pr.until)}`
    : `${esc(s.band)} off${s.drop_c == null ? '' : ` (−${fmt(s.drop_c, 1)} °C)`}`) +
    `, back ≤ ${fmt(s.back_at_c, 1)} °C` +
    (s.test_at && !(pr && pr.band === s.band) ? `, test ${hmUtc(Math.max(s.test_at, Date.now() / 1000))}` : '')).join(' · ');
  return `${m} / ${fmt(t.limit_c, 1)} °C, ${t.average_min}-min mean` +
    (t.state === 'hot' ? ' — <span class="bad">over the limit</span>' : '') +
    // how close the next pause is: the seconds over in the last 5 min against the need
    (t.over_s ? ` · over ${fmt(t.over_s / 60, 1)} of 5 min (a pause at ${fmt(t.over_need_s / 60)})` : '') +
    (shed ? ` · ${shed}` : '');
}
// adaptive RTTY's state, one line: testing, on (a contest) or off till the hour
function rttyAdaptiveText(a) {
  const hm = (t) => { const x = new Date(t * 1000); return `${String(x.getUTCHours()).padStart(2, '0')}:${String(x.getUTCMinutes()).padStart(2, '0')}`; };
  const last = a.last == null ? '' : ` · last test ${fmt(a.last)} spots`;
  return a.state === 'test' ? `testing till ${hm(a.until)} UTC: ${fmt(a.count)} of > ${fmt(a.spots)} spots`
    : a.state === 'on' ? `on — a contest${last} · next test ${hm(a.until)} UTC`
    : `off — no contest${last} (> ${fmt(a.spots)} in ${a.minutes} min) · next test ${hm(a.until)} UTC`;
}
function sum(a) { return a.reduce((x, v) => x + (v || 0), 0); }
// CW and RTTY keep one colour each across Statistics (CSS --cw, --rtty)
function modeColor(m) { return getComputedStyle(document.documentElement).getPropertyValue(`--${m}`).trim(); }
function mean(a) { const v = a.filter((x) => x != null); return v.length ? sum(v) / v.length : null; }

function renderStats() {
  const d = stats.data;
  if (!d) return;
  const t = Array.from({ length: d.n }, (_, i) => d.t0 + i * d.step_min * 60);
  const stepH = d.step_min / 60;
  const label = (i) => {
    const a = new Date(t[i] * 1000), b = new Date((t[i] + d.step_min * 60) * 1000);
    const f = (x) => `${String(x.getUTCHours()).padStart(2, '0')}:${String(x.getUTCMinutes()).padStart(2, '0')}`;
    const day = (x) => `${x.getUTCDate()}.${x.getUTCMonth() + 1}.${stats.hours > 2160 ? x.getUTCFullYear() : ''}`;
    return d.step_min >= 1440 || a.getUTCDate() !== b.getUTCDate() && d.step_min >= 360
      ? `${day(a)} ${f(a)} – ${day(b)} ${f(b)} UTC` : `${day(a)} ${f(a)}–${f(b)} UTC`;
  };
  // the night at the station (the grey line): where the map has its centre
  const site = status && typeof SkMap !== 'undefined' ? SkMap.site(status.locator, status.call) : null;
  stats.sited = !!site;
  Charts.setNight(stats.night);
  const x = { t, spanH: stats.hours, label, step: d.step_min * 60, site,
              sun: typeof SkMap !== 'undefined' ? { at: SkMap.subsolar, alt: SkMap.sunAlt } : null };
  renderTimebar(d);
  const per = d.step_min % 1440 === 0 ? `${d.step_min / 1440}-day` : d.step_min % 60 === 0
    ? `${d.step_min / 60}-hour` : `${d.step_min}-minute`;
  $('#stats-note').textContent = `${per} buckets · times in UTC` +
    (d.res_min > 1 ? ` · kept as ${d.res_min === 60 ? 'hourly' : `${d.res_min}-minute`} records for this range` : '');

  // colour follows the band (config order), never its rank; CW up, RTTY down
  const perHour = (mm) => d.bands.map((b, i) => ({
    name: b, color: Charts.seriesColor(i),
    values: mm.spots[b].map((v) => v == null ? null : v / stepH),
  }));
  const series = perHour(d.cw);
  $('#legend-spots').replaceChildren(...series.map((s) => {
    const sp = document.createElement('span'); const i = document.createElement('i');
    i.style.background = s.color; sp.append(i, document.createTextNode(s.name)); return sp;
  }));
  const loading = (id, on) => $(id).classList.toggle('loading', on);
  Charts.mirror($('#chart-spots'), x,
    [{ name: 'CW', series, color: modeColor('cw') },
     ...(d.rtty ? [{ name: 'RTTY', series: perHour(d.rtty), color: modeColor('rtty') }] : [])],
    (v) => fmt(v, v < 10 && v % 1 ? 1 : 0), 160, stats.logY, stats.smooth);
  // FT8 + FT4 ([ft8]) and JS8 ([js8]): the digital modes, far more spots than
  // CW — a chart of their own below, FT8/FT4 up and JS8 down from one zero
  $('#ft8-spots').hidden = !d.ft8 && !d.js8;
  if (d.ft8 || d.js8) {
    $('#ft8-spots-sub').textContent = `${d.ft8 ? 'FT8 and FT4' : ''}${d.ft8 && d.js8 ? ' up, JS8 down from the same zero' : d.js8 ? 'JS8' : ''}` +
      ', on a scale of their own — each station that sent, spotted once a band in 10 min';
    Charts.mirror($('#chart-spots-ft8'), x,
      [...(d.ft8 ? [{ name: 'FT8/FT4', series: perHour(d.ft8), color: modeColor('ft8') }] : []),
       ...(d.js8 ? [{ name: 'JS8', series: perHour(d.js8), color: modeColor('js8') }] : [])],
      (v) => fmt(v, v < 10 && v % 1 ? 1 : 0), d.ft8 && d.js8 ? 160 : 110, stats.logY, stats.smooth);
  }
  // a band's block: CW over RTTY (a mode the band does not decode: an empty
  // strip), both in one ramp — the strip's place says the mode, each its own scale
  const decoded = (mm, b) => mm && mm.active[b] && mm.active[b].some((v) => v != null) ? mm.active[b] : null;
  // the thermal guard's pauses: the band's share off per bucket (CW and RTTY
  // go together; an older history has none)
  const offOf = (b) => {
    const s = [d.cw, d.rtty, d.ft8, d.js8].map((mm) => (mm && mm.thermal && mm.thermal[b]) || []);
    const v = Array.from({ length: d.n }, (_, i) => Math.max(...s.map((x) => x[i] || 0)));
    return v.some((f) => f > 0) ? v : null;
  };
  const offs = Object.fromEntries(d.bands.map((b) => [b, offOf(b)]));
  // the CW v4 guard's pauses (the CPU behind; its CW only — Dan, 2026-12-02:
  // they were nowhere to be seen): amber over the band's CW strip
  const loadOf = (b) => {
    const v = d.cw && d.cw.load_shed && d.cw.load_shed[b];
    return v && v.some((f) => f > 0) ? v : null;
  };
  const loads = Object.fromEntries(d.bands.map((b) => [b, loadOf(b)]));
  const amax = Charts.heat($('#chart-active'), x, topDown(d.bands).map((b) => ({ name: b, off: offs[b], load: loads[b], parts: [
    { label: 'CW', color: modeColor('cw'), values: decoded(d.cw, b), lo: '--seq-lo', hi: '--seq-hi' },
    ...(d.rtty ? [{ label: 'RTTY', color: modeColor('rtty'), values: decoded(d.rtty, b), lo: '--seq-lo', hi: '--seq-hi' }] : []),
    // FT8: the stations heard sending a minute (it has no channel decoders)
    ...(d.ft8 ? [{ label: 'FT8', color: modeColor('ft8'), values: decoded(d.ft8, b), lo: '--seq-lo', hi: '--seq-hi' }] : []),
    ...(d.js8 ? [{ label: 'JS8', color: modeColor('js8'), values: decoded(d.js8, b), lo: '--seq-lo', hi: '--seq-hi' }] : []),
  ] })), (v) => fmt(v, 1), 'active decoders · FT8, JS8: stations heard a minute');
  // the same, all bands together, a line a mode (Dan, 2026-12-05: the heat
  // map shows where, not how many): log, FT8's senders beside CW's decoders
  const sumOf = (mm) => (mm ? Array.from({ length: d.n }, (_, i) => {
    let s = null;
    for (const b of d.bands) { const v = mm.active[b] && mm.active[b][i]; if (v != null) s = (s || 0) + v; }
    return s;
  }) : null);
  const sums = [['CW', d.cw, 'cw'], ['RTTY', d.rtty, 'rtty'], ['FT8/FT4', d.ft8, 'ft8'], ['JS8', d.js8, 'js8']]
    .map(([name, mm, k]) => ({ name, color: modeColor(k), values: sumOf(mm) }))
    .filter((s) => s.values && s.values.some((v) => v != null));
  $('#legend-active-sum').innerHTML = sums.map((s) => `<span><i style="background:${s.color}"></i>${esc(s.name)}</span>`).join('');
  Charts.lines($('#chart-active-sum'), x, sums, { height: 130, fmtV: (v) => fmt(v, v < 10 && v % 1 ? 1 : 0),
    fmtTick: (v) => fmt(v) });
  const span = (l) => (amax[l] ? ` <span class="mut">0–${fmt(amax[l], amax[l] < 10 ? 1 : 0)}</span>` : '');
  $('#legend-active').innerHTML = '<span><i class="ramp" style="background:linear-gradient(90deg,var(--seq-lo),var(--seq-hi))"></i>' +
    `CW${span('CW')}${d.rtty ? ` · RTTY${span('RTTY')}` : ''}` +
    `${d.ft8 ? ` · FT8/FT4: the stations heard sending a minute${span('FT8')}` : ''}` +
    `${d.js8 ? ` · JS8: the stations heard sending a minute${span('JS8')}` : ''}</span>` +
    (Object.values(offs).some((v) => v) ? '<span><i style="background:var(--bad);opacity:.3"></i>off — paused by the thermal guard</span>' : '') +
    (Object.values(loads).some((v) => v) ? '<span><i style="background:var(--warn);opacity:.5"></i>CW off — paused by the CW v4 guard (the CPU behind)</span>' : '');
  // CPU: the CW and RTTY pipelines' threads and the rest of the process, stacked
  // under the total (history before the split has the total line only)
  const g = d.global;
  // from outside the LAN the history comes without the CPU load and IQ lost
  // (null): the card shows the temperature alone
  $('#card-cpu').hidden = !g.cpu && !g.cpu_temp;
  if (g.cpu || g.cpu_temp) renderCpu(d, x, g);
  renderRp(x, g);
  ['#chart-spots', '#chart-active', '#chart-cpu', '#chart-temp'].forEach((id) => loading(id, false));
  renderStatsTables(d);
}
// the CPU card: the decoders' share stacked under the total, IQ lost, and
// the temperature below
function renderCpu(d, x, g) {
  $('#cpu-load').hidden = !g.cpu;
  $('#cpu-h').textContent = g.cpu ? 'CPU, its temperature and IQ lost' : 'CPU temperature';
  $('#cpu-sub').textContent = g.cpu
    ? 'CPU in % of one core (left), what the CW and RTTY decoders take of it; IQ frames lost on the wire, ' +
      '% in the worst minute of each bucket (right); below, the hottest CPU sensor in the hottest minute of each bucket'
    : 'the hottest CPU sensor in the hottest minute of each bucket — over the thermal guard\'s limit the ' +
      'band with the fewest spots goes OFF until the CPU cools';
  if (g.cpu) renderLoad(x, g);
  renderTemp(x, g);
  renderLoss(x, g);
}
// what the decoders let go, over time (Dan, 2026-11-28): only while the
// range has any (the LAN only: the machine's readings)
function renderLoss(x, g) {
  const nul = x.t.map(() => null), css = (n) => getComputedStyle(document.documentElement).getPropertyValue(n).trim();
  const any = (a) => a && a.some((v) => v);
  const layers = [
    { name: 'CW/RTTY blocks dropped', color: modeColor('cw'), values: g.pipe_drop || nul },
    { name: 'FT8/FT4 cycles skipped', color: modeColor('ft8'), values: g.ft8_skip || nul },
    { name: 'JS8 periods skipped', color: modeColor('js8'), values: g.js8_skip || nul },
    { name: 'Red Pitaya FIFO overflows', color: css('--bad'), values: g.rp_ovf || nul },
  ].filter((l) => any(l.values));
  const dd = g.digi_drop || nul;
  $('#card-loss').hidden = !layers.length && !any(dd);
  if ($('#card-loss').hidden) return;
  const right = Charts.seriesColor(7);
  $('#legend-loss').innerHTML = layers.map((l) => `<span><i style="background:${l.color}"></i>${esc(l.name)}</span>`).join('') +
    `<span><i class="line" style="border-color:${right};opacity:1"></i>FT8/JS8/WSPR front ends dropped, worst minute (right)</span>`;
  const tot = x.t.map((_, i) => (layers.every((l) => l.values[i] == null) ? null : layers.reduce((a, l) => a + (l.values[i] || 0), 0)));
  Charts.area($('#chart-loss'), x, layers.length ? layers : [{ name: '', color: 'transparent', values: x.t.map(() => 0) }],
    layers.length ? tot : x.t.map(() => 0), (v) => fmt(v), 'let go, all',
    { name: 'front ends dropped, worst minute', values: dd, color: right, fmtV: (v) => `${fmt(v, 2)} %`, fmtTick: (v) => `${+v.toPrecision(2)} %` });
}
function renderLoad(x, g) {
  const cpuCw = g.cpu_cw || g.cpu.map(() => null), cpuRt = g.cpu_rtty || g.cpu.map(() => null);
  const anyRt = cpuRt.some((v) => v != null);
  // the helper programs (ionospotter-ft8d, ionospotter-js8d, ionospotter-wsprd, and since
  // v0.11.2 ionospotter-jttyd, which never ends) run beside the process: on top of it, and in "all"
  const help = g.cpu_helpers || g.cpu.map(() => null), anyHelp = help.some((v) => v != null);
  const layers = [
    { name: 'CW decoders', color: modeColor('cw'), values: cpuCw },
    ...(anyRt ? [{ name: 'RTTY decoders', color: modeColor('rtty'), values: cpuRt }] : []),
    { name: 'rest (IQ in, feed, web)', color: getComputedStyle(document.documentElement).getPropertyValue('--axis').trim(),
      values: g.cpu.map((v, i) => v == null || cpuCw[i] == null ? null
        : Math.max(0, v - cpuCw[i] - (anyRt ? cpuRt[i] || 0 : 0))) },
    ...(anyHelp ? [{ name: 'FT8, JS8, WSPR and JTTY decoders (helper programs)', color: modeColor('ft8'), values: help }] : []),
  ];
  const all = anyHelp ? g.cpu.map((v, i) => (v == null ? null : v + (help[i] || 0))) : g.cpu;
  const lostColor = Charts.seriesColor(7);
  $('#legend-cpu').innerHTML = layers.map((l) => `<span><i style="background:${l.color}"></i>${esc(l.name)}</span>`).join('') +
    `<span><i class="line"></i>all</span><span><i class="line" style="border-color:${lostColor};opacity:1"></i>IQ lost (right)</span>`;
  Charts.area($('#chart-cpu'), x, layers, all, (v) => `${fmt(v)} %`, 'CPU, all, % of a core',
    { name: 'IQ lost, worst minute', values: g.lost, color: lostColor,
      fmtV: (v) => `${fmt(v, 3)} %`, fmtTick: (v) => `${+v.toPrecision(2)} %` });
}
function renderTemp(x, g) {
  // the CPU temperature: the hottest minute of each bucket (from v0.8.2 on);
  // the line coloured by its height — green while fine, amber from 70 °C, red
  // at 85 °C and above (the header's colours)
  const css = (n) => getComputedStyle(document.documentElement).getPropertyValue(n).trim();
  const tempRamp = [[60, css('--ok')], [70, css('--ok')], [78, css('--warn')], [85, css('--bad')]];
  const nowT = status && status.cpu_temp_c != null ? status.cpu_temp_c : null;
  $('#legend-temp').innerHTML = '<span><i class="ramp" style="background:linear-gradient(90deg,var(--ok),var(--ok) 35%,var(--warn) 65%,var(--bad))"></i>' +
    `CPU temperature, the hottest minute — green fine, amber from 70 °C, red from 85 °C${nowT != null ? ` · now <b class="temp ${tempClass(nowT)}">${fmt(nowT)} °C</b>` : ''}</span>` +
    (status && status.thermal ? `<span><i class="line dash"></i>the thermal guard's limit (on the ${status.thermal.average_min}-min mean)</span>` : '');
  const guard = status && status.thermal ? status.thermal.limit_c : null;
  Charts.line($('#chart-temp'), x, g.cpu_temp || x.t.map(() => null),
    { name: 'CPU temperature, the hottest minute', color: css('--ok'), ramp: tempRamp, fmtV: (v) => `${fmt(v)} °C`,
      fmtTick: (v) => `${fmt(v)} °C`, height: 110, minSpan: 20,
      mark: guard == null ? null : { value: guard, label: `thermal guard ${fmt(guard)} °C (on the mean)` } });
}
function renderStatsTables(d) {

  // CW, RTTY, FT8 and JS8 one under the other in every table cell
  const modes = [['CW', d.cw], ...(d.rtty ? [['RTTY', d.rtty]] : []), ...(d.ft8 ? [['FT8', d.ft8]] : []),
    ...(d.js8 ? [['JS8', d.js8]] : [])];
  renderStatsSummary(d);

  const hrs = (d.n * d.step_min) / 60;
  // the range in words, for the heads: "24 h", "7 days", and when a past window
  const span = hrs < 48 ? `${fmt(hrs)} h` : `${fmt(hrs / 24)} days`;
  const upTo = stats.end ? ` to ${new Date(stats.end * 1000).toISOString().slice(0, 16).replace('T', ' ')} UTC` : '';
  $('#stats-table-h').textContent = `Table: the bands over the last ${span}${upTo}`;
  const has = (mm, b) => ['spots', 'active'].some((k) => mm[k][b].some((v) => v != null));
  // the columns, each with what it counts (the note under the table too) and
  // its number for the bar beside the value (longest bar = the column's most)
  const cols = [
    [`spots in ${span}`, 'spots sent to the telnet feed in the range', (b, mm) => sum(mm.spots[b]), (v) => fmt(v)],
    ['spots per hour', `the spots divided by the ${span} of the range`, (b, mm) => sum(mm.spots[b]) / hrs, (v) => fmt(v, 1)],
    [`calls decoded in ${span}`, 'calls that came into the band\'s station list — read and validated, spotted or not',
      (b, mm) => sum(mm.stations[b]), (v) => fmt(v)],
    [`busy decoders, mean of ${span}`, 'channel decoders reading running text, on average over the range (FT8, JS8: the stations heard sending a minute)', (b, mm) => mean(mm.active[b]),
      (v) => fmt(v, 1)],
    [`SNR, mean of ${span}`, 'the typical SNR of the spots: the median of each minute\'s spots, averaged',
      (b, mm) => mean(mm.snr[b]), (v) => `${fmt(v)} dB`],
  ];
  const top = cols.map(([, , f]) => Math.max(0, ...d.bands.flatMap((b) => modes.map(([, mm]) => (has(mm, b) ? f(b, mm) || 0 : 0)))));
  const cell = (b, c) => modes.map(([l, mm]) => {
    const v = has(mm, b) ? cols[c][2](b, mm) : null;
    const w = v == null || !(top[c] > 0) ? 0 : Math.max(0, (100 * v) / top[c]);
    return `<div class="ml ${l.toLowerCase()} tb"><span class="tv">${v == null ? '–' : cols[c][3](v)}</span>` +
      `<span class="trk"><i style="width:${w.toFixed(1)}%"></i></span></div>`;
  }).join('');
  $('#stats-table').innerHTML = '<tr><th class="l">band</th><th class="l">mode</th>' +
    `${cols.map(([n, t]) => `<th class="l" title="${esc(t)}">${n}</th>`).join('')}</tr>` +
    topDown(d.bands).map((b) => `<tr><td class="l">${esc(b)}</td>` +
      `<td class="l">${modes.map(([l]) => {
        const p = stats.end ? null : pausedNow(b, l);
        return `<div class="ml ${l.toLowerCase()}">${l}${p ? ` <span class="${offClass(p)}" title="${esc(pausedText(p))}">OFF now</span>` : ''}</div>`;
      }).join('')}</td>` +
      cols.map((_, c) => `<td>${cell(b, c)}</td>`).join('') + '</tr>').join('');
  $('#stats-cols').innerHTML = cols.map(([n, t]) => `<b>${n}</b> = ${esc(t)}`).join(' · ');
}

// Under the table, the visitors: at home (the LAN, a manager) the whole log —
// address, what they watched; from outside the calls of the last 24 h and
// how long each stayed (/api/visitors answers by who asks)
let statsVisAt = 0;
async function renderStatsVisitors(force) {
  if (!force && Date.now() - statsVisAt < 30000) return;
  statsVisAt = Date.now();
  let v;
  try { v = await getJSON('api/visitors'); } catch (e) { return; }
  const box = $('#stats-vis');
  box.hidden = !!v.off;
  if (v.off) return;
  const t = (s) => esc(String(s || '').replace('T', ' ').replace(/:\d\dZ$/, ''));
  const dur = (s) => { s = Number(s) || 0; return s >= 3600 ? `${Math.floor(s / 3600)} h ${Math.floor(s / 60) % 60} min` : s >= 60 ? `${Math.floor(s / 60)} min` : `${s} s`; };
  const open = v.open || [], past = v.visits || [];
  const calls = new Set([...open, ...past].map((r) => r.call));
  const total = [...open, ...past].reduce((a, r) => a + (Number(r.secs) || 0), 0);
  $('#stats-vis-h').textContent = v.public
    ? `Visitors from outside · the last ${v.hours} h · ${calls.size} call${calls.size === 1 ? '' : 's'}`
    : `Visitors from outside · the last ${fmt(past.length + open.length)} visits · ${calls.size} call${calls.size === 1 ? '' : 's'} · ${dur(total)} together`;
  const full = !v.public;
  const freqs = (f) => esc(f || '').replace(/,/g, ', ').replace(/=(\d+)/g, ' $1 s');
  const addr = (r) => `${esc(r.addr)}${r.fwd ? ` <span class="mut">for ${esc(r.fwd)}</span>` : ''}`;
  const row = (r, now) => `<tr${now ? ' class="ok"' : ''}><td class="l">${t(r.start)}${now ? ' <b>now</b>' : ''}</td>` +
    `<td class="l"><b>${esc(r.call)}</b></td><td>${dur(r.secs)}</td>` +
    (full ? `<td class="l">${addr(r)}</td><td class="l">${freqs(r.freqs)}</td>` : '') + '</tr>';
  $('#stats-vis-t').innerHTML = '<tr><th class="l">start UTC</th><th class="l">call</th><th>stayed</th>' +
    (full ? '<th class="l">address</th><th class="l">watched on the waterfall (10 s or more)</th>' : '') + '</tr>' +
    open.map((r) => row(r, true)).join('') + past.map((r) => row(r, false)).join('') +
    (!open.length && !past.length ? `<tr><td colspan="${full ? 5 : 3}" class="mut">no visitor${v.public ? ' in 24 h' : ' yet'}</td></tr>` : '');
}

// Under the bands' table, the WSPR stations of the last 24 h (/api/wspr):
// newest first, or by a column clicked; the distance from the station's place
const wspr = { at: 0, data: null, sort: 'last', down: true, all: false };
// the stations, at most once a minute (the Status page's heatmap too)
async function wsprFetch(force) {
  if (!force && Date.now() - wspr.at < 60000) return;
  wspr.at = Date.now();
  try { wspr.data = await getJSON('api/wspr'); } catch (e) { /* the last one stays */ }
}
// ---- Statistics → Phasing (docs/PHASING.md) ----------------------------------------
// A phased band's coarse waterfall: /api/phase_hist, one byte a channel a
// row (0.25 dB, -128 none), the rows of the stats window (a minute each up
// to 7 days, a quarter hour beyond; merged to ≤ 720), and the band's medians.
const phaseH = { band: '', plane: 'drop', at: 0, key: '', data: null };
function phaseBands() {
  return status && status.bands ? status.bands.filter((b) => b.phase) : [];
}
function phaseColour(db, plane) {
  // interference: 0 grey, red where it got worse, yellow → green up to 30 dB;
  // gain the same way, its scale 15 dB
  const top = plane === 'gain' ? 15 : 30;
  if (db < -1) { const t = Math.min(1, (-db - 1) / 6); return [120 + 135 * t, 40, 40]; }
  if (db < 1) return [52, 60, 72];
  const t = Math.min(1, (db - 1) / (top - 1));
  return t < 0.5 ? [80 + 350 * t, 80 + 260 * t, 40] : [255 - 300 * (t - 0.5), 210 + 30 * (t - 0.5), 40 + 120 * (t - 0.5)];
}
async function renderPhase(force) {
  const card = $('#card-phase'), list = phaseBands();
  card.hidden = !list.length;
  if (!list.length) return;
  const sel = $('#phase-band');
  if (!list.some((b) => b.band === phaseH.band)) phaseH.band = list[0].band;
  sel.innerHTML = ladderOrder(list).map((b) => `<option${b.band === phaseH.band ? ' selected' : ''}>${esc(b.band)}</option>`).join('');
  const key = `${phaseH.band}|${stats.hours}|${stats.end || 0}`;
  if (force || key !== phaseH.key || Date.now() - phaseH.at > 60000) {
    try {
      phaseH.data = await getJSON(`api/phase_hist?band=${encodeURIComponent(phaseH.band)}&hours=${stats.hours}${stats.end ? `&end=${stats.end}` : ''}`);
      phaseH.key = key;
      phaseH.at = Date.now();
    } catch (e) { phaseH.data = null; }
  }
  drawPhase();
  phaseVerdict();
  phaseDigi();
}
// FT8 / FT4 and JS8 on a band on both antennas (Settings → Bands & modes,
// [phase] digital): what the FT8 window measures on B against A and the
// antenna it picked, and — merged decoding — what each way decoded, counted
// over the cycles all three decoded since the start (status.ft8,
// status.js8, docs/PHASING.md).
// a merged band's counts (rx[].div of either): cycles, merged, the
// combination, each antenna, and what merging gave — six cells
function phaseDigiCells(d, noun) {
  if (!d.cycles || !d.all) {
    return `<td>${fmt(d.cycles)}</td><td>—</td><td>—</td><td>—</td><td>—</td><td class="l flat">nothing decoded yet</td>`;
  }
  const add = d.all - d.sum, pct = d.sum ? 100 * add / d.sum : null;
  const cls = add > 0 && (pct == null || pct >= 2) ? 'good' : 'flat';
  const say = add > 0 ? `+${fmt(add)} ${noun}${pct == null ? '' : ` (+${pct.toFixed(pct < 10 ? 1 : 0)} %)`} over the combination alone`
    : 'nothing over the combination alone';
  return `<td>${fmt(d.cycles)}</td><td class="${cls}"><b>${fmt(d.all)}</b></td>`
    + `<td title="only the combination decoded ${fmt(d.only_sum)} of them">${fmt(d.sum)}</td>`
    + `<td title="only this antenna decoded ${fmt(d.only_a)} of them">${fmt(d.a)}</td>`
    + `<td title="only this antenna decoded ${fmt(d.only_b)} of them">${fmt(d.b)}</td>`
    + `<td class="l ${cls}">${say}</td>`;
}
function phaseDigi() {
  const el = $('#phase-digi');
  if (!el) return;
  const f = status && status.ft8, rx = f && f.on ? (f.rx || []).filter((r) => r.div) : [];
  const j8 = status && status.js8, jrx = j8 && j8.on ? (j8.rx || []).filter((r) => r.div) : [];
  if (!rx.length && !jrx.length) { el.innerHTML = ''; return; }
  const sg = (x) => (x == null ? '—' : `${x > 0 ? '+' : x < 0 ? '−' : ''}${Math.abs(x).toFixed(1)}`);
  const merged = rx.some((r) => r.div.mode === 'merged') || jrx.length > 0;
  const rows = ladderOrder(rx).map((r) => {
    const d = r.div, band = (status.bands || []).find((b) => b.band === r.band);
    const wins = (band && band.phase && band.phase.win) || [];
    // each dial: the window on B against A, and the antenna the decoders get there
    const dials = (f.dials || []).filter((x) => x.rx_band === r.band).map((x) => {
      const w = wins.find((y) => Math.abs(y.lo_khz * 1000 - x.lo_hz) < 2);
      const ref = w && w.ref ? ` → ${esc(antIn(w.ref === 'b' ? 1 : 0))}` : '';
      const dec = merged && x.snr_ba_db != null ? ` (the decoder ${sg(x.snr_ba_db)})` : '';
      return `${esc(x.mode)} ${x.win_ba_db == null ? '—' : `${sg(x.win_ba_db)} dB`}${dec}${ref}`;
    }).join(' · ');
    if (d.mode !== 'merged') {
      return `<tr><td class="l"><b>${esc(r.band)}</b></td>${merged ? '<td>—</td><td>—</td><td>—</td><td>—</td><td>—</td><td class="l flat">measured only</td>' : ''}`
        + `<td class="l">${dials}</td></tr>`;
    }
    return `<tr><td class="l"><b>${esc(r.band)}</b></td>${phaseDigiCells(d, 'messages')}<td class="l">${dials}</td></tr>`;
  }).join('');
  // JS8, merged: its frames the same way, and of those both antennas
  // decoded the decoder's SNR on B against A
  const jrows = ladderOrder(jrx).map((r) => `<tr><td class="l"><b>${esc(r.band)}</b></td>${phaseDigiCells(r.div, 'frames')}`
    + `<td class="l">${r.div.snr_ba_db == null ? '—' : `${sg(r.div.snr_ba_db)} dB`}</td></tr>`).join('');
  const since = Math.min(...rx.concat(jrx).map((r) => r.div.since || Infinity));
  const from = merged && isFinite(since) ? ` since ${new Date(since * 1000).toISOString().slice(0, 16).replace('T', ' ')} UTC` : '';
  const head = (what, unit, last) => `<tr><th class="l">${what}</th>${merged
    ? `<th title="the ${unit} all three were decoded in — only those are counted">${unit}</th>`
      + '<th title="what was decoded, each once: what goes out">merged</th>'
      + '<th title="what the band\'s combination alone decoded of them — what goes out without merging">the combination</th>'
      + `<th>${esc(antIn(0))} alone</th><th>${esc(antIn(1))} alone</th><th class="l">what merging gives</th>` : ''}${last}</tr>`;
  el.innerHTML = (rx.length ? `<table class="grid">${head('FT8 / FT4', 'cycles',
      `<th class="l" title="every cycle the window's stations measured on ${esc(antIn(1))} against ${esc(antIn(0))} (dB of SNR, the last cycles' mean) — past ±2 dB the decoders get that antenna">the window on ${esc(antIn(1))} against ${esc(antIn(0))}</th>`)}${rows}</table>` : '')
    + (jrx.length ? `<table class="grid">${head('JS8', 'periods',
      `<th class="l" title="the frames both antennas decoded: the decoder's SNR on ${esc(antIn(1))} against ${esc(antIn(0))}, the last ones' mean">${esc(antIn(1))} against ${esc(antIn(0))}</th>`)}${jrows}</table>` : '')
    + `<p class="sub mut">${merged ? `Messages${from}, counted over the cycles all three were decoded in. Merging takes about three times the ${rx.length && jrx.length ? 'FT8 and JS8' : jrx.length ? 'JS8' : 'FT8'} decoders' CPU.`
      : 'The window\'s own measure picks the antenna FT8 and FT4 decode on; Settings → Bands &amp; modes can also decode each antenna beside the combination and count what that gives.'}</p>`;
}
// Does phasing pay? A week of each phased band, measured on the stations'
// own keying: what the combination gave over the better antenna, over each
// antenna alone — and, where it gives nothing, the way to hand the second
// receiver back (the band on its better antenna alone, in Settings, unsaved).
const phaseV = { at: 0, data: null };
async function phaseVerdict() {
  const el = $('#phase-verdict');
  if (!el) return;
  if (!phaseV.data || Date.now() - phaseV.at > 300000) {
    try { phaseV.data = await getJSON('api/phase_hist?verdict=1&hours=168'); phaseV.at = Date.now(); } catch (e) { phaseV.data = null; }
  }
  const d = phaseV.data, list = d && d.bands ? d.bands : [];
  if (!list.length) { el.innerHTML = ''; return; }
  const sg = (x) => (x == null ? '—' : `${x > 0 ? '+' : x < 0 ? '−' : ''}${Math.abs(x).toFixed(1)}`);
  const may = !!document.getElementById('hdr-update');
  const rows = ladderOrder(list.map((v) => ({ ...v, band: v.band }))).map((v) => {
    const h = (v.meas_minutes || 0) / 60;
    if (h < 1 || v.meas_db == null) {
      return `<tr><td class="l"><b>${esc(v.band)}</b></td><td>${h.toFixed(1)} h</td><td>—</td><td>—</td><td>—</td>`
        + '<td class="l flat">not enough measured yet — it needs CW stations the decoder holds, an hour of them at least</td></tr>';
    }
    // the better antenna alone: the one the combination gains less over
    const better = (v.meas_b_db != null && v.meas_a_db != null && v.meas_b_db < v.meas_a_db) ? 1 : 0;
    const diff = v.meas_a_db != null && v.meas_b_db != null ? Math.abs(v.meas_a_db - v.meas_b_db) : 0;
    const cls = v.meas_db >= 0.5 ? 'good' : v.meas_db <= -0.5 ? 'bad' : 'flat';
    const btn = may ? ` <button type="button" class="small" data-solo="${esc(v.band)}" data-ant="${better + 1}" `
      + `title="Settings → Bands &amp; modes with ${esc(v.band)} set to ${esc(antIn(better))} — not saved until you press Save">run ${esc(v.band)} on ${esc(antIn(better))} alone</button>` : '';
    const say = cls === 'good' ? `pays: ${sg(v.meas_db)} dB over the better antenna (${esc(antIn(better))})`
      : cls === 'bad' ? `costs: ${sg(v.meas_db)} dB against ${esc(antIn(better))} alone — one antenna does better.${btn}`
        : `nothing either way: ${esc(antIn(better))} alone gives the same`
          + (diff >= 1 ? ` (the antennas are ${diff.toFixed(1)} dB apart — picking the better one is the whole gain)` : '')
          + ` and frees a receiver of the board.${btn}`;
    const held = v.held ? ` · the watchdog held it ${v.held >= 90 ? `${(v.held / 60).toFixed(1)} h` : `${v.held} min`}` : '';
    return `<tr><td class="l"><b>${esc(v.band)}</b></td><td>${h.toFixed(h < 10 ? 1 : 0)} h</td><td class="${cls}"><b>${sg(v.meas_db)}</b></td>`
      + `<td>${sg(v.meas_a_db)}</td><td>${sg(v.meas_b_db)}</td><td class="l ${cls}">${say}<span class="mut">${held}</span></td></tr>`;
  }).join('');
  el.innerHTML = '<table class="grid"><tr><th class="l">7 days</th><th title="the time with stations measured (CW stations a decoder held, three at least)">measured</th>'
    + '<th title="the combination\'s SNR over the better antenna\'s, on the stations\' own keying (dB, the mean of the minutes\' medians)">over the better</th>'
    + `<th>over ${esc(antIn(0))}</th><th>over ${esc(antIn(1))}</th><th class="l">does it pay?</th></tr>${rows}</table>`
    + '<p class="sub mut">dB of SNR, measured on the stations\' own keying (CW). Against it stands what a phased band takes: a second receiver of the board and about twice the band\'s CPU.</p>';
}
// "run it on one antenna alone": the band's row in Settings → Bands & modes, changed and not saved
on('#phase-verdict', 'click', async (e) => {
  const b = e.target.closest('button[data-solo]');
  if (!b) return;
  show('settings');
  showPane('bands');
  for (let i = 0; i < 40; i++) {                     // the form loads
    const tr = [...document.querySelectorAll('#band-rows tr')].find((r) => (r.dataset.seg || (r.querySelector('[data-k=name]') || {}).value) === b.dataset.solo);
    const sel = tr && tr.querySelector('select[data-k=input]');
    if (sel && !sel.disabled) {
      if (sel.value !== b.dataset.ant) {
        sel.value = b.dataset.ant;                    // as a pick by hand: both events (input marks the form unsaved)
        sel.dispatchEvent(new Event('input', { bubbles: true }));
        sel.dispatchEvent(new Event('change', { bubbles: true }));
      }
      tr.scrollIntoView({ block: 'center' });
      tr.classList.add('flash');
      setTimeout(() => tr.classList.remove('flash'), 2500);
      return;
    }
    await new Promise((r) => setTimeout(r, 100));
  }
});
function drawPhase() {
  const d = phaseH.data, cv = $('#phase-cv');
  const band = phaseBands().find((b) => b.band === phaseH.band);
  const now = band && band.phase;
  const sgn = (x) => (x == null ? '—' : `${x > 0 ? '+' : x < 0 ? '−' : ''}${Math.abs(x).toFixed(1)} dB`);
  $('#phase-card-sub').textContent = now
    ? `${phaseH.band}: now ${now.mode.toUpperCase()}${now.b_missing ? ', IN2 missing' : ''}`
      + (now.watchdog ? ` — the watchdog holds it on antenna ${now.watchdog.ant.toUpperCase()} alone` : '')
      + ` — measured ${sgn(now.meas_db)} over the better antenna on ${now.meas_n || 0} stations, interference ${now.drop_db == null ? '—' : `${now.drop_db.toFixed(1)} dB`} off the floor, coherence ${now.coherence == null ? '—' : now.coherence.toFixed(2)}`
    : '';
  if (!d || !d.rows) {
    cv.height = 0;
    $('#phase-note').textContent = 'nothing kept yet — a row a minute from the first one on';
    return;
  }
  const plane = phaseH.plane, n = d.nchan, rows = d.rows;
  const bytes = Uint8Array.from(atob(d[plane]), (c) => c.charCodeAt(0));
  const v = new Int8Array(bytes.buffer);
  const dpr = devicePixelRatio || 1, W = cv.clientWidth || 800, strip = 90, H = Math.max(140, Math.min(380, rows * 2));
  cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr); cv.style.height = `${H}px`;
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.fillStyle = '#05090e'; g.fillRect(0, 0, W, H);
  // the picture: n × rows pixels, the newest row on top, scaled to fit
  const img = new ImageData(n, rows);
  for (let r = 0; r < rows; r++) {
    const y = rows - 1 - r, est = d.est[r];
    for (let c = 0; c < n; c++) {
      const q = v[r * n + c], o = (y * n + c) * 4;
      let rgb = q === -128 ? [5, 9, 14] : phaseColour(q / 4, plane);
      if (est && q !== -128) rgb = rgb.map((x) => 0.45 * x + 0.55 * 70);
      img.data[o] = rgb[0]; img.data[o + 1] = rgb[1]; img.data[o + 2] = rgb[2]; img.data[o + 3] = 255;
    }
  }
  const tmp = document.createElement('canvas'); tmp.width = n; tmp.height = rows;
  tmp.getContext('2d').putImageData(img, 0, 0);
  const left = 44, bottom = 16, pw = W - left - strip - 8, ph = H - bottom;
  g.imageSmoothingEnabled = false;
  g.drawImage(tmp, left, 0, pw, ph);
  // time on the left, frequency below
  g.fillStyle = '#6a7d96'; g.font = '10px RC, sans-serif'; g.textBaseline = 'middle'; g.textAlign = 'right';
  const tOf = (r) => new Date((d.t0 + r * d.step_min * 60) * 1000);
  for (let k = 0; k <= 4; k++) {
    const r = Math.round((rows - 1) * k / 4), y = Math.max(6, Math.min(ph - 6, ph - ((r + 0.5) / rows) * ph));
    const t = tOf(r);
    g.fillText(stats.hours > 48 ? `${t.getUTCDate()}.${t.getUTCMonth() + 1}.` : `${String(t.getUTCHours()).padStart(2, '0')}:${String(t.getUTCMinutes()).padStart(2, '0')}`, left - 4, y);
  }
  g.textAlign = 'center'; g.textBaseline = 'alphabetic';
  const centre = band ? band.centre_hz : 0;
  for (let k = 0; k <= 4; k++) {
    const i = (n - 1) * k / 4, f = centre + d.first_hz + i * d.spacing_hz;
    g.textAlign = k === 0 ? 'left' : k === 4 ? 'right' : 'center';
    g.fillText(fmtKhz(f / 1000), left + ((i + 0.5) / n) * pw, H - 3);
  }
  // the medians on the right: interference (yellow) and gain (cyan), 0 … 30 dB
  const sx = W - strip, sw = strip - 6;
  g.strokeStyle = '#1a283a'; g.strokeRect(sx + 0.5, 0.5, sw, ph - 1);
  const line = (arr, colour, top) => {
    g.strokeStyle = colour; g.lineWidth = 1.5; g.beginPath();
    let on = false;
    for (let r = 0; r < rows; r++) {
      const val = arr[r];
      if (val == null) { on = false; continue; }
      const x = sx + Math.max(0, Math.min(1, val / top)) * sw, y = ph - ((r + 0.5) / rows) * ph;
      if (on) g.lineTo(x, y); else g.moveTo(x, y);
      on = true;
    }
    g.stroke();
  };
  line(d.sum.drop_db, '#ffd24a', 30);
  line(d.sum.gain_db, '#58d6ff', 15);
  g.fillStyle = '#6a7d96'; g.textAlign = 'left'; g.fillText('0', sx + 2, H - 3); g.textAlign = 'right'; g.fillText('dB', W - 8, H - 3);
  const med = (a) => { const x = a.filter((y) => y != null).sort((p, q) => p - q); return x.length ? x[x.length >> 1] : null; };
  const md = med(d.sum.drop_db), mg = med(d.sum.gain_db), mc = med(d.sum.coherence);
  $('#phase-legend').innerHTML = `<span style="color:#ffd24a">━ interference off the floor (0–30 dB)</span> · <span style="color:#58d6ff">━ gain (0–15 dB)</span>` +
    ` · A = ${esc(antIn(0))}, B = ${esc(antIn(1))}`;
  $('#phase-note').textContent = `over the window: interference ${md == null ? '—' : `${md.toFixed(1)} dB`} off the floor, `
    + `stations ${mg == null ? '—' : `${mg > 0 ? '+' : ''}${mg.toFixed(1)} dB`} over the better antenna, coherence ${mc == null ? '—' : mc.toFixed(2)} (medians); `
    + `a row ${d.step_min} min, ${rows} rows, ${n} channels of ${d.spacing_hz} Hz`;
}
document.addEventListener('change', (e) => {
  if (e.target.id === 'phase-band') { phaseH.band = e.target.value; renderPhase(true); }
  if (e.target.id === 'phase-plane') { phaseH.plane = e.target.value; drawPhase(); }
});

async function renderStatsWspr(force) {
  await wsprFetch(force);
  const d = wspr.data, box = $('#stats-wspr');
  box.hidden = !d || !!d.off;
  if (box.hidden) return;
  const site = status && typeof SkMap !== 'undefined' ? SkMap.site(status.locator, status.call) : null;
  const rows = d.stations.map((s) => {
    const ll = typeof SkMap !== 'undefined' ? SkMap.locToLL(s.grid) : null;
    return { ...s, km: site && ll ? SkMap.geo(site, ll.lat, ll.lon).km : null };
  });
  const key = wspr.sort, dir = wspr.down ? -1 : 1;
  rows.sort((a, b) => {
    const x = a[key], y = b[key];
    if (x == null || y == null) return x == null ? (y == null ? 0 : 1) : -1;
    return (typeof x === 'string' ? x.localeCompare(y) : x - y) * dir || b.last - a.last;
  });
  const cols = [
    ['call', 'call', 'l', 'the station heard'],
    ['grid', 'locator', 'l', 'the locator it sends (the longest heard)'],
    ['km', 'km', '', 'the distance from this station (its locator, else its call\'s DXCC)'],
    ['bands', 'bands', 'l', 'every band it was heard on in 24 h'],
    ['last', 'last heard UTC', 'l', 'the even minute of its newest decode — the band and the frequency beside'],
    ['snr', 'SNR', '', 'dB in 2500 Hz, the newest decode (wsprd)'],
    ['best', 'best', '', 'the best SNR in 24 h'],
    ['dbm', 'power', '', 'the power it sends, dBm (and in W)'],
    ['n', 'decodes', '', 'its decodes in 24 h, all bands'],
    ['drift', 'drift', '', 'Hz a minute, the newest decode'],
  ];
  const watt = (dbm) => { const w = 10 ** ((dbm - 30) / 10); return w >= 1 ? `${fmt(w, w < 10 ? 1 : 0)} W` : `${fmt(w * 1000, w < 0.01 ? 1 : 0)} mW`; };
  const cell = (r, k) => k === 'call' ? `<b>${esc(r.call)}</b>`
    : k === 'grid' ? esc(r.grid || '–')
    : k === 'km' ? (r.km == null ? '–' : fmt(r.km))
    : k === 'bands' ? esc(r.bands.replace(/,/g, ', '))
    : k === 'last' ? `${new Date(r.last * 1000).toISOString().slice(11, 16)} <span class="mut">${esc(r.band)} ${fmtKhz(r.freq / 1000, 3)}</span>`
    : k === 'snr' || k === 'best' ? `${fmt(r[k])} dB`
    : k === 'dbm' ? `${fmt(r.dbm)} <span class="mut">${watt(r.dbm)}</span>`
    : fmt(r[k]);
  const shown = wspr.all ? rows : rows.slice(0, 200);
  const calls = rows.length;
  $('#stats-wspr-h').textContent = `WSPR: the stations heard in the last ${d.hours} h · ${fmt(calls)} call${calls === 1 ? '' : 's'} · ${fmt(d.spots)} decodes`;
  $('#stats-wspr-t').innerHTML = '<tr>' + cols.map(([k, n, c, t]) =>
    `<th class="${c} sort${k === key ? ' on' : ''}" data-k="${k}" title="${esc(t)} — click: sort">${n}${k === key ? (wspr.down ? ' ▾' : ' ▴') : ''}</th>`).join('') + '</tr>' +
    (shown.length ? shown.map((r) => '<tr>' + cols.map(([k, , c]) => `<td class="${c}">${cell(r, k)}</td>`).join('') + '</tr>').join('')
      : `<tr><td colspan="${cols.length}" class="mut">no WSPR station decoded in ${d.hours} h${status && status.wspr && status.wspr.on && !status.wspr.dials.length ? ' — no WSPR frequency inside the bands received' : ''}</td></tr>`);
  $('#stats-wspr-note').innerHTML = (rows.length > shown.length
    ? `the first ${fmt(shown.length)} of ${fmt(rows.length)} · <a href="#" id="wspr-all">show all</a> · ` : '') +
    (status && status.wspr && status.wspr.on
      ? `decoded on ${status.wspr.dials.map((x) => `${esc(x.band)} ${fmtKhz(x.dial_hz / 1000)}`).join(', ') || 'no frequency'}` +
        (status.wspr.upload ? ` · sent to WSPRnet as ${esc(status.wspr.call)}` : '')
      : 'WSPR is off now (Settings → Decoders) — the stations heard before');
}
on('#stats-wspr-t', 'click', (e) => {
  const th = e.target.closest('th[data-k]');
  if (!th) return;
  const k = th.dataset.k;
  if (wspr.sort === k) wspr.down = !wspr.down;
  else { wspr.sort = k; wspr.down = !['call', 'grid', 'bands'].includes(k); }
  renderStatsWspr();
});
on('#stats-wspr-note', 'click', (e) => {
  if (e.target.id !== 'wspr-all') return;
  e.preventDefault();
  wspr.all = true;
  renderStatsWspr();
});

tabs.stats = {
  enter() { this.refresh(true); },
  async refresh(force) {
    // drawn before the first status came: again now that the station's place is known
    if (!force && stats.data && !stats.sited && status) renderStats();
    // history moves by the minute: refetch at most every 30 s
    if (!force && (stats.end || Date.now() - stats.at < 30000)) return;   // a past window stays
    ['#chart-spots', '#chart-active', '#chart-cpu', '#chart-temp'].forEach((id) => $(id).classList.add('loading'));
    stats.data = await getJSON(`stats.json?hours=${stats.hours}${stats.end ? `&end=${stats.end}` : ''}`);
    stats.at = Date.now();
    renderStats();
    fetchLoss(force);
    renderStatsVisitors(force);
    renderStatsWspr(force);
    renderPhase(force);
  },
};
// The time slider: shown while the range is shorter than the history kept;
// right = now, left = as far back as the oldest record. All charts follow.
// Above it, the whole history in small (spots per bucket, CW + RTTY) with the
// window the charts show as a frame that moves with the slider while it is
// dragged — and the frame can be dragged (or the history clicked) directly.
function sliderStep() { return stats.hours <= 24 ? 1 : stats.hours <= 168 ? 6 : stats.hours <= 2160 ? 24 : 24 * 7; }
const over = { key: '', at: 0, data: null, maxOff: 0, busy: false };
function renderTimebar(d) {
  const bar = $('#timebar'), inp = $('#t-end');
  const nowS = Math.floor(Date.now() / 1000);
  const back = d.first ? Math.floor((nowS - d.first) / 3600) - stats.hours : 0;
  bar.hidden = back < sliderStep();
  if (bar.hidden) return;
  const step = sliderStep(), maxOff = Math.floor(back / step) * step;
  inp.min = String(-maxOff); inp.max = '0'; inp.step = String(step);
  const off = stats.end ? Math.round((nowS - stats.end) / 3600) : 0;
  if (document.activeElement !== inp && !over.drag) inp.value = String(-Math.min(off, maxOff));
  over.maxOff = maxOff;
  timeLabel(-Number(inp.value));
  // the history the slider spans: fetched once per range, again after 5 min
  const key = `${maxOff + stats.hours}`;
  if ((over.key !== key || Date.now() - over.at > 300000) && !over.busy) {
    over.busy = true;
    getJSON(`stats.json?hours=${Math.min(17520, maxOff + stats.hours)}`)
      .then((o) => { over.data = o; over.key = key; over.at = Date.now(); drawOver(); })
      .catch(() => {})
      .finally(() => { over.busy = false; });
  }
  drawOver();
}
// the overview's time axis: from the slider's leftmost window start to now
function overSpan() {
  const nowS = Math.floor(Date.now() / 1000);
  return { t0: nowS - (over.maxOff + stats.hours) * 3600, t1: nowS };
}
function drawOver() {
  const box = $('#t-over');
  if (!box || $('#timebar').hidden) return;
  const W = Math.max(200, box.clientWidth), H = 48;
  const { t0, t1 } = overSpan(), xt = (t) => ((t - t0) / (t1 - t0)) * W;
  let bars = '';
  const o = over.data;
  if (o) {
    const tot = Array.from({ length: o.n }, (_, i) => {
      let v = 0, any = false;
      for (const mm of [o.cw, o.rtty]) {
        if (!mm) continue;
        for (const b of o.bands) { const x = mm.spots[b][i]; if (x != null) { v += x; any = true; } }
      }
      return any ? v : null;
    });
    const mx = Math.max(1, ...tot.filter((v) => v != null));
    const bw = Math.max(1, xt(o.t0 + o.step_min * 60) - xt(o.t0));
    tot.forEach((v, i) => {
      if (!v) return;
      const x = xt(o.t0 + i * o.step_min * 60), h = Math.max(1, (H - 4) * Math.sqrt(v / mx));
      if (x + bw < 0 || x > W) return;
      bars += `M${x.toFixed(1)},${H}v${(-h).toFixed(1)}h${bw.toFixed(1)}v${h.toFixed(1)}Z`;
    });
  }
  const off = -Number($('#t-end').value), end = t1 - off * 3600, start = end - stats.hours * 3600;
  const a = Math.max(0, xt(start)), b = Math.min(W, xt(end));
  // the history dim, the charts' window bright inside a green frame
  box.innerHTML = `<svg viewBox="0 0 ${W} ${H}" height="${H}" preserveAspectRatio="none">` +
    `<defs><clipPath id="t-win"><rect x="${a.toFixed(1)}" y="0" width="${Math.max(2, b - a).toFixed(1)}" height="${H}"/></clipPath></defs>` +
    `<path d="${bars}" fill="var(--axis)" opacity=".7"/>` +
    `<rect class="win" x="${a.toFixed(1)}" y="1" width="${Math.max(3, b - a).toFixed(1)}" height="${H - 2}"/>` +
    `<path d="${bars}" fill="var(--fg)" opacity=".8" clip-path="url(#t-win)"/>` +
    `${o ? '' : `<text x="${W / 2}" y="${H / 2 + 4}" text-anchor="middle" font-size="11" fill="var(--tick)">loading the history…</text>`}</svg>`;
}
function timeLabel(offH) {
  const nowS = Math.floor(Date.now() / 1000), end = nowS - offH * 3600, start = end - stats.hours * 3600;
  const f = (t) => { const x = new Date(t * 1000); return `${x.getUTCDate()}.${x.getUTCMonth() + 1}.${stats.hours > 2160 ? x.getUTCFullYear() : ''} ${String(x.getUTCHours()).padStart(2, '0')}:00`; };
  $('#t-label').textContent = offH ? `${f(start)} – ${f(end)} UTC` : `the last ${stats.hours >= 48 ? `${stats.hours / 24} days` : `${stats.hours} h`}, up to now`;
  $('#t-now').disabled = !offH;
}
on('#t-end', 'input', (e) => { timeLabel(-Number(e.target.value)); drawOver(); });
on('#t-end', 'change', (e) => {
  const off = -Number(e.target.value);
  stats.end = off ? Math.floor(Date.now() / 1000) - off * 3600 : null;
  tabs.stats.refresh(true);
});
// the overview: press or drag puts the window's middle under the pointer
function overPick(e) {
  const box = $('#t-over'), r = box.getBoundingClientRect(), { t0, t1 } = overSpan();
  const t = t0 + ((e.clientX - r.left) / r.width) * (t1 - t0) + (stats.hours * 3600) / 2;
  const step = sliderStep();
  const off = Math.min(over.maxOff, Math.max(0, Math.round((t1 - t) / 3600 / step) * step));
  $('#t-end').value = String(-off);
  timeLabel(off);
  drawOver();
}
on('#t-over', 'pointerdown', (e) => {
  over.drag = true;
  e.currentTarget.setPointerCapture(e.pointerId);
  overPick(e);
});
on('#t-over', 'pointermove', (e) => { if (over.drag) overPick(e); });
const overDone = () => {
  if (!over.drag) return;
  over.drag = false;
  $('#t-end').dispatchEvent(new Event('change'));
};
on('#t-over', 'pointerup', overDone);
on('#t-over', 'pointercancel', overDone);
on('#t-now', 'click', () => { stats.end = null; tabs.stats.refresh(true); });

for (const b of document.querySelectorAll('#range button')) {
  b.addEventListener('click', () => {
    stats.hours = Number(b.dataset.h);
    stats.end = null;
    for (const o of document.querySelectorAll('#range button')) o.classList.toggle('on', o === b);
    tabs.stats.refresh(true);
  });
}
let resizeT = 0;
window.addEventListener('resize', () => {
  clearTimeout(resizeT);
  resizeT = setTimeout(() => { if (tab === 'stats') renderStats(); }, 150);
});

// ---- settings --------------------------------------------------------------------
const cfg = { data: null, dirty: false };
// The settings in tabs of related ones, each a page; the form is one (Save
// takes every tab). A tab with an edit not saved carries a dot, one with a
// field marked wrong a red one; the tab is kept for a reload.
// Seven tabs by the manager's questions since 2026-12-05 (Station, Receiver,
// Bands & modes, Decoders, Spots out, Visitors, System); a tab of before (kept
// in sessionStorage, or named by older code) opens where its settings went.
const PANE_WAS = { radio: 'receiver', rp: 'receiver', decoding: 'decoders', digital: 'decoders', feed: 'spots',
  filters: 'spots', network: 'visitors' };
const paneName = (n) => PANE_WAS[n] || n || 'station';
let setPane = (() => { try { return paneName(sessionStorage.getItem('ionospotter-settab')); } catch (e) { return 'station'; } })();
const paneShown = (b) => b && getComputedStyle(b).display !== 'none';
function showPane(name) {
  name = paneName(name);
  const btns = [...document.querySelectorAll('#set-tabs button[data-pane]')];
  let b = btns.find((x) => x.dataset.pane === name);
  if (!paneShown(b)) b = btns.find(paneShown);       // a tab hidden now (nothing but advanced settings on it)
  if (!b) return;
  setPane = b.dataset.pane;
  for (const x of btns) { x.classList.toggle('on', x === b); x.setAttribute('aria-selected', String(x === b)); }
  for (const p of document.querySelectorAll('#settings .set-pane')) p.hidden = p.dataset.pane !== setPane;
  try { sessionStorage.setItem('ionospotter-settab', setPane); } catch (e) { /* private window */ }
}
on('#set-tabs', 'click', (e) => { const b = e.target.closest('button[data-pane]'); if (b) showPane(b.dataset.pane); });
// A note under a field or a tile: its first sentence stays in sight, the rest
// folds under "(i) more" (the i drawn by the stylesheet: no font needed — Dan, 2026-12-05: walls of text under nearly every
// field). A note of one sentence, a short one, a warning, one the page writes
// itself (it has an id), the board's card and the notes marked data-nofold
// stay as they are. The nodes are moved, never written anew — a link or a
// field inside keeps its listeners.
const NOTE_MIN = 150, NOTE_MIN_REST = 70;
const NOTE_ABBR = /(?:\b(?:e\.g|i\.e|vs|cf|approx|ca|No)|\.\.)$/;
// where the first sentence of a note's own text ends: . ! or ? (and a closing
// quote or bracket), then a space and a capital, a digit or an opening quote
// or bracket — or the text's end when more of the note follows it; -1 = none
function noteCut(text, more) {
  const re = /[.!?]["”')\]]?(?=\s+["“'(\[]?[A-Z0-9]|\s*$)/g;
  for (let m; (m = re.exec(text));) {
    const end = m.index + m[0].length;
    if (NOTE_ABBR.test(text.slice(0, m.index))) continue;
    if (/^\s*$/.test(text.slice(end)) && !more) return -1;   // the note's own end
    return end;
  }
  return -1;
}
function noteFold(n) {
  if (n.textContent.length < NOTE_MIN) return;
  let cut = null;
  for (const c of [...n.childNodes]) {               // only the note's own text: never inside <b>, <code>, a link
    if (c.nodeType !== 3) continue;
    const k = noteCut(c.data, !!c.nextSibling);
    if (k >= 0) { cut = c.splitText(k); break; }
  }
  if (!cut) return;
  const tail = [];
  for (let x = cut; x; x = x.nextSibling) tail.push(x);
  if (tail.reduce((t, x) => t + x.textContent.trim().length, 0) < NOTE_MIN_REST) { n.normalize(); return; }
  const rest = document.createElement('span'), a = document.createElement('a');
  rest.className = 'note-rest';
  rest.hidden = true;
  for (const x of tail) rest.appendChild(x);
  a.href = '#';
  a.className = 'note-more';
  a.setAttribute('role', 'button');
  a.setAttribute('aria-expanded', 'false');
  a.textContent = 'more';
  n.append(' ', a, rest);
}
for (const n of document.querySelectorAll('#settings .set-pane small, #settings .set-pane p.note')) {
  if (n.id || n.hidden || n.dataset.nofold != null || n.matches('.bad, .warn, .ferr, .inline-w') ||
      n.closest('#rp-card, details.more, .mx-pop, label.check, .upd, .dcw') || n.querySelector('[id], button, input, select')) continue;
  noteFold(n);
}
on('#settings', 'click', (e) => {
  const a = e.target.closest && e.target.closest('a.note-more');
  if (!a) return;
  e.preventDefault();
  const rest = a.nextElementSibling, open = rest.hidden;
  rest.hidden = !open;
  a.textContent = open ? 'less' : 'more';
  a.setAttribute('aria-expanded', String(open));
});
// a link from one part of the settings to another: the matrix, the routes
const SET_GOTO = { mx: ['bands', '#mx-card'], routes: ['spots', '#routes'] };
on('#settings', 'click', (e) => {
  const a = e.target.closest && e.target.closest('a[data-goto]');
  if (!a) return;
  e.preventDefault();
  const [pane, sel] = SET_GOTO[a.dataset.goto] || [];
  if (!pane) return;
  showPane(pane);
  const t = $(sel);
  if (t) t.scrollIntoView({ block: 'center', behavior: 'smooth' });
});
const paneOf = (el) => el && el.closest && el.closest('.set-pane');
function paneMark(cls, els) {
  for (const b of document.querySelectorAll('#set-tabs button')) b.classList.remove(cls);
  for (const el of els) {
    const p = paneOf(el);
    const b = p && document.querySelector(`#set-tabs button[data-pane="${p.dataset.pane}"]`);
    if (b) b.classList.add(cls);
  }
}
function paneChanged(e) {
  const p = paneOf(e.target);
  if (!p || !cfg.data || (!e.target.name && !e.target.closest('#band-rows, #matrix, #mx-pop, #routes'))) return;   // a config field only
  const b = document.querySelector(`#set-tabs button[data-pane="${p.dataset.pane}"]`);
  if (b) b.classList.add('chg');
}
on('#settings', 'input', paneChanged);
on('#settings', 'change', paneChanged);
// An edit not saved yet: a bar in the header on every tab, and the browser
// asks before the page is left.
function setDirty(v) {
  cfg.dirty = v;
  const bar = $('#unsaved');
  if (bar) bar.hidden = !v;
}
addEventListener('beforeunload', (e) => {
  if (!cfg.dirty) return;
  e.preventDefault();
  e.returnValue = '';
});
on('#unsaved-show', 'click', () => show('settings'));
on('#unsaved-save', 'click', () => { show('settings'); $('#settings').requestSubmit(); });
on('#unsaved-discard', 'click', () => {
  if (tab === 'settings') tabs.settings.refresh(true); else setDirty(false);
});
// A call and a locator in capitals, whatever is typed (the caret stays put).
const upperFields = () => document.querySelectorAll('#settings input.upper');
on('#settings', 'input', (e) => {
  const t = e.target;
  if (!t.classList || !t.classList.contains('upper')) return;
  const u = t.value.toUpperCase();
  if (u === t.value) return;
  const a = t.selectionStart, b = t.selectionEnd;
  t.value = u;
  try { t.setSelectionRange(a, b); } catch (err) { /* not a text field */ }
});
const MAX_BANDS = 8;          // receivers an IP: the bands on it (a Red Pitaya's IP A, IP B)
const maxOn = (ip) => (ipRate(ip) === 384000 ? 4 : MAX_BANDS);   // 384 kHz: 4 (the board's ARM)
const MAX_LISTED = 32;        // [bands] lines, the ones off included

// Read-only settings (an address outside [web] settings_from) stay readable:
// a choice list still opens to show its options, a text field can be selected
// and copied — only nothing takes a change. Ticks and buttons are disabled.
function applyLock(root, may) {
  for (const inp of root.querySelectorAll('input, select, button')) {
    if (inp.tagName === 'SELECT') {
      inp.disabled = false;
      inp.dataset.locked = may ? '' : '1';
      inp.dataset.v = inp.value;
    } else if (inp.tagName === 'BUTTON' || inp.type === 'checkbox' || inp.type === 'file') {
      inp.disabled = !may;
    } else {
      inp.disabled = false;
      inp.readOnly = !may;
    }
  }
}
// a locked list snaps back to its value before anything sees the change
for (const ev of ['input', 'change']) {
  on('#settings', ev, (e) => {
    const t = e.target;
    if (t.tagName === 'SELECT' && t.dataset.locked === '1') {
      t.value = t.dataset.v;
      e.stopImmediatePropagation();
    }
  }, true);
}

// The segments a rate offers, as CW Skimmer offers them: per band its low
// edge and how many segments each rate takes (48, 96, 192 kHz). A segment
// spans 91/96 of the rate (45.5, 91, 182 kHz — the rest is the filter's
// edge), the first from the band's low edge, the next right above it. The
// rate is one for every receiver (the Red Pitaya's), so it sets the list;
// up to 8 of them are on (its receivers).
// (the last column, 384 kHz: not CW Skimmer's — a segment of 364 kHz each)
// 60 m (Dan, 2026-12-04; not in CW Skimmer's list): from 5330 kHz, so the
// first segment holds WRC-15's 5351.5–5366.5 kHz, its FT8 and WSPR dials
// and the US channels from 5332 kHz
const SEG_BANDS = [['160m', 1800000, 1, 1, 1, 1], ['80m', 3500000, 2, 1, 1, 1], ['60m', 5330000, 1, 1, 1, 1], ['40m', 7000000, 1, 1, 1, 1],
  ['30m', 10100000, 1, 1, 1, 1], ['20m', 14000000, 2, 1, 1, 1], ['17m', 18068000, 1, 1, 1, 1], ['15m', 21000000, 2, 1, 1, 1],
  ['12m', 24890000, 1, 1, 1, 1], ['10m', 28000000, 2, 2, 1, 1], ['6m', 50000000, 4, 2, 1, 1]];
function segments(rate) {
  const col = rate === 48000 ? 2 : rate === 192000 ? 4 : rate === 384000 ? 5 : 3, step = (rate * 91) / 96;
  const out = [];
  for (const b of SEG_BANDS) {
    for (let k = 0; k < b[col]; k++) out.push({ name: k ? `${b[0]}-${k + 1}` : b[0], hz: Math.round(b[1] + step / 2 + k * step) });
  }
  return out;
}
const bandRate = () => Number($('[name="radio.rate"]').value) || 96000;
const parseKhz = (v) => parseFloat(String(v).replace(/\s/g, '').replace(',', '.'));
// a band's centre in Hz: the one typed, else its segment's
const bandHz = (b) => (b.khz ? Math.round(parseKhz(b.khz) * 1000) : b.def);
// IQ on the wire for n receivers at a rate (HPSDR P1: 24-bit I and Q per
// receiver and a 16-bit mic word per sample, 504 bytes of them in each half
// of a 1032-byte packet; + Ethernet, IP and UDP headers)
function wireMbps(n, rate) {
  if (!n) return 0;
  return (rate / (2 * Math.floor(504 / (6 * n + 2)))) * (1032 + 42) * 8 / 1e6;
}

// The rows: every segment of the rate (a band of the config with its name
// takes it, its own centre kept — empty = the segment's) and the config's
// other bands as bands of the user's own, all in frequency order = the
// receivers' order. A segment band the new rate has not (80m-2 at 96 kHz)
// stays as a band of its own while it is on or set up, else it goes.
function withSegments(list, rate) {
  const left = [...list];
  const out = [];
  for (const s of segments(rate)) {
    const i = left.findIndex((b) => b.name === s.name), b = i >= 0 ? left.splice(i, 1)[0] : null;
    if (!b) { out.push({ seg: true, def: s.hz, name: s.name, khz: '', ...defModes(), on: false, worker: '', ip: 'a', input: 1 }); continue; }
    const hz = bandHz(b);
    out.push({ ...b, seg: true, def: s.hz, khz: b.khz && hz !== s.hz && !(b.seg && hz === b.def) ? b.khz : '' });
  }
  for (const b of left) {
    if (b.seg && !b.on && !setUp(b)) continue;
    out.push({ ...b, seg: false, khz: b.khz || fmtKhz(b.def / 1000, null, ' '), def: 0 });
  }
  return out.sort((a, b) => (bandHz(a) || Infinity) - (bandHz(b) || Infinity));
}
// a band off that is still saved: its own, or a segment set up beyond a plain CW one
function setUp(b) {
  const d = defModes();
  const modes = MX_MODES.some(([k]) => !!b[k] !== d[k]) || !!b.engine || Object.keys(b.sched || {}).length > 0;
  return !b.seg || modes || !!b.worker || !!b.khz || b.ip === 'b' || b.ip === 'ab' || b.input === 2 || b.input === 12;
}
// The band × mode matrix (Dan, 2026-11-27): what a band decodes, each mode
// with an optional schedule (schedule.h), CW with its engine. A new band
// decodes everything; the row of Bands carries it (tr.dataset.modes).
const MX_MODES = [['cw', 'CW'], ['rtty', 'RTTY'], ['ft8', 'FT8'], ['ft4', 'FT4'], ['js8', 'JS8'], ['wspr', 'WSPR'], ['jtty', 'JTTY']];
const defModes = () => ({ cw: true, engine: '', rtty: true, rtty_engine: '', ft8: true, ft4: true, js8: true, wspr: true, jtty: true, sched: {} });
function modesOf(tr) {
  try { return { ...defModes(), ...JSON.parse(tr.dataset.modes || '{}') }; } catch (e) { return defModes(); }
}
const modesPick = (b) => ({ cw: !!b.cw, engine: b.engine || '', rtty: !!b.rtty, rtty_engine: b.rtty_engine || '',
  ft8: !!b.ft8, ft4: !!b.ft4,
  js8: !!b.js8, wspr: !!b.wspr, jtty: !!b.jtty, sched: { ...(b.sched || {}) } });
// the board's two IPs: a Red Pitaya source only; extended = IN1 → A, IN2 → B
const rpOn = () => $('[name="radio.type"]').value === 'hpsdr-p1';
const rpSplit = () => !skrsOn() && $('[name="rp.mode"]').value === 'extended';
// SKRS (the skimmer's own bitstream): no IPs — slots, each band its own rate
const SLOTS = 24;
const skrsOn = () => rpOn() && ($('[name="rp.stream"]') || {}).value === 'skrs';
const bandOwnRate = (b) => (skrsOn() && b.rate) || bandRate();
const ipRate = (ip) => (ip === 'b' && Number($('[name="rp.b_rate"]').value)) || bandRate();
// A band's CW engine: '' = the default ([decode] engine, "cw" in [bands]),
// so a new default reaches it; a named one (cw:v4) stays whatever the
// default becomes. The file cannot tell "cw:v3" under a v3 default from
// "cw", so a band on the default's engine reads back as the default.
const ENGINE_SHORT = { v3: 'v3.1', v4: 'v4.1 DeepCW', v2: 'v2', deepcw: 'DeepCW v1' };
function defaultEngineText() {
  const e = $('[name="decode.engine"]').value || 'v3';
  return `default (${ENGINE_SHORT[e] || e})`;
}
// A digital mode's depth under its tick, as the engine's name under CW's and
// RTTY's (Dan, 2026-12-05: "pod digitální módy nastavení hloubky dekódování,
// když u CW a RTTY je dekodér"): the decoder's own setting — one for every
// band (Decoders, advanced) — in a word, def = it is the default
const JS8_SUBS = [['normal', '15 s'], ['fast', '10 s'], ['turbo', '6 s'], ['slow', '30 s, the deepest']];
function js8Subs() {
  const got = (($('[name="js8.submodes"]') || {}).value || '').toLowerCase().split(/[\s,]+/).filter(Boolean);
  const set = JS8_SUBS.map(([k]) => k).filter((k) => got.includes(k));
  return set.length ? set : JS8_SUBS.map(([k]) => k);            // empty = all four
}
function digDepth(k) {
  const f = (n) => $(`[name="${n}"]`) || {};
  if (k === 'ft8' || k === 'ft4') {
    const d = f('ft8.depth').value || '2';
    return { text: { 1: 'Fast', 2: 'Normal', 3: 'Deep' }[d] || `depth ${d}`, def: d === '2', cost: costOf(f('ft8.depth')),
             tip: `FT8 and FT4 depth ${d} of 3 (WSJT-X's Decode menu: Fast, Normal, Deep)` };
  }
  if (k === 'js8') {
    // the decoder started anew every period (js8.serve off) costs about ten
    // times the CPU of the kept-running one (34 s against 3 s of CPU in 180 s
    // a frequency, 2026-12-05; docs/JS8.md 144 against 14): said under the
    // tick — it hid in Decoders' advanced settings
    const set = js8Subs(), kept = f('js8.serve').checked !== false;
    return { text: `${set.length === JS8_SUBS.length ? '4 submodes' : set.length <= 2 ? set.join('+') : `${set.length} submodes`}${kept ? '' : ' · restarted'}`,
             def: set.length === JS8_SUBS.length && kept, cost: costOf(f('js8.serve')),
             tip: `JS8 submodes decoded: ${set.join(', ')}${kept ? '' : ' · not kept running'}` };
  }
  if (k === 'wspr') {
    const deep = !!f('wspr.deep').checked, sub = f('wspr.subtract').checked !== false;
    return { text: `${deep ? 'Deep' : 'Normal'}${sub ? '' : ' · 1 pass'}`, def: !deep && sub,
             tip: `WSPR: ${deep ? 'the deeper candidate search' : 'the normal candidate search'}, ${sub ? 'decoded signals subtracted and the rest decoded again' : 'one pass (nothing subtracted)'}` };
  }
  return null;
}
// … and in the cell's panel: the same setting, changed there (it writes the
// Decoders field, so Save lists it once)
function digPanel(mode) {
  const f = (n) => $(`[name="${n}"]`) || {};
  const note = '<small>the decoder\'s own setting — one for every band (the same field as under Decoders, advanced settings)</small>';
  if (mode === 'ft8' || mode === 'ft4') {
    const s = f('ft8.depth');
    return `<label>Depth — FT8 and FT4 <select data-dig="ft8.depth">${[...(s.options || [])].map((o) =>
      `<option value="${esc(o.value)}"${o.value === s.value ? ' selected' : ''}>${esc(o.textContent)}</option>`).join('')}</select>${costNote('ft8.depth')}${note}</label>`;
  }
  if (mode === 'js8') {
    const set = js8Subs();
    return `<div>Submodes — JS8</div><div class="mx-subs">${JS8_SUBS.map(([k, t]) =>
      `<label class="check"><input type="checkbox" data-sub="${k}"${set.includes(k) ? ' checked' : ''}> ${k} <small>(${t})</small></label>`).join('')}</div>` +
      `<label class="check"><input type="checkbox" data-dig="js8.serve"${f('js8.serve').checked !== false ? ' checked' : ''}> one decoder per frequency kept running</label>${costNote('js8.serve')}${note}`;
  }
  if (mode === 'wspr') {
    return `<label class="check"><input type="checkbox" data-dig="wspr.deep"${f('wspr.deep').checked ? ' checked' : ''}> Deeper candidate search <small>(slower, a few more decodes)</small></label>` +
      `<label class="check"><input type="checkbox" data-dig="wspr.subtract"${f('wspr.subtract').checked !== false ? ' checked' : ''}> Subtract decoded signals <small>(off = one pass)</small></label>${note}`;
  }
  return '';
}
// the RTTY engine the same way: a band's own (rtty:deep) or [decode] rtty_engine's
const RTTY_ENGINE_SHORT = { classic: 'classic', deep: 'DeepRTTY' };
function defaultRttyEngineText() {
  const e = $('[name="decode.rtty_engine"]').value || 'classic';
  return `default (${RTTY_ENGINE_SHORT[e] || e})`;
}

// A band's row. The antenna column is the one choice of what the band listens
// to (Dan, 2026-12-05: phasing was switched in two columns): IN1, IN2, or
// both combined (Φ). The file keeps its keys: both is ip=ab (a receiver on
// each IP) or in=12 (two receivers of one IP — two slots of IonoSpotter's own
// bitstream, which has no IPs, so there the IP column is not shown at all).
// With Pavel Demin's original the IP column says where the receivers are
// taken: A or B, and for a band on both antennas A (2 receivers), B (2
// receivers) or A + B (1 on each). Inputs = Split: the antenna names the IP.
function bandRow(b, may, rx, rate) {
  if (skrsOn() && b.ip === 'b') b.ip = 'a';          /* SKRS has no IPs */
  if (skrsOn()) rate = bandOwnRate(b);
  const split = rpSplit();
  const ip = b.ip === 'b' || b.ip === 'ab' ? b.ip : 'a';
  const input = ip === 'ab' ? 12 : split ? (ip === 'b' ? 2 : 1) : b.input === 12 ? 12 : b.input === 2 ? 2 : 1;
  const both = input === 12;
  const tr = document.createElement('tr');
  tr.dataset.phase = b.phase || '';
  const dis = may ? '' : ' disabled';
  tr.classList.toggle('off', !b.on);
  tr.dataset.seg = b.seg ? b.name : '';
  tr.dataset.def = b.def || '';
  tr.dataset.ip0 = ip;                               /* what the row had: a choice refused goes back to it */
  tr.dataset.in0 = String(input);
  const hz = bandHz(b);
  const span = Number.isFinite(hz) && hz > 0
    ? `${fmtKhz((hz - rate / 2) / 1000, 0, ' ')} – ${fmtKhz((hz + rate / 2) / 1000, 0, ' ')}` : '–';
  const bothTip = `both antennas at this centre — ${antIn(0)} and ${antIn(1)} — combined channel by channel before decoding (phasing): ` +
    `${skrsOn() ? 'two slots' : 'two receivers — two of one IP, or one on each IP (the column IP)'}; needs IonoSpotter's agent on the board. ` +
    'How they are combined: the list under the table';
  const ipTip = split ? 'Inputs = Split (Receiver): the antenna names the IP — IN1 on A, IN2 on B, both = a receiver on each'
    : both ? 'where this band\'s two receivers are taken' : 'the board\'s IP this band\'s receiver is taken on';
  tr.innerHTML =
    `<td class="rxl">${b.on ? (skrsOn() ? `slot ${rx}${both ? `+${rx + 1}` : ''}`
      : ip === 'ab' && rpOn() ? `A·RX${rx} + B·RX${(b.rxB || 0) + 8}`
      : `${rpOn() ? `${ip.toUpperCase()}·` : ''}RX${ip === 'b' ? rx + 8 : rx}${both ? `+${(ip === 'b' ? rx + 8 : rx) + 1}` : ''}`) : '<span class="mut">off</span>'}` +
      `${b.on && phaseMissing(b.name) ? ` <span class="warn" title="on both antennas, but ${esc(antIn(1))} does not come: another program holds IP B — this band decodes ${esc(antIn(0))} alone. Choose IP “A · 2 receivers” (both antennas on IP A) or free IP B">⚠ Φ off</span>` : ''}</td>` +
    `<td><input type="checkbox" data-k="on"${b.on ? ' checked' : ''}${dis} title="received"></td>` +
    (b.seg ? `<td class="segname" title="a segment of the rate">${esc(b.name)}</td>`
      : `<td><input data-k="name" value="${esc(b.name)}" size="6"${dis} title="a band of your own"></td>`) +
    `<td><input data-k="khz" value="${esc(b.khz)}" inputmode="decimal" size="9"${b.seg ? ` placeholder="${esc(fmtKhz(b.def / 1000, null, ' '))}" title="empty = the segment's centre; a number moves it"` : ''}${dis}></td>` +
    `<td class="mut span">${span}</td>` +
    `<td class="rp-only"><select data-k="input"${dis} title="the antenna this band listens to">` +
      `<option value="1">${esc(antIn(0))}</option><option value="2">${esc(antIn(1))}</option>` +
      `<option value="12" title="${esc(bothTip)}">both — combined Φ</option></select></td>` +
    `<td class="rp-only p1-only"><select data-k="ip"${!may || split ? ' disabled' : ''} title="${esc(ipTip)}">${both
      ? '<option value="a" title="both antennas on IP A: two of its receivers at this centre, one stream — aligned by itself; up to 4 such bands per IP, IP B stays free (e.g. for CW Skimmer Server)">A · 2 receivers</option>' +
        '<option value="b" title="both antennas on IP B: two of its receivers at this centre; up to 4 such bands per IP">B · 2 receivers</option>' +
        `<option value="ab" title="${esc(`${antIn(0)} on IP A and ${antIn(1)} on IP B at this centre — one receiver on each IP (so up to 8 such bands), one rate on both; IP B must be free`)}">A + B · 1 on each</option>`
      : '<option value="a">A</option><option value="b">B</option>'}</select></td>` +
    `<td class="skrs-only"><select data-k="rate"${dis} title="the band's own rate; default = Receiver → Rate"><option value="">default (${bandRate() / 1000} k)</option>` +
      [48000, 96000, 192000, 384000].filter((r) => r !== bandRate()).map((r) => `<option value="${r}">${r / 1000} k</option>`).join('') +
      `</select></td>` +
    `<td class="adv"><input data-k="worker" value="${esc(b.worker || '')}" list="worker-names" size="8" placeholder="this PC"${dis}></td>` +
    `<td>${b.seg ? '' : `<button type="button" data-a="del" title="remove this band of your own"${may ? '' : ' disabled'}>✕</button>`}</td>`;
  tr.dataset.modes = JSON.stringify(modesPick(b));
  tr.querySelector('select[data-k=ip]').value = ip;
  tr.querySelector('select[data-k=input]').value = String(input);
  tr.querySelector('select[data-k=rate]').value = b.rate && b.rate !== bandRate() ? String(b.rate) : '';
  if (!may) applyLock(tr, false);
  return tr;
}
// The antenna picked in a row: both antennas is one way at a time (ip=ab, or
// in=12 on the row's IP), so IN1 or IN2 takes a band off A + B; with Inputs =
// Split the antenna names the IP.
function antPicked(tr) {
  const ipS = tr.querySelector('[data-k=ip]'), v = tr.querySelector('[data-k=input]').value;
  const want = rpSplit() ? (v === '12' ? 'ab' : v === '2' ? 'b' : 'a') : v !== '12' && ipS.value === 'ab' ? 'a' : ipS.value;
  if (want === ipS.value) return;
  if (![...ipS.options].some((o) => o.value === want)) ipS.add(new Option(want, want));
  ipS.value = want;
}
// how two antennas are combined (the list under the table): asked only while a band is on both
function phaseModeShow(list) {
  const l = $('#phase-mode-l'), d = $('#phase-digi-l');
  const none = !(rpOn() && list.some((b) => b.on && (b.ip === 'ab' || b.input === 12)));
  if (l) l.hidden = none;
  if (d) d.hidden = none;
}
// a phased band whose antenna B does not come (status: phase.b_missing)
function phaseMissing(name) {
  const b = status && (status.bands || []).find((x) => (x.band || x.name) === name);
  return !!(b && b.phase && b.phase.b_missing);
}
// WSPR (Settings → Decoders → WSPR): the WSPR-2 dials (WSJT-X's) that the bands as
// edited take — dial + 1500 ± 150 Hz inside 45 % of the rate around a
// centre, the first receiver once (wspr.c's rule) — and, from status, how it runs
const WSPR_DIALS = [['2200m', 136000], ['630m', 474200], ['160m', 1836600], ['80m', 3568600], ['60m', 5287200],
  ['60m', 5364700], ['40m', 7038600], ['30m', 10138700], ['20m', 14095600], ['17m', 18104600], ['15m', 21094600],
  ['12m', 24924600], ['10m', 28124600], ['6m', 50293000], ['4m', 70091000], ['2m', 144489000]];
function wsprDials(centres, rate) {
  const edge = 0.45 * rate, got = [];
  for (const c of centres) {
    for (const [band, dial] of WSPR_DIALS) {
      const mid = dial + 1500;
      if (mid - 150 >= c - edge && mid + 150 <= c + edge && !got.some((g) => g[1] === dial)) got.push([band, dial]);
    }
  }
  return got;
}
// each digital tile's first line, for everyone (Dan, 2026-12-05: without "advanced settings" the tiles were bare
// notes): where the mode decodes with the bands as edited, the way to the matrix, and under it how it runs
const DIG_LINK = ' · <a href="#" class="set-link" data-goto="mx">which bands, and when…</a>';
const digRun = (run) => (run ? `<span class="dig-run">${run.replace(/^ · /, '')}</span>` : '');
function wsprShow() {
  const el = $('#wspr-note');
  if (!el || !document.querySelector('#band-rows tr')) return;
  const centres = readBands().filter((b) => b.on && b.wspr).map((b) => (b.khz ? Math.round(parseKhz(b.khz) * 1000) : b.def))
    .filter((hz) => Number.isFinite(hz) && hz > 0);
  const got = wsprDials(centres, bandRate());
  const w = status && status.wspr;
  let run = '';
  if (w && w.on) {
    const last = w.last_cycle ? new Date(w.last_cycle * 1000).toISOString().slice(11, 16) + ' UTC' : '';
    run = ` · running: ${w.dials.length ? w.dials.map((d) => esc(d.band)).join(', ') : 'no frequency'}` +
      (w.decoder ? '' : ' — <b class="bad">no decoder (ionospotter-wsprd) found</b>') +
      ` · ${fmt(w.cycles)} band cycles decoded, ${fmt(w.decodes)} spots${last ? `, the last at ${last} (${fmt(w.last_decodes)})` : ''}` +
      (w.upload ? ` · WSPRnet: ${fmt(w.uploaded)} sent${w.queued ? `, ${fmt(w.queued)} waiting` : ''}` : '') +
      (w.error ? ` · <span class="bad">${esc(w.error)}</span>` : '');
  }
  el.innerHTML = (got.length
    ? `Decoded on ${got.map(([b, d]) => `<b>${esc(b)}</b> ${fmtKhz(d / 1000)}`).join(', ')}`
    : 'Not decoded now: no WSPR frequency inside the bands ticked for WSPR at their rate (20 m, 15 m and 10 m need 192 kHz from the band\'s low edge, or a centre of their own)') +
    DIG_LINK + digRun(run);
  // the bands, with what the matrix gives each
  const named = readBands().filter((b) => b.on)
    .map((b) => ({ ...b, hz: b.khz ? Math.round(parseKhz(b.khz) * 1000) : b.def }))
    .filter((b) => Number.isFinite(b.hz) && b.hz > 0);
  ft8Show(named);
  js8Show(named);
}

// JS8 (Settings → Decoders → JS8): JS8Call's dials that the bands as edited take — the
// same rule as FT8's (js8.c) — and, from status, how it runs
// JTTY: WSJT-X 3.3's dials (models/FrequencyList.cpp; src/headless/jtty.c)
const JTTY_DIALS = [['160m', 1839000], ['80m', 3572000], ['40m', 7078000], ['30m', 10140000], ['20m', 14090000],
  ['17m', 18104000], ['15m', 21090000], ['12m', 24920000], ['10m', 28090000], ['6m', 50160000]];
const JS8_DIALS = [['160m', 1842000], ['80m', 3578000], ['40m', 7078000], ['30m', 10130000],
  ['20m', 14078000], ['17m', 18104000], ['15m', 21078000], ['12m', 24922000], ['10m', 28078000],
  ['6m', 50318000]];
function js8Show(bands) {
  const el = $('#js8-note');
  if (!el) return;
  const centres = bands.map((b) => (b.js8 ? b.hz : null));
  const num = (n, dv) => { const v = Number(($(`[name="js8.${n}"]`) || {}).value); return Number.isFinite(v) && v > 0 ? v : dv; };
  const lo = num('lo_hz', 200), hi = num('hi_hz', 3500), edge = 0.45 * bandRate(), got = [];
  for (const c of centres) {
    if (c == null) continue;
    for (const [band, dial] of JS8_DIALS) {
      if (dial + lo < c - edge || dial + hi > c + edge || got.some((g) => g[1] === dial)) continue;
      got.push([band, dial]);
    }
  }
  const j = status && status.js8;
  let run = '';
  if (j && j.on) {
    const last = j.last_cycle ? new Date(j.last_cycle).toISOString().slice(11, 19) + ' UTC' : '';
    run = ` · running: ${j.dials.length ? j.dials.map((x) => esc(x.band)).join(', ') : 'no frequency'}` +
      ` (${(j.submodes || []).map((x) => esc(x.name)).join(', ')})` +
      (j.decoder ? '' : ' — <b class="bad">no decoder (ionospotter-js8d) found</b>') +
      ` · ${fmt(j.cycles)} periods decoded, ${fmt(j.decodes)} frames (${fmt(j.deep)} deep), ${fmt(j.spots)} spots` +
      `, ${fmt(j.known)} calls confirmed on JS8` + (last ? ` · the last period at ${last}` : '') +
      (j.skipped ? ` · <span class="warn">${fmt(j.skipped)} periods skipped (the decoders were behind)</span>` : '') +
      (j.error ? ` · <span class="bad">${esc(j.error)}</span>` : '');
  }
  el.innerHTML = (got.length
    ? `Decoded on ${got.map(([b, d]) => `<b>${esc(b)}</b> ${fmtKhz(d / 1000)}`).join(', ')}`
    : 'Not decoded now: no JS8 frequency inside the bands ticked for JS8 at this rate') + DIG_LINK + digRun(run);
}

// FT8 / FT4 (Settings → Decoders → FT8 / FT4): WSJT-X's FT8/FT4 dials that the bands as
// edited take — dial + lo … hi Hz inside 45 % of the rate around a centre,
// the first receiver once (ft8.c's rule) — and, from status, how it runs
const FT8_DIALS = [['160m', 'FT8', 1840000], ['80m', 'FT8', 3573000], ['80m', 'FT4', 3575000],
  ['60m', 'FT8', 5357000], ['40m', 'FT8', 7074000], ['40m', 'FT4', 7047500], ['30m', 'FT8', 10136000],
  ['30m', 'FT4', 10140000], ['20m', 'FT8', 14074000], ['20m', 'FT4', 14080000], ['17m', 'FT8', 18100000],
  ['17m', 'FT4', 18104000], ['15m', 'FT8', 21074000], ['15m', 'FT4', 21140000], ['12m', 'FT8', 24915000],
  ['12m', 'FT4', 24919000], ['10m', 'FT8', 28074000], ['10m', 'FT4', 28180000], ['6m', 'FT8', 50313000],
  ['6m', 'FT4', 50318000]];
function ft8Dials(centres, rate, lo, hi, modes) {
  const edge = 0.45 * rate, got = [];
  for (const c of centres) {
    if (c == null) continue;                      // a band [ft8] bands leaves out
    for (const [band, mode, dial] of FT8_DIALS) {
      if (!modes[mode] || dial + lo < c - edge || dial + hi > c + edge || got.some((g) => g[2] === dial)) continue;
      got.push([band, mode, dial]);
    }
  }
  return got;
}
function ft8Show(bands) {
  const el = $('#ft8-note');
  if (!el) return;
  const num = (n, d) => { const v = Number(($(`[name="ft8.${n}"]`) || {}).value); return Number.isFinite(v) && v > 0 ? v : d; };
  const got = [];
  for (const b of bands) {                        // each band its own FT8 / FT4 (the matrix)
    for (const g of ft8Dials([b.hz], bandOwnRate(b), num('lo_hz', 200), num('hi_hz', 3500), { FT8: b.ft8, FT4: b.ft4 })) {
      if (!got.some((x) => x[2] === g[2])) got.push(g);
    }
  }
  const f = status && status.ft8;
  let run = '';
  if (f && f.on) {
    const last = f.last_cycle ? new Date(f.last_cycle).toISOString().slice(11, 19) + ' UTC' : '';
    run = ` · running: ${f.dials.length ? f.dials.map((d) => `${esc(d.band)} ${esc(d.mode)}`).join(', ') : 'no frequency'}` +
      (f.decoder ? '' : ' — <b class="bad">no decoder (ionospotter-ft8d) found</b>') +
      ` · ${fmt(f.cycles)} cycles decoded, ${fmt(f.decodes)} decodes, ${fmt(f.spots)} spots` +
      (last ? `, the last cycle at ${last}` : '') +
      (f.skipped ? ` · <span class="warn">${fmt(f.skipped)} cycles skipped (the decoders were behind)</span>` : '') +
      (f.error ? ` · <span class="bad">${esc(f.error)}</span>` : '');
    const p = status.pskreporter;
    if (p && p.on) {
      const at = p.last ? new Date(p.last * 1000).toISOString().slice(11, 16) + ' UTC' : '';
      run += ` · PSK Reporter as ${esc(p.call)} ${esc(p.locator)}: ${fmt(p.sent)} sent in ${fmt(p.datagrams)} datagrams` +
        `${at ? `, the last at ${at}` : ''}${p.queued ? `, ${fmt(p.queued)} waiting` : ''}` +
        (p.error ? ` · <span class="bad">${esc(p.error)}</span>` : '');
    }
  }
  el.innerHTML = (got.length
    ? `Decoded on ${got.map(([b, m, d]) => `<b>${esc(b)} ${m}</b> ${fmtKhz(d / 1000)}`).join(', ')}`
    : 'Not decoded now: no FT8/FT4 frequency inside the bands ticked for FT8 / FT4 at their rate') + DIG_LINK + digRun(run);
}

// the FT8 tile's own fields change which dials count
on('#settings', 'input', (e) => { if (e.target.name && /^(ft8|js8)\./.test(e.target.name)) wsprShow(); });
on('#settings', 'change', (e) => {
  if (e.target.name && /^(ft8|js8)\./.test(e.target.name)) wsprShow();
  if (e.target.name === 'decode.engine' || e.target.name === 'decode.rtty_engine') drawMatrix();
});
// what stands under the digital modes' ticks follows its fields
const MX_DIG_FIELDS = /^(ft8\.depth|js8\.submodes|js8\.serve|wspr\.deep|wspr\.subtract|phase\.digital)$/;   // (their costs: costShow)
on('#settings', 'input', (e) => { if (MX_DIG_FIELDS.test(e.target.name || '')) drawMatrix(); });
on('#settings', 'change', (e) => { if (MX_DIG_FIELDS.test(e.target.name || '')) drawMatrix(); });

const rowName = (tr) => tr.dataset.seg || tr.querySelector('[data-k=name]').value.trim();
// the rows stand top-down (the highest band first): read back in frequency order
function readBands() {
  return [...document.querySelectorAll('#band-rows tr')].reverse().map((tr) => ({
    seg: !!tr.dataset.seg,
    def: Number(tr.dataset.def) || 0,
    name: rowName(tr),
    khz: tr.querySelector('[data-k=khz]').value.trim(),
    ...modesOf(tr),
    on: tr.querySelector('[data-k=on]').checked,
    worker: tr.querySelector('[data-k=worker]').value.trim(),
    ip: tr.querySelector('[data-k=ip]').value,
    input: tr.querySelector('[data-k=ip]').value === 'ab' ? 1 : Number(tr.querySelector('[data-k=input]').value),
    rate: Number(tr.querySelector('[data-k=rate]').value) || 0,
    phase: tr.dataset.phase || '',
  }));
}
function drawBandsSkrs(list, note) {
  const may = cfg.data && cfg.data.may_change;
  let slot = 0, mbps = 0;
  document.body.classList.add('skrs');
  $('#band-rows').replaceChildren(...list.map((b) => {     /* in frequency order (the slots), shown top-down */
    const two = b.ip === 'ab' || b.input === 12;
    const row = bandRow(b, may, b.on ? slot + 1 : 0, bandOwnRate(b));
    if (b.on) {
      slot += two ? 2 : 1;
      mbps += wireMbps(two ? 2 : 1, bandOwnRate(b));
    }
    return row;
  }).reverse());
  $('#band-count').textContent = `${slot} of ${SLOTS} slots (IonoSpotter's own bitstream) · ≈ ${Math.round(mbps)} Mb/s of a 1 Gb/s link` +
    `${note ? ` · ${note}` : ''}`;
  $('#band-count').classList.toggle('bad', slot > SLOTS || !!note);
  phaseModeShow(list);
  rpDiagram();
  drawMatrix();
  $('#band-add').disabled = !may || list.filter((b) => b.on || setUp(b)).length >= MAX_LISTED;
  wsprShow();
}
function drawBands(list, note) {
  if (skrsOn()) { drawBandsSkrs(list, note); return; }
  document.body.classList.remove('skrs');
  const may = cfg.data && cfg.data.may_change, rate = bandRate();
  const n = { a: 0, b: 0 };
  if (!rpOn()) for (const b of list) b.ip = 'a';
  $('#band-rows').replaceChildren(...list.map((b) => {     /* in frequency order (the receivers), shown top-down */
    if (b.ip === 'ab') {                       /* phased: a receiver on each IP */
      if (b.on) b.rxB = ++n.b;
      return bandRow(b, may, b.on ? ++n.a : 0, ipRate('a'));
    }
    const ip = b.ip === 'b' ? 'b' : 'a';
    const row = bandRow(b, may, b.on ? ++n[ip] : 0, ipRate(ip));
    if (b.on && b.input === 12 && !rpSplit()) n[ip]++;   /* in=12: its IN2 receiver too */
    return row;
  }).reverse());
  const rx = n.a + n.b;
  // the workers this hub knows: named in a band, connected, or found on the LAN
  const names = new Set(list.map((b) => b.worker).filter(Boolean));
  for (const w of (status && status.hub && status.hub.workers) || []) names.add(w.name);
  for (const n of cfg.lanWorkers || []) names.add(n);
  $('#worker-names').innerHTML = [...names].map((n) => `<option value="${esc(n)}">`).join('');
  const ma = wireMbps(n.a, rate), mb = wireMbps(n.b, ipRate('b'));
  const ipText = (k, cnt, r, m) => `${rpOn() ? `IP ${k} ` : ''}${cnt} of ${maxOn(k.toLowerCase())} receivers · ${r / 1000} kHz` +
    `${cnt ? ` · ≈ ${Math.round(m)} Mb/s` : ''}`;
  $('#band-count').textContent = ipText('A', n.a, rate, ma) +
    (n.b ? ` | ${ipText('B', n.b, ipRate('b'), mb)} | together ≈ ${Math.round(ma + mb)} Mb/s of a 1 Gb/s link` : '') +
    `${note ? ` · ${note}` : ''}`;
  $('#band-count').classList.toggle('bad', n.a > maxOn('a') || n.b > maxOn('b') || !!note);
  phaseModeShow(list);
  rpDiagram();
  drawMatrix();
  $('#band-add').disabled = !may || list.filter((b) => b.on || setUp(b)).length >= MAX_LISTED;
  wsprShow();
}
// ---- the band × mode matrix (Settings → Bands & modes → Modes and schedules) ----
// A schedule as schedule.c reads it: windows "," between them — HHMM-HHMM,
// A..B (HHMM, HH:MM, sunrise/sunset ±N or ±Nh, sr/ss), night, day,
// grayline. → [[from, to], …] with each end {ref: 'utc'|'sr'|'ss', min}, or
// null when it does not read.
function schedParse(text) {
  const out = [];
  const end = (t, hh) => {
    const m = /^(sunrise|sunset|sr|ss)(?:([+-])(\d+)(h|m)?)?$/.exec(t);
    if (m) {
      const n = m[3] ? Number(m[3]) * (m[4] === 'h' ? 60 : 1) : 0;
      if (n > 720) return null;
      return { ref: m[1][1] === 'r' || m[1] === 'sunrise' ? 'sr' : 'ss', min: m[2] === '-' ? -n : n };
    }
    const u = /^(\d\d):?(\d\d)$/.exec(t) || (hh && /^(\d\d)$/.exec(t));
    if (!u) return null;
    const h = Number(u[1]), mi = u[2] ? Number(u[2]) : 0;
    if (h > 24 || mi > 59 || (h === 24 && mi)) return null;
    return { ref: 'utc', min: (h * 60 + mi) % 1440 };
  };
  for (let w of String(text || '').toLowerCase().split(/[,;]/)) {
    w = w.replace(/\s+/g, '');
    if (!w || w === 'always') continue;
    if (w === 'night') { out.push([{ ref: 'ss', min: 0 }, { ref: 'sr', min: 0 }]); continue; }
    if (w === 'day') { out.push([{ ref: 'sr', min: 0 }, { ref: 'ss', min: 0 }]); continue; }
    if (w === 'grayline' || w === 'greyline') {
      out.push([{ ref: 'sr', min: -60 }, { ref: 'sr', min: 60 }], [{ ref: 'ss', min: -60 }, { ref: 'ss', min: 60 }]);
      continue;
    }
    let a, b;
    if (w.includes('..')) {
      const [x, y] = w.split('..');
      a = end(x, false); b = end(y, false);
    } else {
      const parts = w.split('-');
      if (parts.length !== 2) return null;
      const hh = parts[0].length === 2 && parts[1].length === 2;
      a = end(parts[0], hh); b = end(parts[1], hh);
      if (a && b && (a.ref !== 'utc' || b.ref !== 'utc')) return null;
    }
    if (!a || !b) return null;
    out.push([a, b]);
  }
  return out.length > 6 ? null : out;
}
const schedSun = (w) => w.some(([a, b]) => a.ref !== 'utc' || b.ref !== 'utc');
function schedOn(w, m, rise, set) {
  if (!w || !w.length) return true;
  const at = (e) => (e.ref === 'sr' ? rise + e.min : e.ref === 'ss' ? set + e.min : e.min);
  return w.some(([x, y]) => {
    const a = at(x);
    let b = at(y);
    if (b <= a) b += 1440;
    if (b - a >= 1440) return true;
    return [-1, 0, 1].some((k) => m + k * 1440 >= a && m + k * 1440 < b);
  });
}
const hhmm = (m) => { const v = ((m % 1440) + 1440) % 1440; return `${String(Math.floor(v / 60)).padStart(2, '0')}:${String(v % 60).padStart(2, '0')}`; };
function sunText() {
  const sun = status && status.sun, loc = ($('[name="station.locator"]').value || '').slice(0, 4).toUpperCase();
  if (!loc) return 'no locator (Station → Locator): a sun window cannot be read';
  if (!sun) return `the sun at ${loc} — after a save IonoSpotter works it out`;
  if (sun.rise_min >= 1440) return `the sun at ${loc} today: it does not rise (polar night)`;
  if (sun.set_min >= 1440 && sun.rise_min <= 0) return `the sun at ${loc} today: it does not set`;
  return `the sun at ${loc} today: rises ${hhmm(sun.rise_min)}, sets ${hhmm(sun.set_min)} UTC`;
}
const rowByName = (name) => [...document.querySelectorAll('#band-rows tr')].find((tr) => rowName(tr) === name);
// Does band b (its centre, its rate) hold a dial of this mode?
function mxDial(k, b) {
  const hz = bandHz(b), rate = bandOwnRate(b);
  if (!Number.isFinite(hz) || hz <= 0) return true;
  if (k === 'wspr') return wsprDials([hz], rate).length > 0;
  if (k === 'ft8' || k === 'ft4') {
    const num = (n, d) => { const v = Number(($(`[name="ft8.${n}"]`) || {}).value); return Number.isFinite(v) && v > 0 ? v : d; };
    return ft8Dials([hz], rate, num('lo_hz', 200), num('hi_hz', 3500), { FT8: k === 'ft8', FT4: k === 'ft4' }).length > 0;
  }
  if (k === 'jtty') {                              // WSJT-X's dials, dial + 200…2800 Hz
    const edge = 0.45 * rate;
    return JTTY_DIALS.some(([, d]) => d + 200 >= hz - edge && d + 2800 <= hz + edge);
  }
  if (k === 'js8') {
    const num = (n, d) => { const v = Number(($(`[name="js8.${n}"]`) || {}).value); return Number.isFinite(v) && v > 0 ? v : d; };
    const lo = num('lo_hz', 200), hi = num('hi_hz', 3500), edge = 0.45 * rate;
    return JS8_DIALS.some(([, d]) => d + lo >= hz - edge && d + hi <= hz + edge);
  }
  return true;
}
function drawMatrix() {
  const t = $('#matrix');
  if (!t || !cfg.data) return;
  const may = cfg.data.may_change, dis = may ? '' : ' disabled';
  const list = readBands().filter((b) => b.on && b.name);
  const offNow = (status && status.sched_off) || {};
  const clock = (band, mode, w) => `<button type="button" class="mx-t${w ? ' set' : ''}" data-band="${esc(band)}" data-mode="${mode}"` +
    ` title="${w ? `schedule: ${esc(w)}` : 'a schedule (always now)'}${mode === 'cw' ? ' · the CW engine' : mode === 'rtty' ? ' · the RTTY engine' : ''}"${dis}>⏱</button>`;
  // each column's own switch (Dan, 2026-12-02): on = the mode on every band,
  // off = on none; half-checked while some bands have it
  const colState = (k) => (list.length && list.every((b) => b[k]) ? 'all' : list.some((b) => b[k]) ? 'some' : 'none');
  const defCw = $('[name="decode.engine"]').value || 'v3', defRtty = $('[name="decode.rtty_engine"]').value || 'classic';
  const both = (b) => rpOn() && (b.ip === 'ab' || b.input === 12);     // a band on both antennas
  const digiWay = ($('[name="phase.digital"]') || {}).value || 'combined';
  let h = `<thead><tr><th>band</th>${MX_MODES.map(([k, l]) => `<th><label class="mx-col" title="${esc(l)} on every band, or on none"><span>${l}</span>` +
    `<input type="checkbox" data-col="${k}"${colState(k) === 'all' ? ' checked' : ''}${dis || (list.length ? '' : ' disabled')}></label></th>`).join('')}</tr></thead><tbody>`;
  for (const b of [...list].reverse()) {                 /* top-down, as the bands above */
    const off = offNow[b.name] || [], sb = (b.sched || {}).band || '';
    h += `<tr><th class="mx-b${off.includes('band') ? ' now-off' : ''}"${off.includes('band') ? ' title="off now: its schedule"' : ''}>` +
      `${esc(b.name)} ${clock(b.name, 'band', sb)}${sb ? `<small>${esc(sb)}</small>` : ''}</th>`;
    for (const [k, l] of MX_MODES) {
      const w = (b.sched || {})[k] || '', dial = mxDial(k, b), now = b[k] && off.includes(k);
      // the engine in sight under a CW or RTTY tick (Dan, 2026-12-05: the choice hid behind ⏱): the band's own
      // (accent) or the default's name — a click opens the cell's panel, where it is chosen
      const own = k === 'cw' ? b.engine : k === 'rtty' ? b.rtty_engine : '';
      const engName = k === 'cw' ? ENGINE_SHORT[own || defCw] || own || defCw
        : k === 'rtty' ? RTTY_ENGINE_SHORT[own || defRtty] || own || defRtty : '';
      // … and under a digital mode's tick how deep its decoder goes (one setting for every band; in the accent
      // where it is off its default), with ×3 / A·B on a band on both antennas whose digital modes are decoded
      // on each antenna too ([phase] digital — WSPR and JTTY never)
      const dig = b[k] ? digDepth(k) : null;
      const way = dig && both(b) ? digiWay : '';
      const x3 = way === 'merged' && k !== 'wspr';
      const cost = dig ? [dig.cost, x3 ? costOf($('[name="phase.digital"]')) : ''].filter(Boolean).join('; ') : '';
      const more = x3 ? [' ×3', ' · here decoded three times — the combination and each antenna alone, the messages merged (FT8, FT4 and JS8 on both antennas, under the bands\' table)']
        : way === 'window' && (k === 'ft8' || k === 'ft4') ? [' A·B', ' · here each cycle on the antenna its own window hears better (FT8, FT4 and JS8 on both antennas, under the bands\' table)'] : ['', ''];
      // an engine that costs CPU (DeepCW, DeepRTTY) is marked as a costly setting is (costShow): the default's
      // select carries what each costs
      const engCost = (k === 'cw' || k === 'rtty') && b[k] ? costOfValue($(`[name="decode.${k === 'cw' ? 'engine' : 'rtty_engine'}"]`), own || (k === 'cw' ? defCw : defRtty)) : '';
      const eng = (k === 'cw' || k === 'rtty') && b[k]
        ? `<button type="button" class="mx-t mx-eng${own ? ' own' : ''}${engCost ? ' cost' : ''}" data-band="${esc(b.name)}" data-mode="${k}"` +
          ` title="${esc(`${own ? 'this band\'s own engine' : 'the default engine (Decoders)'} — click to choose this band\'s${engCost ? ` · costs CPU: ${engCost}` : ''}`)}"${dis}>${esc(engName)}</button>`
        : dig ? `<button type="button" class="mx-t mx-eng mx-dig${dig.def ? '' : ' own'}${cost ? ' cost' : ''}" data-band="${esc(b.name)}" data-mode="${k}"` +
          ` title="${esc(`${dig.tip} — one setting for every band${dig.def ? '' : ', not the default'}; click to change it${more[1]}${cost ? ` · costs CPU: ${cost}` : ''}`)}"${dis}>${esc(dig.text + more[0])}</button>` : '';
      h += `<td class="mx-c${b[k] ? ' on' : ''}${now ? ' now-off' : ''}${dial ? '' : ' nodial'}"` +
        ` title="${esc(`${b.name} ${l}`)}${dial ? '' : ' — no frequency of this mode inside the band at its rate'}${now ? ' — off now: its schedule' : ''}">` +
        `<input type="checkbox" data-band="${esc(b.name)}" data-mx="${k}"${b[k] ? ' checked' : ''}${dis}>${k === 'jtty' ? '' : clock(b.name, k, w)}` +   /* JTTY: the band's schedule only, for now */
        `${eng}${w ? `<small>${esc(w)}</small>` : ''}</td>`;
    }
    h += '</tr>';
  }
  t.innerHTML = `${h}</tbody>`;
  for (const c of t.querySelectorAll('input[data-col]')) c.indeterminate = colState(c.dataset.col) === 'some';
  const n = list.reduce((a, b) => a + MX_MODES.filter(([k]) => b[k]).length, 0);
  $('#mx-sub').textContent = list.length ? `${n} of ${list.length * MX_MODES.length} on` : 'no band on';
  if (!list.length) t.innerHTML = '<tbody><tr><td class="mut">tick a band in the table above</td></tr></tbody>';
}
function mxSet(band, fn) {
  const tr = rowByName(band);
  if (!tr) return;
  const m = modesOf(tr);
  fn(m);
  tr.dataset.modes = JSON.stringify(m);
  setDirty(true);
  const b = document.querySelector('#set-tabs button[data-pane="bands"]');
  if (b) b.classList.add('chg');
}
on('#matrix', 'change', (e) => {
  const col = e.target.dataset && e.target.dataset.col;
  if (col) {                                             // the column's switch
    for (const b of readBands().filter((x) => x.on && x.name)) mxSet(b.name, (m) => { m[col] = e.target.checked; });
    drawMatrix();
    wsprShow();
    inlineWarn();
    return;
  }
  const k = e.target.dataset && e.target.dataset.mx;
  if (!k) return;
  mxSet(e.target.dataset.band, (m) => { m[k] = e.target.checked; });
  drawMatrix();
  wsprShow();
  inlineWarn();
});
on('#matrix', 'click', (e) => {
  const c = e.target.closest('.mx-t');
  if (c) mxOpen(c);
});
// The cell's panel: its schedule (and CW's engine)
let mxCell = null;
function mxOpen(btn) {
  const band = btn.dataset.band, mode = btn.dataset.mode, tr = rowByName(band);
  if (!tr) return;
  mxCell = { band, mode };
  const m = modesOf(tr), pop = $('#mx-pop');
  $('#mx-pop-title').textContent = `${band} · ${mode === 'band' ? 'the whole band' : MX_MODES.find(([k]) => k === mode)[1]}`;
  $('#mx-pop-eng').hidden = mode !== 'cw' && mode !== 'rtty';
  $('#mx-pop-eng-l').textContent = mode === 'rtty' ? 'RTTY engine' : 'CW engine';
  if (mode === 'rtty') {
    $('#mx-pop-engine').innerHTML = `<option value="">${esc(defaultRttyEngineText())}</option>` +
      '<option value="classic">classic</option><option value="deep">DeepRTTY (neural, on the CPU)</option>';
    $('#mx-pop-engine').value = m.rtty_engine || '';
  }
  if (mode === 'cw') {
    $('#mx-pop-engine').innerHTML = `<option value="">${esc(defaultEngineText())}</option><option value="v3">v3.1</option>` +
      '<option value="v4">v4.1 DeepCW</option><option class="adv" value="v2">v2</option>';
    $('#mx-pop-engine').value = m.engine || '';
  }
  const dig = $('#mx-pop-dig');
  dig.innerHTML = digPanel(mode);
  dig.hidden = !dig.innerHTML;
  if (!cfg.data.may_change) for (const x of dig.querySelectorAll('input, select')) x.disabled = true;
  $('#mx-pop-sched').value = (m.sched || {})[mode] || '';
  $('#mx-pop-sun').textContent = sunText();
  $('#mx-pop-err').textContent = '';
  pop.hidden = false;
  const card = $('#mx-card').getBoundingClientRect(), r = btn.getBoundingClientRect();
  pop.style.top = `${r.bottom - card.top + 4}px`;
  pop.style.left = `${Math.max(8, Math.min(r.left - card.left - 20, card.width - pop.offsetWidth - 8))}px`;
  (btn.classList.contains('mx-dig') ? dig.querySelector('input, select') || $('#mx-pop-sched')
    : btn.classList.contains('mx-eng') ? $('#mx-pop-engine') : $('#mx-pop-sched')).focus();
}
// the panel's digital setting → the Decoders field it stands for (as typed
// there: the form goes unsaved, Save lists it, the matrix redraws)
on('#mx-pop-dig', 'change', (e) => {
  const t = e.target;
  const put = (inp, fn) => {
    if (!inp) return;
    fn(inp);
    for (const ev of ['input', 'change']) inp.dispatchEvent(new Event(ev, { bubbles: true }));
  };
  if (t.dataset.dig) {
    put($(`[name="${t.dataset.dig}"]`), (inp) => { if (inp.type === 'checkbox') inp.checked = t.checked; else inp.value = t.value; });
  } else if (t.dataset.sub) {
    const boxes = [...$('#mx-pop-dig').querySelectorAll('input[data-sub]')];
    if (!boxes.some((x) => x.checked)) { t.checked = true; return; }       // one at least: an empty list means all four
    const set = boxes.filter((x) => x.checked).map((x) => x.dataset.sub);
    put($('[name="js8.submodes"]'), (inp) => { inp.value = set.length === boxes.length ? '' : set.join(','); });
  }
});
function mxSchedInput() {
  if (!mxCell) return;
  const v = $('#mx-pop-sched').value.trim(), w = schedParse(v);
  const loc = ($('[name="station.locator"]').value || '').trim();
  $('#mx-pop-err').textContent = w === null ? 'windows like 2000-0600, sunset-60..sunrise+60, night, day, grayline — at most 6'
    : schedSun(w) && !loc ? 'the sun needs the station\'s locator (Station → Locator)' : '';
  if (w === null) return;
  const { band, mode } = mxCell;
  mxSet(band, (m) => { m.sched = { ...(m.sched || {}) }; if (v) m.sched[mode] = v; else delete m.sched[mode]; });
  const sun = status && status.sun;
  if (v && sun) {
    const now = new Date(), mi = now.getUTCHours() * 60 + now.getUTCMinutes();
    $('#mx-pop-sun').textContent = `${sunText()} · now ${schedOn(w, mi, sun.rise_min, sun.set_min) ? 'on' : 'off'}`;
  } else {
    $('#mx-pop-sun').textContent = sunText();
  }
}
on('#mx-pop-sched', 'input', mxSchedInput);
on('#mx-pop', 'click', (e) => {
  const pre = e.target.closest('[data-pre]');
  if (pre) { $('#mx-pop-sched').value = pre.dataset.pre; mxSchedInput(); return; }
  if (e.target.closest('#mx-pop-close')) { $('#mx-pop').hidden = true; mxCell = null; drawMatrix(); }
});
on('#mx-pop-engine', 'change', () => {
  if (!mxCell) return;
  const v = $('#mx-pop-engine').value;
  if (mxCell.mode === 'rtty') { mxSet(mxCell.band, (m) => { m.rtty_engine = v; }); return; }
  mxSet(mxCell.band, (m) => { m.engine = v; });
});
addEventListener('keydown', (e) => {
  if (e.key === 'Escape' && !$('#mx-pop').hidden) { $('#mx-pop').hidden = true; mxCell = null; drawMatrix(); }
});
// a band of its own renamed: its row in the matrix follows
on('#band-rows', 'input', (e) => { if (e.target.dataset && e.target.dataset.k === 'name') drawMatrix(); });

// IP B has a receiver free (another program not holding it)
function b8Room(list) {
  const known = !!(($('[name="rp.b_host"]').value || '').trim() || (rp.d && rp.d.ips && rp.d.ips[1] && rp.d.ips[1].host));
  if (!known) return false;                          // no second IP known (no decoder agent, no address)
  const busyB = rp.d && rp.d.ips && rp.d.ips[1] && rp.d.ips[1].state === 'busy' && !list.some((b) => b.on && (b.ip === 'b' || b.ip === 'ab'));
  const usedB = list.reduce((t, b) => t + (b.on ? ((b.ip === 'b' || b.ip === 'ab') ? 1 : 0) + (b.ip === 'b' && b.input === 12 ? 1 : 0) : 0), 0);
  return !busyB && usedB < maxOn('b');
}
// ticking a band on or off renumbers the receivers; a ninth stays off
on('#band-rows', 'change', (e) => {
  const k = e.target.dataset && e.target.dataset.k, tr = e.target.closest('tr');
  if (k === 'input' && tr) antPicked(tr);
  // a choice the board cannot carry: the row goes back to what it had
  const undo = () => {
    if (k === 'on') { e.target.checked = false; return; }
    if (k !== 'ip' && k !== 'input') return;
    tr.querySelector('[data-k=ip]').value = tr.dataset.ip0;
    tr.querySelector('[data-k=input]').value = tr.dataset.in0;
  };
  if (skrsOn() && (k === 'on' || k === 'ip' || k === 'input' || k === 'rate')) {
    const list = readBands();
    const used = list.reduce((t, b) => t + (b.on ? (b.ip === 'ab' || b.input === 12 ? 2 : 1) : 0), 0);
    if (used > SLOTS && (k !== 'on' || e.target.checked)) {
      undo();
      drawBands(readBands(), `the bitstream has ${SLOTS} slots (a band on both antennas takes two): turn one off first`);
      return;
    }
    drawBands(list);
    return;
  }
  if (k === 'on' || k === 'ip' || k === 'input') {
    const list = readBands();
    const ip = tr.querySelector('[data-k=ip]').value;
    const uses = (b, x) => (b.on ? ((b.ip === x || b.ip === 'ab') ? 1 : 0) + (b.ip === x && b.input === 12 ? 1 : 0) : 0);
    if (ip === 'ab' && ipRate('a') !== ipRate('b') && (k !== 'on' || e.target.checked)) {
      undo();
      drawBands(readBands(), `both antennas over A + B need one rate on both IPs: ${ipRate('a') / 1000} and ${ipRate('b') / 1000} kHz now`);
      return;
    }
    const full = ip === 'ab' ? ['a', 'b'].find((x) => list.reduce((t, b) => t + uses(b, x), 0) > maxOn(x))
      : list.reduce((t, b) => t + uses(b, ip), 0) > maxOn(ip) ? ip : null;
    // a band ticked on with IP A full: IP B takes it when it has room (Dan,
    // 2026-11-27 — 12 m used to stay off with the board's second IP empty)
    if (k === 'on' && e.target.checked && full === 'a' && ip === 'a' && rpOn() && !rpSplit() && b8Room(list)) {
      tr.querySelector('[data-k=ip]').value = 'b';
      drawBands(readBands(), `IP A is full — ${rowName(tr)} goes on IP B (the board's second address)`);
      return;
    }
    if ((k !== 'on' || e.target.checked) && full) {
      undo();
      drawBands(readBands(), `IP ${full.toUpperCase()} takes ${maxOn(full)} receivers at ${ipRate(full) / 1000} kHz: turn one off first`);
      return;
    }
    drawBands(list);
  }
});
// a centre typed: its span follows
on('#band-rows', 'input', (e) => {
  if (!e.target.dataset || e.target.dataset.k !== 'khz') return;
  const tr = e.target.closest('tr'), rate = bandRate();
  const hz = e.target.value.trim() ? Math.round(parseKhz(e.target.value) * 1000) : Number(tr.dataset.def);
  tr.querySelector('.span').textContent = Number.isFinite(hz) && hz > 0
    ? `${fmtKhz((hz - rate / 2) / 1000, 0, ' ')} – ${fmtKhz((hz + rate / 2) / 1000, 0, ' ')}` : '–';
  wsprShow();
});
on('#band-rows', 'click', (e) => {
  if (!(e.target.dataset && e.target.dataset.a === 'del')) return;
  const list = readBands();
  const rows = [...$('#band-rows').children];
  list.splice(rows.length - 1 - rows.indexOf(e.target.closest('tr')), 1);
  drawBands(list);
  setDirty(true);
});
on('#band-add', 'click', () => {
  const list = readBands();
  const on = list.filter((b) => b.on && b.ip !== 'b').length < MAX_BANDS;   // a ninth on A starts off
  list.push({ seg: false, def: 0, name: '', khz: '', ...defModes(), on, ip: 'a', input: 1 });
  drawBands(list);
  setDirty(true);
  // no centre yet: it stands on top (the list is top-down) — there to be named
  const nm = $('#band-rows tr:first-child [data-k=name]');
  if (nm) nm.focus();
});
// From CW Skimmer: the rate and the segments CW Skimmer Server has on (its
// SkimSrv.ini, [Skimmer]: Rate=0/1/2 = 48/96/192 kHz, CenterFreqs48/96/192 the
// centres in Hz, SegmentSel48/96/192 a 0/1 each). The skimmer finds the file
// under wine on its PC (/api/skimsrv, the band keys only); else one is chosen.
// The segments CW Skimmer has on go on (8 at most), the rest off; a band that
// was on keeps its modes, one newly on gets CW and RTTY as most bands had it;
// a centre no segment here has becomes a band of its own. Nothing is saved
// until Save.
function skimsrvParse(text) {
  const kv = {};
  let inS = false;
  for (const raw of String(text).split(/\r?\n/)) {
    const l = raw.trim();
    if (l.startsWith('[')) { inS = /^\[skimmer\]$/i.test(l); continue; }
    const i = l.indexOf('=');
    if (inS && i > 0) kv[l.slice(0, i).trim()] = l.slice(i + 1).trim();
  }
  const rate = [48000, 96000, 192000][Number(kv.Rate)];
  if (!rate || kv.Rate === '') return null;
  const k = rate / 1000;
  const cen = (kv[`CenterFreqs${k}`] || '').split(',').map(Number);
  const sel = kv[`SegmentSel${k}`] || '';
  return { rate, on: cen.filter((hz, i) => hz > 0 && sel[i] === '1'), cal: kv.FreqCalibration || '' };
}
function skimsrvApply(r, from) {
  $('[name="radio.rate"]').value = String(r.rate);
  const list = withSegments(readBands(), r.rate);
  const was = new Set(list.filter((b) => b.on).map((b) => b.name));
  const wasOn = list.filter((b) => b.on);
  const rtty = wasOn.length > 0 && wasOn.filter((b) => b.rtty).length * 2 >= wasOn.length;
  for (const b of list) b.on = false;
  const want = r.on.slice(0, MAX_BANDS);
  for (const hz of want) {
    let b = list.find((x) => x.seg && x.def === hz);
    if (b) b.khz = '';                                 // the segment, at its own centre
    else b = list.find((x) => bandHz(x) === hz);
    if (!b) {                                          // a centre of CW Skimmer's own
      const band = [...SEG_BANDS].reverse().find((s) => hz >= s[1] && hz < s[1] + 2e6);
      let name = band ? band[0] : `${Math.round(hz / 1000)}k`, n = 2;
      while (list.some((x) => x.name === name)) name = `${band ? band[0] : Math.round(hz / 1000) + 'k'}-${n++}`;
      b = { seg: false, def: 0, name, khz: fmtKhz(hz / 1000, null, ' '), ...defModes(), rtty, on: false, worker: '' };
      list.push(b);
    }
    if (!was.has(b.name)) { b.cw = true; b.rtty = rtty; }
    b.on = true;
  }
  list.sort((a, b) => (bandHz(a) || Infinity) - (bandHz(b) || Infinity));
  drawBands(list);
  setDirty(true);
  $('#band-from').textContent = `taken from ${from}: ${r.rate / 1000} kHz, ${want.length} segment${want.length === 1 ? '' : 's'} on` +
    (r.on.length > MAX_BANDS ? ` (it has ${r.on.length}: the first ${MAX_BANDS})` : '') +
    (r.cal ? ` · its FreqCalibration ${r.cal} is not taken (Clock ppm is measured here)` : '') + ' — check, then Save';
}
on('#band-skimsrv', 'click', async () => {
  $('#band-from').textContent = 'looking for SkimSrv.ini …';
  let j = null;
  try { j = await getJSON('api/skimsrv'); } catch (e) { /* choose a file */ }
  const r = j && j.found ? skimsrvParse(j.ini) : null;
  if (r) { skimsrvApply(r, j.path.split('/').slice(-6).join('/')); return; }
  $('#band-from').textContent = j && j.found ? 'SkimSrv.ini found, but without a rate — choose another'
    : 'no SkimSrv.ini on this PC (wine) — choose the file';
  $('#band-skimsrv-file').click();
});
on('#band-skimsrv-file', 'change', async (e) => {
  const f = e.target.files && e.target.files[0];
  e.target.value = '';
  if (!f) return;
  const r = skimsrvParse(await f.text());
  if (r) skimsrvApply(r, f.name);
  else $('#band-from').textContent = `${f.name}: no Rate in its [Skimmer] — not a SkimSrv.ini?`;
});
// another rate, other segments: the bands move to the new rate's segment of
// the same name, a centre of their own kept
on('[name="radio.rate"]', 'change', () => {
  if (!cfg.data) return;
  drawBands(withSegments(readBands(), bandRate()));
});
// the source, the layout, IP B's rate: the bands' columns, spans and inputs follow
function rpLayout() {
  $('#settings').classList.toggle('no-rp', !rpOn());
  showPane(setPane);
}
for (const n of ['radio.type', 'rp.mode', 'rp.stream', 'rp.b_rate']) {
  on(`[name="${n}"]`, 'change', () => {
    if (!cfg.data) return;
    rpLayout();
    drawBands(readBands());
    rpRefresh();
  });
}
// A browser's password manager fills in what it saved for this page (Dan,
// 2026-12-04, 0.10.2: Chrome put the manager's setup code into Address IP B
// beside the Red Pitaya's password field, and every load was "unsaved"):
// passwords are never the config, and a field the browser filled in gets the
// config's value back instead of marking the form changed.
const autofilled = (t) => {
  for (const sel of [':autofill', ':-webkit-autofill']) {
    try { if (t.matches(sel)) return true; } catch (e) { /* not this browser's */ }
  }
  return false;
};
on('#settings', 'input', (e) => {
  const t = e.target;
  if (t.type === 'password' || t.classList.contains('pw-user')) return;
  if (t.name && cfg.data && autofilled(t) && t.name in cfg.data.values) {
    t.value = cfg.data.values[t.name];
    return;
  }
  setDirty(true);
});

// The callsign filter, as IP-rotator's DX filter (its DXC page): plain text
// (part of a call, any case) or, with Regex, a regular expression ignoring
// case. (Its preset regex went in v0.8.13: it missed calls — Bad calls, the
// tile below, leaves calls out by prefix, call or country.)
function filterCheck() {
  const inp = $('#filter-call'), re = $('#filter-regex').checked;
  let ok = true;
  if (re && inp.value.trim()) { try { new RegExp(inp.value.trim(), 'i'); } catch (e) { ok = false; } }
  inp.classList.toggle('bad', !ok);
  $('#filter-bad').hidden = ok;
  return ok;
}
on('#filter-call', 'input', filterCheck);
on('#filter-regex', 'change', filterCheck);
// Bad calls: comma-separated; each a prefix or a call (A-Z, 0-9, /), or —
// four letters and more — a country's name (config.c says the same)
function badCallsCheck() {
  const toks = $('#filter-bad-calls').value.split(/[,;]/).map((t) => t.trim()).filter(Boolean);
  const ok = toks.every((t) => /^[A-Z0-9/]+$/i.test(t) || (/^[A-Z .'-]+$/i.test(t) && t.replace(/[^A-Z]/gi, '').length >= 4));
  $('#filter-bad-calls').classList.toggle('bad', !ok);
  $('#filter-bad-calls-bad').hidden = ok;
  return ok;
}
on('#filter-bad-calls', 'input', badCallsCheck);
// Good calls (Dan, 2026-12-02): the typed list's shape, and the file's state
function goodCallsCheck() {
  const toks = $('#filter-good').value.split(/[\s,;]+/).filter(Boolean);
  const ok = toks.every((t) => /^[A-Z0-9/]{3,15}$/i.test(t) && /\d/.test(t) && /[A-Z]/i.test(t));
  $('#filter-good').classList.toggle('bad', !ok);
  $('#filter-good-bad').hidden = ok;
  return ok;
}
on('#filter-good', 'input', goodCallsCheck);
function goodShow(j, err) {
  const el = $('#good-state');
  if (!el) return;
  if (err) { el.innerHTML = `<span class="bad">${esc(err)}</span>`; return; }
  if (!j) return;
  el.textContent = `${j.on === false ? 'off — ' : ''}${j.file ? `the file: ${fmt(j.file)} calls` : 'no file'} · the list: ${fmt(j.list)} · ` +
    `the database: ${fmt(j.dict)} calls`;
  $('#good-remove').hidden = !j.file;
}
function goodRefresh() { getJSON('api/goodcalls').then((j) => goodShow(j)).catch(() => {}); }

// Access → Measure the connection: M-Lab's ndt7 on IonoSpotter's side
// (/api/speedtest); from the upload, how many windows the visitors may hold.
const SPEED_WIN = 0.4;                      // Mbit/s a window: the waterfall (fast top) + the sound
let speedTimer = 0;
function speedFill(up) {
  const users = Math.max(1, Math.min(500, Math.floor(up * 0.75 / SPEED_WIN)));
  const set = (k, v) => {
    const el = $(`[name="${k}"]`);
    if (!el || el.value === String(v)) return;
    el.value = String(v);
    el.dispatchEvent(new Event('input', { bubbles: true }));
  };
  set('access.users', users);
  if (users < 10) set('access.per_ip', 1);
  return users;
}
function speedShow(j, filled) {
  const el = $('#speed-state'), btn = $('#speed-run');
  if (!el || !j) return;
  btn.disabled = !!j.running;
  const mb = (v) => v == null ? '–' : v >= 100 ? v.toFixed(0) : v.toFixed(1);
  if (j.running) {
    const what = { locate: 'finding the nearest server…', download: 'download', upload: 'upload' }[j.phase] || j.phase;
    el.textContent = `${what}${j.live != null ? ` ${mb(j.live)} Mbit/s` : ''}`;
    return;
  }
  if (j.phase === 'error') { el.innerHTML = `<span class="bad">${esc(j.error || 'failed')}</span>`; return; }
  if (j.up == null) { el.textContent = ''; return; }
  const when = j.t ? new Date(j.t * 1000).toISOString().slice(0, 16).replace('T', ' ') + 'Z' : '';
  el.textContent = `↓ ${mb(j.down)} · ↑ ${mb(j.up)} Mbit/s${j.server ? ` (${j.server}, ${when})` : ''}` +
    (filled ? ` → ${filled} visitor${filled === 1 ? '' : 's'}` : '');
}
function speedPoll(fill) {
  clearTimeout(speedTimer);
  getJSON('api/speedtest').then((j) => {
    if (j.running) { speedShow(j); speedTimer = setTimeout(() => speedPoll(fill), 700); return; }
    speedShow(j, fill && j.phase === 'done' && j.up != null ? speedFill(j.up) : 0);
  }).catch(() => {});
}
on('#speed-run', 'click', async () => {
  try { speedShow(await post('api/speedtest', new URLSearchParams({ action: 'start' }))); speedPoll(true); }
  catch (err) { $('#speed-state').innerHTML = `<span class="bad">${esc(err.message)}</span>`; }
});
on('#good-upload', 'click', () => $('#good-file').click());
on('#good-file', 'change', async (e) => {
  const f = e.target.files && e.target.files[0];
  e.target.value = '';
  if (!f) return;
  if (f.size > 8 * 1024 * 1024) { goodShow(null, 'the file is larger than 8 MB'); return; }
  try { goodShow(await post('api/goodcalls', new URLSearchParams({ text: await f.text() }))); }
  catch (err) { goodShow(null, err.message); }
});
on('#good-remove', 'click', async () => {
  try { goodShow(await post('api/goodcalls', new URLSearchParams({ remove: '1' }))); }
  catch (err) { goodShow(null, err.message); }
});
// the own call's filter names the call it compares with (Station → Call)
function mycallShow() {
  const c = $('[name="feed.call"]').value.trim().toUpperCase();
  $('#filter-mycall-call').textContent = c ? `(${c})` : '(no call set)';
  const d = $('#filter-mycall-diff').value.trim();
  const ok = d === '' || /^[0-3]$/.test(d);
  $('#filter-mycall-diff').classList.toggle('bad', !ok);
  return ok;
}
on('[name="feed.call"]', 'input', mycallShow);
on('#filter-mycall-diff', 'input', mycallShow);
on('#filter-clear', 'click', () => {
  $('#filter-call').value = '';
  $('#filter-regex').checked = false;
  setDirty(true);
  filterCheck();
});

// a tile with its own switch (data-tile): its other fields dimmed while it is off
function tileSwitches() {
  for (const sw of document.querySelectorAll('#settings input[data-tile]')) {
    const lab = sw.closest('label');
    if (lab) lab.classList.add('tile-sw');
    sw.closest('fieldset').classList.toggle('tile-off', !sw.checked);
  }
}
on('#settings', 'change', (e) => { if (e.target.matches && e.target.matches('input[data-tile]')) tileSwitches(); });
// the console switched on over a 0 of before: the default seconds
on('[name="status.console"]', 'change', (e) => {
  const sec = $('[name="status.console_s"]');
  if (e.target.checked && sec && sec.value.trim() === '0') sec.value = '';
});
function fillSettings(d) {
  cfg.data = d;
  setDirty(false);
  paneMark('chg', []);
  paneMark('err', []);
  const f = $('#settings');
  for (const [k, v] of Object.entries(d.values)) {
    const inp = f.elements[k];
    if (!inp) continue;
    if (inp.type === 'checkbox') inp.checked = v === '' ? inp.dataset.default === 'true' : v === 'true' || v === '1';
    else if (inp.tagName === 'SELECT') {
      inp.value = v || inp.dataset.default || inp.options[0].value;
      // a value no longer offered (extractor=current before 2026-12-04): the default
      if (inp.selectedIndex < 0 && inp.dataset.default) inp.value = inp.dataset.default;
    }
    // a text of several lines (the page's words): the file keeps \n and \\ (config.c)
    else if (inp.tagName === 'TEXTAREA') inp.value = String(v || '').replace(/\\(n|\\)/g, (m, c) => (c === 'n' ? '\n' : '\\'));
    else inp.value = v;
  }
  if (d.may_change) { goodRefresh(); speedPoll(false); }
  // [record] without enabled= (an older config): on while bands names any
  if (f.elements['record.enabled'] && !d.values['record.enabled']) {
    f.elements['record.enabled'].checked = !!String(d.values['record.bands'] || '').trim();
  }
  // each tile's switch (Dan, 2026-12-04) without its key: as config.c reads the file of before
  const has = (k) => !!String(d.values[k] || '').trim();
  const DERIVED = {
    'archive.enabled': () => has('archive.dir'),
    'filter.call_enabled': () => has('filter.call') || ['true', '1'].includes(d.values['filter.mycall']),
    'filter.bad_enabled': () => has('filter.bad'),
    'peers.enabled': () => has('peers.hosts'),
    'hub.enabled': () => String(d.values['hub.port'] || '').trim() !== '0',
    'status.console': () => String(d.values['status.console_s'] || '').trim() !== '0',
  };
  for (const [k, fn] of Object.entries(DERIVED)) if (f.elements[k] && !d.values[k]) f.elements[k].checked = fn();
  tileSwitches();
  for (const inp of upperFields()) inp.value = inp.value.toUpperCase();
  for (const [t] of ROUTE_TO) {                       // the keys of before taken over (config.c)
    const inp = f.elements[`feed.${t}`];
    if (inp && d.routes && d.routes[t]) inp.value = d.routes[t].modes || 'none';
  }
  drawRoutes();
  cpuShow(d.cpu);
  applyLock(f, d.may_change);
  f.classList.toggle('locked', !d.may_change);
  $('#set-export').disabled = false;                 // anyone may read the file
  $('#lan-find').disabled = false;                   // a search changes nothing
  const fileEngine = d.values['decode.engine'] || 'v3';
  drawBands(withSegments(d.bands.map((b) => ({ name: b.name, khz: fmtKhz(b.centre_hz / 1000, null, ' '), cw: b.cw,
                                  engine: b.engine === fileEngine ? '' : b.engine, rtty: b.rtty,
                                  rtty_engine: b.rtty_engine || '', ft8: !!b.ft8,
                                  ft4: !!b.ft4, js8: !!b.js8, wspr: !!b.wspr, jtty: !!b.jtty, sched: b.sched || {}, on: b.on !== false,
                                  worker: b.worker || '', ip: b.ip || 'a', input: b.input || 1,
                                  rate: b.rate || 0, phase: b.phase || '' })), bandRate()));
  rpLayout();
  $('#band-from').textContent = '';
  const lock = $('#set-lock');
  lock.hidden = d.may_change;
  if (!d.may_change) {
    const host = location.hostname, port = location.port || '80';
    lock.innerHTML = `Settings are read-only from this address — only ${d.settings_from.map(esc).join(', ')} ` +
      'may change them (<code>[web] settings_from</code> in the config file). From another machine, open a tunnel: ' +
      `<code>ssh -L ${esc(port)}:127.0.0.1:${esc(port)} ${esc(host)}</code> and use <code>http://localhost:${esc(port)}/</code>.`;
  }
  const err = $('#set-error');
  err.hidden = !d.file_error;
  if (d.file_error) err.textContent = `The config file does not parse: ${d.file_error}`;
  $('#set-ro').innerHTML = Object.entries(d.readonly).map(([k, v]) =>
    `<dt>${esc(k)}</dt><dd>${esc(v) || '<span class="mut">(empty)</span>'}</dd>`).join('') ||
    '<dt>—</dt><dd class="mut">nothing beyond the form</dd>';
  $('#set-path').textContent = `config file: ${d.path} · start switches (--feed-gate, --feed-gate-mode, SKIM_*) win over it`;
  $('#set-baks').innerHTML = '<tr><th>saved</th><th>file</th><th></th></tr>' + (d.backups.length ? d.backups.map((b) =>
    `<tr><td>${esc(new Date(b.time * 1000).toISOString().replace('T', ' ').slice(0, 19))} UTC</td><td>${esc(b.name)}</td>` +
    `<td><button type="button" class="small" data-restore="${esc(b.name)}"${d.may_change ? '' : ' disabled'}>Restore</button></td></tr>`).join('')
    : '<tr><td colspan="3" class="mut">none yet — every save keeps the previous file</td></tr>');
  $('#set-msg').textContent = '';
  filterCheck();
  badCallsCheck();
  mycallShow();
  if (status) { renderDcw(status.deepcw); renderV4(status.v4); }
  rpRefresh();
  ppmRefresh();
  showPane(setPane);
  advApply();
  inlineWarn();
  saveBase = saveSnap();                             // what Save compares the form with
  // a new spotter (no call yet): the setup guide opens by itself, once a visit
  if (d.may_change && !(d.values['feed.call'] || '').trim() && !wzAuto) {
    wzAuto = true;
    setTimeout(wzOpen, 300);
  }
}

function formBody() {
  const f = $('#settings'), p = new URLSearchParams();
  for (const k of Object.keys(cfg.data.values)) {
    const inp = f.elements[k];
    if (!inp) continue;
    p.set(k, inp.type === 'checkbox' ? String(inp.checked) : inp.value.trim());
  }
  const lines = [], sched = [], kept = [];
  for (const b of readBands()) {
    if (!b.name && !b.khz) continue;
    if (!b.on && !setUp(b)) continue;               // a segment off, nothing set: not a line
    kept.push(b);
    const hz = bandHz(b);
    const modes = [];
    if (b.cw) modes.push(b.engine ? `cw:${b.engine}` : 'cw');
    if (b.rtty) modes.push(b.rtty_engine ? `rtty:${b.rtty_engine}` : 'rtty');
    for (const k of ['ft8', 'ft4', 'js8', 'wspr', 'jtty']) if (b[k]) modes.push(k);
    if (!modes.length) modes.push('none');          // received, nothing decoded
    for (const [k, v] of Object.entries(b.sched || {})) {
      if (v) sched.push(`${b.name}${k === 'band' ? '' : `.${k}`}=${v}`);
    }
    if (!b.on) modes.push('off');
    if (b.worker) modes.push(`@${b.worker}`);
    if (rpOn() && !skrsOn() && b.ip === 'b') modes.push('ip=b');
    if (rpOn() && b.ip === 'ab') modes.push('ip=ab');
    if (rpOn() && !rpSplit() && b.ip !== 'ab' && b.input === 12) modes.push('in=12');
    if (rpOn() && (b.ip === 'ab' || b.input === 12) && b.phase) modes.push(`phase=${b.phase}`);
    if (rpOn() && !rpSplit() && b.ip !== 'ab' && b.input === 2) modes.push('in=2');
    if (skrsOn() && b.rate) modes.push(`rate=${b.rate / 1000}`);
    lines.push(`${b.name}=${Number.isFinite(hz) ? hz : b.khz}${modes.length ? ` ${modes.join(',')}` : ''}`);
  }
  p.set('bands', lines.join('\n'));
  p.set('schedule', sched.join('\n'));
  // the file's keys of before, in step with the matrix (a file whose lines
  // name no digital mode is read the old way — config.c); the decoders'
  // own call and locator gave way to Feed's
  const any = (k) => kept.some((b) => b.on && b[k]);
  const keep = { 'ft8.enabled': any('ft8') || any('ft4'), 'ft8.ft8': any('ft8') || !any('ft4'), 'ft8.ft4': any('ft4') || !any('ft8'),
    'ft8.bands': '', 'ft8.call': '', 'ft8.locator': '', 'js8.enabled': any('js8'), 'js8.bands': '',
    'wspr.enabled': any('wspr'), 'wspr.call': '', 'wspr.locator': '' };
  // … and with the matrix of Feed: the switches of before ([feed] rtty, [ft8]/[js8]
  // feed and upload, [wspr] upload) as it says — the matrix's keys win
  const rs = (t, ...m) => m.some((x) => routeSet(t).has(x));
  Object.assign(keep, { 'feed.rtty': rs('telnet', 'RTTY'), 'ft8.feed': rs('telnet', 'FT8', 'FT4'), 'js8.feed': rs('telnet', 'JS8'),
    'ft8.upload': rs('pskreporter', 'FT8', 'FT4'), 'js8.upload': rs('pskreporter', 'JS8'), 'wspr.upload': rs('wsprnet', 'WSPR') });
  for (const [k, v] of Object.entries(keep)) if (k in cfg.data.values) p.set(k, String(v));
  return p;
}

async function post(url, body) {
  const r = await fetch(url, { method: 'POST', body, cache: 'no-store' });
  const j = await r.json().catch(() => ({ error: `HTTP ${r.status}` }));
  if (!r.ok) throw new Error(j.error || `HTTP ${r.status}`);
  return j;
}

// After a restart: wait for a NEW process (uptime falls), then carry on.
async function waitRestart(what, newPort) {
  const ov = $('#overlay');
  $('#overlay-text').textContent = `${what} — restarting…`;
  $('#overlay-sub').textContent = '';
  ov.hidden = false;
  const base = newPort && String(newPort) !== (location.port || '80')
    ? `${location.protocol}//${location.hostname}:${newPort}/` : '';
  const old = status ? status.started_us : 0, t0 = Date.now();
  while (Date.now() - t0 < 60000) {
    await new Promise((r) => setTimeout(r, 1000));
    try {
      const d = await getJSON(`${base}status.json`);
      if (d.started_us !== old) {
        if (base) { location.href = base; return; }
        ov.hidden = true;
        renderStatus(d);
        if (tab === 'settings') tabs.settings.refresh(true);
        return;
      }
    } catch (e) { $('#overlay-sub').textContent = 'waiting for IonoSpotter…'; }
  }
  $('#overlay-text').textContent = 'IonoSpotter has not come back within 60 s.';
  $('#overlay-sub').innerHTML = 'Check its log on the machine; an earlier config can be restored under Settings once it answers.';
}

// Saving: every field checked first. A wrong one turns red with what is
// wrong under it (and the bar on top says how many); a refusal from the
// skimmer names its key ("[hub] port: …") or its band, and that field turns
// red the same way. An empty field whose hint is the default takes the hint
// (the skimmer reads a blank value as the default too), so a part that is
// not used — the hub, the RBN — never asks to be filled in.
const HINT_IS_DEFAULT = ['radio.host', 'radio.clock_ppm', 'feed.port', 'rbn.port', 'rbn.delay_s',
  'hub.port', 'status.http_port', 'filter.mycall_diff', 'record.minutes'];
const int = (lo, hi, what) => (v) => (/^\d+$/.test(v) && +v >= lo && +v <= hi ? '' : what);
const FIELD_CHECK = {
  'radio.clock_ppm': (v) => (/^[+-]?\d+([.,]\d+)?$/.test(v) && Math.abs(parseFloat(v.replace(',', '.'))) <= 200
    ? '' : 'ppm: a number, e.g. 3.81 or -1.2'),
  'feed.port': int(0, 65535, '0 (off) to 65535'),
  'rbn.port': int(1, 65535, '1 to 65535'),
  'rbn.delay_s': int(0, 99, 'whole seconds, 0 to 99'),
  'hub.port': int(0, 65535, '0 (no hub) to 65535'),
  'status.console_s': int(0, 86400, 'whole seconds, 0 = quiet'),
  'status.http_port': int(1, 65535, '1 to 65535'),
  'filter.mycall_diff': int(0, 3, '0 to 3'),
  'station.locator': (v) => (/^[A-Ra-r]{2}[0-9]{2}([A-Xa-x]{2})?$/.test(v) ? '' : 'a Maidenhead locator: JN18 or JN18EU'),
  'hub.name': (v) => (/^[A-Za-z0-9._-]+$/.test(v) ? '' : 'letters, digits, - _ . only'),
  'record.minutes': (v) => (/^\d+([.,]\d+)?$/.test(v) && parseFloat(v.replace(',', '.')) > 0 ? '' : 'minutes, more than 0'),
  'record.start_utc': (v) => (/^([01]?\d|2[0-3]):[0-5]\d$/.test(v) ? '' : 'HH:MM in UTC'),
};
function fieldBad(inp, msg) {
  const lab = inp.closest('label, .filter-row') || inp.parentNode;
  let note = lab.querySelector(':scope > .ferr');
  inp.classList.toggle('bad', !!msg);
  if (!msg) { if (note) note.remove(); return; }
  if (!note) { note = document.createElement('small'); note.className = 'ferr'; lab.appendChild(note); }
  note.textContent = msg;
}
function clearBad() {
  for (const n of document.querySelectorAll('#settings .ferr')) n.remove();
  for (const i of document.querySelectorAll('#settings .bad')) if (i.tagName === 'INPUT' || i.tagName === 'SELECT') i.classList.remove('bad');
}
// the form's own checks: the wrong fields, marked
function checkFields() {
  const f = $('#settings'), wrong = [];
  for (const [k, test] of Object.entries(FIELD_CHECK)) {
    const inp = f.elements[k];
    if (!inp) continue;
    const v = inp.value.trim(), msg = v === '' ? '' : test(v);
    fieldBad(inp, msg);
    if (msg) wrong.push(inp);
  }
  // recording on wants its bands
  const rb = f.elements['record.bands'], re = f.elements['record.enabled'];
  if (rb && re && re.checked && !rb.value.trim()) { fieldBad(rb, 'the bands to record'); wrong.push(rb); }
  for (const tr of document.querySelectorAll('#band-rows tr')) {
    const name = tr.querySelector('[data-k=name]'), khz = tr.querySelector('[data-k=khz]');
    if (tr.dataset.seg && !khz.value.trim()) { khz.classList.remove('bad'); continue; }   // the segment's centre
    if (name && !name.value.trim() && !khz.value.trim()) continue;
    const kv = parseKhz(khz.value);
    const nm = !name || name.value.trim() ? '' : 'a name';
    const km = Number.isFinite(kv) && kv > 0 ? '' : 'kHz';
    if (name) name.classList.toggle('bad', !!nm);
    khz.classList.toggle('bad', !!km);
    if (nm) wrong.push(name);
    if (km) wrong.push(khz);
  }
  return wrong;
}
// the skimmer's refusal names a key or a band: mark that field
function markRefusal(msg) {
  const f = $('#settings');
  const b = /band (\S+?):/.exec(msg);             // a band's line first ("band 20m: … [hub] port is 0")
  if (b) {
    const tr = [...document.querySelectorAll('#band-rows tr')]
      .find((r) => rowName(r) === b[1]);
    if (tr) { for (const i of tr.querySelectorAll('input:not([type=checkbox])')) i.classList.add('bad'); return tr; }
  }
  const k = /\[(\w+)\] (\w+)/.exec(msg);
  if (k && f.elements[`${k[1]}.${k[2]}`]) {
    const inp = f.elements[`${k[1]}.${k[2]}`];
    fieldBad(inp, msg.slice(k.index + k[0].length).replace(/^[:\s]+/, '') || 'refused');
    return inp;
  }
  return null;
}
function notSaved(text, first) {
  const box = $('#set-error');
  box.hidden = false;
  box.textContent = `Not saved: ${text}`;
  $('#set-msg').textContent = '';
  paneMark('err', document.querySelectorAll('#settings .bad, #settings .ferr'));
  if (paneOf(first)) showPane(paneOf(first).dataset.pane);   // the tab with the first wrong field
  if (first) { first.scrollIntoView({ block: 'center', behavior: 'smooth' }); if (first.focus) first.focus({ preventScroll: true }); }
}
on('#settings', 'input', (e) => {                 // typing in a red field clears it
  const t = e.target;
  if (t.classList && t.classList.contains('bad') && t.name) fieldBad(t, '');
  else if (t.classList) t.classList.remove('bad');
});

// ---- Save and restart: what changes, shown before it does (Dan, 2026-12-05) ----
// The form as it was filled in (in formBody's own words) against the form
// now: each changed field as "tab › tile › label: before → now", a band's
// line and a schedule in the table's words, a password never shown. Nothing
// here decides what is saved — the server's check and its "changed" stay.
let saveBase = null;
// the file's keys of before, which follow the matrix and the routes by themselves
const SAVE_DERIVED = new Set(['ft8.enabled', 'ft8.ft8', 'ft8.ft4', 'ft8.bands', 'ft8.call', 'ft8.locator', 'js8.enabled', 'js8.bands',
  'wspr.enabled', 'wspr.call', 'wspr.locator', 'feed.rtty', 'ft8.feed', 'js8.feed', 'ft8.upload', 'js8.upload', 'wspr.upload']);
const SAVE_LABEL = { 'ft8.lo_hz': 'Audio from, Hz', 'ft8.hi_hz': 'Audio to, Hz', 'js8.lo_hz': 'Audio from, Hz', 'js8.hi_hz': 'Audio to, Hz',
  'filter.mycall': 'drop my call and the calls close to it', 'filter.mycall_diff': 'characters off my call' };
function saveSnap(body) {
  const m = new Map(body || formBody()), f = $('#settings');
  for (const k of HINT_IS_DEFAULT) {                 // an empty field takes its hint at Save: no change by itself
    const inp = f.elements[k];
    if (m.get(k) === '' && inp && inp.placeholder) m.set(k, inp.placeholder);
  }
  return m;
}
const saveCut = (t, n = 48) => { t = String(t).replace(/\s+/g, ' ').trim(); return t.length > n ? `${t.slice(0, n - 1)}…` : t; };
const saveTab = (pane) => { const b = document.querySelector(`#set-tabs button[data-pane="${pane}"]`); return b ? b.textContent.trim() : 'Settings'; };
// a field's name as the page shows it: its tab, its tile, its label
function saveName(inp, k) {
  const pane = paneOf(inp), tab = saveTab(pane ? pane.dataset.pane : '');
  const text = (el) => {
    const c = el.cloneNode(true);
    for (const x of c.querySelectorAll('small, input, select, textarea, details, button, .mut, .note-rest, .note-more')) x.remove();
    return c.textContent.replace(/\s+/g, ' ').replace(/^[\s…—–-]+|[\s:…—–-]+$/g, '');
  };
  const fs = inp.closest('fieldset'), lg = fs && fs.querySelector(':scope > legend'), l = inp.closest('label');
  const tile = lg ? text(lg) : '', lab = saveCut(SAVE_LABEL[k] || (l && text(l)) || k, 56);
  const same = (a, b) => a.toLowerCase() === b.toLowerCase();
  return [tab, tile && !same(tile, tab) && !same(tile, lab) ? tile : '', lab].filter(Boolean).join(' › ');
}
function saveVal(inp, k, v) {
  if (inp.type === 'password' || /pass|secret|token/i.test(k)) return v ? '••••••' : '(empty)';
  if (inp.type === 'checkbox') return v === 'true' ? 'on' : 'off';
  if (inp.tagName === 'SELECT') {
    const o = [...inp.options].find((x) => x.value === v);
    return saveCut(o ? o.textContent.split(' — ')[0] : v || '(empty)', 44);
  }
  return v === '' ? '(empty)' : saveCut(v);
}
// a destination's modes ("CW,RTTY", "none") as a set in the table's order
const saveRoute = (v) => { const got = new Set(String(v || '').split(',').map((x) => x.trim().toUpperCase())); return ROUTE_MODES.map(([m]) => m).filter((m) => got.has(m)).join(', ') || 'nothing'; };
// a band's line of the file ("14045500 cw:v4,rtty,ip=ab") in the table's words; side = that side's receiver
function saveBand(line, side) {
  const [hz, rest = ''] = line.split(' '), t = rest.split(',').filter(Boolean);
  const has = (x) => t.includes(x), val = (pre) => { const x = t.find((y) => y.startsWith(pre)); return x ? x.slice(pre.length) : ''; };
  const both = has('ip=ab') || has('in=12');
  const modes = MX_MODES.map(([k, l]) => {
    const x = t.find((y) => y === k || y.startsWith(`${k}:`)), e = x && x.split(':')[1];
    return !x ? '' : e ? `${l} (${(k === 'cw' ? ENGINE_SHORT : RTTY_ENGINE_SHORT)[e] || e})` : l;
  }).filter(Boolean);
  return {
    on: !has('off'),
    'centre kHz': Number.isFinite(Number(hz)) ? fmtKhz(Number(hz) / 1000, null, ' ') : hz,
    decodes: modes.join(', ') || 'nothing',
    antenna: !side.rp ? '' : both ? 'both — combined Φ' : has('in=2') || (side.split && has('ip=b')) ? 'IN2' : 'IN1',
    IP: !side.p1 ? '' : has('ip=ab') ? 'A + B · 1 on each' : `${has('ip=b') ? 'B' : 'A'}${both ? ' · 2 receivers' : ''}`,
    rate: val('rate=') ? `${val('rate=')} kHz` : 'default',
    'decoded by': val('@') || 'this PC',
  };
}
const saveLines = (v) => new Map(String(v || '').split('\n').filter(Boolean).map((l) => { const i = l.indexOf('='); return [l.slice(0, i), l.slice(i + 1)]; }));
// → [{ k: 'Station › Call', a: 'before', b: 'now' }, …] in the tabs' order
function saveChanges(body) {
  const f = $('#settings'), now = saveSnap(body), was = saveBase || new Map();
  const by = {}, add = (pane, k, a, b) => { (by[pane] = by[pane] || []).push({ k, a, b }); };
  const side = (m) => { const rp = (m.get('radio.type') || 'hpsdr-p1') === 'hpsdr-p1', p1 = rp && m.get('rp.stream') !== 'skrs'; return { rp, p1, split: p1 && m.get('rp.mode') === 'extended' }; };
  // the bands' table: a band on or off in a line, else what differs
  const bt = saveTab('bands'), b0 = saveLines(was.get('bands')), b1 = saveLines(now.get('bands')), s0 = side(was), s1 = side(now);
  for (const name of new Set([...b1.keys(), ...b0.keys()])) {
    if (b0.get(name) === b1.get(name) && s0.split === s1.split) continue;
    const o = b0.has(name) ? saveBand(b0.get(name), s0) : null, n = b1.has(name) ? saveBand(b1.get(name), s1) : null;
    const oOn = !!(o && o.on), nOn = !!(n && n.on);
    if (!oOn && !nOn) continue;
    if (!nOn) { add('bands', `${bt} › ${name}`, 'received', 'off'); continue; }
    if (!oOn) {
      add('bands', `${bt} › ${name}`, 'off', `received — ${n['centre kHz']} kHz, ${n.decodes}${n.antenna && n.antenna !== 'IN1' ? `, ${n.antenna}` : ''}`);
      continue;
    }
    for (const a of Object.keys(n)) {
      if (a === 'on' || o[a] === n[a] || (a === 'IP' && !(s0.p1 && s1.p1))) continue;
      add('bands', `${bt} › ${name} › ${a}`, o[a] || '–', n[a] || '–');
    }
  }
  // the fields, as they stand on the page
  const seen = new Set(['bands', 'schedule']);
  for (const inp of f.elements) {
    const k = inp.name;
    if (!k || seen.has(k) || !now.has(k)) continue;
    seen.add(k);
    if (SAVE_DERIVED.has(k) || was.get(k) === now.get(k)) continue;
    const pane = paneOf(inp), pn = pane ? pane.dataset.pane : '';
    const route = /^feed\.(\w+)$/.exec(k), dest = route && inp.type === 'hidden' && ROUTE_TO.find((x) => x[0] === route[1]);
    if (dest) {
      const a = saveRoute(was.get(k)), b = saveRoute(now.get(k));
      if (a !== b) add(pn, `${saveTab(pn)} › Where the spots go › ${dest[1]}`, a, b);
    } else add(pn, saveName(inp, k), saveVal(inp, k, was.get(k) || ''), saveVal(inp, k, now.get(k)));
  }
  // the schedules: a band's own, a mode's
  const c0 = saveLines(was.get('schedule')), c1 = saveLines(now.get('schedule'));
  for (const key of new Set([...c1.keys(), ...c0.keys()])) {
    if (c0.get(key) === c1.get(key)) continue;
    const [band, mode] = key.split('.'), ml = mode ? (MX_MODES.find(([m]) => m === mode) || [0, mode])[1] : 'the whole band';
    add('bands', `${bt} › ${band} › schedule, ${ml}`, c0.get(key) || 'always', c1.get(key) || 'always');
  }
  const out = [];
  for (const b of document.querySelectorAll('#set-tabs button[data-pane]')) out.push(...(by[b.dataset.pane] || []));
  out.push(...(by[''] || []));
  // nothing a field shows, yet the body differs (a key that follows another): as the file names it
  if (!out.length) for (const [k, v] of now) if (was.get(k) !== v) out.push({ k, a: saveCut(was.get(k) || '(empty)'), b: saveCut(v || '(empty)') });
  return out;
}
// the summary, and the answer: true = save
function saveAsk(body) {
  const dlg = $('#save-sum');
  if (!dlg || !dlg.showModal || !saveBase) return Promise.resolve(true);   // no <dialog> here: as before
  const ch = saveChanges(body);
  $('#ss-lead').textContent = ch.length ? `${ch.length === 1 ? 'One change' : `${ch.length} changes`} to save:`
    : 'Nothing was changed — there is nothing to save.';
  $('#ss-list').innerHTML = ch.map((c) => `<li><span class="ss-k">${esc(c.k)}</span> <span class="ss-a">${esc(c.a)}</span> → <b>${esc(c.b)}</b></li>`).join('');
  $('#ss-list').hidden = !ch.length;
  $('#ss-note').hidden = !ch.length;
  $('#ss-go').hidden = !ch.length;
  if (!ch.length) { setDirty(false); paneMark('chg', []); }
  return new Promise((done) => {
    dlg.returnValue = '';
    dlg.addEventListener('close', () => done(dlg.returnValue === 'go'), { once: true });
    dlg.showModal();
    (ch.length ? $('#ss-go') : $('#ss-back')).focus();
  });
}
on('#ss-go', 'click', () => $('#save-sum').close('go'));
on('#ss-back', 'click', () => $('#save-sum').close(''));
on('#ss-close', 'click', () => $('#save-sum').close(''));
on('#save-sum', 'click', (e) => { if (e.target === e.currentTarget) e.currentTarget.close(''); });

on('#settings', 'submit', async (e) => {
  e.preventDefault();
  if (!cfg.data || !cfg.data.may_change) return;
  clearBad();
  $('#set-error').hidden = true;
  const wrong = checkFields();
  if (!filterCheck()) wrong.push($('#filter-call'));      // its own note under it
  if (!badCallsCheck()) wrong.push($('#filter-bad-calls'));
  if (!goodCallsCheck()) wrong.push($('#filter-good'));
  if (wrong.length) {
    notSaved(`${wrong.length === 1 ? 'one field is' : `${wrong.length} fields are`} not right — marked red below.`, wrong[0]);
    return;
  }
  const f = $('#settings');
  for (const k of HINT_IS_DEFAULT) {              // an empty field takes its hint
    const inp = f.elements[k];
    if (inp && !inp.value.trim() && inp.placeholder) inp.value = inp.placeholder;
  }
  if (v4Chosen() && v4Short() &&
      !confirm('The compute check says this machine is short of compute for v4.1 DeepCW on these bands. ' +
               'Under load the governor will pause the quietest bands. Save with v4 anyway?')) return;
  const body = formBody();
  $('#set-msg').textContent = '';
  if (!(await saveAsk(body))) return;                // the summary of what changes: Back
  $('#set-msg').textContent = 'checking…';
  try {
    const j = await post('api/config', body);
    setDirty(false);                               // saved: leaving is fine now
    if (!j.changed) { $('#set-msg').textContent = 'nothing changed'; return; }
    const port = body.get('status.http_port');
    await waitRestart('Saved', port || '8074');
  } catch (err) {
    const at = markRefusal(err.message);
    notSaved(`${err.message}${at ? ' — marked red below' : ''}`, at && at.tagName === 'TR' ? at.querySelector('input') : at);
  }
});
on('#set-reset', 'click', () => tabs.settings.refresh(true));
on('#set-restart', 'click', async () => {
  if (cfg.dirty && !confirm('Restart without the unsaved changes in the form? They are lost.')) return;
  setDirty(false);
  try { await post('api/restart', new URLSearchParams()); await waitRestart('Restart'); }
  catch (err) { $('#set-msg').textContent = err.message; }
});
// Export (Dan, 2026-12-04: the whole setup): a tar of the config file on
// disk as it is (what a restart would run), the page's picture (one
// uploaded, not the block diagram) and the good-calls file, named after the
// day. Import: such a tar, or a bare .ini as before — the picture and the
// good calls first (each at once, as their own buttons), then the config:
// the skimmer keeps its own [web] settings_from, checks the file with the
// start's parser and restarts. What the tar lacks is left as it is here.
const TAR_INI = 'headless.ini', TAR_PIC = 'banner.img', TAR_GOOD = 'good-calls.txt';
function tarBuild(files) {                       // [{ name, data: Uint8Array }] → a ustar Blob
  const enc = new TextEncoder(), parts = [];
  const put = (h, off, len, s) => { const b = enc.encode(s); h.set(b.subarray(0, len), off); };
  const oct = (n, len) => n.toString(8).padStart(len - 1, '0') + '\0';
  for (const f of files) {
    const h = new Uint8Array(512);
    put(h, 0, 100, f.name);
    put(h, 100, 8, '0000644\0');
    put(h, 108, 8, oct(0, 8)); put(h, 116, 8, oct(0, 8));
    put(h, 124, 12, oct(f.data.length, 12));
    put(h, 136, 12, oct(Math.floor(Date.now() / 1000), 12));
    h.fill(32, 148, 156);                        // the checksum counts its own field as spaces
    h[156] = 48;                                 // '0': a file
    put(h, 257, 6, 'ustar\0'); put(h, 263, 2, '00');
    let sum = 0;
    for (const x of h) sum += x;
    put(h, 148, 8, sum.toString(8).padStart(6, '0') + '\0 ');
    parts.push(h, f.data);
    const pad = (512 - (f.data.length % 512)) % 512;
    if (pad) parts.push(new Uint8Array(pad));
  }
  parts.push(new Uint8Array(1024));
  return new Blob(parts, { type: 'application/x-tar' });
}
function tarRead(buf) {                          // ArrayBuffer → { name: Uint8Array }, null when no tar
  const u = new Uint8Array(buf), dec = new TextDecoder(), out = {};
  if (u.length < 512 || dec.decode(u.subarray(257, 262)) !== 'ustar') return null;
  for (let o = 0; o + 512 <= u.length;) {
    const h = u.subarray(o, o + 512);
    if (h.every((x) => x === 0)) break;
    const name = dec.decode(h.subarray(0, 100)).replace(/\0.*$/s, '').replace(/^.*\//, '');
    const size = parseInt(dec.decode(h.subarray(124, 136)).replace(/\0.*$/s, '').trim() || '0', 8);
    if (!(size >= 0) || o + 512 + size > u.length) throw new Error('a broken tar');
    if (h[156] === 48 || h[156] === 0) out[name] = u.slice(o + 512, o + 512 + size);
    o += 512 + Math.ceil(size / 512) * 512;
  }
  return out;
}
on('#set-export', 'click', async () => {
  try {
    const enc = new TextEncoder(), c = await getJSON('api/config');
    const files = [{ name: TAR_INI, data: enc.encode(c.ini) }];
    const what = ['the config'];
    if (banner.d && banner.d.own) {              // the uploaded picture (the diagram is built in)
      const r = await fetch(`banner.img?v=${Number(banner.d.v) || 0}`, { cache: 'no-store' });
      if (!r.ok) throw new Error(`the picture: HTTP ${r.status}`);
      files.push({ name: TAR_PIC, data: new Uint8Array(await r.arrayBuffer()) });
      what.push('the picture');
    }
    const g = await getJSON('api/goodcalls?text=1');
    if (g.text) { files.push({ name: TAR_GOOD, data: enc.encode(g.text) }); what.push('the good calls'); }
    const a = document.createElement('a');
    a.href = URL.createObjectURL(tarBuild(files));
    a.download = `ionospotter-setup-${new Date().toISOString().slice(0, 10)}.tar`;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
    $('#set-msg').textContent = `Exported: ${what.join(', ')}`;
  } catch (err) { $('#set-msg').textContent = `Not exported: ${err.message}`; }
});
on('#set-import', 'click', () => $('#set-import-file').click());
on('#set-import-file', 'change', async (e) => {
  const file = e.target.files[0];
  e.target.value = '';
  if (!file || !cfg.data || !cfg.data.may_change) return;
  if (cfg.dirty && !confirm('Discard the unsaved changes in the form?')) return;
  let tar = null;
  try { tar = tarRead(await file.arrayBuffer()); } catch (err) { $('#set-msg').textContent = `Not imported: ${err.message}`; return; }
  if (tar && !tar[TAR_INI]) { $('#set-msg').textContent = `Not imported: no ${TAR_INI} in ${file.name}`; return; }
  const also = tar ? [tar[TAR_PIC] && 'the page\'s picture', tar[TAR_GOOD] && 'the good-calls file'].filter(Boolean) : [];
  if (!confirm(`Use ${file.name} as the config${also.length ? ` (and ${also.join(' and ')}, at once)` : ''} and restart? ` +
               'The current file is kept as a backup (Earlier configs), and [web] settings_from stays as it is on this machine.')) return;
  try {
    if (tar && tar[TAR_GOOD]) {
      try { goodShow(await post('api/goodcalls', new URLSearchParams({ text: new TextDecoder().decode(tar[TAR_GOOD]) }))); }
      catch (err) { throw new Error(`the good calls: ${err.message}`); }
    }
    if (tar && tar[TAR_PIC]) {
      const r = await fetch('api/banner', { method: 'POST', body: new Blob([tar[TAR_PIC]]) });
      const j = await r.json();
      if (!r.ok) throw new Error(`the picture: ${j.error || `HTTP ${r.status}`}`);
      banner.d = j;
      bannerShow();
    }
    const text = tar ? new TextDecoder().decode(tar[TAR_INI]) : await file.text();
    const j = await post('api/config/import', new URLSearchParams({ ini: text }));
    if (!j.changed) {
      $('#set-msg').textContent = `the imported file is the config already${also.length ? ` — ${also.join(' and ')} taken` : ''}`;
      return;
    }
    const port = /^\s*http_port\s*=\s*(\d+)/m.exec(text);   // the page may move with it
    await waitRestart('Imported', port && port[1] !== '0' ? port[1] : '8074');
  } catch (err) {
    const box = $('#set-error');
    box.hidden = false;
    box.textContent = `Not imported: ${err.message}`;
  }
});

async function restore(name) {
  if (!confirm(`Put ${name} back as the config and restart?`)) return;
  try { await post('api/rollback', new URLSearchParams({ name })); await waitRestart('Restored'); }
  catch (err) { alert(`Not restored: ${err.message}`); }
}
on('#set-baks', 'click', (e) => { if (e.target.dataset.restore) restore(e.target.dataset.restore); });

// Skimmers on the LAN: a search, and what each found one can be used for here
async function findSpotters() {
  $('#lan-msg').textContent = 'searching…';
  $('#lan-find').disabled = true;
  try {
    const d = await getJSON('api/spotters');
    $('#lan-self').textContent = `${d.self.name}${d.self.call ? ` (${d.self.call})` : ''}`;
    const may = cfg.data && cfg.data.may_change;
    const peersIn = $('[name="peers.hosts"]');
    const have = new Set(peersIn.value.split(/[\s,]+/).filter(Boolean));
    $('#lan-list').innerHTML = '<tr><th>address</th><th class="l">name</th><th class="l">role</th><th class="l">call</th>' +
      '<th class="l">bands</th><th></th></tr>' + (d.found.length ? d.found.map((s, i) => {
        const feed = s.feed_port ? `${s.addr}:${s.feed_port}` : '';
        const bands = (s.bands || []).map((b) => `${b.name}${b.modes && b.modes !== 'cw' ? ` ${b.modes}` : ''}`).join(', ');
        return `<tr><td><a href="http://${esc(s.addr)}:${esc(s.http_port)}/" target="_blank" rel="noopener">${esc(s.addr)}:${esc(s.http_port)}</a></td>` +
          `<td class="l">${esc(s.name)}</td><td class="l">${esc(s.role)}</td><td class="l">${esc(s.call || '–')}</td>` +
          `<td class="l">${esc(bands)}</td><td>` +
          (feed ? `<button type="button" class="small" data-peer="${esc(feed)}"${may && !have.has(feed) ? '' : ' disabled'}>` +
                  `${have.has(feed) ? 'a peer already' : 'Add as peer'}</button>` : '<span class="mut">no feed</span>') +
          (s.hub_port && s.role !== 'worker'
            ? ` <button type="button" class="small" data-hub="${esc(`${s.addr}:${s.hub_port}`)}"${may ? '' : ' disabled'} ` +
              `title="this spotter becomes its worker: it decodes the bands that hub assigns to ${esc(d.self.name)}">Use as hub</button>` : '') +
          '</td></tr>';
      }).join('') : '<tr><td colspan="6" class="mut">no other spotter answered</td></tr>');
    $('#lan-msg').textContent = `${d.found.length} found`;
    cfg.lanWorkers = d.found.filter((s) => s.role === 'worker').map((s) => s.name);
    if (cfg.data) drawBands(readBands());
  } catch (err) {
    $('#lan-msg').textContent = err.message;
  } finally {
    $('#lan-find').disabled = false;
  }
}
on('#lan-find', 'click', findSpotters);
on('#lan', 'toggle', () => { if ($('#lan').open) findSpotters(); });
on('#lan-list', 'click', (e) => {
  const hub = e.target.dataset && e.target.dataset.hub;
  if (hub) {
    $('[name="radio.type"]').value = 'hub';
    $('[name="radio.host"]').value = hub;
    setDirty(true);
    e.target.disabled = true;
    e.target.textContent = 'set as the hub — Save to apply';
    return;
  }
  const peer = e.target.dataset && e.target.dataset.peer;
  if (!peer) return;
  const inp = $('[name="peers.hosts"]');
  inp.value = [...inp.value.split(/[\s,]+/).filter(Boolean), peer].join(', ');
  setDirty(true);
  e.target.disabled = true;
  e.target.textContent = 'added — Save to apply';
});

tabs.settings = {
  enter() { if (!cfg.dirty) this.refresh(true); },   // an edit not saved stays
  async refresh(force) {
    if (!force) return;                        // never overwrite the user's edits
    $('#set-error').hidden = true;
    fillSettings(await getJSON('api/config'));
    loadUpd();
  },
};

// A start that saved a new config and does not stream a minute later:
// offer the config it replaced.
let rbChecked = 0;
async function checkRollback(d) {
  const box = $('#rollback');
  if (d.streaming || d.uptime_s < 60) { box.hidden = true; return; }
  if (Date.now() - rbChecked < 15000) return;
  rbChecked = Date.now();
  try {
    const c = await getJSON('api/config');
    const b = c.backups[0];
    if (!b || b.time < c.started - 120) { box.hidden = true; return; }
    box.hidden = false;
    box.innerHTML = `The radio has not streamed since this start, right after the config was changed. ` +
      (c.may_change ? `<button type="button" class="small" id="rb-go">Restore the previous config</button> (${esc(b.name)})`
                    : `The previous config is ${esc(b.name)} — restore it under Settings from an allowed address.`);
    const go = $('#rb-go');
    if (go) go.addEventListener('click', () => restore(b.name));
  } catch (e) { /* the next poll tries again */ }
}

// ---- waterfall -------------------------------------------------------------------
// waterfall.js loads after this file (deferred): reach it when the tab opens.
tabs.waterfall = {
  // from the top: the page may come scrolled down (the DX cluster's speaker),
  // and the waterfall takes its height from where it starts on the screen
  enter() { scrollTo(0, 0); if (typeof Wf !== 'undefined') Wf.enter(); else setTimeout(() => tab === 'waterfall' && Wf.enter(), 300); },
  leave() { if (typeof Wf !== 'undefined') Wf.leave(); },
};
// the DX cluster's speaker: the waterfall, listening to that spot
window.addEventListener('sk-listen', (e) => {
  if (typeof Wf === 'undefined') return;
  show('waterfall');
  Wf.listen(e.detail.band, e.detail.hz, e.detail.mode);
});
// ---- the link to another web application (link.js, docs/LINK.md) ----------------
// a frequency an application asks to see: the waterfall there, listening
function linkTune(hz, mode) {
  if (typeof Wf === 'undefined' || !status) return 'the page is not ready yet';
  const b = (status.bands || []).find((x) => x.centre_hz && x.ksps && Math.abs(hz - x.centre_hz) < x.ksps * 500);
  if (!b) return 'not in a band this spotter receives';
  show('waterfall');
  Wf.listen(b.band, hz, mode);
  return '';
}
function linkShow() {
  const s = IonoLink.state(), a = $('#link-app'), st = $('#link-state');
  let host = '';
  try { host = s.app ? new URL(s.app).host : ''; } catch (e) { /* the server checked it */ }
  a.hidden = !host;
  if (host) {
    a.innerHTML = `<span class="mut">app</span> ${esc(host)}${s.peers.length ? ' <span class="mut">· linked</span>' : ''}`;
  }
  if (st) {                                           // Settings → Spots out → Link (a manager's page only)
    st.textContent = !s.on ? 'Now: off.'
      : `Now, in this window: ${s.peers.length ? `linked with ${s.peers.map((p) => (p.app ? `${p.app} (${p.origin})` : p.origin)).join(', ')}` : 'no application has said hello'}`
        + `${s.refused.length ? `; not listed and not answered: ${s.refused.join(', ')}` : ''}.`;
  }
}
window.addEventListener('DOMContentLoaded', () => {
  if (typeof IonoLink === 'undefined') return;
  IonoLink.start({ role: 'page', tune: linkTune, change: linkShow });
  $('#link-app').addEventListener('click', (e) => {
    e.preventDefault();
    const s = IonoLink.state();
    if (s.app) IonoLink.opened(window.open(s.app, 'ionospotter-app'));   // no noopener: the two windows must reach each other
  });
});
window.addEventListener('sk-spot', (e) => { if (typeof IonoLink !== 'undefined') IonoLink.click(e.detail); });
// a hidden window watches nothing: the skimmer stops computing for it
document.addEventListener('visibilitychange', () => {
  if (tab !== 'waterfall' || typeof Wf === 'undefined') return;
  if (document.hidden) Wf.leave(); else Wf.enter();
});

// ---- log -------------------------------------------------------------------------
tabs.log = {
  enter() { this.refresh(); },
  async refresh() {
    const lines = await getJSON('api/log');
    const el = $('#log');
    const atEnd = el.scrollTop + el.clientHeight >= el.scrollHeight - 8;
    el.innerHTML = lines.map((l) =>
      `<span class="${esc(l.level)}">${esc(l.t)} ${esc(l.text)}</span>`).join('\n');
    if (atEnd) el.scrollTop = el.scrollHeight;
    if (Date.now() - visitorsAt > 15000) { visitorsAt = Date.now(); renderVisitors(await getJSON('api/visitors')); }
  },
};
let visitorsAt = 0;
// the visitors' log for the managers: who is here now, the last visits, the refusals
function renderVisitors(v) {
  $('#visitors-box').hidden = !!v.off;
  if (v.off) return;
  const t = (s) => esc(String(s || '').replace('T', ' ').replace('Z', ''));
  const freqs = (f) => esc(f || '').replace(/,/g, ', ').replace(/=(\d+)/g, ' $1 s');
  const dur = (s) => { s = Number(s) || 0; return s >= 3600 ? `${Math.floor(s / 3600)} h ${Math.floor(s / 60) % 60} min` : s >= 60 ? `${Math.floor(s / 60)} min ${s % 60} s` : `${s} s`; };
  const addr = (r) => `${esc(r.addr)}${r.fwd ? ` <span class="mut">for ${esc(r.fwd)}</span>` : ''}`;
  $('#visitors').innerHTML = '<tr><th class="l">start UTC</th><th>call</th><th>time</th><th class="l">address</th><th class="l">watched on the waterfall (10 s or more)</th></tr>' +
    (v.open || []).map((r) => `<tr class="ok"><td class="l">${t(r.start)} <b>now</b></td><td>${esc(r.call)}</td><td>${dur(r.secs)}</td><td class="l">${addr(r)}</td><td class="l">${freqs(r.freqs)}</td></tr>`).join('') +
    (v.visits || []).map((r) => `<tr><td class="l">${t(r.start)}</td><td>${esc(r.call)}</td><td>${dur(r.secs)}</td><td class="l">${addr(r)}</td><td class="l">${freqs(r.freqs)}</td></tr>`).join('') +
    (!(v.open || []).length && !(v.visits || []).length ? '<tr><td colspan="5" class="mut">no visitor yet</td></tr>' : '');
  $('#visitors-failed').innerHTML = '<tr><th class="l">time UTC</th><th class="l">address</th><th class="l">typed</th><th class="l">why</th></tr>' +
    (v.failed || []).map((r) => `<tr><td class="l">${t(r.time)}</td><td class="l">${addr(r)}</td><td class="l">${esc(r.typed)}</td><td class="l">${esc(r.why)}</td></tr>`).join('') +
    (!(v.failed || []).length ? '<tr><td colspan="4" class="mut">none</td></tr>' : '');
}

// The tables at the foot of Statistics start folded; one opened stays open
// in this browser (localStorage).
(() => {
  let open = [];
  try { open = JSON.parse(localStorage.getItem('ionospotter-open') || '[]'); } catch (e) { /* private */ }
  for (const d of document.querySelectorAll('details.keep')) {
    if (open.includes(d.id)) d.open = true;
    d.addEventListener('toggle', () => {
      open = open.filter((x) => x !== d.id).concat(d.open ? [d.id] : []);
      try { localStorage.setItem('ionospotter-open', JSON.stringify(open)); } catch (e) { /* private */ }
    });
  }
})();

// ---- a window refused ([access], Dan 2026-12-04) ---------------------------------
// One window an address, so many visitors in all, so long a visit: a window
// turned away sees why over the page's picture, with the way to an
// IonoSpotter of one's own. Refused as full or as a second window it tries
// again every 15 s by itself; a visit whose time is up comes back on a click
// (as a new window). Once it has its seat again, the card goes.
const access = { on: false, why: '', next: 0 };
function accessShow(j) {
  const was = access.on;
  access.on = true;
  access.why = j.why;
  access.next = j.why === 'time' ? Infinity : Date.now() + 15000;
  const mins = (m) => `${m} minute${m === 1 ? '' : 's'}`;
  const head = { ip: 'This page is already open from your address',
    full: 'All places are taken', time: 'Your visit has ended' }[j.why] || 'Not now';
  const why = {
    ip: `Each address may have ${j.per_ip === 1 ? 'one window' : `${j.per_ip} windows`} of this page open at a time —
      the web page or its waterfall stream. Close the other window or tab, and this one comes in by itself.`,
    full: `${j.users} visitors are watching right now, as many as this spotter takes.` +
      (j.busy_min ? ` While every place is taken, a visit lasts at most ${mins(j.busy_min)} — the oldest goes first,
      so a place frees soon.` : ''),
    time: (j.max_min ? `A visit here lasts at most ${mins(j.max_min)}` : 'A visit here is short while the spotter is full') +
      (j.busy_min && j.users ? ` (${mins(j.busy_min)} while every place is taken and someone waits)` : '') +
      ', so that others get their turn too.',
  }[j.why] || '';
  $('#access-head').textContent = head;
  $('#access-why').textContent = why;
  $('#access-retry').textContent = j.why === 'time' ? '' : 'This page tries again every 15 seconds.';
  $('#access-back').hidden = j.why !== 'time';
  $('#access').hidden = false;
  if (!was && typeof Wf !== 'undefined' && tab === 'waterfall') Wf.leave();
}
function accessHide() {
  if (!access.on) return;
  access.on = false;
  $('#access').hidden = true;
  if (tab === 'waterfall' && typeof Wf !== 'undefined') Wf.enter();
}
on('#access-back', 'click', () => {             // a new window: a new seat, if one is free
  seat.fresh();
  access.next = 0;
  poll();
});

// ---- the loop --------------------------------------------------------------------
async function poll() {
  if (visitor.need) return;                     // nothing until the visitor signs in
  if (access.on && Date.now() < access.next) return;
  try {
    await tabs.status.refresh();
    accessHide();
    offline.fails = 0;
    offlineShow(status.offline || null);
    checkRollback(status);
    coachSync(true);
    if (tab !== 'status' && tabs[tab] && tabs[tab].refresh) await tabs[tab].refresh();
  } catch (e) {
    if (visitor.need || access.on) return;
    $('#radio .dot').className = 'dot bad';
    $('#radio-text').textContent = `no answer from IonoSpotter (${e.message})`;
    $('#radio').title = '';
    // three polls (6 s) without an answer, and no restart the page asked for
    if (++offline.fails >= 3 && $('#overlay').hidden) {
      offlineShow({ why: 'down', since: offline.lastSeen || Date.now() / 1000 });
    }
  }
}

// ---- two tips for a newcomer, each at its place (Dan, 2026-12-04, -05) ------------
// The first time this browser sees the page: the eye filters, the speaker
// listens — until 2026-12-05 a dialog over the page, which fought the page's
// picture and the manager's dialog for the first seconds. Now a small callout
// at the thing itself (the first band's eye, then the first speaker of the DX
// cluster), one at a time, and only once the page is calm: on Status, signed
// in, the picture folded, no dialog, card or tour over it — two polls in a
// row. "Got it" goes to the next tip, × ends them; using the eye or the
// speaker ends its tip too. Once a browser: localStorage skhints — "1" = both
// read (the old dialog's "seen" too), "eye" / "spk" = that one read.
const SPK_SVG = '<svg viewBox="0 0 20 20" aria-hidden="true"><path d="M3 7.5h3.2L10.5 4v12L6.2 12.5H3z" fill="currentColor"/>' +
  '<path d="M13.2 7.2a4 4 0 0 1 0 5.6M15.6 5a7.2 7.2 0 0 1 0 10" stroke="currentColor" stroke-width="1.6" fill="none" stroke-linecap="round"/></svg>';
const COACH = [
  { key: 'eye', ico: () => EYE_ON, anchor: () => document.querySelector('#ladder td.eye button'),
    html: '<b>The eye filters.</b> Click an eye beside a mode, a band or a continent: <i>OFF</i> leaves it out, <i>ONLY</i> keeps ' +
      'it alone, <i>ALL</i> brings everything back. The map, the bands, the heat map and the DX cluster all follow one filter.' },
  { key: 'spk', ico: () => SPK_SVG, anchor: () => document.querySelector('#dxc .dxc-play'),
    html: '<b>The speaker listens.</b> The speaker beside a spot opens the waterfall and plays that spot\'s frequency — CW and ' +
      'RTTY are decoded in the browser too.' },
];
const coach = { done: { eye: true, spk: true }, el: null, ring: null, key: '', calm: 0, timer: 0 };
try {
  const v = localStorage.getItem('skhints');
  coach.done = { eye: v === '1' || v === 'eye', spk: v === '1' || v === 'spk' };
} catch (e) { /* a private window: no tips, they would come back at every look */ }
function coachSave() {
  const d = coach.done;
  try { localStorage.setItem('skhints', d.eye && d.spk ? '1' : d.eye ? 'eye' : d.spk ? 'spk' : ''); } catch (e) { /* private */ }
}
// nothing else asks for the visitor's eyes now
function coachCalm() {
  if (visitor.need || access.on || tab !== 'status') return false;
  for (const id of ['#signin', '#offline', '#access', '#overlay']) { const x = $(id); if (x && !x.hidden) return false; }
  const bn = $('#banner');
  if (bn && !bn.hidden) return false;                 // the page's picture first: it folds by itself
  return !document.querySelector('dialog[open]') && !document.body.classList.contains('touring');
}
function coachHide() {
  clearInterval(coach.timer);
  coach.timer = 0;
  if (coach.el) { coach.el.remove(); coach.ring.remove(); coach.el = coach.ring = null; }
  coach.key = '';
}
// read: "Got it" — the next tip at once; else (the eye or the speaker was
// used) the next one waits for the page to be calm again
function coachDone(key, read) {
  if (key === '*') coach.done.eye = coach.done.spk = true;
  else if (coach.done[key]) return;
  else coach.done[key] = true;
  coachSave();
  if (coach.el && (key === '*' || coach.key === key)) coachHide();
  if (!read) coach.calm = 0;
  coachSync(false);
}
// the callout under its anchor, its arrow at the anchor's middle; the ring
// around the anchor — in the page (they scroll with it, under the top bar)
function coachPlace(a) {
  const r = a.getBoundingClientRect(), el = coach.el, w = el.offsetWidth;
  const cx = r.left + r.width / 2 + scrollX;
  const left = Math.max(8, Math.min(document.documentElement.clientWidth + scrollX - w - 8, cx - 30));
  el.style.left = `${Math.round(left)}px`;
  el.style.top = `${Math.round(r.bottom + scrollY + 11)}px`;
  el.style.setProperty('--arrow', `${Math.round(Math.max(12, Math.min(w - 12, cx - left)))}px`);
  const d = Math.max(r.width, r.height) + 10;
  coach.ring.style.width = coach.ring.style.height = `${Math.round(d)}px`;
  coach.ring.style.left = `${Math.round(cx - d / 2)}px`;
  coach.ring.style.top = `${Math.round(r.top + r.height / 2 + scrollY - d / 2)}px`;
}
// fromPoll: the 2-s loop's call — it counts the calm polls; the others
// (the timer, a tip read) only follow what is there
function coachSync(fromPoll) {
  const todo = COACH.filter((c) => !coach.done[c.key]);
  if (!todo.length) { coachHide(); return; }
  if (!coachCalm()) { coach.calm = 0; coachHide(); return; }
  if (fromPoll) coach.calm++;
  if (coach.calm < 2) return;
  const c = todo[0], a = c.anchor();
  if (!a || !a.getClientRects().length) { coachHide(); return; }      // no band, no spot yet
  if (coach.key !== c.key) {
    coachHide();
    const n = COACH.indexOf(c) + 1, last = todo.length === 1;
    coach.ring = document.createElement('div');
    coach.ring.className = 'coach-ring';
    coach.el = document.createElement('div');
    coach.el.className = 'coach';
    coach.el.setAttribute('role', 'note');
    coach.el.innerHTML = `<span class="coach-ico">${c.ico()}</span><div class="coach-txt"><div>${c.html}</div>` +
      `<div class="coach-btns"><span class="mut">tip ${n} of ${COACH.length}</span>` +
      (last && typeof Tour !== 'undefined' ? '<button type="button" data-coach="tour">The guided tour</button>' : '') +
      `<button type="button" class="primary" data-coach="ok">Got it</button></div></div>` +
      '<button type="button" class="coach-x" data-coach="x" title="no more tips" aria-label="no more tips">×</button>';
    coach.el.addEventListener('click', (e) => {
      const b = e.target.closest('button[data-coach]');
      if (!b) return;
      const what = b.dataset.coach;
      coachDone(what === 'ok' ? c.key : '*', true);
      if (what === 'tour' && typeof Tour !== 'undefined') Tour.start('status');
    });
    document.body.append(coach.ring, coach.el);
    coach.key = c.key;
    // the ladder is drawn anew with every status, the page's parts move
    // (the picture rolls up, the line between is dragged): keep to the anchor
    coach.timer = setInterval(() => coachSync(false), 300);
  }
  coachPlace(a);
}
window.addEventListener('sk-listen', () => coachDone('spk'));        // the speaker's tip: the speaker is found
window.addEventListener('resize', () => { if (coach.el) coachSync(false); });

// ---- the receiver offline (Dan, 2026-12-01) --------------------------------------
// The radio does not stream (status.json "offline": why and since when — the
// skimmer keeps trying every minute), or the skimmer itself does not answer:
// over the page's picture a card with the logo says so, why, and sorry. A
// start's first search (a few seconds) shows nothing; "show the page anyway"
// hides it until the receiver is back.
const OFFLINE_WHY = {
  busy: 'Its receiver, a Red Pitaya, is in use by another program at the moment, and IonoSpotter never takes it away from it.',
  silent: 'Its receiver, a Red Pitaya, does not answer on the network — it may be switched off, restarting or disconnected.',
  lost: 'The stream from its receiver, a Red Pitaya, was interrupted — the receiver left the network or another program took it.',
  search: 'IonoSpotter is looking for its receiver, a Red Pitaya, on the network.',
  hub: 'The computer that has the receiver does not send this spotter its signal at the moment.',
  down: 'IonoSpotter itself does not answer — the computer it runs on may be restarting, switched off or offline.',
};
function offlineShow(o) {
  const now = Date.now() / 1000;
  if (!o) {
    offline.lastSeen = now;
    offline.dismissed = false;
    offline.want = false;
    offlineApply();
    return;
  }
  // a start's first search: a few seconds, nothing to apologise for yet
  if (o.why === 'search' && o.since && now - o.since < 20) { offline.want = false; offlineApply(); return; }
  $('#offline-why').textContent = OFFLINE_WHY[o.why] || OFFLINE_WHY.search;
  const t = o.since ? new Date(o.since * 1000) : null;
  $('#offline-since').textContent = t ? `Offline since ${t.toISOString().slice(11, 16)} UTC` +
    (t.toISOString().slice(0, 10) !== new Date().toISOString().slice(0, 10) ? ` on ${t.toISOString().slice(0, 10)}` : '') +
    (o.why === 'down' ? '' : ' · IonoSpotter tries again every minute') : '';
  offline.want = true;
  offlineApply();
}
// Settings is where the receiver is put right (an unconfigured spotter is
// offline by nature): the card never covers it (Dan, 2026-12-02)
function offlineApply() {
  $('#offline').hidden = !offline.want || offline.dismissed || tab === 'settings';
}
on('#offline-dismiss', 'click', () => { offline.dismissed = true; $('#offline').hidden = true; });

// a page opened anew starts on Status; a reload (a restart after Save) stays
// on its tab — kept for this browser tab only
let saved = 'status';
try { saved = sessionStorage.getItem('ionospotter-tab') || 'status'; } catch (e) { /* private window */ }
show(document.getElementById(`tab-${saved}`) ? saved : 'status');
// a new spotter (no call yet) opened by a manager: straight to Settings, where
// the setup guide opens by itself (fillSettings) — once a browser tab
// (Dan, 2026-12-02: the first look at an unconfigured spotter is the guide)
if (tab === 'status' && document.getElementById('tab-settings')) {
  let asked = false;
  try { asked = sessionStorage.getItem('ionospotter-newsetup') === '1'; } catch (e) { /* private window */ }
  if (!asked) {
    getJSON('api/config').then((d) => {
      if (!d || !d.may_change || (d.values['feed.call'] || '').trim()) return;
      try { sessionStorage.setItem('ionospotter-newsetup', '1'); } catch (e) { /* private window */ }
      if (tab === 'status') show('settings');
    }).catch(() => {});
  }
}
// ---- the manager (manager.c): an address in [web] settings_from AND the password ----------
async function mgrPost(fields) {
  const r = await fetch('api/manager', { method: 'POST', body: new URLSearchParams(fields), cache: 'no-store',
    headers: { 'Content-Type': 'application/x-www-form-urlencoded' } });
  let j = {};
  try { j = await r.json(); } catch (e) { /* none */ }
  return { ok: r.ok, ...j };
}
function mgrDialog(st) {
  const d = $('#mgr');
  $('#mgr-login').hidden = !st.set;
  $('#mgr-setup').hidden = !!st.set;
  if (st.setup_file) $('#mgr-setup-file').textContent = st.setup_file;
  if (!d.open) d.showModal();
  setTimeout(() => (st.set ? $('#mgr-pw') : $('#mgr-code')).focus(), 0);
}
let mgrState = null;
async function mgrCheck() {
  try { mgrState = await getJSON('api/manager'); } catch (e) { return; }   // an old IonoSpotter
  // the button where this address may sign in but has not; with no password yet the
  // dialog opens by itself — nobody can change anything before one is set
  $('#mgr-open').hidden = !(mgrState.may && !mgrState.in);
  if (mgrState.may && !mgrState.in && !mgrState.set) mgrDialog(mgrState);
}
on('#mgr-open', 'click', () => { if (mgrState) mgrDialog(mgrState); });
on('#mgr-close', 'click', () => $('#mgr').close());
on('#mgr', 'click', (e) => { if (e.target === e.currentTarget) e.currentTarget.close(); });
on('#mgr-login', 'submit', async (e) => {
  e.preventDefault();
  const err = $('#mgr-login-err');
  const r = await mgrPost({ action: 'login', password: $('#mgr-pw').value });
  $('#mgr-pw').value = '';
  if (!r.ok) { err.hidden = false; err.textContent = r.error || 'not signed in'; return; }
  location.reload();                     // Settings and Log come with the page itself
});
on('#mgr-setup', 'submit', async (e) => {
  e.preventDefault();
  const err = $('#mgr-setup-err'), a = $('#mgr-new').value, b = $('#mgr-new2').value;
  if (a !== b) { err.hidden = false; err.textContent = 'the two passwords differ'; return; }
  const r = await mgrPost({ action: 'set', code: $('#mgr-code').value, password: a });
  if (!r.ok) { err.hidden = false; err.textContent = r.error || 'not set'; return; }
  $('#mgr-new').value = $('#mgr-new2').value = '';
  location.reload();
});
// Settings → Visitors → Manager: never part of the config form (no names, no "unsaved")
on('.mgr-set', 'input', (e) => e.stopPropagation());
on('#mgr-change', 'click', async () => {
  const msg = $('#mgr-chg-msg'), a = $('#mgr-chg').value, b = $('#mgr-chg2').value;
  msg.className = 'small';
  if (a !== b) { msg.classList.add('bad'); msg.textContent = 'the two new passwords differ'; return; }
  const r = await mgrPost({ action: 'set', old: $('#mgr-old').value, password: a });
  $('#mgr-old').value = $('#mgr-chg').value = $('#mgr-chg2').value = '';
  if (!r.ok) { msg.classList.add('bad'); msg.textContent = r.error || 'not changed'; return; }
  msg.textContent = 'changed — other browsers sign in again';
});
on('#mgr-out', 'click', async () => { await mgrPost({ action: 'logout' }); location.reload(); });

bannerLoad();
mgrCheck();
visitorCheck().then(poll);
setInterval(poll, 2000);

// ---- Settings → Receiver → Red Pitaya: the board over SSH (/api/redpitaya, rp_manage.c) ----------
// The state comes from the skimmer (its key, the board, the job running);
// the diagram from the form as edited (the bands' IPs and inputs, the
// layout) and the IPs' state. Every action is a button — nothing on the
// board changes otherwise.
const rp = { d: null, timer: 0 };
const svgEsc = (t) => esc(String(t));
// ---- the board's diagram (Settings → Receiver and → Bands & modes) ----
// Drawn, not written: each antenna in its input's colour, each receiver (or
// SKRS slot) a cell in its band's colour with a stripe of the input it hears,
// a phased band's two cells joined by Φ, then the IPs and who takes them.
const IN_COL = ['#18b0c9', '#ffb21f'];                // IN1, IN2
const antLabel = (k) => (($(`[name="rp.in${k + 1}_name"]`) || {}).value || '').trim() || antName(k);
// Where each band on sits: P1 → two rows of receivers (IP A, IP B), SKRS →
// the 24 slots. A cell: {band, input 1|2, pair: '' | 'ab' | '12', over}.
function rxPlan(list) {
  const split = rpSplit();
  if (skrsOn()) {
    const slots = [];
    for (const b of list) {
      if (b.ip === 'ab' || b.input === 12) slots.push({ band: b.name, input: 1, pair: '12' }, { band: b.name, input: 2, pair: '12' });
      else slots.push({ band: b.name, input: b.input === 2 ? 2 : 1, pair: '' });
    }
    slots.forEach((c, i) => { c.over = i >= SLOTS; });
    return { skrs: true, slots };
  }
  const rows = { a: [], b: [] };
  for (const b of list) {
    const own = b.ip === 'b' ? 'b' : 'a';
    if (b.ip === 'ab') { rows.a.push({ band: b.name, input: 1, pair: 'ab' }); rows.b.push({ band: b.name, input: 2, pair: 'ab' }); continue; }
    if (split) { rows[own].push({ band: b.name, input: own === 'b' ? 2 : 1, pair: '' }); continue; }
    if (b.input === 12) { rows[own].push({ band: b.name, input: 1, pair: '12' }, { band: b.name, input: 2, pair: '12' }); continue; }
    rows[own].push({ band: b.name, input: b.input === 2 ? 2 : 1, pair: '' });
  }
  for (const k of ['a', 'b']) rows[k].forEach((c, i) => { c.over = i >= maxOn(k); });
  return { skrs: false, rows };
}
// an antenna: a mast with its elements, in its input's colour
const antIcon = (x, y, col, on) => `<g class="ant${on ? ' on' : ''}" style="--c:${col}"><path d="M${x} ${y + 16} L${x} ${y - 16} M${x - 10} ${y - 12} L${x} ${y - 4} L${x + 10} ${y - 12} M${x - 7} ${y - 18} L${x} ${y - 11} L${x + 7} ${y - 18}"/>` +
  `<circle cx="${x}" cy="${y + 18}" r="3"/></g>`;
function cellSvg(c, x, y, w, h) {
  if (!c) return `<rect class="cell free" x="${x}" y="${y}" width="${w}" height="${h}" rx="3"/>`;
  const col = typeof SkMap !== 'undefined' ? SkMap.bandColor(c.band) : '#8fb9ff';
  return `<g class="cell${c.over ? ' over' : ''}"><title>${svgEsc(`${c.band} · ${antIn(c.input - 1)}${c.pair ? ' · both antennas, combined (Φ)' : ''}${c.over ? ' · no receiver left' : ''}`)}</title>` +
    `<rect x="${x}" y="${y}" width="${w}" height="${h}" rx="3" style="fill:${col};stroke:${col}"/>` +
    `<rect class="stripe" x="${x}" y="${y}" width="${w}" height="5" rx="2" style="fill:${IN_COL[c.input - 1]}"/>` +
    `<text x="${x + w / 2}" y="${y + h / 2 + 7}" text-anchor="middle">${svgEsc(c.band)}</text></g>`;
}
// The inputs of an IP this decoder takes no band from — what another
// program streaming from it gets (Dan, 2026-11-28: the diagram had IP B on
// IN2): Split gives IP B IN2; else the board's input select (the agent's
// sel=, bit r = RX r on IN2); without it Pavel Demin's start.sh, which puts
// every receiver of both IPs on IN1 (sdr-receiver-hpsdr eth0|mvl0 1 1 1 1 1 1 1 1).
function otherInputs(k) {
  if (rpSplit()) return [k === 'b' ? 2 : 1];
  const sel = ((rp.d && rp.d.board && rp.d.board.sel) || '').split(',');
  const m = parseInt(sel[k === 'b' ? 1 : 0], 16) & 0xff || 0;
  return m === 0 ? [1] : m === 0xff ? [2] : [1, 2];
}
// who takes an IP: this decoder, another program, nobody
function ipWho(k, ours) {
  const st = (rp.d && rp.d.ips) || [];
  const missing = (status && status.bands || []).some((b) => b.phase && b.phase.b_missing);
  if (ours && k === 1 && missing) return ['busy', 'another program', 'holds it — phasing on IN1 alone'];
  if (ours) return ['on', 'this spotter', ''];
  if (st[k] && st[k].state === 'busy') return ['busy', 'another program', 'e.g. CW Skimmer Server'];
  return ['off', 'free', 'for another program'];
}
function boardSvg(list) {
  const plan = rxPlan(list), W = 900;
  const host = (k) => { const st = (rp.d && rp.d.ips) || []; return (st[k] && st[k].host) || (k ? ($('[name="rp.b_host"]').value.trim() || 'IP B') : (($('[name="radio.host"]').value.split(',')[0] || '').split('@')[0].trim() || 'IP A')); };
  const used = [false, false];
  let g = '', H;
  const cw = 54, ch = 34, gap = 5, gx = 150;
  if (plan.skrs) {
    const rows = 3, y0 = 40;
    for (const c of plan.slots) used[c.input - 1] = true;
    const at = (i) => [gx + (i % 8) * (cw + gap), y0 + Math.floor(i / 8) * (ch + 20)];
    g += `<text class="mut cap" x="22" y="14">antennas</text>` +
         `<text class="mut cap" x="${gx}" y="14">the board's slots — one band each, either antenna (the stripe)</text>` +
         `<text class="mut cap" x="${gx + 8 * (cw + gap) + 22}" y="14">network</text><text class="mut cap" x="${gx + 8 * (cw + gap) + 108}" y="14">streams to</text>`;
    for (let i = 0; i < SLOTS; i++) {
      const [x, y] = at(i);
      g += cellSvg(plan.slots[i], x, y, cw, ch);
      if (!plan.slots[i]) g += `<text class="mut free-t" x="${x + cw / 2}" y="${y + ch / 2 + 4}" text-anchor="middle">free</text>`;
    }
    // every slot takes either input: the antennas come to a bus along them
    g += `<path class="bus-v" d="M${gx - 10} ${y0} L${gx - 10} ${y0 + rows * (ch + 20) - 20}"/>`;
    plan.slots.forEach((c, i) => {                    // a phased band: Φ under its two slots
      if (c.pair && plan.slots[i + 1] && plan.slots[i + 1].band === c.band && c.input === 1 && i % 8 !== 7) {
        const [x, y] = at(i);
        g += `<path class="phi" d="M${x + cw / 2} ${y + ch + 2} L${x + cw / 2} ${y + ch + 6} L${x + cw + gap + cw / 2} ${y + ch + 6} L${x + cw + gap + cw / 2} ${y + ch + 2}"/>` +
             `<text class="phi" x="${x + cw + gap / 2}" y="${y + ch + 17}" text-anchor="middle">Φ</text>`;
      }
    });
    const gy = y0 + (rows * (ch + 20)) / 2 - 10, right = gx + 8 * (cw + gap);
    for (let i = 0; i < 2; i++) {                     // the antennas feed the slots' bus
      const y = y0 + ch / 2 + i * 70;
      g += antIcon(40, y, IN_COL[i], used[i]) + `<text class="ant-n" x="62" y="${y - 4}">IN${i + 1}</text>` +
           `<text class="mut ant-n" x="62" y="${y + 10}">${svgEsc((antLabel(i) || '').slice(0, 11))}</text>` +
           (used[i] ? `<path class="bus" style="stroke:${IN_COL[i]}" d="M100 ${y} L${gx - 10} ${y}"/>` : '');
    }
    const n = plan.slots.length, ours = n > 0;
    const [cls, who, sub] = ipWho(0, ours);
    g += `<path class="${cls}" d="M${right} ${gy} L ${right + 22} ${gy}"/>` +
         `<rect class="box ${cls}" x="${right + 22}" y="${gy - 24}" width="78" height="48" rx="4"/>` +
         `<text x="${right + 61}" y="${gy - 3}" text-anchor="middle">IP A</text><text class="mut" x="${right + 61}" y="${gy + 13}" text-anchor="middle">${svgEsc(host(0))}</text>` +
         `<text class="who ${cls}" x="${right + 108}" y="${gy - 3}">${who}</text><text class="mut" x="${right + 108}" y="${gy + 13}">${n} of ${SLOTS} slots</text>`;
    H = y0 + rows * (ch + 20) + 22;
    g += `<text class="mut legend" x="${gx}" y="${H - 6}">IonoSpotter's own bitstream · 24 slots, each its own antenna, frequency and rate · one stream</text>`;
  } else {
    // Read left to right (Dan, 2026-11-30: without the context the dashed
    // line into an empty row of cells meant nothing): the antennas, the
    // board's receivers on each IP — a band each, the stripe its input —, the
    // IP, who streams from it. A row this decoder takes no band from is one
    // box that says so: its receivers are another program's, on the input
    // they hear (the dashed line).
    const ys = [44, 44 + ch + 44];
    for (const k of ['a', 'b']) for (const c of plan.rows[k]) used[c.input - 1] = true;
    const x8 = (i) => gx + i * (cw + gap), right = x8(8);
    g += `<text class="mut cap" x="22" y="14">antennas</text>` +
         `<text class="mut cap" x="${gx}" y="14">the board's receivers — one band each, the stripe its antenna</text>` +
         `<text class="mut cap" x="${right + 22}" y="14">network</text><text class="mut cap" x="${right + 108}" y="14">streams to</text>`;
    const inName = (list) => list.map((i) => `IN${i}${antLabel(i - 1) && antLabel(i - 1) !== `IN${i}` ? ` (${antLabel(i - 1)})` : ''}`).join(' and ');
    ['a', 'b'].forEach((k, r) => {
      const row = plan.rows[k], n = Math.max(maxOn(k), row.length);
      if (!row.length) {                               // not ours: one box, what it is
        const busy = ipWho(r, false)[0] === 'busy', ins = otherInputs(k);
        const wBox = x8(8) - gap - gx;
        g += `<rect class="cell other" x="${gx}" y="${ys[r]}" width="${wBox}" height="${ch}" rx="3"/>` +
             `<text class="mut" x="${gx + wBox / 2}" y="${ys[r] + 14}" text-anchor="middle">${busy ? 'taken by another program' : 'not used by this spotter'} — ${maxOn(k)} receivers for another program</text>` +
             `<text class="mut" x="${gx + wBox / 2}" y="${ys[r] + 27}" text-anchor="middle">${svgEsc(`they hear ${inName(ins)}${rpSplit() ? ' (inputs split)' : rp.d && rp.d.board && rp.d.board.sel ? ' (the board\'s input select)' : ' (Pavel Demin\'s start.sh)'}`)}</text>`;
      } else {
        for (let i = 0; i < Math.min(n, 8); i++) {
          g += cellSvg(row[i], x8(i), ys[r], cw, ch);
          if (!row[i]) g += `<text class="mut free-t" x="${x8(i) + cw / 2}" y="${ys[r] + ch / 2 + 4}" text-anchor="middle">free</text>`;
        }
      }
      row.forEach((c, i) => {                          // in=12: Φ under its two receivers
        if (c.pair === '12' && c.input === 1 && row[i + 1] && row[i + 1].band === c.band && i < 7) {
          g += `<path class="phi" d="M${x8(i) + cw / 2} ${ys[r] + ch + 2} L${x8(i) + cw / 2} ${ys[r] + ch + 6} L${x8(i + 1) + cw / 2} ${ys[r] + ch + 6} L${x8(i + 1) + cw / 2} ${ys[r] + ch + 2}"/>` +
               `<text class="phi" x="${x8(i) + cw + gap / 2}" y="${ys[r] + ch + 15}" text-anchor="middle">Φ</text>`;
        }
      });
      const ours = row.length > 0, [cls, who, sub] = ipWho(r, ours), yc = ys[r] + ch / 2;
      g += `<path class="${cls}" d="M${right} ${yc} L ${right + 22} ${yc}"/>` +
           `<rect class="box ${cls}" x="${right + 22}" y="${yc - 22}" width="78" height="44" rx="4"/>` +
           `<text x="${right + 61}" y="${yc - 3}" text-anchor="middle">IP ${k.toUpperCase()}</text><text class="mut" x="${right + 61}" y="${yc + 12}" text-anchor="middle">${svgEsc(host(r))}</text>` +
           `<text class="who ${cls}" x="${right + 108}" y="${yc - 3}">${who}</text>` +
           `<text class="mut" x="${right + 108}" y="${yc + 12}">${svgEsc(sub || (ours ? `${Math.min(row.length, maxOn(k))} of ${maxOn(k)} receivers · ${ipRate(k) / 1000} kHz` : ''))}</text>`;
    });
    plan.rows.a.forEach((c, i) => {                    // ip=ab: Φ between its receiver on A and on B
      if (c.pair !== 'ab') return;
      const j = plan.rows.b.findIndex((d) => d.pair === 'ab' && d.band === c.band);
      if (j < 0 || i > 7 || j > 7) return;
      const xa = x8(i) + cw / 2, xb = x8(j) + cw / 2, y1 = ys[0] + ch, y2 = ys[1];
      g += `<path class="phi" d="M${xa} ${y1} C ${xa} ${y1 + 16}, ${xb} ${y2 - 16}, ${xb} ${y2}"/>` +
           `<text class="phi" x="${(xa + xb) / 2 + 7}" y="${(y1 + y2) / 2 + 4}">Φ</text>`;
    });
    // the antennas, a line to each row they feed: ours solid; an IP this
    // decoder leaves to another program (or free) dashed, from the input its
    // receivers take — the same IN1 as IP A on Pavel Demin's start.sh
    const other = { a: plan.rows.a.length ? [] : otherInputs('a'), b: plan.rows.b.length ? [] : otherInputs('b') };
    for (let i = 0; i < 2; i++) {
      const y = ys[i] + ch / 2, feedsOther = other.a.includes(i + 1) || other.b.includes(i + 1);
      g += antIcon(40, y, IN_COL[i], used[i] || feedsOther) + `<text class="ant-n" x="62" y="${y - 4}">IN${i + 1}</text>` +
           `<text class="mut ant-n" x="62" y="${y + 10}">${svgEsc((antLabel(i) || '').slice(0, 11))}</text>`;
      for (let r = 0; r < 2; r++) {
        const k = r ? 'b' : 'a', row = plan.rows[k], ours = row.length > 0;
        if (ours ? !row.some((c) => c.input === i + 1) : !other[k].includes(i + 1)) continue;
        const yr = ys[r] + ch / 2;
        g += `<path class="bus${ours ? '' : ' other'}" style="stroke:${IN_COL[i]}" d="M100 ${y} C 122 ${y}, 122 ${yr}, ${gx - 4} ${yr + (i ? 5 : -5)}"/>`;
      }
    }
    H = ys[1] + ch + 30;
    g += `<text class="mut legend" x="${gx}" y="${H - 6}">Pavel Demin's original bitstream · 8 receivers on each IP, each on IN1 or IN2${rpSplit() ? ` · inputs split: IN1 → IP A, IN2 → IP B` : ''}</text>`;
  }
  return `<svg class="rp-diagram board" viewBox="0 0 ${W} ${H}" role="img" aria-label="the board: antennas, receivers, IPs">${g}</svg>`;
}
function rpDiagram() {
  if (!cfg.data) return;
  const list = readBands().filter((b) => b.on);
  for (const id of ['#rp-diagram', '#bands-diagram']) {
    const el = $(id);
    if (el) el.innerHTML = rpOn() ? boardSvg(list) : '';
  }
}
function rpRender() {
  const d = rp.d;
  if (!d) return;
  const b = d.board || {};
  const sub = !d.ssh ? 'ssh is not installed on this PC (openssh-client)'
    : !d.connected ? (d.key ? 'not connected' : 'not connected yet — Connect puts IonoSpotter\'s key there')
    : `${b.hw || '?'} · Alpine ${b.alpine || '?'} · ${b.installed && b.agent ? b.agent.replace('ionospotter-rp', 'agent') : b.stock ? 'Pavel Demin\'s servers' : 'no servers running'}` +
      (b.installed && b.fpga === 'ionospotter' ? ' · IonoSpotter\'s own bitstream' : '');
  $('#rp-sub').textContent = sub;
  const busy = !!d.job;
  const stEl = $('#rp-state');
  stEl.classList.toggle('bad', !busy && !!d.error);
  // the bitstream the Stream above asks for, and what the board runs now
  const want = skrsOn() ? 'ionospotter' : 'stock', has = b.fpga === 'ionospotter' ? 'ionospotter' : 'stock';
  const bsName = (x) => (x === 'ionospotter' ? 'IonoSpotter\'s own bitstream' : 'Pavel Demin\'s original bitstream');
  const mismatch = !busy && d.connected && b.installed && want !== has;
  stEl.textContent = busy ? `${d.job}: ${d.step || '…'}` : d.error ||
    (mismatch ? `the board runs ${bsName(has)}, Stream above asks for ${bsName(want)} — Install the agent puts it there`
      : d.connected ? 'connected' : '');
  stEl.classList.toggle('warn', mismatch && !d.error);
  const may = cfg.data && cfg.data.may_change;
  // Pavel Demin's image comes with root / changeme: filled in while asked for
  // and empty, typed over when the board has another (Dan, 2026-12-04)
  const pwEl = $('#rp-pw');
  if (d.need_password && pwEl.hidden && !pwEl.value) pwEl.value = RP_PW_DEFAULT;
  pwEl.hidden = !d.need_password;
  $('#rp-connect').disabled = !may || busy || !d.ssh;
  const supported = (b.hw || '').startsWith('STEM_122-16SDR') && b.pavel && b.xdevcfg;
  $('#rp-install').disabled = !may || busy || !d.connected || !supported || !d.agent_file;
  $('#rp-install').title = !d.agent_file ? 'this build carries no Red Pitaya agent'
    : !supported && d.connected ? 'only a STEMlab 122.88-16 SDR on Pavel Demin\'s image' : 'IonoSpotter\'s agent in place of Pavel Demin\'s two servers (his start.sh kept)';
  $('#rp-install').textContent = `${b.installed ? 'Reinstall' : 'Install'} the agent + ${want === 'ionospotter' ? 'IonoSpotter\'s own bitstream' : 'Pavel Demin\'s bitstream'}`;
  if (want === 'ionospotter' && !d.bit_file) {
    $('#rp-install').disabled = true;
    $('#rp-install').title = 'this build does not carry IonoSpotter\'s own bitstream';
  }
  $('#rp-uninstall').disabled = !may || busy || !d.connected || !b.backup;
  $('.rp-take').classList.toggle('hi', /another client/.test(d.error || ''));
  // inputs for another client: on an IP this skimmer takes no band from
  const list = cfg.data ? readBands().filter((x) => x.on) : [];
  const free = ['a', 'b'].filter((ip) => !list.some((x) => (x.ip === 'b' ? 'b' : 'a') === ip));
  const ext = $('#rp-ext');
  ext.hidden = !(b.installed && d.connected && free.length);
  if (!ext.hidden) {
    const sel = (b.sel || '').split(',').map((v) => parseInt(v, 16) || 0);
    $('#rp-ext-rows').innerHTML = free.map((ip) => {
      const m = sel[ip === 'b' ? 1 : 0] || 0;
      return `<div class="rp-ext-row" data-ip="${ip}"><b>IP ${ip.toUpperCase()}</b>` +
        [...Array(8).keys()].map((r) => `<label><input type="checkbox" data-r="${r}"${m >> r & 1 ? ' checked' : ''}> RX${r + 1} IN2</label>`).join('') + '</div>';
    }).join('');
  }
  rpDiagram();
  inlineWarn();
}
async function rpRefresh() {
  clearTimeout(rp.timer);
  if (!cfg.data || !cfg.data.may_change || !rpOn()) return;
  try { rp.d = await getJSON('api/redpitaya'); rpRender(); } catch (e) { $('#rp-state').textContent = e.message; }
  // a job: follow it closely; otherwise now and then while Settings is open
  const visible = !!($('#rp-card') && $('#rp-card').offsetParent);
  if (rp.d && rp.d.job) rp.timer = setTimeout(rpRefresh, 1000);
  else if (visible) rp.timer = setTimeout(rpRefresh, 10000);
}
async function rpAction(fields) {
  try {
    await post('api/redpitaya', new URLSearchParams(fields));
  } catch (e) {
    $('#rp-state').textContent = e.message;
    $('#rp-state').classList.add('bad');
  }
  rpRefresh();
}
const RP_PW_DEFAULT = 'changeme';             /* Pavel Demin's Alpine image's root password */
on('#rp-pw', 'focus', (e) => { if (e.target.value === RP_PW_DEFAULT) e.target.select(); });
on('#rp-connect', 'click', () => {
  const host = (($('[name="radio.host"]').value.split(',')[0] || '').split('@')[0] || '').trim();
  if (!host || host === 'auto') {
    $('#rp-state').textContent = 'put the board\'s address in Hosts first (not auto)';
    $('#rp-state').classList.add('bad');
    return;
  }
  const pw = $('#rp-pw').value;
  $('#rp-pw').value = '';                               // typed once, never kept here
  rpAction({ action: 'connect', host, ...(pw ? { password: pw } : {}) });
});
on('#rp-pw', 'keydown', (e) => { if (e.key === 'Enter') { e.preventDefault(); $('#rp-connect').click(); } });
on('#rp-install', 'click', () => {
  const take = $('#rp-take').checked;
  if (!confirm(`Install IonoSpotter's agent on the Red Pitaya, on ${skrsOn() ? 'IonoSpotter\'s own bitstream' : 'Pavel Demin\'s original bitstream'}?\n\n` +
               'Pavel Demin\'s start.sh is kept (start.sh.pavel) and comes back with Uninstall. ' +
               'Both IPs\' streams stop for a moment while the agent takes over' + (take ? ' — including another client\'s.' : '.'))) return;
  // the bitstream follows Stream (Dan, 2026-11-27): SKRS needs the decoder's, Original runs on Pavel Demin's
  const fpga = skrsOn() ? 'ionospotter' : 'stock';
  rpAction({ action: 'install', ...(take ? { take_over: '1' } : {}), fpga });
});
on('#rp-uninstall', 'click', () => {
  const take = $('#rp-take').checked;
  if (!confirm('Put Pavel Demin\'s start.sh back and run it? IonoSpotter\'s agent leaves the board.')) return;
  rpAction({ action: 'uninstall', ...(take ? { take_over: '1' } : {}) });
});
on('#rp-ext-apply', 'click', () => {
  const sel = (rp.d && rp.d.board && rp.d.board.sel || '').split(',').map((v) => parseInt(v, 16) || 0);
  for (const row of document.querySelectorAll('#rp-ext-rows .rp-ext-row')) {
    let m = 0;
    for (const c of row.querySelectorAll('input[data-r]')) if (c.checked) m |= 1 << Number(c.dataset.r);
    sel[row.dataset.ip === 'b' ? 1 : 0] = m;
  }
  rpAction({ action: 'sel', sel_a: String(sel[0] || 0), sel_b: String(sel[1] || 0), persist: '1' });
});

// ---- Statistics → Red Pitaya: the board (status.redpitaya, from the skimmer's
// agent on it) and its history (rp_temp, rp_mbps_a/b; rp_peak1/2 and
// rp_clip1/2 on the skimmer's bitstream, rp_ovf the FIFO overflows). From outside the LAN
// without addresses, load and memory (status_public); no agent: no card.
function renderRp(x, g) {
  const r = status && status.redpitaya;
  const has = (a) => a && a.some((v) => v != null);
  const card = $('#card-rp');
  card.hidden = !(r && r.managed) && !has(g.rp_temp) && !has(g.rp_mbps_a) && !has(g.rp_mbps_b) && !has(g.rp_ovf);
  if (card.hidden) return;
  const css = (n) => getComputedStyle(document.documentElement).getPropertyValue(n).trim();
  const fpgaClass = (t) => (t >= 85 ? 'hot' : t >= 75 ? 'warm' : 'cool');
  $('#rp-card-sub').textContent = r ? `${r.board || ''}${r.firmware ? ` · ${r.firmware.replace('ionospotter-rp', 'agent')}` : ''}` : '';
  const tiles = [];
  const tile = (k, v, title = '') => tiles.push(`<div class="tile"${title ? ` title="${esc(title)}"` : ''}><div class="k">${esc(k)}</div><div class="v">${v}</div></div>`);
  if (r && r.fpga_c != null) tile('FPGA', `<b class="temp ${fpgaClass(r.fpga_c)}">${fmt(r.fpga_c)} °C</b>`, 'the Zynq\'s own sensor (XADC); rated to 85 °C');
  if (r && r.uptime_s != null) tile('up', `${fmt(r.uptime_s / 86400, 1)} days`);
  if (r && r.rp_load != null) tile('load', fmt(r.rp_load, 2), 'the board\'s 1-minute load average (2 cores)');
  if (r && r.bitstream === 'skrf') {
    const db = (p) => (p > 0 ? `${fmt(Math.min(0, Math.round(200 * Math.log10(p / 32768)) / 10) || 0, 1)} dBFS` : '–');
    // a tile an input (Dan, 2026-12-05: one tile for both wrapped and
    // stretched the row): its peak, and when it last clipped — the newest
    // bucket of the range with clipped windows, "N min ago"
    const ago = (series) => {
      const v = series || [];
      for (let i = v.length - 1; i >= 0; i--) {
        if (v[i] > 0) {
          const s = Math.max(0, Date.now() / 1000 - (x.t[i] + x.step));
          return s < 90 ? 'now' : s < 5400 ? `${Math.round(s / 60)} min ago` : s < 172800 ? `${Math.round(s / 3600)} h ago` : `${Math.round(s / 86400)} d ago`;
        }
      }
      return null;
    };
    for (const [k, peak, bit, series] of [[0, r.peak_in1, 1, g.rp_clip1], [1, r.peak_in2, 2, g.rp_clip2]]) {
      const when = ago(series), sticky = !!(r.clips & bit);
      const note = when ? `<small class="temp hot">clipped ${esc(when)}</small>` : sticky ? '<small class="temp hot">clipped</small>' : '';
      tile(`ADC ${antIn(k)}`, `${db(peak)}${note ? `<br>${note}` : ''}`,
        `IonoSpotter's own bitstream: the input's peak over the last 5 ms${when ? `; it last clipped ${when} (the newest bucket of the range with a clipped 5-ms window — the chart below has them)` : ''}` +
        `${sticky ? '; the board saw a full-scale sample since its last sync' : ''} (a null needs both inputs unclipped)`);
    }
    tile('bitstream', `decoder · ${r.slots || 24} slots`, 'docs/FPGA.md');
  }
  const rb = status && status.rp_bands;
  if (rb && rb.length) {
    const total = rb.reduce((a, b) => a + b.slots, 0), on = rb.reduce((a, b) => a + (b.on ? b.slots : 0), 0);
    tile('slots on', `${on} of ${total}`, 'IonoSpotter\'s own bitstream: a band IonoSpotter does not use now has its slots off on the board — no DSP, no DMA, no datagram (a thermal guard, a closed band, its schedule)');
  }
  for (const [k, ip] of ((r && r.ips) || []).entries()) {
    const name = `IP ${k ? 'B' : 'A'}`;
    const skrsHere = !k && rb && rb.length && !ip.streaming;   /* SKRS goes out from IP A */
    const what = ip.streaming
      ? `${ip.receivers} × ${fmt((ip.rate || 0) / 1000)} kHz${ip.mbps != null ? `<br><small>${fmt(ip.mbps, 1)} Mb/s</small>` : ''}`
      : skrsHere ? `${ip.mbps != null ? `${fmt(ip.mbps, 1)} <small>Mb/s</small>` : '–'}<br><small>own bitstream</small>` : '<span class="mut">idle</span>';
    tile(name, what, `${ip.host || ''}${ip.client ? ` → ${ip.client}` : ''}${ip.link_mbps ? ` · link ${ip.link_mbps} Mb/s` : ''}` +
      `${ip.overflows ? ` · FIFO overflows ${ip.overflows}` : ''}${ip.orphan_stops ? ` · orphans stopped ${ip.orphan_stops}` : ''}`);
  }
  // the FIFO overflows since the agent started, both IPs — the history below
  const ovf = ((r && r.ips) || []).reduce((a, ip) => (ip.overflows == null ? a : (a || 0) + ip.overflows), null);
  if (ovf != null) {
    tile('overflows', ovf ? `<b class="temp hot">${fmt(ovf)}</b>` : '0',
      'FIFO overflows since the agent started (both IPs): IQ the board dropped before it was sent — the chart below has them by time');
  }
  $('#rp-tiles').innerHTML = tiles.join('');
  const slotsEl = $('#rp-slots');
  slotsEl.hidden = !(rb && rb.length);
  if (rb && rb.length) {
    slotsEl.innerHTML = rb.map((b) => `<span class="rp-slot ${b.on ? 'on' : offClass(b.why)}" title="${esc(b.on ? 'on' : pausedText(b.why === 'unused' ? 'unused' : b.why))}">` +
      `${esc(b.band)}${b.slots > 1 ? ' ×2' : ''} ${b.on ? '●' : `○ ${esc(b.why === 'unused' ? '(nothing decodes it)' : pausedShort(b.why))}`}</span>`).join('');
  }
  const ramp = [[55, css('--ok')], [70, css('--ok')], [78, css('--warn')], [85, css('--bad')]];
  $('#legend-rptemp').innerHTML = '<span><i class="ramp" style="background:linear-gradient(90deg,var(--ok),var(--ok) 35%,var(--warn) 65%,var(--bad))"></i>FPGA, the hottest minute</span>';
  // its restarts (Dan, 2026-12-02): a red ↻ on the temperature's chart —
  // the uptime fell, or both IPs were silent ≥ 90 s and came back
  const boots = (g.rp_boot || []).map((v, i) => [v, i]).filter(([v]) => v > 0);
  const nBoot = boots.reduce((a2, [v]) => a2 + v, 0);
  $('#legend-rptemp').innerHTML += nBoot
    ? `<span><i class="line dash" style="border-color:var(--bad);opacity:1"></i>↻ the board restarted — ${fmt(nBoot)}× in the range</span>`
    : (g.rp_boot && g.rp_boot.some((v) => v != null) ? '<span class="mut">no restart in the range</span>' : '');
  Charts.line($('#chart-rptemp'), x, g.rp_temp || x.t.map(() => null),
    { name: 'FPGA, the hottest minute', color: css('--ok'), ramp, fmtV: (v) => `${fmt(v)} °C`,
      fmtTick: (v) => `${fmt(v)} °C`, height: 110, minSpan: 20, mark: { value: 85, label: 'rated 85 °C' },
      events: boots.map(([v, i]) => ({ i, label: `${x.label(i)} — the Red Pitaya restarted${v > 1 ? ` (${fmt(v)}×)` : ''}: ` +
        'its uptime fell, or both its IPs did not answer for 90 s or more and then came back (a boot takes ~3 min)' })) });
  const a = g.rp_mbps_a || x.t.map(() => null), b = g.rp_mbps_b || x.t.map(() => null);
  const layers = [{ name: 'IP A', color: Charts.seriesColor(0), values: a }, { name: 'IP B', color: Charts.seriesColor(1), values: b }];
  $('#legend-rpnet').innerHTML = layers.map((l) => `<span><i style="background:${l.color}"></i>${l.name}</span>`).join('') + '<span><i class="line"></i>both</span>';
  Charts.area($('#chart-rpnet'), x, layers, a.map((v, i) => (v == null && b[i] == null ? null : (v || 0) + (b[i] || 0))),
    (v) => `${fmt(v, 1)} Mb/s`, 'Mb/s from the board');
  // the ADC (the skimmer's bitstream only): each input's loudest peak
  const nul = x.t.map(() => null), p1 = g.rp_peak1 || nul, p2 = g.rp_peak2 || nul;
  $('#rp-adc').hidden = !has(p1) && !has(p2);
  if (!$('#rp-adc').hidden) {
    const c1 = Charts.seriesColor(0), c2 = Charts.seriesColor(1);
    $('#legend-rppeak').innerHTML = `<span><i style="background:${c1}"></i>${esc(antIn(0))}</span><span><i style="background:${c2}"></i>${esc(antIn(1))}</span>`;
    Charts.line($('#chart-rppeak'), x, p1, { name: `${antIn(0)}, the loudest peak`, color: c1, fmtV: (v) => `${fmt(v, 1)} dBFS`,
      fmtTick: (v) => `${fmt(v)} dB`, height: 110, minSpan: 20, mark: { value: 0, label: 'full scale (0 dBFS)' },
      more: [{ name: `${antIn(1)}, the loudest peak`, color: c2, values: p2 }] });
  }
  // clipped windows (stacked, left) and the FIFO overflows (right)
  const k1 = g.rp_clip1 || nul, k2 = g.rp_clip2 || nul, ov = g.rp_ovf || nul;
  $('#rp-ev').hidden = !has(k1) && !has(k2) && !has(ov);
  if (!$('#rp-ev').hidden) {
    const evLayers = [{ name: `${antIn(0)} clipped`, color: css('--warn'), values: k1 }, { name: `${antIn(1)} clipped`, color: css('--bad'), values: k2 }];
    $('#legend-rpev').innerHTML = evLayers.map((l) => `<span><i style="background:${l.color}"></i>${esc(l.name)}</span>`).join('') +
      `<span><i class="line" style="border-color:${css('--accent')};opacity:1"></i>FIFO overflows (right)</span>` +
      '<span><i class="line"></i>clipped, both</span>';
    Charts.area($('#chart-rpev'), x, evLayers, k1.map((v, i) => (v == null && k2[i] == null ? null : (v || 0) + (k2[i] || 0))),
      (v) => `${fmt(v)} window${v === 1 ? '' : 's'}`, 'clipped, both inputs',
      { name: 'FIFO overflows', color: css('--accent'), values: ov, fmtV: (v) => fmt(v), fmtTick: (v) => (Number.isInteger(v) ? fmt(v) : '') });
  }
  $('#rp-card-note').textContent = r && r.age_s > 60 ? `the board's last status is ${Math.round(r.age_s)} s old` : '';
}

// ---- the setup guide (Settings → Setup guide; Dan, 2026-11-27: "kolik máš
// antén, pásem, dekodérů… a provést uživatele") ----
// Plain questions → a plan (the stream, each band's receivers and input,
// the modes) shown in words and in the board's diagram → the settings' form
// filled in. Its last step saves by the form's own way (Save and start: the
// checks, the summary of what changes, the restart), or only fills the tabs
// in to be looked over (review first). The call and the locator come first
// (Dan, 2026-12-05): they are what every newcomer has ready.
const WZ_STEPS = ['station', 'radio', 'ant', 'share', 'stream', 'bands', 'modes', 'plan'];
// SKRS, each band as wide as its CW and digital part (docs/FPGA.md "Why"): its rate
const WZ_FIT = { '160m': 48000, '80m': 192000, '60m': 48000, '40m': 96000, '30m': 96000, '20m': 192000, '17m': 48000, '15m': 192000,
  '12m': 48000, '10m': 384000, '6m': 384000 };
const WZ_BANDS = SEG_BANDS.map((b) => b[0]);
const WZ_CPU = { cw: 0.13, rtty: 0.075, ft8: 0.12, ft4: 0.08, js8: 0.03, wspr: 0.02, jtty: 0.03 };   // cores a band at 96 kHz, rough
let wzAt = 0, wzAuto = false;
const wzVal = (name) => (document.querySelector(`input[name="${name}"]:checked`) || {}).value;
function wzState() {
  return {
    src: wzVal('wz-src'), host: $('#wz-host').value.trim() || 'auto', ant: Number(wzVal('wz-ant')),
    phase: wzVal('wz-ph') === '1', share: wzVal('wz-share') === '1',
    bands: [...document.querySelectorAll('#wz-bands input:checked')].map((c) => c.value),
    rate: Number(wzVal('wz-rate')), eng: wzVal('wz-eng'),
    // the receiver (Dan, 2026-11-30: the guide chose it by itself): SKRS only
    // with the board this skimmer's alone
    stream: wzVal('wz-share') === '1' ? 'p1' : wzVal('wz-stream') || 'p1', skw: wzVal('wz-skw') || 'fit',
    modes: Object.fromEntries(MX_MODES.map(([k]) => [k, !!(document.querySelector(`#wz-modes input[value="${k}"]`) || {}).checked])),
    n1: $('#wz-n1').value.trim(), n2: $('#wz-n2').value.trim(),
    call: $('#wz-call').value.trim().toUpperCase(), loc: $('#wz-loc').value.trim().toUpperCase(),
  };
}
function wzPlan(st) {
  const rp = st.src === 'hpsdr-p1', per = rp && st.ant === 2 && st.phase ? 2 : 1, n = st.bands.length;
  const ipCap = st.rate === 384000 ? 4 : 8, p1Cap = (st.share ? 1 : 2) * ipCap, need = n * per;
  const stream = rp ? st.stream : 'p1';
  const fits = !rp || need <= (stream === 'skrs' ? SLOTS : p1Cap);
  // a band's own rate (SKRS fitted) and its centre: the segment from the band's low edge
  const rateOf = (name) => (rp && stream === 'skrs' && st.skw === 'fit' && WZ_FIT[name]) || st.rate;
  const bands = [];
  let a = 0;
  for (const name of st.bands) {
    let ip = 'a', input = 1;
    if (rp && stream === 'skrs') input = per === 2 ? 12 : 1;
    else if (rp && per === 2) {
      if (st.share) input = 12;                       // both antennas on IP A, IP B left to the other program
      else ip = 'ab';                                 // one receiver on each IP
    } else if (rp && !st.share && a >= ipCap) ip = 'b';
    if (rp) a += per === 2 && st.share ? 2 : 1;
    const r = rateOf(name), seg = SEG_BANDS.find((b) => b[0] === name);
    bands.push({ name, ip, input, rate: r !== st.rate ? r : 0, hz: seg && r !== st.rate ? Math.round(seg[1] + (r * 91) / 96 / 2) : 0 });
  }
  const cpu = st.bands.reduce((sum, name) => sum + Object.entries(WZ_CPU).reduce((t, [k, c]) => t + (st.modes[k]
    ? c * (k === 'cw' && st.eng === 'v4' ? 3 : 1) * (k === 'cw' || k === 'rtty' ? (rateOf(name) / 96000) * (per === 2 ? 1.3 : 1) : 1) : 0), 0), 0);
  return { stream, bands, fits, need, cap: stream === 'skrs' ? SLOTS : p1Cap, per, cpu, p1Cap };
}
function wzShow() {
  const st = wzState(), step = WZ_STEPS[wzAt];
  for (const s of document.querySelectorAll('.wz-step')) s.hidden = s.dataset.step !== step;
  $('#wz-step-n').textContent = `${wzAt + 1} of ${WZ_STEPS.length}`;
  $('#wz-back').disabled = wzAt === 0;
  $('#wz-next').textContent = step === 'plan' ? 'Save and start' : 'Next';
  $('#wz-next').disabled = false;
  $('#wz-next').title = '';
  $('#wz-review').hidden = step !== 'plan';
  $('#wz-host-l').hidden = st.src !== 'hpsdr-p1';
  $('#wz-find-b').hidden = st.src !== 'hpsdr-p1';
  $('#wz-n2-l').hidden = st.ant !== 2;
  $('#wz-phase-q').hidden = st.ant !== 2;
  const plan = wzPlan(st);
  // the receiver: SKRS only with the board this skimmer's alone
  const skIn = document.querySelector('input[name="wz-stream"][value="skrs"]');
  skIn.disabled = st.share;
  $('#wz-skrs-l').classList.toggle('dis', st.share);
  if (st.share && skIn.checked) document.querySelector('input[name="wz-stream"][value="p1"]').checked = true;
  if (step === 'stream') {
    const p1need = st.bands.length * plan.per;
    // which one the guide recommends: the original while the bands fit it (nothing to install), else IonoSpotter's own
    const recSkrs = !st.share && p1need > plan.p1Cap;
    $('#wz-rec-p1').hidden = recSkrs;
    $('#wz-rec-skrs').hidden = !recSkrs;
    $('#wz-stream-note').innerHTML = st.share ? 'The board is shared (the step before): Pavel Demin\'s receiver keeps its second IP for the other program.'
      : p1need > plan.p1Cap ? `<span class="warn">${p1need} receivers for the bands chosen now — more than Pavel Demin's ${plan.p1Cap}: IonoSpotter's own bitstream takes up to ${SLOTS}.</span>` : '';
  }
  $('#wz-skw-q').hidden = st.stream !== 'skrs' || st.src !== 'hpsdr-p1';
  $('#wz-rate-q').hidden = st.stream === 'skrs' && st.src === 'hpsdr-p1' && st.skw === 'fit';
  if (step === 'bands') {
    $('#wz-cap').innerHTML = st.src !== 'hpsdr-p1' ? '' : plan.fits
      ? `${plan.need} of ${plan.cap} ${plan.stream === 'skrs' ? 'slots of IonoSpotter\'s own bitstream' : `receivers${st.share ? ' of the first IP' : ''}`}` +
        `${plan.per === 2 ? ' — a band on both antennas takes two' : ''}`
      : `<span class="bad">${plan.need} receivers needed, ${st.share ? `8 left beside the other program${plan.per === 2 ? ' (4 bands on both antennas)' : ''}`
        : plan.stream === 'skrs' ? `${SLOTS} at most` : `Pavel Demin's receiver has ${plan.p1Cap} — take some bands off, or go back and choose IonoSpotter's own bitstream (${SLOTS})`}</span>`;
  }
  if (step === 'modes') $('#wz-cpu').textContent = `≈ ${plan.cpu.toFixed(1)} CPU cores for ${st.bands.length} band${st.bands.length === 1 ? '' : 's'} (a rough figure; Statistics shows the real one)`;
  if (step === 'plan') {
    const rp = st.src === 'hpsdr-p1', li = [];
    if (!rp) li.push(st.src === 'hub' ? 'The bands come from the hub — it decides them; this PC decodes.' : 'A test without a radio: a synthetic CW and RTTY signal.');
    if (rp) {
      li.push(`The Red Pitaya at <b>${esc(st.host)}</b>, with <b>${plan.stream === 'skrs' ? 'IonoSpotter\'s own bitstream (24 slots)' : 'Pavel Demin\'s original receiver (Protocol 1)'}</b>` +
        `${wzFpga(plan).need ? ' — <b>the guide installs it on the board</b> (below)' : plan.stream === 'skrs' ? ' — already on the board' : ' — nothing to install'}.`);
      li.push(st.ant === 2 ? (st.phase ? `Both antennas on every band, combined (phasing) — ${st.share ? 'both on the board\'s first IP, two of its receivers per band; the second IP stays for the other program' : plan.stream === 'skrs' ? 'two slots per band' : 'one receiver on each IP per band'}.`
        : 'Two antennas, each band on IN1 for now — choose a band\'s antenna in Bands & modes → antenna.') : 'One antenna, on IN1.');
    }
    const own = plan.bands.filter((b) => b.rate);
    li.push(`${st.bands.length} band${st.bands.length === 1 ? '' : 's'}: <b>${st.bands.map(esc).join(', ') || 'none'}</b>, ` +
      (own.length ? `each its own width: ${plan.bands.map((b) => `${esc(b.name)} ${(b.rate || st.rate) / 1000} k`).join(', ')}.` : `${st.rate / 1000} kHz each.`));
    li.push(`Decoded: <b>${MX_MODES.filter(([k]) => st.modes[k]).map(([, l]) => l).join(', ') || 'nothing'}</b>${st.modes.cw ? `, CW with ${st.eng === 'v4' ? 'v4.1 DeepCW' : 'v3.1'}` : ''} — about ${plan.cpu.toFixed(1)} CPU cores. Per band and with schedules: Bands & modes → Modes and schedules.`);
    li.push(st.call ? `Spots under <b>${esc(st.call)}</b>${st.loc ? ` from ${esc(st.loc)}` : ''}.` : '<span class="bad">No call yet — the spots need one.</span>');
    if (rp && !plan.fits) li.push('<span class="bad">Too many bands for the receivers — go back and take some off.</span>');
    $('#wz-plan').innerHTML = `<ul>${li.map((x) => `<li>${x}</li>`).join('')}</ul>`;
    $('#wz-diagram').innerHTML = rp ? wzDiagram(st, plan) : '';
    const fp = rp ? wzFpga(plan) : { need: false };
    $('#wz-fpga').hidden = !fp.need;
    if (fp.need) {
      $('#wz-fpga-what').innerHTML = fp.known
        ? `The board runs <b>${WZ_BS[fp.has]}</b>; this plan needs <b>${WZ_BS[fp.want]}</b>.`
        : `This plan needs <b>${WZ_BS[fp.want]}</b> on the board (not there, or the board not reached yet).`;
      $('#wz-fpga-pw-l').hidden = !!(rpG.d && rpG.d.connected);
    }
    // Save and start needs a plan that can run: a call, and bands that fit the board (the red lines above say so);
    // "review first" stays, as before
    const why = !st.call ? 'the spots need a call — the first step' : rp && !plan.fits ? 'too many bands for the receivers — go back and take some off' : '';
    $('#wz-next').disabled = !!why;
    $('#wz-next').title = why;
  }
}
// the bitstream the plan needs vs what the board runs (Dan, 2026-12-04: a
// bitstream other than the installed one is installed by the guide itself)
const WZ_BS = { ionospotter: 'IonoSpotter\'s own bitstream', stock: 'Pavel Demin\'s original bitstream' };
const rpG = rp;                                      // the module's rp (a block below shadows the name)
function wzFpga(plan) {
  const d = rpG.d, b = (d && d.board) || {}, known = !!(d && d.connected);
  const want = plan.stream === 'skrs' ? 'ionospotter' : 'stock';
  const has = b.installed && b.fpga === 'ionospotter' ? 'ionospotter' : 'stock';
  // Pavel Demin's receiver: nothing to do unless the board runs ours; SKRS: unless it is there
  const need = want === 'ionospotter' ? !(known && has === 'ionospotter') : known && has === 'ionospotter';
  return { want, has, known, need };
}
const rpIdle = async () => {                          // the board's job (connect, install) done
  for (let i = 0; i < 600; i++) {
    rpG.d = await getJSON('api/redpitaya');
    if (!rpG.d.job) return rpG.d;
    rpRender();
    await new Promise((r) => setTimeout(r, 1000));
  }
  throw new Error('the Red Pitaya does not answer');
};
// connect (the root password once, never kept) if needed, then install the
// agent with the bitstream the plan needs and wait for it; Settings →
// Receiver shows its steps. → true when the board has it
async function wzInstallFpga(host, pw, fpga) {
  const say = (t, bad) => { $('#rp-state').textContent = t; $('#rp-state').classList.toggle('bad', !!bad); };
  try {
    let d = await rpIdle();
    if (!d.connected) {
      if (!host || host === 'auto') host = d.host || '';
      if (!host) { say('the guide: put the board\'s address in Hosts, then Install the agent', true); return false; }
      await post('api/redpitaya', new URLSearchParams({ action: 'connect', host, ...(pw ? { password: pw } : {}) }));
      d = await rpIdle();
      if (!d.connected) { rpRender(); return false; }
    }
    await post('api/redpitaya', new URLSearchParams({ action: 'install', fpga }));
    d = await rpIdle();                              // a minute or so: the card shows each step
    rpRender();
    if (d.error) return false;
  } catch (e) { say(e.message, true); return false; }
  rpRefresh();
  return true;
}
// the plan's diagram: the board drawn as it would be (the form's own fields
// stand in for a moment, then go back)
function wzDiagram(st, plan) {
  const keep = { stream: $('[name="rp.stream"]').value, mode: $('[name="rp.mode"]').value, type: $('[name="radio.type"]').value, rate: $('[name="radio.rate"]').value };
  $('[name="rp.stream"]').value = plan.stream; $('[name="rp.mode"]').value = 'p1'; $('[name="radio.type"]').value = 'hpsdr-p1';
  $('[name="radio.rate"]').value = String(st.rate);
  const svg = boardSvg(plan.bands.map((b) => ({ ...b, on: true })));
  $('[name="rp.stream"]').value = keep.stream; $('[name="rp.mode"]').value = keep.mode; $('[name="radio.type"]').value = keep.type;
  $('[name="radio.rate"]').value = keep.rate;
  return svg;
}
function wzOpen() {
  if (!cfg.data) return;
  rpRefresh();                                       // what the board runs, for the plan
  const f = (n) => ($(`[name="${n}"]`) || {}).value || '';
  const on = readBands().filter((b) => b.on);
  const src = f('radio.type') || 'hpsdr-p1';
  for (const r of document.querySelectorAll('input[name="wz-src"]')) r.checked = r.value === src;
  $('#wz-host').value = (f('radio.host').split(',')[0] || '').split('@')[0].trim();
  const two = on.some((b) => b.ip === 'ab' || b.input === 12 || b.input === 2) || !!f('rp.in2_name');
  for (const r of document.querySelectorAll('input[name="wz-ant"]')) r.checked = r.value === (two ? '2' : '1');
  const ph = on.some((b) => b.ip === 'ab' || b.input === 12);
  for (const r of document.querySelectorAll('input[name="wz-ph"]')) r.checked = r.value === (ph || !two ? '1' : '0');
  $('#wz-n1').value = f('rp.in1_name');
  $('#wz-n2').value = f('rp.in2_name');
  const busyB = rp.d && rp.d.ips && rp.d.ips[1] && rp.d.ips[1].state === 'busy' && !on.some((b) => b.ip === 'b' || b.ip === 'ab');
  for (const r of document.querySelectorAll('input[name="wz-share"]')) r.checked = r.value === (busyB ? '1' : '0');
  for (const r of document.querySelectorAll('input[name="wz-stream"]')) r.checked = r.value === (f('rp.stream') === 'skrs' ? 'skrs' : 'p1');
  for (const r of document.querySelectorAll('input[name="wz-skw"]')) r.checked = r.value === (f('rp.stream') !== 'skrs' || on.some((b) => b.rate) ? 'fit' : 'one');
  const names = new Set(on.map((b) => b.name.replace(/-\d+$/, '')));
  $('#wz-bands').innerHTML = WZ_BANDS.map((n) => `<label><input type="checkbox" value="${n}"${names.size ? (names.has(n) ? ' checked' : '') : n !== '6m' && n !== '60m' ? ' checked' : ''}> ${n}</label>`).join('');
  for (const r of document.querySelectorAll('input[name="wz-rate"]')) r.checked = r.value === String(Number(f('radio.rate')) === 192000 ? 192000 : 96000);
  const any = (k) => !on.length || on.some((b) => b[k]);
  const tips = { cw: 'Morse', rtty: '45.45 Bd', ft8: '15 s cycles', ft4: '7.5 s cycles', js8: 'all 4 speeds', wspr: 'beacons, 2 min', jtty: 'WSJT-X 3.3 keyboard' };
  $('#wz-modes').innerHTML = MX_MODES.map(([k, l]) => `<label><input type="checkbox" value="${k}"${any(k) ? ' checked' : ''}> ${l}<small>${tips[k]}</small></label>`).join('');
  for (const r of document.querySelectorAll('input[name="wz-eng"]')) r.checked = r.value === (!f('feed.call') || f('decode.engine') === 'v4' ? 'v4' : 'v3');   /* a new spotter: DeepCW (Dan, 2026-12-04) */
  $('#wz-call').value = f('feed.call');
  $('#wz-loc').value = f('station.locator');
  wzAt = 0;
  wzShow();
  $('#wizard').showModal();
}
function wzApply() {
  const st = wzState(), plan = wzPlan(st);
  const set = (n, v) => { const e = $(`[name="${n}"]`); if (e) { e.value = v; } };
  set('radio.type', st.src);
  if (st.src === 'hpsdr-p1') {
    const cur = $('[name="radio.host"]').value, ppm = /@([+-]?[\d.]+)/.exec(cur);
    set('radio.host', st.host === 'auto' ? 'auto' : `${st.host}${ppm && cur.startsWith(st.host) ? `@${ppm[1]}` : ''}`);
    set('rp.stream', plan.stream);
    set('rp.mode', 'p1');
    set('rp.b_rate', '');
  } else if (st.src === 'hub') set('radio.host', st.host === 'auto' ? 'auto' : st.host);
  set('radio.rate', String(st.rate));
  set('rp.in1_name', st.n1);
  set('rp.in2_name', st.ant === 2 ? st.n2 : '');
  if (st.modes.cw) set('decode.engine', st.eng);
  set('feed.call', st.call);
  set('station.locator', st.loc);
  rpLayout();
  const want = new Map(plan.bands.map((b) => [b.name, b]));
  const list = readBands().map((b) => {
    const w = want.get(b.name);
    if (!w) return { ...b, on: false };
    return { ...b, on: true, ip: w.ip, input: w.input, rate: w.rate, khz: w.hz ? fmtKhz(w.hz / 1000, null, ' ') : '',
             ...Object.fromEntries(MX_MODES.map(([k]) => [k, st.modes[k]])), engine: '' };
  });
  for (const [name, w] of want) {                    // a band not in the list yet (another rate's segments)
    if (!list.some((b) => b.name === name)) list.push({ seg: false, def: 0, name, khz: w.hz ? fmtKhz(w.hz / 1000, null, ' ') : '', ...defModes(), ...Object.fromEntries(MX_MODES.map(([k]) => [k, st.modes[k]])), on: true, ip: w.ip, input: w.input, rate: w.rate, worker: '' });
  }
  drawBands(withSegments(list, st.rate));
  setDirty(true);
  for (const p of ['station', 'receiver', 'bands', 'decoders']) {
    const b = document.querySelector(`#set-tabs button[data-pane="${p}"]`);
    if (b) b.classList.add('chg');
  }
  const fp = st.src === 'hpsdr-p1' ? wzFpga(plan) : { need: false };
  const doFpga = fp.need && $('#wz-fpga-do').checked;
  const pw = $('#wz-fpga-pw').value;
  $('#wz-fpga-pw').value = RP_PW_DEFAULT;               // typed once, never kept here
  $('#wizard').close();
  return doFpga ? { host: st.host, pw, fpga: fp.want } : null;   // what is left to do on the board
}
// The guide's end. The form is filled in either way; then the bitstream the
// plan needs goes on the board (when asked), and with "Save and start" the
// form saves by its own way — its checks, the summary of what changes, the
// restart. A board that did not take the bitstream: nothing is saved, the
// form stays filled in.
async function wzFinish(save) {
  const inst = wzApply(), msg = $('#set-msg');
  if (inst) {
    showPane('receiver');
    if (save) msg.textContent = 'the guide: installing on the Red Pitaya (Receiver) — then it saves';
    const ok = await wzInstallFpga(inst.host, inst.pw, inst.fpga);
    if (!save) return;
    if (!ok) { msg.textContent = 'the guide: not saved — the Red Pitaya did not take the bitstream (Receiver says why); then Save and restart'; return; }
    msg.textContent = '';
  }
  showPane('bands');
  if (!save) return;
  const f = $('#settings');
  if (f.requestSubmit) f.requestSubmit(); else $('#set-save').click();
}
on('#wz-review', 'click', () => wzFinish(false));
on('#wz-open', 'click', wzOpen);
on('#wz-close', 'click', () => $('#wizard').close());
on('#wz-back', 'click', () => { if (wzAt > 0) { wzAt--; if (WZ_STEPS[wzAt] === 'stream' && wzVal('wz-src') !== 'hpsdr-p1') wzAt--; if (WZ_STEPS[wzAt] === 'share' && wzVal('wz-src') !== 'hpsdr-p1') wzAt--; if (WZ_STEPS[wzAt] === 'ant' && wzVal('wz-src') === 'hub') wzAt--; wzShow(); } });
on('#wz-next', 'click', () => {
  if (WZ_STEPS[wzAt] === 'plan') { wzFinish(true); return; }
  wzAt++;
  const src = wzVal('wz-src');                       // a worker has no antennas nor a board of its own
  if (WZ_STEPS[wzAt] === 'ant' && src === 'hub') wzAt++;
  if (WZ_STEPS[wzAt] === 'share' && src !== 'hpsdr-p1') wzAt++;
  if (WZ_STEPS[wzAt] === 'stream' && src !== 'hpsdr-p1') wzAt++;
  wzShow();
});
on('#wizard', 'change', wzShow);
on('#wizard', 'input', (e) => { if (e.target.classList && e.target.classList.contains('upper')) e.target.value = e.target.value.toUpperCase(); });

// ---- the clock's ppm measured against the RBN (Receiver → Clock ppm) ----
let ppmTimer = 0;
const ppmNow = () => {                               // the ppm in force for the first radio
  const h = ($('[name="radio.host"]').value.split(',')[0] || '').trim(), at = /@([+-]?[\d.]+)/.exec(h);
  return at ? Number(at[1]) : Number(($('[name="radio.clock_ppm"]').value || '0').replace(',', '.')) || 0;
};
function ppmShow(d) {
  clearTimeout(ppmTimer);
  const st = $('#ppm-state');
  if (!d || !st) return;
  const left = Math.max(0, d.ends - Date.now() / 1000);
  $('#ppm-stop').hidden = !d.running;
  $('#ppm-start').disabled = d.running || !(cfg.data && cfg.data.may_change);
  const has = d.suggested_ppm != null;
  st.className = d.error ? 'bad' : 'mut';
  st.textContent = d.error ? d.error
    : !d.started ? ''
    : `${d.running ? `${Math.ceil(left / 60)} min left · ` : 'done · '}${d.rbn_spots} RBN spots, ${d.own_spots} of ours, ${d.pairs} pairs` +
      (has ? ` · this spotter ${d.offset_ppm >= 0 ? '+' : ''}${d.offset_ppm.toFixed(2)} ± ${d.error_ppm.toFixed(2)} ppm off the RBN (now ${d.ppm_now.toFixed(2)})`
        : d.pairs < 20 ? ' — 20 pairs at least for a figure' : '');
  const use = $('#ppm-use');
  use.hidden = !has || d.running || Math.abs(d.offset_ppm) < 0.1;
  if (has) use.textContent = `Use ${d.suggested_ppm.toFixed(2)} ppm`, use.dataset.v = d.suggested_ppm.toFixed(2);
  if (d.running) ppmTimer = setTimeout(async () => { try { ppmShow(await getJSON('api/ppm')); } catch (e) { /* next time */ } }, 5000);
}
on('#ppm-start', 'click', async () => {
  try { ppmShow(await post('api/ppm', new URLSearchParams({ action: 'start', minutes: $('#ppm-min').value }))); }
  catch (e) { $('#ppm-state').textContent = e.message; $('#ppm-state').className = 'bad'; }
});
on('#ppm-stop', 'click', async () => { try { ppmShow(await post('api/ppm', new URLSearchParams({ action: 'stop' }))); } catch (e) { /* shown next poll */ } });
on('#ppm-use', 'click', () => {
  const v = $('#ppm-use').dataset.v, hosts = $('[name="radio.host"]');
  const parts = hosts.value.split(',');
  if (/@/.test(parts[0])) {                          // the radio's own @ppm wins over clock_ppm: set that one
    parts[0] = parts[0].replace(/@[+-]?[\d.]+/, `@${v}`);
    hosts.value = parts.join(',');
    hosts.dispatchEvent(new Event('input', { bubbles: true }));
  } else {
    const f = $('[name="radio.clock_ppm"]');
    f.value = v;
    f.dispatchEvent(new Event('input', { bubbles: true }));
  }
  $('#ppm-state').textContent = `${v} ppm put in — Save and restart to use it`;
});
async function ppmRefresh() {
  if (!cfg.data || !cfg.data.may_change || !$('#ppm-start')) return;
  try { ppmShow(await getJSON('api/ppm')); } catch (e) { /* an older IonoSpotter */ }
}

// ---- basic / advanced settings (Settings: "advanced settings") ----
// The expert settings (class adv) stay hidden until asked for; hidden, they
// keep their values and still go into the file. The choice is this
// browser's. A tab left with nothing on it hides too.
function advApply() {
  let on = false;
  try { on = localStorage.getItem('skadv') === '1'; } catch (e) { /* private window */ }
  const box = $('#adv-on');
  if (box) box.checked = on;
  const f = $('#settings');
  if (!f) return;
  f.classList.toggle('adv-on', on);
  for (const b of document.querySelectorAll('#set-tabs button[data-pane]')) {
    const pane = document.querySelector(`.set-pane[data-pane="${b.dataset.pane}"]`);
    if (!pane || b.classList.contains('rp-only')) continue;
    const parts = [...pane.querySelectorAll('fieldset, details')];
    b.hidden = !on && parts.length > 0 && parts.every((x) => x.classList.contains('adv') || x.closest('.adv'));
  }
}
on('#adv-on', 'change', () => {
  try { localStorage.setItem('skadv', $('#adv-on').checked ? '1' : '0'); } catch (e) { /* private window */ }
  advApply();
  showPane(setPane);                                 // the open tab may have gone: the first one left
});
advApply();

// ---- Settings → Receiver → Find Red Pitayas ----
on('#radio-find', 'click', async () => {
  const msg = $('#radio-find-msg'), list = $('#radio-list');
  msg.textContent = 'looking…';
  list.innerHTML = '';
  try {
    const d = await getJSON('api/radios');
    const here = ($('[name="radio.host"]').value.split(',')[0] || '').split('@')[0].trim();
    msg.textContent = d.radios.length ? `${d.radios.length} found — a click puts it in Hosts`
      : 'none answered — is it on, on this network? One on another subnet: type its address';
    list.innerHTML = d.radios.map((r) => `<button type="button" class="radio-row" data-host="${esc(r.host)}"${r.agent && r.inst === 1 ? ' title="the board\'s second IP — Hosts takes the first"' : ''}>` +
      `<b>${esc(r.host)}</b> <span class="mut">${esc(r.name)} · ${r.nrx} RX${r.agent ? ` · agent ${esc(r.agent_version)}${r.inst === 1 ? ' · second IP' : ''}${r.slots ? ' · IonoSpotter\'s own bitstream' : ''}` : ''}</span> ` +
      `<span class="${r.busy ? 'warn' : 'ok'}">${r.busy ? (r.host === here ? 'streaming (this spotter, or another program)' : 'busy — another program streams from it') : 'free'}</span></button>`).join('');
  } catch (e) { msg.textContent = e.message; }
});
on('#radio-list', 'click', (e) => {
  const b = e.target.closest('.radio-row');
  if (!b) return;
  const h = $('[name="radio.host"]'), cur = h.value.split(',')[0] || '', ppm = /@[+-]?[\d.]+/.exec(cur);
  h.value = `${b.dataset.host}${ppm && cur.startsWith(b.dataset.host) ? ppm[0] : ''}`;
  h.dispatchEvent(new Event('input', { bubbles: true }));
  $('#radio-find-msg').textContent = `${b.dataset.host} put in Hosts — Save and restart to use it`;
});

// ---- warnings where the field is (Dan, 2026-11-27: G) ----
// A setting that needs another one says so beside itself, at once — not
// only when Save is refused.
// ---- Settings → Spots out: where each mode goes (Dan, 2026-11-28) -----------------------
// A column a destination ([feed] telnet, rbn, pskreporter, wsprnet, archive:
// the modes it gets, "none" = nothing), a row a mode; a cell a destination
// cannot take is "—". /api/config gives what the file asks for (the keys of
// before taken over) and what each can take; every mode everywhere by default.
const ROUTE_TO = [['telnet', 'Telnet feed'], ['rbn', 'RBN Aggregator'], ['pskreporter', 'PSK Reporter'],
  ['wsprnet', 'WSPRnet'], ['archive', 'Spot archive']];
const ROUTE_MODES = [['CW', 'cw'], ['RTTY', 'rtty'], ['FT8', 'ft8'], ['FT4', 'ft4'], ['JS8', 'js8'], ['WSPR', 'wspr'], ['JTTY', 'jtty']];
const routeSet = (t) => new Set((($(`[name="feed.${t}"]`) || {}).value || '').split(',')
  .map((x) => x.trim().toUpperCase()).filter((x) => x && x !== 'NONE'));
const routeCan = (t) => new Set(((cfg.data && cfg.data.routes && cfg.data.routes[t] && cfg.data.routes[t].can) || '').split(',').filter(Boolean));
// a destination's state under its name: off, or what it still needs
function routeState(t) {
  const val = (n) => (($(`[name="${n}"]`) || {}).value || '').trim();
  const chk = (n) => !!($(`[name="${n}"]`) || {}).checked;
  const call = val('feed.call'), loc = val('station.locator');
  if (t === 'telnet') return val('feed.port') === '0' ? ['off', 'off (Port 0)'] : !call ? ['warn', 'needs Call'] : null;
  if (t === 'rbn') return !chk('rbn.enabled') ? ['off', 'off — Reverse Beacon Network below'] : !call ? ['warn', 'needs Call'] : null;
  if (t === 'archive') return !val('archive.dir') ? ['off', 'off — no Directory (advanced settings)'] : null;
  return !call || !loc ? ['warn', `needs ${[!call ? 'Call' : '', !loc ? 'Locator' : ''].filter(Boolean).join(' and ')}`] : null;
}
function drawRoutes() {
  const el = $('#routes');
  if (!el || !cfg.data) return;
  const head = ROUTE_TO.map(([t, name]) => {
    const st = routeState(t);
    return `<th><button type="button" data-route-col="${t}" title="${name}: tick or clear every mode it takes">${name}</button>` +
      `${st ? `<small class="${st[0] === 'warn' ? 'warn' : ''}">${esc(st[1])}</small>` : ''}</th>`;
  }).join('');
  const rows = ROUTE_MODES.map(([m, cls]) => `<tr><td class="m"><i class="m-${cls}"></i>${m}</td>${ROUTE_TO.map(([t, name]) => {
    if (!routeCan(t).has(m)) return `<td class="no" title="${m} does not go to ${name}">—</td>`;
    const st = routeState(t), on = routeSet(t).has(m);
    return `<td${st && st[0] === 'off' ? ' class="off"' : ''}><input type="checkbox" data-route="${t}" data-rmode="${m}"${on ? ' checked' : ''} ` +
      `aria-label="${m} to ${name}" title="${m} to ${name}"></td>`;
  }).join('')}</tr>`).join('');
  el.innerHTML = `<thead><tr><th></th>${head}</tr></thead><tbody>${rows}</tbody>`;
}
function routeWrite(t) {
  const on = [...document.querySelectorAll(`#routes input[data-route="${t}"]`)].filter((x) => x.checked).map((x) => x.dataset.rmode);
  $(`[name="feed.${t}"]`).value = on.length ? on.join(',') : 'none';
}
on('#routes', 'change', (e) => {
  const x = e.target.closest('input[data-route]');
  if (x) routeWrite(x.dataset.route);
});
on('#routes', 'click', (e) => {                       // a destination's name: its whole column
  const b = e.target.closest('button[data-route-col]');
  if (!b) return;
  const t = b.dataset.routeCol, boxes = [...document.querySelectorAll(`#routes input[data-route="${t}"]`)];
  const all = boxes.every((x) => x.checked);
  for (const x of boxes) x.checked = !all;
  routeWrite(t);
  setDirty(true);
  paneChanged({ target: b });
  inlineWarn();
});
// the states under the names follow the fields they read
on('#settings', 'input', (e) => { if (/^(feed\.(call|port)|station\.locator|archive\.dir)$/.test(e.target.name || '')) drawRoutes(); });
on('#settings', 'change', (e) => { if (e.target.name === 'rbn.enabled') drawRoutes(); });
// ---- Settings → System → CPU (Dan, 2026-11-28): what the CPU runs at now,
// whether the skimmer may set it, and if not the one-time root command ----
function cpuShow(c) {
  const el = $('#cpu-state');
  if (!el) return;
  cfg.cpu = c || null;
  if (!c || (!c.driver && c.turbo == null)) { el.innerHTML = 'this machine shows no CPU frequency switches (no cpufreq)'; return; }
  $('#cpu-range').textContent = `MHz, ${fmt(c.hw_min_mhz)}–${fmt(c.hw_max_mhz)} on this CPU now (with the turbo as it is); 0 = the CPU's own top; empty = left as it is`;
  el.innerHTML = `now: <b>${esc(c.driver || 'cpufreq')}</b> · turbo <b>${c.turbo == null ? 'no switch' : c.turbo ? 'on' : 'off'}</b>` +
    ` · top <b>${fmt(c.max_mhz)} MHz</b>${c.policies > 1 ? ` · ${c.policies} policies` : ''}` +
    (c.writable ? ' · <span class="ok">IonoSpotter may set them</span>'
      : `<br><span class="warn">IonoSpotter may not set them yet.</span> Once, in a terminal on this machine (sudo asks for your password):` +
        `<code id="cpu-cmd">${esc(c.grant || '')}</code><button type="button" id="cpu-copy">copy</button>`);
}
on('#cpu-state', 'click', (e) => {
  if (!e.target.closest('#cpu-copy')) return;
  const t = ($('#cpu-cmd') || {}).textContent || '';
  (navigator.clipboard ? navigator.clipboard.writeText(t) : Promise.reject()).then(
    () => { e.target.textContent = 'copied'; }, () => { e.target.textContent = 'select it and copy'; });
});
function warnAt(el, id, text) {
  if (!el) return;
  let w = document.getElementById(id);
  if (!text) { if (w) w.remove(); return; }
  if (!w) { w = document.createElement('small'); w.id = id; w.className = 'warn inline-w'; el.after(w); }
  w.textContent = text;
}
function inlineWarn() {
  if (!cfg.data) return;
  const val = (n) => (($(`[name="${n}"]`) || {}).value || '').trim();
  const chk = (n) => !!($(`[name="${n}"]`) || {}).checked;
  const call = val('feed.call'), loc = val('station.locator');
  const need = !call || !loc ? `needs ${[!call ? 'Station → Call' : '', !loc ? 'Station → Locator' : ''].filter(Boolean).join(' and ')}` : '';
  const ups = ['pskreporter', 'wsprnet'].filter((t) => routeSet(t).size).map((t) => ROUTE_TO.find((x) => x[0] === t)[1]);
  warnAt($('#routes') && $('#routes').closest('.routes-wrap'), 'w-up', ups.length && need ? `${ups.join(' and ')}: nothing is sent — it ${need}` : '');
  const cpuSet = val('cpu.turbo') || val('cpu.max_mhz');
  const ct = $('[name="cpu.turbo"]');
  warnAt(ct && ct.closest('label'), 'w-cpu', cpuSet && cfg.cpu && !cfg.cpu.writable
    ? 'IonoSpotter may not set the CPU yet — the command below, once, as root' : '');
  const rbn = $('[name="rbn.enabled"]');
  warnAt(rbn && rbn.closest('label'), 'w-rbn', chk('rbn.enabled') && !call ? 'the RBN needs Station → Call (the spots go out under it)' : '');
  // the matrix: a sun window without a locator
  const sun = readBands().some((b) => b.on && Object.values(b.sched || {}).some((w) => { const p = schedParse(w); return p && schedSun(p); }));
  warnAt($('#matrix'), 'w-sun', sun && !loc ? 'a schedule follows the sun, and the sun needs Station → Locator' : '');
  // SKRS without the decoder bitstream on the board
  const b = rp.d && rp.d.board, st = $('[name="rp.stream"]');
  warnAt(st && st.closest('label'), 'w-skrs', skrsOn() && rp.d && rp.d.connected && b && b.installed && b.fpga !== 'ionospotter'
    ? 'the board runs Pavel Demin\'s bitstream — Install the agent (below) puts IonoSpotter\'s own bitstream there, then save' : '');
  recShow();
  costShow();
}
// The phasing choices off their recommended setting stand out (Dan,
// 2026-12-05: "měly by být zvýrazněné, pokud nejsou v doporučeném nastavení"):
// a select with data-rec — its box in the warning colour and a line that says
// so, with the way back (data-default is the value, data-rec the word for it)
// A setting that costs CPU as it stands says so: a "CPU" mark and what it
// costs under the control (index.html data-cost="VALUE=what;;VALUE=what", a
// tick's values are on and off), an amber edge, and it stays in sight
// without "advanced settings" (Dan, 2026-12-05: "nastaveni, ktera maji
// negativni dopad na vykon maji byt zvyraznene, aby se user orientoval" —
// his spotter ran JS8 started anew every period and FT8 at Deep, eight cores
// of helper decoders, and nothing on the page said which setting it was).
// The figures are measured ones: docs and CLAUDE.md name the recordings.
function costOfValue(el, v) {
  if (!el || !el.dataset || !el.dataset.cost) return '';
  for (const part of el.dataset.cost.split(';;')) {
    const i = part.indexOf('=');
    if (i > 0 && part.slice(0, i) === v) return part.slice(i + 1);
  }
  return '';
}
const costOf = (el) => (el ? costOfValue(el, el.type === 'checkbox' ? (el.checked ? 'on' : 'off') : el.value) : '');
const costHtml = (what) => `<b>CPU</b>${esc(what)}`;
// … the same line for a panel that edits the setting from elsewhere (the matrix's)
const costNote = (name) => { const what = costOf($(`[name="${name}"]`)); return `<span class="cost-note" data-cost-of="${esc(name)}"${what ? '' : ' hidden'}>${what ? costHtml(what) : ''}</span>`; };
function costShow() {
  for (const el of document.querySelectorAll('#settings [data-cost]')) {
    const l = el.closest('label');
    if (!l) continue;
    const what = costOf(el);
    l.classList.toggle('costly', !!what);
    let n = l.querySelector(':scope > .cost-note');
    if (!what) { if (n) n.remove(); continue; }
    if (!n) {
      n = document.createElement('span');
      n.className = 'cost-note';
      if (el.type === 'checkbox') l.append(n); else (l.querySelector(':scope > .rec-note') || el).after(n);
    }
    const html = costHtml(what);
    if (n.innerHTML !== html) n.innerHTML = html;
  }
  for (const n of document.querySelectorAll('[data-cost-of]')) {
    const what = costOf($(`[name="${n.dataset.costOf}"]`));
    n.hidden = !what;
    const html = what ? costHtml(what) : '';
    if (n.innerHTML !== html) n.innerHTML = html;
  }
}
function recShow() {
  for (const s of document.querySelectorAll('#settings select[data-rec]')) {
    const l = s.closest('label'), def = s.dataset.default;
    if (!l) continue;
    const off = s.value !== def;
    l.classList.toggle('off-rec', off);
    let n = l.querySelector('.rec-note');
    if (!off) { if (n) n.remove(); continue; }
    if (!n) { n = document.createElement('span'); n.className = 'rec-note'; s.after(n); }
    const o = [...s.options].find((x) => x.value === def);
    const name = (o ? o.textContent : def).replace(/\s*\(recommended\)$/, '');
    const html = `not the ${esc(s.dataset.rec)} setting <button type="button" class="small rec-back" data-rec-back="${esc(s.name)}"` +
      `${cfg.data && cfg.data.may_change ? '' : ' disabled'} title="${esc(`set it back to: ${name}`)}">back to “${esc(name)}”</button>`;
    if (n.innerHTML !== html) n.innerHTML = html;
  }
}
on('#settings', 'click', (e) => {
  const b = e.target.closest && e.target.closest('button[data-rec-back]');
  if (!b) return;
  e.preventDefault();
  const s = $(`[name="${b.dataset.recBack}"]`);
  if (!s) return;
  s.value = s.dataset.default;
  for (const ev of ['input', 'change']) s.dispatchEvent(new Event(ev, { bubbles: true }));
});
on('#settings', 'input', inlineWarn);
on('#settings', 'change', inlineWarn);
on('#wz-find', 'click', async () => {
  const msg = $('#wz-find-msg'), list = $('#wz-radios');
  msg.textContent = 'looking…';
  list.innerHTML = '';
  try {
    const d = await getJSON('api/radios');
    const first = d.radios.filter((r) => !(r.agent && r.inst === 1));   // a board's second IP: not a board of its own
    msg.textContent = first.length ? 'a click takes it' : 'none answered — type its address';
    list.innerHTML = first.map((r) => `<button type="button" class="radio-row" data-host="${esc(r.host)}"><b>${esc(r.host)}</b> ` +
      `<span class="mut">${esc(r.name)} · ${r.nrx} RX${r.agent ? ` · agent ${esc(r.agent_version)}` : ''}</span> ` +
      `<span class="${r.busy ? 'warn' : 'ok'}">${r.busy ? 'streaming now' : 'free'}</span></button>`).join('');
    // a board streaming to another program: the guide's next question answers itself
    const pick = (host) => {
      $('#wz-host').value = host;
      const r = d.radios.find((x) => x.host === host);
      const peer = r && r.agent && d.radios.find((x) => x.host === r.peer);
      if (peer && peer.busy) for (const i of document.querySelectorAll('input[name="wz-share"]')) i.checked = i.value === '1';
      msg.textContent = `${host} taken`;
    };
    list.onclick = (e) => { const b = e.target.closest('.radio-row'); if (b) pick(b.dataset.host); };
  } catch (e) { msg.textContent = e.message; }
});
