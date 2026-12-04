// voacap.js — the VOACAP prediction on the page (the server's voacap.c: the
// system's voacapl from every DXCC to this station, a day a month). Two views
// of it: the map's VOACAP layer (map.js asks layer() for one band and hour)
// and the wheel of one DXCC — 24 UTC hours round, the bands as rings from
// 160 m in the middle to 10 m outside, each cell the reliability of a CW
// signal from there to here — opened from a DX cluster call (its icon after
// the call) or a click on the map's layer; the hour now and the spot's band
// are marked. The colours are the map's heat scale.
// Part of IonoSpotter. GPL-3.0-or-later.
'use strict';

window.Voacap = (() => {
  let st = null, loc = '', key = '';
  const days = new Map(), layers = new Map(), asked = new Set();
  const NS = 'http://www.w3.org/2000/svg';
  const escH = (s) => String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  const utcHour = () => new Date().getUTCHours();
  // the path (sp the short, lp the long — round the other side) and the
  // station's size (s, m, b: 10 dB under [voacap]'s power, it, 10 dB over),
  // this browser's choice for the wheel and the map's layer (Dan, 2026-12-04)
  const P = (() => {
    try { const o = JSON.parse(localStorage.getItem('skvoa') || '{}');
      return { path: o.path === 'lp' ? 'lp' : 'sp', size: ['s', 'b'].includes(o.size) ? o.size : 'm' }; }
    catch (e) { return { path: 'sp', size: 'm' }; }
  })();
  const variant = () => `path=${P.path}&size=${P.size}`;
  const SIZES = [['s', 'small', -1], ['m', 'medium', 0], ['b', 'big', 1]];
  // a size as the watts it stands for (isotropic antennas, the gain folded in)
  function sizeW(k) {
    const z = SIZES.find((x) => x[0] === k), db = (st && st.size_db) || 10;
    const w = ((st && st.power_w) || 100) * Math.pow(10, (z ? z[2] : 0) * db / 10);
    return w >= 1000 ? `${+(w / 1000).toFixed(1)} kW` : `${+w.toFixed(w < 10 ? 1 : 0)} W`;
  }
  const label = () => `${P.path === 'lp' ? 'long path' : 'short path'}, a ${SIZES.find((x) => x[0] === P.size)[1]} station (${sizeW(P.size)})`;

  // status.json's voacap and the station's locator, each refresh; a new
  // prediction (month, SSN, made) drops what was fetched of the old one
  function setStatus(v, locator) {
    st = v || null;
    loc = locator || '';
    const k = st && st.on ? `${st.month}|${st.ssn}|${st.made}` : '';
    if (k !== key) { key = k; days.clear(); layers.clear(); asked.clear(); }
  }
  const on = () => !!(st && st.on);
  const bands = () => (st && st.bands) || [];
  // a band as the prediction has it ("80m-2" is 80m), '' when it has none
  const bandOf = (b) => { const x = String(b || '').replace(/-\d+$/, ''); return bands().includes(x) ? x : ''; };

  async function getJson(url) {
    const r = await fetch(url, { cache: 'no-store' });
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    return r.json();
  }
  // the map's layer: cached, or null now and done() once it came
  function layer(band, hour, done) {
    const k = `${band}|${hour}|${variant()}`;
    if (layers.has(k)) return layers.get(k);
    if (on() && !asked.has(k)) {
      asked.add(k);
      getJson(`/api/voacap?band=${encodeURIComponent(band)}&hour=${hour}&${variant()}`)
        .then((d) => { if (d && d.pts) { layers.set(k, d); if (done) done(); } })
        .catch(() => {})
        .finally(() => asked.delete(k));
    }
    return null;
  }
  async function day(prefix) {
    const k = `${prefix}|${variant()}`;
    if (days.has(k)) return days.get(k);
    const d = await getJson(`/api/voacap?p=${encodeURIComponent(prefix)}&${variant()}`);
    if (d && d.rel) days.set(k, d);
    return d;
  }
  // a switch pressed: the wheel read again, the map's layer redrawn
  function choose(k, v) {
    if (P[k] === v) return;
    P[k] = v;
    try { localStorage.setItem('skvoa', JSON.stringify(P)); } catch (e) { /* private window */ }
    optsUi();
    if (dlg && dlg.open && cur) open({ prefix: cur.prefix, call: cur.call, band: cur.band });
    if (typeof SkMap !== 'undefined' && SkMap.redraw) SkMap.redraw();
  }
  function optsUi() {
    if (!dlg) return;
    for (const b of dlg.querySelectorAll('.voa-opts button[data-k]')) b.classList.toggle('on', P[b.dataset.k] === b.dataset.v);
    for (const b of dlg.querySelectorAll('.voa-opts button[data-k=size]')) {
      const z = SIZES.find((x) => x[0] === b.dataset.v);
      b.title = `a ${z[1]} station and antenna: as ${sizeW(z[0])} between isotropic antennas` +
        (z[2] ? ` (${z[2] < 0 ? '−' : '+'}${(st && st.size_db) || 10} dB from the medium one)` : ' — Settings → System → Propagation');
    }
  }
  // a reliability's colour: the map's heat scale in VOACAP's 10 % steps; none under 10 %
  function relColor(rel) {
    if (rel == null || rel < 10) return null;
    const t = Math.min(100, Math.floor(rel / 10) * 10) / 100;
    const [r, g, b] = typeof SkMap !== 'undefined' ? SkMap.heatColor(t) : [255, 128, 0];
    return `rgb(${r},${g},${b})`;
  }

  // ---- the wheel ---------------------------------------------------------------------
  let dlg = null, cur = null;
  function dialog() {
    if (dlg) return dlg;
    dlg = document.createElement('dialog');
    dlg.className = 'about voa';
    dlg.setAttribute('aria-labelledby', 'voa-title');
    dlg.innerHTML = `
      <div class="ab-head"><span id="voa-title" class="ab-title">VOACAP</span><span class="ab-ver mut voa-sub"></span>
        <button type="button" class="ab-close" title="close" aria-label="close">×</button></div>
      <div class="ab-body voa-body">
        <div class="voa-opts">
          <span class="seg" role="group" aria-label="the path">
            <button type="button" data-k="path" data-v="sp" title="the short path: the great circle's shorter way">SP</button>
            <button type="button" data-k="path" data-v="lp" title="the long path: round the other side of the Earth, from the opposite direction">LP</button></span>
          <span class="seg" role="group" aria-label="the station's size">
            <button type="button" data-k="size" data-v="s">small</button>
            <button type="button" data-k="size" data-v="m">medium</button>
            <button type="button" data-k="size" data-v="b">big</button></span>
          <a class="voa-link" href="https://www.voacap.com/" target="_blank" rel="noopener" title="VOACAP Online — the VOACAP project's pages">voacap.com ↗</a>
        </div>
        <div class="voa-path"></div>
        <div class="voa-wrap"><svg class="voa-wheel" viewBox="-205 -205 410 410" role="img"></svg></div>
        <div class="voa-read"></div>
        <div class="voa-legend"></div>
        <p class="mut voa-note"></p>
      </div>`;
    document.body.appendChild(dlg);
    dlg.querySelector('.ab-close').addEventListener('click', () => dlg.close());
    dlg.querySelector('.voa-opts').addEventListener('click', (e) => {
      const b = e.target.closest('button[data-k]');
      if (b) choose(b.dataset.k, b.dataset.v);
    });
    dlg.addEventListener('click', (e) => { if (e.target === dlg) dlg.close(); });
    return dlg;
  }
  const R0 = 46, R1 = 178;                       // the hole in the middle, the outer ring
  const pt = (r, deg) => { const a = deg * Math.PI / 180; return [r * Math.sin(a), -r * Math.cos(a)]; };
  function sector(r0, r1, a0, a1) {
    const [x0, y0] = pt(r1, a0), [x1, y1] = pt(r1, a1), [x2, y2] = pt(r0, a1), [x3, y3] = pt(r0, a0);
    return `M${x0.toFixed(2)},${y0.toFixed(2)}A${r1},${r1} 0 0 1 ${x1.toFixed(2)},${y1.toFixed(2)}` +
      `L${x2.toFixed(2)},${y2.toFixed(2)}A${r0},${r0} 0 0 0 ${x3.toFixed(2)},${y3.toFixed(2)}Z`;
  }
  const el = (tag, attrs, text) => {
    const e = document.createElementNS(NS, tag);
    for (const [k, v] of Object.entries(attrs || {})) e.setAttribute(k, v);
    if (text != null) e.textContent = text;
    return e;
  };

  function draw() {
    if (!cur || !cur.d || !dlg) return;
    const { d, band } = cur, svg = dlg.querySelector('.voa-wheel'), nb = d.bands.length;
    const hNow = utcHour(), bi = d.bands.indexOf(band);
    const w = (R1 - R0) / nb, ring = (i) => [R0 + i * w, R0 + (i + 1) * w];
    svg.textContent = '';
    const cells = el('g', { class: 'voa-cells' });
    for (let i = 0; i < nb; i++) {
      const [r0, r1] = ring(i);
      for (let h = 0; h < 24; h++) {
        const rel = d.rel[i][h], snr = d.snr[i][h], col = relColor(rel);
        const p = el('path', { d: sector(r0, r1, h * 15 - 7.5, h * 15 + 7.5), class: col ? 'c' : 'c e' });
        if (col) p.setAttribute('fill', col);
        p.dataset.b = i; p.dataset.h = h;
        p.appendChild(el('title', {}, `${d.bands[i]} · ${String(h).padStart(2, '0')} UTC: ` +
          (rel == null ? 'not computed' : `REL ${rel} % · SNR ${snr} dB`)));
        cells.appendChild(p);
      }
    }
    svg.appendChild(cells);
    // the hour now: its whole sector outlined; the spot's band: its ring
    svg.appendChild(el('path', { d: sector(R0, R1, hNow * 15 - 7.5, hNow * 15 + 7.5), class: 'voa-now' }));
    if (bi >= 0) {
      const [r0, r1] = ring(bi), col = typeof SkMap !== 'undefined' ? SkMap.bandColor(band) : '#fff';
      for (const r of [r0, r1]) svg.appendChild(el('circle', { r, class: 'voa-band', stroke: col }));
      svg.appendChild(el('path', { d: sector(r0, r1, hNow * 15 - 7.5, hNow * 15 + 7.5), class: 'voa-cell' }));
    }
    // the hours round the outside, the now in the station's colour
    for (let h = 0; h < 24; h++) {
      const [x, y] = pt(R1 + 15, h * 15);
      svg.appendChild(el('text', { x: x.toFixed(1), y: (y + 4).toFixed(1), class: h === hNow ? 'voa-h now' : 'voa-h' }, String(h)));
    }
    // the bands up the 0 UTC line (MHz, as the rings go out)
    for (let i = 0; i < nb; i++) {
      const [r0, r1] = ring(i), y = -(r0 + r1) / 2;
      svg.appendChild(el('text', { x: 0, y: (y + 3).toFixed(1), class: i === bi ? 'voa-bl on' : 'voa-bl' }, d.bands[i].replace('m', '')));
    }
    // the middle: the hour now, the band, its reliability (or the best band now)
    let b = bi, rel = bi >= 0 ? d.rel[bi][hNow] : null;
    if (b < 0) {
      for (let i = 0; i < nb; i++) if (d.rel[i][hNow] != null && (rel == null || d.rel[i][hNow] > rel)) { rel = d.rel[i][hNow]; b = i; }
    }
    svg.appendChild(el('text', { x: 0, y: -12, class: 'voa-c1' }, `${String(hNow).padStart(2, '0')} UTC`));
    svg.appendChild(el('text', { x: 0, y: 6, class: 'voa-c2' }, b >= 0 ? d.bands[b].toUpperCase() : '—'));
    svg.appendChild(el('text', { x: 0, y: 24, class: 'voa-c3' }, rel == null ? '—' : `${rel} %`));
    readout(b, hNow);
  }
  function readout(b, h) {
    const d = cur && cur.d, out = dlg.querySelector('.voa-read');
    if (!d || b < 0 || d.rel[b][h] == null) { out.innerHTML = '&nbsp;'; return; }
    out.innerHTML = `<b>${escH(d.bands[b])}</b> · ${String(h).padStart(2, '0')} UTC: REL <b>${d.rel[b][h]} %</b> · ` +
      `SNR <b>${d.snr[b][h]} dB</b> · MUF <b>${d.muf[h]} MHz</b>` +
      (d.bands[b] === '160m' ? ' <span class="mut">(160 m lies under VOACAP\'s 2–30 MHz)</span>' : '');
  }

  // open the wheel of a DXCC (prefix as the map labels it), for a spot's call
  // and band when there is one
  async function open(o) {
    if (!on() || !o || !o.prefix) return;
    const g = dialog();
    cur = { prefix: o.prefix, call: o.call || '', band: bandOf(o.band), d: null };
    const me = cur;
    optsUi();
    g.querySelector('.voa-path').textContent = 'reading the prediction…';
    g.querySelector('.voa-wheel').textContent = '';
    g.querySelector('.voa-read').innerHTML = '&nbsp;';
    if (!g.open) g.showModal();
    let d;
    try { d = await day(o.prefix); } catch (e) { d = { error: e.message }; }
    if (cur !== me) return;
    if (!d || !d.rel) {
      g.querySelector('.voa-path').textContent = `no prediction for ${o.prefix}${d && (d.error || d.why) ? `: ${d.error || d.why}` : ''}`;
      return;
    }
    cur.d = d;
    const c = typeof SkMap !== 'undefined' ? SkMap.center() : null, gd = c ? SkMap.geo(c, d.lat, d.lon) : null;
    const who = cur.call ? `${escH(cur.call)} <span class="mut">(${escH(d.name)})</span>` : escH(d.name);
    g.querySelector('.voa-sub').textContent = `${d.month} · SSN ${d.ssn}`;
    // the long path: the rest of the great circle, from the other side
    const lp = P.path === 'lp', km = gd ? (lp ? 40030 - gd.km : gd.km) : 0, az = gd ? (lp ? (gd.az + 180) % 360 : gd.az) : 0;
    g.querySelector('.voa-path').innerHTML = `${cur.call ? '' : `${escH(d.p)} `}${who} → ${escH(loc || 'here')}` +
      (gd ? ` · ${lp ? 'long path ' : ''}<b>${Math.round(km).toLocaleString('en-US')} km</b> · azimuth ${Math.round(az)}°` : '') +
      (d.near ? ' · <span class="warn">under 100 km: no prediction</span>' : '');
    const steps = [10, 20, 30, 40, 50, 60, 70, 80, 90, 100];
    g.querySelector('.voa-legend').innerHTML = '<span class="mut">REL</span>' +
      steps.map((p) => `<i style="background:${relColor(p)}">${p}%</i>`).join('');
    g.querySelector('.voa-note').innerHTML = `The reliability of a CW signal from ${escH(d.name)} to this station by VOACAP ` +
      `(NTIA/ITS, run here by voacapl): the share of the month's days it reaches the SNR it needs (${st.req_snr} dB in 1 Hz) — ` +
      `a ${SIZES.find((x) => x[0] === P.size)[1]} station: as ${sizeW(P.size)} between isotropic antennas` +
      `${P.size === 'm' && st.gain_dbi ? ` (${st.power_w} W and ${st.gain_dbi} dBi)` : ''}, our noise ${st.noise_dbw} dBW at 3 MHz, ` +
      `the ${P.path === 'lp' ? 'long path (round the other side of the Earth)' : 'short path'}, SSN ${d.ssn} (${st.ssn_from === 'config' ? 'Settings' : st.ssn_from === 'builtin' ? 'NOAA SWPC\'s prediction as this release has it' : 'NOAA SWPC\'s prediction'} for ${d.month}). ` +
      'A median month, not today\'s ionosphere: what is heard is on the map and in the bands\' heat map.';
    draw();
    const svg = g.querySelector('.voa-wheel');
    svg.onmouseover = (e) => { const p = e.target.closest('path.c'); if (p) readout(Number(p.dataset.b), Number(p.dataset.h)); };
    svg.onmouseleave = () => draw();
  }
  // the hour moves on while the wheel is open
  setInterval(() => { if (dlg && dlg.open && cur && cur.d && new Date().getUTCMinutes() === 0) draw(); }, 60000);

  return { setStatus, on, status: () => st, bands, bandOf, layer, day, open, relColor, label, choose, choice: () => ({ ...P }) };
})();
