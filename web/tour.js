// tour.js — the "?" in the menu: a guided tour of the page open (Status,
// Statistics, Waterfall, and for the manager Settings). The page goes dim and blurred but for one part,
// ringed, with a card that says what it is and how it is used; "Got it"
// goes to the next part, "Back" to the one before, "End the tour" (or Esc)
// ends it at once. A part the page does not show now (a mode not decoded, a
// palette not offered) is left out. Nothing on the page is changed or
// clicked by the tour — while it runs the page takes no clicks. In Settings
// a part may stand on another tab of the settings (a step's "pane"): the
// tour opens that tab for the step, and at its end the tab that was open.
'use strict';

const Tour = (() => {
  // the parts of each page: what to ring (one selector or several — the box
  // around all of them), a title, what to say
  const STEPS = {
    status: [
      { sel: '#banner', t: 'The station',
        x: 'The station\'s picture and a few words about it (Settings → Station → The page; without a picture, IonoSpotter\'s block diagram). <b>fold</b> folds it away — this browser remembers; the <b>▾</b> beside the call brings it back.' },
      { sel: 'nav', t: 'The pages',
        x: 'Status shows what IonoSpotter hears now, Statistics its history, Waterfall one band live. The <b>?</b> starts this guide on each of these pages.' },
      { sel: '.strip', t: 'IonoSpotter at a glance',
        x: 'The radio (green dot: it streams IQ), the CPU load and its temperature (green, amber from 70 °C, red from 85 °C), IQ lost on the wire, the telnet clients on the spot feed, the CW decoder and the version.' },
      { sel: '#feed-address', t: 'The spot feed',
        x: 'The address of this spotter\'s telnet DX cluster feed — connect a logger or a cluster client there to get its spots.' },
      { sel: '#map-age', t: 'How far back',
        x: 'The age of the spots shown: 5, 10, 15 or 30 minutes. It sets the map, the bands table and the DX cluster together.' },
      { sel: '#skmap .map-bar', t: 'The map\'s layers',
        x: 'AUTO zooms to the spots; grayline, borders, DXCC, the lines from the station, the dots, the calls, the SNR and the heat map can each be switched on or off.' },
      { sel: '#skmap .map-canvas', t: 'The map',
        x: 'Every station spotted, at its true distance and bearing from this station (the centre) — a call spotted again is one dot, at its newest spot. The mouse wheel zooms, a spot under the mouse tells its call, band and signal.' },
      { sel: '#st-split', t: 'The line between',
        x: 'The line between the map and the bands can be moved: take its grip and drag — the map wider or narrower (this browser remembers). A double click puts it back.' },
      { sel: ['#ladder .legend-row', '#ladder button[data-band]', '#ladder th.hm'], t: 'The eyes: one filter for the page',
        x: 'Every eye is a filter, and they all filter the whole page at once: the map, the bands\' numbers, the heat map and the DX cluster. The eyes of the <b>modes</b> (above), of the <b>bands</b> (left of each band) and of the <b>continents</b> (over the heat map). A click opens a small menu: <b>OFF</b> leaves it out (ON brings it back), <b>ONLY</b> keeps it alone in its group, <b>ALL</b> brings the whole group back. A left-out one stays grey.' },
      { sel: '#ladder .lad-clear', t: 'Clear filters',
        x: 'While anything is filtered, a line says what: a chip per filter, each with its own × — and <b>clear all</b> takes every one off at once: the eyes, the age, the DX cluster\'s column filters.' },
      { sel: '#ladder', t: 'The bands',
        x: 'A row a band, the highest on top: the spots of the age chosen and the decoders active now, each mode its part of the bar, and what a worker or the thermal guard does with the band.' },
      { sel: ['#ladder th.hm', '#ladder th.hm:nth-last-child(3)', '#ladder tr:last-child td.hm:nth-last-child(3)'], t: 'Where the bands go: the continents',
        x: 'A heat map, a column a continent (EU, NA, SA, AS, AF, OC): the stations heard on each band from there in the age chosen — brighter = more and louder stations. It says how open a band is, not how busy: two loud stations make an open band.' },
      { sel: '#readouts', t: 'The numbers',
        x: 'The spots, the stations and the countries of the age chosen. The engine\'s own counters are under Details.' },
      { sel: '#dxc .dxc-bar', t: 'The DX cluster',
        x: 'The newest spots of this spotter, as a DX cluster shows them. <b>columns</b> picks the columns shown.' },
      { sel: '#dxc table', t: 'Filters and listening',
        x: 'The ▾ in a column head filters by it — band, mode, distance, bearing, signal, speed, country, the age. The speaker in a row tunes the waterfall there and plays it (an RTTY spot opens the RTTY palette, an FT8 or JS8 spot its palette).' },
    ],
    stats: [
      { sel: '#range', t: 'The range',
        x: 'How much history the charts show: 6 hours up to 2 years. <b>grayline</b> shades the night at this station.' },
      { sel: ['#stats-modes', '#stats-station'], t: 'The summary',
        x: 'A row a mode: what it decodes now, its spots and the calls decoded over the range; beside it the station — the telnet clients, how long the radio streamed.' },
      { sel: '#stats-losses', t: 'Losses',
        x: 'What the machine let go in the last hour and the last 24 hours, whatever range the charts show: IQ lost on the wire, IQ the decoders could not take, cycles skipped. 0 everywhere: it keeps up.' },
      { sel: ['#spots-y', '#spots-smooth'], t: 'How the charts are drawn',
        x: '<b>linear</b> or <b>log</b>: a logarithmic scale keeps the quiet hours readable beside a busy one. <b>smooth</b> rounds the columns off (each bucket with its nearest neighbours) — the same chart, drawn round.' },
      { sel: '#chart-spots', t: 'Spots per hour',
        x: 'CW up and RTTY down from the same zero, a colour a band (the band\'s own, never its rank). The mouse shows the values of a moment.' },
      { sel: '#ft8-spots', t: 'The digital modes',
        x: 'FT8/FT4 and JS8 send many more spots than CW: a chart of their own, FT8/FT4 up and JS8 down.' },
      { sel: '#timebar', t: 'Back in time',
        x: 'The whole history kept, the green frame is the window the charts show: drag it, or click where it should be.' },
      { sel: '#chart-active', t: 'Active decoders',
        x: 'How busy each band was: a band under its name (the highest on top), a strip a mode named on the left in its colour, darker = busier. Red: the band was paused by the thermal guard.' },
      { sel: '#card-cpu', t: 'CPU and temperature',
        x: 'The CPU IonoSpotter takes (and what its decoders take of it), IQ lost on the wire, and the hottest CPU sensor — with the thermal guard\'s limit when it is on.' },
      { sel: '#card-phase', t: 'Phasing',
        x: 'A band received from both antennas (IN1 + IN2): what the combination gave, a pixel a channel and a row a minute — the interference it took off the floor, or a station\'s gain over the better antenna alone. Greyed rows: phasing was off (what it would have given). On the right the band\'s medians.' },
      { sel: '#stats-tbl', t: 'The table',
        x: 'The range band by band: spots, spots per hour, calls decoded, busy decoders, the typical SNR — each mode on its own line, the bars beside the numbers comparing the bands.' },
      { sel: '#stats-wspr', t: 'WSPR stations',
        x: 'The stations WSPR heard in the last 24 h. A click on a column head sorts by it.' },
    ],
    waterfall: [
      { sel: ['#wf-band', '#wf-span'], t: 'Which band, how wide',
        x: 'The band shown and the span: the whole band, or zoomed in on a part of it.' },
      { sel: '#wf-view-more', t: 'The picture\'s settings',
        x: 'Under ⚙: the speed (rows a second), the contrast — RANGE is how many dB the colours span, FLOOR where black starts, <b>auto</b> puts both back on the noise — the <b>spectrum</b> above the picture, the <b>calls</b> written where they were heard, and the <b>fast top</b> that draws the newest rows taller.' },
      { sel: ['#wf-audio', '#wf-freq', '#wf-bw', '#wf-smeter'], t: 'Listening',
        x: 'The speaker plays the frequency heard; type a frequency in kHz and press Enter to tune there; the passband beside it; the S-meter shows the signal.' },
      { sel: ['#wf-cw', '#wf-rtty', '#wf-ft8', '#wf-js8', '#wf-wsprp'], t: 'The palettes',
        x: '<b>CW</b> and <b>RTTY</b> decode the frequency heard in the browser — CW with e04\'s DeepCW network. <b>FT8</b>, <b>JS8</b> and <b>WSPR</b> show what IonoSpotter decodes on the band\'s frequency of that mode — JS8\'s messages put back together, WSPR as WSJT-X lists it — and narrow the picture to it (JS8 and WSPR: the window on the left, the palette on the right). They are always there: on a band where the mode is not decoded the palette shows its window and says so.' },
      { sel: '#wf-phase', t: 'Phasing: one number',
        x: 'This band comes from both antennas. <b>Φ</b> says what combining them gives over the better antenna alone, measured on the stations\' own keying: green — it pays, grey — nothing either way, red — it costs. A click opens the panel: the station you listen to on antenna A, on antenna B and combined; for a manager a try of another method on this band; and, folded, the expert\'s fixed weight and phasor.' },
      { sel: '#wf-mon', t: 'Σ, A or B: compare by ear',
        x: 'What this waterfall shows and plays: <b>Σ</b> the band as it is decoded, <b>A</b> or <b>B</b> one antenna alone. It changes only your picture and sound, never the decoding. Hold the <b>A</b> or <b>B</b> key for a quick listen; a coloured edge marks the rows of one antenna.' },
      { sel: '#wf-scale', t: 'The scale',
        x: 'The frequency in kHz. Coloured feet mark the windows the digital decoders listen to (FT8 violet, JS8 gold, WSPR red).' },
      { sel: '#wf-box', t: 'The waterfall',
        x: 'Time runs down. A click listens there; the mouse wheel zooms around the cursor (over the spectrum it tunes, Shift: 10 Hz steps); drag moves the view; a double click centres it. The calls near the mouse show in a tip.' },
    ],
    // the manager's Settings: a step with "pane" stands on that tab of the settings
    settings: [
      { sel: '#set-tabs', t: 'Seven tabs, seven questions',
        x: '<b>Station</b>: who you are — the call, the locator, the antennas\' names. <b>Receiver</b>: the Red Pitaya. <b>Bands &amp; modes</b>: which bands, on which antenna, decoding what and when. <b>Decoders</b>: how. <b>Spots out</b>: where the spots go, and which calls never do. <b>Visitors</b>: who may look. <b>System</b>: the machine. A dot on a tab is an edit not saved yet, a red one a field that is not right.' },
      { sel: '#wz-open', t: 'The setup guide',
        x: 'A few plain questions — your call, the receiver, the antennas, the bands, what to decode — and the guide fills the tabs in. Its last step saves and starts, or only fills in for you to look over. Run it again at any time: it starts from what is set now.' },
      { sel: '.adv-tg', t: 'Advanced settings',
        x: 'Off, each tab shows what a station needs to run. On, the expert settings appear too — threads, the callsign filter, recording, workers. A hidden setting keeps its value. This browser remembers the switch.' },
      { pane: 'station', sel: '#settings label:has([name="station.locator"])', t: 'A field and its note',
        x: 'One sentence under a field says what it is. <b>more</b> opens the rest — the details, the limits, an example — and <b>less</b> folds it again. The grey text in an empty field is its default, or an example.' },
      { pane: 'bands', sel: '.bands-edit', t: 'The bands',
        x: 'A row per band: tick <b>on</b> to receive it. <b>antenna</b> is what the band listens to — IN1, IN2, or <b>both — combined Φ</b>, which takes a second receiver and about twice the band\'s CPU. The line over the table counts the receivers taken.' },
      { pane: 'bands', sel: '#phase-mode-l', t: 'Two antennas combined',
        x: 'Shown while a band is on both antennas. <b>Auto</b> takes each station from both antennas in the proportion they hear it, puts a null only on a steady interferer, and leaves a station on its better antenna where combining measures worse. The expert methods are for trying things out.' },
      { pane: 'bands', sel: '#matrix', t: 'What each band decodes',
        x: 'A tick per band and mode. <b>⏱</b> sets a schedule — a band\'s own beside its name, a mode\'s in its cell: night, day, grayline, or hours in UTC. The small name under a CW or RTTY tick is the engine: a click picks that band\'s own (the default for every band is in Decoders).' },
      { sel: ['#set-save', '#set-reset'], t: 'Save and restart',
        x: 'Nothing takes effect until <b>Save and restart</b>. It first lists what changed — each field, before → now — then IonoSpotter restarts with it: reception pauses for a few seconds. <b>Discard changes</b> puts the form back as the file has it. Every save keeps the file of before (System → Earlier configs, with advanced settings on).' },
    ],
  };

  let el = null, steps = [], i = 0, prevFocus = null, prevPane = '';
  const visible = (n) => n && !n.hidden && n.offsetParent !== null && n.getBoundingClientRect().width > 0;
  const targets = (s) => (Array.isArray(s.sel) ? s.sel : [s.sel]).map((q) => document.querySelector(q)).filter(visible);
  // Settings: the tab a step stands on (app.js showPane), and whether the step's part would show there —
  // nothing hidden between the part and its tab (an advanced setting while those are off, a list not offered)
  const paneBtn = (name) => document.querySelector(`#set-tabs button[data-pane="${name}"]`);
  const paneOpen = () => { const b = document.querySelector('#set-tabs button.on'); return b ? b.dataset.pane : ''; };
  const openPane = (name) => { if (name && name !== paneOpen() && typeof showPane === 'function') showPane(name); };
  function offered(s) {
    if (!s.pane) return targets(s).length > 0;
    const pane = document.querySelector(`.set-pane[data-pane="${s.pane}"]`), b = paneBtn(s.pane);
    if (!pane || !b || getComputedStyle(b).display === 'none') return false;
    return (Array.isArray(s.sel) ? s.sel : [s.sel]).some((q) => {
      const n = pane.querySelector(q.replace(/^#settings /, ''));
      for (let x = n; x && x !== pane; x = x.parentElement) if (getComputedStyle(x).display === 'none') return false;
      return !!n;
    });
  }

  function build() {
    el = document.createElement('div');
    el.className = 'tour';
    el.hidden = true;
    el.innerHTML = '<div class="tour-shade"></div><div class="tour-shade"></div><div class="tour-shade"></div>' +
      '<div class="tour-shade"></div><div class="tour-ring"></div>' +
      '<div class="tour-card" role="dialog" aria-modal="true" aria-labelledby="tour-t">' +
      '<div class="tour-n"></div><h3 id="tour-t"></h3><p class="tour-x"></p>' +
      '<div class="tour-btns"><button type="button" class="tour-end">End the tour</button>' +
      '<button type="button" class="tour-back">Back</button>' +
      '<button type="button" class="tour-next primary">Got it</button></div></div>';
    document.body.appendChild(el);
    el.querySelector('.tour-next').addEventListener('click', next);
    el.querySelector('.tour-back').addEventListener('click', () => go(i - 1));
    el.querySelector('.tour-end').addEventListener('click', end);
    addEventListener('resize', () => { if (!el.hidden) place(); });
    addEventListener('scroll', () => { if (!el.hidden) place(); }, true);
    document.addEventListener('keydown', (e) => {
      if (!el || el.hidden) return;
      if (e.key === 'Escape') { e.preventDefault(); end(); }
      else if (e.key === 'ArrowRight' || e.key === 'Enter') { e.preventDefault(); next(); }
      else if (e.key === 'ArrowLeft') { e.preventDefault(); go(i - 1); }
    });
  }

  // the box around the step's parts, a little apart from them
  function box() {
    const ts = targets(steps[i]);
    if (!ts.length) return null;
    const rs = ts.map((t) => t.getBoundingClientRect()), pad = 6;
    return {
      l: Math.max(0, Math.min(...rs.map((r) => r.left)) - pad), t: Math.max(0, Math.min(...rs.map((r) => r.top)) - pad),
      r: Math.min(innerWidth, Math.max(...rs.map((r) => r.right)) + pad),
      b: Math.min(innerHeight, Math.max(...rs.map((r) => r.bottom)) + pad),
    };
  }
  function place() {
    const b = box();
    if (!b) return;
    const [top, bottom, left, right] = el.querySelectorAll('.tour-shade');
    const set = (n, l, t, w, h) => Object.assign(n.style, { left: `${l}px`, top: `${t}px`, width: `${Math.max(0, w)}px`, height: `${Math.max(0, h)}px` });
    set(top, 0, 0, innerWidth, b.t);
    set(bottom, 0, b.b, innerWidth, innerHeight - b.b);
    set(left, 0, b.t, b.l, b.b - b.t);
    set(right, b.r, b.t, innerWidth - b.r, b.b - b.t);
    set(el.querySelector('.tour-ring'), b.l, b.t, b.r - b.l, b.b - b.t);
    // the card: below the part, else above it, else over its bottom
    const c = el.querySelector('.tour-card'), cw = c.offsetWidth, ch = c.offsetHeight, gap = 12;
    let y = b.b + gap;
    if (y + ch > innerHeight - 8) y = b.t - gap - ch >= 8 ? b.t - gap - ch : Math.max(8, innerHeight - ch - 8);
    const x = Math.max(8, Math.min(innerWidth - cw - 8, (b.l + b.r) / 2 - cw / 2));
    c.style.left = `${x}px`; c.style.top = `${y}px`;
  }
  function go(k) {
    if (k < 0 || k >= steps.length) return;
    i = k;
    const s = steps[i];
    openPane(s.pane);
    const ts = targets(s);
    if (!ts.length) {                                // not there after all: without this step
      steps.splice(i, 1);
      if (steps.length) go(Math.min(i, steps.length - 1)); else end();
      return;
    }
    // the part into view (the tallest one in the middle), then the ring around it
    const tall = ts.reduce((a, t) => (t.getBoundingClientRect().height > a.getBoundingClientRect().height ? t : a), ts[0]);
    const r = tall.getBoundingClientRect();
    if (r.top < 60 || r.bottom > innerHeight - 8) tall.scrollIntoView({ block: r.height > innerHeight * 0.7 ? 'start' : 'center' });
    el.querySelector('.tour-n').textContent = `${i + 1} / ${steps.length}`;
    el.querySelector('#tour-t').textContent = s.t;
    el.querySelector('.tour-x').innerHTML = s.x;
    el.querySelector('.tour-back').hidden = i === 0;
    el.querySelector('.tour-next').textContent = i === steps.length - 1 ? 'Got it — done' : 'Got it — next';
    requestAnimationFrame(place);
    el.querySelector('.tour-next').focus();
  }
  function next() { if (i >= steps.length - 1) end(); else go(i + 1); }
  function start(page) {
    // the parts this page shows now
    steps = (STEPS[page] || []).filter(offered);
    if (!steps.length) return;
    if (!el) build();
    prevFocus = document.activeElement;
    prevPane = paneOpen();
    el.hidden = false;
    document.body.classList.add('touring');
    go(0);
  }
  function end() {
    if (!el) return;
    el.hidden = true;
    document.body.classList.remove('touring');
    openPane(prevPane);
    prevPane = '';
    if (prevFocus && prevFocus.focus) prevFocus.focus();
  }

  // the "?" in the menu: there on the pages that have a tour
  const btn = document.querySelector('#tour-open');
  const page = () => { const b = document.querySelector('nav button[data-tab].on'); return b ? b.dataset.tab : ''; };
  const sync = () => { if (btn) btn.hidden = !STEPS[page()]; };
  if (btn) btn.addEventListener('click', () => start(page()));
  for (const b of document.querySelectorAll('nav button[data-tab]')) b.addEventListener('click', () => { end(); sync(); });
  sync();
  return { start, end, sync };
})();
