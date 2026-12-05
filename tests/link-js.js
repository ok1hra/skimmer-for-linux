// Gate link-js: web/link.js (the link to another web application in the
// browser, docs/LINK.md) between made-up windows — no browser:
//   1. nothing listed: off, no message answered;
//   2. the page: "ready" to its opener at the listed origin only; an origin
//      not listed and a message that is not the link's get no answer; hello →
//      hello (addressed to the sender's origin), then the minutes asked for,
//      oldest first; a new spot goes out once; the spot picked goes to those
//      who want it; tune reaches the page's hook, a wrong frequency does not;
//      a sign-in wanted is said once, the spots' return too; a closed window
//      is dropped and the asking stops;
//   3. the bridge: says so, takes no tune, asks with a seat id;
//   4. "*": anyone is answered, each at its own origin.
// Usage: node tests/link-js.js web/link.js
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm');
const SRC = fs.readFileSync(path.resolve(process.argv[2] || 'web/link.js'), 'utf8');

let failed = 0;
function check(ok, what) { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`); if (!ok) failed++; }
const flush = async () => { for (let i = 0; i < 12; i++) await new Promise((r) => setImmediate(r)); };

function win() { return { closed: false, got: [], postMessage(msg, origin) { this.got.push({ msg, origin }); } }; }
const take = (w, type) => w.got.filter((g) => g.msg.type === type);

// one page (or bridge) with link.js loaded: its server's answers in `srv`
function world({ origins, app, bridge, opener, parent }) {
  const srv = { now: 1000000, spots: [], spotsStatus: 200, asked: [], headers: [] };
  const timers = [];
  const handlers = {};
  const self = { addEventListener: (t, f) => { handlers[t] = f; }, opener: opener || null };
  self.parent = parent || self;
  const warned = [];
  const ctx = vm.createContext({
    window: self,
    document: { documentElement: { dataset: bridge ? { link: 'bridge' } : {} }, getElementById: () => null },
    console: { warn: (t) => warned.push(t), log: () => {} },
    navigator: { sendBeacon: () => true },
    crypto: { getRandomValues: (b) => { for (let i = 0; i < b.length; i++) b[i] = 17 + i; return b; } },
    URLSearchParams, Date, Math, JSON, Number, Array, Set, Map, Uint8Array, Promise,
    setTimeout: (f) => { timers.push(f); return timers.length; },
    clearTimeout: (id) => { if (id) timers[id - 1] = null; },
    setInterval: () => 0, clearInterval: () => {},
    fetch: async (url, o) => {
      srv.asked.push(url);
      srv.headers.push((o && o.headers) || {});
      const json = (v, status = 200) => ({ ok: status >= 200 && status < 300, status, json: async () => v });
      if (url === 'api/link') return json({ origins, app: app || null });
      if (url === 'status.json') return json({ version: '9.9.9', call: 'OK1TEST', locator: 'JO70', bands: [{ band: '40m', centre_hz: 7048000, ksps: 96 }, { band: 'idle' }] });
      if (url.startsWith('api/spots')) {
        if (srv.spotsStatus !== 200) return json({ error: 'login' }, srv.spotsStatus);
        const minutes = Number(/minutes=(\d+)/.exec(url)[1]);
        return json({ now: srv.now, call: 'OK1TEST', locator: 'JO70', spots: srv.spots.filter((s) => srv.now - s.t <= minutes * 60).sort((a, b) => b.t - a.t) });
      }
      return json({}, 404);
    },
  });
  const link = vm.runInContext(`${SRC}\n;IonoLink`, ctx);
  return { link, srv, self, handlers, warned,
    say: (source, origin, data) => handlers.message && handlers.message({ source, origin, data }),
    tick: async () => { const f = timers.splice(0); for (const t of f) if (t) t(); await flush(); },
    pending: () => timers.filter(Boolean).length };
}
const spot = (t, call, khz, extra = {}) => ({ t, call, mode: 'CW', khz, snr: 21, speed: 28, band: '40m', src: '', ...extra });
const APP = 'http://app.example:8080';

(async () => {
  // 1. off
  {
    const w = world({ origins: [] });
    await w.link.start({ role: 'page' });
    check(!w.link.state().on && !w.handlers.message, 'nothing listed: the link is off and listens to no message');
  }
  // 2. the page
  {
    const opener = win(), other = win(), late = win();
    const w = world({ origins: [APP], opener });
    const tuned = [];
    let changes = 0;
    w.srv.spots = [spot(w.srv.now - 1500, 'OLD1AAA', 7005.0), spot(w.srv.now - 300, 'OK1ABC', 7012.3), spot(w.srv.now - 60, 'DL1XYZ', 7020.1, { nocq: true, msg: 'x' })];
    await w.link.start({ role: 'page', tune: (hz, mode) => { tuned.push([hz, mode]); return hz > 7.2e6 ? 'not in a band this spotter receives' : ''; }, change: () => { changes++; } });
    await flush();
    check(take(opener, 'ready').length === 1 && opener.got[0].origin === APP && opener.got[0].msg.role === 'page' && opener.got[0].msg.ionospotter === 1,
      'the page says "ready" to its opener — addressed to the listed origin alone');
    w.say(other, 'http://evil.example', { ionospotter: 1, type: 'hello' });
    await flush();
    check(other.got.length === 0 && w.link.state().refused.includes('http://evil.example') && w.warned.length === 1,
      'an origin not listed gets no answer (the console and Settings say who knocked)');
    w.say(opener, APP, { type: 'hello' });
    w.say(opener, APP, 'hello');
    w.say(opener, APP, { ionospotter: 2, type: 'hello' });
    await flush();
    check(opener.got.length === 1 && w.link.state().peers.length === 0, 'a message that is not the link\'s (no ionospotter: 1) is left alone');
    w.say(opener, APP, { ionospotter: 1, type: 'tune', hz: 7012300 });
    await flush();
    check(tuned.length === 0 && opener.got.length === 1, 'tune before hello: nothing');

    w.say(opener, APP, { ionospotter: 1, type: 'hello', app: 'MyLog', minutes: 10 });
    await flush();
    const h = take(opener, 'hello')[0];
    check(h && h.origin === APP && h.msg.role === 'page' && h.msg.version === '9.9.9' && h.msg.bands.length === 1 &&
          h.msg.bands[0].band === '40m' && h.msg.bands[0].lo_hz === 7000000 && h.msg.bands[0].hi_hz === 7096000 &&
          h.msg.send.join() === 'spots,click' && h.msg.accept.join() === 'tune' && h.msg.spotter.call === 'OK1TEST' &&
          h.msg.spotter.locator === 'JO70',
      'hello → hello at the sender\'s origin: the page\'s role, the spotter\'s call, locator, version and bands, what it sends and takes');
    const b = take(opener, 'spots');
    check(b.length === 1 && b[0].msg.backlog === true && b[0].msg.spots.length === 2 && b[0].msg.spots[0].call === 'OK1ABC' &&
          b[0].msg.spots[1].call === 'DL1XYZ' && b[0].origin === APP,
      'then the 10 minutes asked for, oldest first (the spot of 25 minutes ago stays behind)');
    const s0 = b[0].msg.spots[0], s1 = b[0].msg.spots[1];
    check(s0.hz === 7012300 && s0.mode === 'CW' && s0.band === '40m' && s0.snr_db === 21 && s0.speed === 28 && s0.cq === true &&
          s0.t === w.srv.now - 300 && !('msg' in s0) && !('source' in s0) && s1.cq === false && s1.msg === 'x',
      'a spot: t, call, hz, mode, band, snr_db, speed, cq — a message and a source only when there are');
    check(w.link.state().peers.length === 1 && w.link.state().peers[0].app === 'MyLog' && changes > 0, 'the page knows who is linked');
    check(w.srv.asked.filter((u) => u === 'api/spots?minutes=60').length === 1, 'the first asking takes the hour, for whoever comes next');

    await w.tick();
    check(take(opener, 'spots').length === 1, 'nothing new: nothing sent');
    w.srv.now += 10;
    w.srv.spots.push(spot(w.srv.now - 2, 'G4NEW', 7030.0));
    await w.tick();
    const n = take(opener, 'spots');
    check(n.length === 2 && !n[1].msg.backlog && n[1].msg.spots.length === 1 && n[1].msg.spots[0].call === 'G4NEW', 'a new spot goes out, alone');
    await w.tick();
    check(take(opener, 'spots').length === 2, '… and once');
    check(w.srv.asked[w.srv.asked.length - 1] === 'api/spots?minutes=5', 'later askings take 5 minutes');

    // a second application: spots only, an hour back
    w.say(late, APP, { ionospotter: 1, type: 'hello', want: ['spots'], minutes: 999 });
    await flush();
    const lb = take(late, 'spots');
    check(lb.length === 1 && lb[0].msg.spots.length === 4 && lb[0].msg.spots[0].call === 'OLD1AAA' && take(opener, 'spots').length === 2,
      'a second application gets its own hour back (60 minutes at most); the first one nothing twice');
    w.link.click({ call: 'OK1ABC', hz: 7012300.4, mode: 'CW', band: '40m' });
    const c = take(opener, 'click');
    check(c.length === 1 && c[0].msg.call === 'OK1ABC' && c[0].msg.hz === 7012300 && c[0].origin === APP && take(late, 'click').length === 0,
      'the spot picked goes to the application that wants clicks, not to the other');

    w.say(opener, APP, { ionospotter: 1, type: 'tune', hz: 7012300, mode: 'CW' });
    w.say(opener, APP, { ionospotter: 1, type: 'tune', hz: 14012300, mode: 'nonsense' });
    w.say(opener, APP, { ionospotter: 1, type: 'tune', hz: 'x' });
    await flush();
    const t = take(opener, 'tuned');
    check(tuned.length === 2 && tuned[0][0] === 7012300 && tuned[0][1] === 'CW' && tuned[1][1] === '' && t.length === 3 &&
          t[0].msg.ok === true && t[1].msg.ok === false && /band/.test(t[1].msg.why) && t[2].msg.ok === false,
      'tune reaches the page (a mode it does not know as none); what cannot be shown is answered with why');

    w.srv.spotsStatus = 401;
    await w.tick();
    await w.tick();
    check(take(opener, 'error').length === 1 && take(opener, 'error')[0].msg.error === 'login' && w.link.state().error === 'login',
      'the spotter wants a sign-in: said once');
    w.srv.spotsStatus = 200;
    await w.tick();
    check(take(opener, 'spots').length === 3 && take(opener, 'spots')[2].msg.spots.length === 0 && w.link.state().error === '',
      'the spots come again: an (empty) spots message says so');

    w.say(late, APP, { ionospotter: 1, type: 'bye' });
    check(w.link.state().peers.length === 1, 'bye: unlinked');
    opener.closed = true;
    await w.tick();
    check(w.link.state().peers.length === 0 && w.pending() === 0, 'a closed window is dropped, and with nobody linked the asking stops');
  }
  // 3. the bridge
  {
    const parent = win();
    const w = world({ origins: [APP, 'https://log.example'], bridge: true, parent });
    await flush();                                    // link.html starts it by itself
    check(take(parent, 'ready').length === 2 && parent.got[0].msg.role === 'bridge' && parent.got.map((g) => g.origin).join() === `${APP},https://log.example`,
      'the bridge starts by itself and says "ready" to its parent, once for each listed origin');
    w.say(parent, 'https://log.example', { ionospotter: 1, type: 'hello' });
    await flush();
    const h = take(parent, 'hello')[0];
    check(h && h.origin === 'https://log.example' && h.msg.role === 'bridge' && h.msg.send.join() === 'spots' && h.msg.accept.length === 0,
      'its hello: a bridge, spots only, takes nothing');
    w.say(parent, 'https://log.example', { ionospotter: 1, type: 'tune', hz: 7012300 });
    await flush();
    check(take(parent, 'tuned').length === 1 && take(parent, 'tuned')[0].msg.ok === false, 'tune to a bridge: answered no');
    const i = w.srv.asked.findIndex((u) => u.startsWith('api/spots'));
    check(i >= 0 && /^[0-9a-f]{24}$/.test(w.srv.headers[i]['X-Sk-Seat'] || ''), 'the bridge asks with a seat id of its own ([access])');
  }
  // 4. any origin
  {
    const a = win(), b = win();
    const w = world({ origins: ['*'], opener: a });
    await w.link.start({ role: 'page' });
    await flush();
    w.say(a, 'http://one.example', { ionospotter: 1, type: 'hello' });
    w.say(b, 'https://two.example', { ionospotter: 1, type: 'hello' });
    await flush();
    check(take(a, 'ready')[0].origin === '*' && take(a, 'hello')[0].origin === 'http://one.example' && take(b, 'hello')[0].origin === 'https://two.example',
      '"*": "ready" to anyone, each answered at its own origin');
  }
  console.log(failed ? `link-js: ${failed} FAILED` : 'link-js: PASS');
  process.exit(failed ? 1 : 0);
})();
