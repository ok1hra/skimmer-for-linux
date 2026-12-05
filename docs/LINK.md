# The link: IonoSpotter's page and another web application, in the browser

A logger, a rig control, a contest dashboard — a web application open in the
same browser as IonoSpotter's page — gets the spots from it and the spot its
user picks there, and may ask the page to show a frequency. The two **pages**
talk to each other; neither server knows of the other, none needs a route to
the other, and nothing is stored anywhere (Dan, 2026-12-05).

Off until an application is named: Settings → Spots out → Link, or

```ini
[link]
# the applications that may: each origin as the browser's address bar has it
origins = https://log.example.org http://192.168.1.20:8080
# an application the page's header opens in a window of its own (optional)
app = https://log.example.org/
```

`origins = *` answers any page: the spots then go to whatever page asks for
them. The application under `app` may link without being listed.

## Why messages between windows

A page cannot read another origin's page, its storage or its requests — the
browser's same-origin rule. What two origins have in common:

| way | verdict |
|---|---|
| `window.postMessage` to a window the page holds (a frame it made, a window it opened, its opener) | **used**: the one channel between origins that browsers give, each message carrying its sender's origin |
| `BroadcastChannel`, a `SharedWorker`, `storage` events | one origin only; and inside another site's frame the storage is partitioned, so not even IonoSpotter's own frame and tab meet there |
| the application's script fetching IonoSpotter's `/api/spots` (CORS) | that is the application talking to IonoSpotter's *server*: it needs the server reachable under one name from every page, an https application cannot ask an http spotter at all, and a visitor's sign-in does not travel |
| the servers talking (the telnet feed, a peer) | exists (`[feed]`, `[peers]`) — but it is the servers, and it knows nothing of what the user picks on the page |

## The two ways to link

**1. One window opens the other** — the page as it is, with everything it does.

- IonoSpotter opens the application: `[link] app`, the link in the page's
  header (`app log.example.org`).
- or the application opens IonoSpotter: `window.open('http://spotter:8073/')`.

The page sends the spots and the spot picked, and shows a frequency it is
asked. It works between http and https, and for a visitor signed in to the
spotter. Both windows must stay open; a browser slows a tab in the background
(timers down to one a minute after a while), so the spots may then come in
bunches.

**2. The bridge in a frame** — `link.html` of the spotter in an `<iframe>` of
the application (a hidden one will do). The bridge is the spotter's own small
page: it asks for the spots as the page does and posts them to its parent.
IonoSpotter's page need not be open. Its limits are the browser's:

- an **https** application cannot frame an **http** spotter (mixed content) —
  use way 1, or serve the spotter over https;
- a spotter that asks its visitors to **sign in** gives the bridge nothing
  from outside its `[visitors] free_from` (a frame of another site gets no
  cookie): the bridge answers `error: "login"` — use way 1;
- the spots only: there is no page to pick a spot on or to show a frequency.

Only `link.html` may be framed, and only by the listed applications (its
`Content-Security-Policy: frame-ancestors`); the page itself — Settings above
all — stays unframable by anyone.

## The messages

Every message is a plain object with `ionospotter: 1` (the protocol's
version) and a `type`; anything else is left alone. The link answers only a
listed origin and addresses every message to that origin alone
(`postMessage`'s `targetOrigin`). An origin not listed gets no answer at all —
the spotter's page says who knocked (Settings → Spots out → Link, and the
browser's console).

From the link to the application:

| type | fields | when |
|---|---|---|
| `ready` | `role`: `"page"` or `"bridge"` | once the link has loaded, to its parent and its opener (and to the application it opened, until that says hello). The message's own `origin` is the spotter's: answer there |
| `hello` | `role`, `version` (IonoSpotter's), `spotter`: `{call, locator}`, `bands`: `[{band, lo_hz, hi_hz}]`, `send`: what this link sends (`["spots", "click"]`, a bridge `["spots"]`), `accept`: what it takes (`["tune"]`, a bridge `[]`) | the answer to the application's `hello` |
| `spots` | `spots`: an array, oldest first; `backlog: true` on the first one | after `hello` the minutes asked for, then each new spot within ~10 s. An empty array after an `error`: the spots come again |
| `click` | `call`, `hz`, `mode`, `band` | the page's user marked a row of the DX cluster or pressed its speaker (way 1 only) |
| `tuned` | `hz`, `ok`; `why` when not | the answer to `tune` |
| `error` | `error`: `"login"` (the spotter wants a sign-in), `"seat"` (it has no place for another window, `[access]`), `"offline"`; `text` | once, when the spots stop coming |

A spot:

```js
{ t: 1796480000,        // when, Unix seconds
  call: "OK1HRA", hz: 7012300, mode: "CW", band: "40m",
  snr_db: 21,           // as the page shows it
  cq: true,             // false: heard, not calling CQ
  speed: 28,            // CW: WPM, RTTY: baud; absent otherwise
  msg: "CQ OK1HRA JO70",// a digital mode's message; absent otherwise
  source: "worker-2" }  // a worker's or a peer's name; absent: the spotter's own
```

`mode` is one of CW, RTTY, FT8, FT4, JS8, WSPR, JTTY. Every spot the page
shows goes out — also those the telnet feed leaves out (not calling CQ:
`cq: false`).

From the application to the link:

| type | fields | |
|---|---|---|
| `hello` | `app`: its name (shown on the spotter's page), `want`: `["spots", "click"]` or a part (default both), `minutes`: how far back the first `spots` goes, 0–60 (default 0: only what comes) | first, and again to change what it wants |
| `tune` | `hz`, `mode` (optional) | way 1: the page opens the waterfall on that frequency and listens there. Answered with `tuned` — `ok: false` outside the bands received |
| `bye` | | unlink (a closed window unlinks by itself) |

Up to 8 applications at a time on one page or bridge.

## A client

```js
let link = null, origin = '';
addEventListener('message', (ev) => {
  const m = ev.data;
  if (!m || m.ionospotter !== 1) return;
  if (ev.origin !== 'http://spotter.lan:8073') return;   // the spotter you mean, no other page
  if (m.type === 'ready') {
    link = ev.source; origin = ev.origin;
    link.postMessage({ ionospotter: 1, type: 'hello', app: 'MyLog', minutes: 15 }, origin);
  } else if (m.type === 'spots') {
    for (const s of m.spots) addToBandmap(s);
  } else if (m.type === 'click') {
    rig.tune(m.hz, m.mode); log.prefill(m.call);
  }
});
// way 2: <iframe hidden src="http://spotter.lan:8073/link.html"></iframe>
// way 1: window.open('http://spotter.lan:8073/')        — or be opened by the spotter's header link
// later: link.postMessage({ ionospotter: 1, type: 'tune', hz: 7012300, mode: 'CW' }, origin);
```

Check `ev.origin` on your side as the link does on its own: any page that
holds your window may post to it. `docs/link-demo.html` is this client as a
whole page — serve it from any web server (a `file://` page has no origin to
list), name that server under `[link] origins`, and try both ways.

## In the code

`web/link.js` is the link for both ways (`IonoLink`: the page starts it as
`page`, `web/link.html` as `bridge`); `GET /api/link` gives it the origins
(`web.c`, `skim_hd_web_set_link` — also `link.html`'s `frame-ancestors`),
`[link]` is read by `config.c` (`skim_hd_config_origin`: an origin as a
browser writes it). The page's part: `app.js` (`linkTune`, the header's
link), `dxc.js` (`sk-spot`: the row picked). Gates: `link-js` (the protocol
between made-up windows: who is answered, what goes out once), `config`
(origins), `headless-mock` (`/api/link`, the framing headers).
