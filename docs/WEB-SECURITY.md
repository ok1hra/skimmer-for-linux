# The web page on a public address

Can the skimmer's page (`[status] http_port`, default 8074) be reachable
from the internet? Yes — for watching. Managing it stays on the machine,
behind the manager's password. This file is the rule set and why; it
comes from the audits of 2026-11-19 and 2026-12-03. What the system around
it should do (its own user, a sandbox, a firewall, a proxy) is in README.md,
"Running it on a public address".

## Who is a manager

A request may manage the skimmer only when all four hold:

1. its address is in `[web] settings_from` (default `127.0.0.1,::1`);
2. no proxy forwarded it — it carries none of `X-Forwarded-For`,
   `Forwarded`, `X-Real-IP`, `Via`;
3. its `Host` is this machine: an IP address, `localhost`, the host name,
   or the host name with `.local`, `.lan`, `.home`, `.localdomain`,
   `.home.arpa` (`src/headless/web.c`, `host_ok`);
4. it carries the manager's session cookie (`skm`, HttpOnly,
   SameSite=Strict, 14 days, HMAC-SHA256 with `<state>/manager.key`) — it
   signed in with the manager's password (`src/headless/manager.c`; Dan,
   2026-12-03).

Everyone else is a viewer. A manager's request another site's page made
(`Sec-Fetch-Site` other than `same-origin`/`none`) is refused — every POST
and the managers' GETs (the LAN search held the main loop 0.8 s for an
`<img>` on any page opened on this machine).

**Why the password** (2026-12-03): rules 1–3 judge the connection, and a
TCP tunnel (`ssh -R`, frp, ngrok's TCP, socat, Docker's userland proxy)
brings every visitor from 127.0.0.1 without a header to tell — the whole
internet was a manager. The password is kept as scrypt (N=2^15, r=8, p=1)
in `<state>/manager.pw` (0600), never in the config. Until one is set, a
setup code (10 characters, in the log and in `manager-setup.code`, 0600)
must come with the first: whoever reads the machine's log or state may set
it, a stranger who found the page first may not. `--set-password` sets it
on the console; a new password makes a new session key (everyone signs in
again), and a running process takes a changed file at once. Wrong
passwords and codes: 5 a minute from one address, 30 in all, then 429.
`POST /api/manager` (login, logout, set) needs rules 1–3 and this page's
Origin; `GET /api/manager` says whether this client may sign in, whether a
password is set and whether it is signed in (the setup code's file only to
one that may).

## Who must sign in

With `[visitors] login=true` (the default), a viewer that is not **free**
signs in with a callsign before it gets any data. Free is a manager, or a
client whose address is in `[visitors] free_from` (default: the private
networks, loopback, link-local) and that no proxy forwarded — through a
proxy every visitor signs in, the same reason a proxy never makes a
manager. A visitor that has not signed in gets the page itself (HTML, JS,
CSS, fonts, the map's data, so the sign-in form can show) and nothing else:
`status.json`, `stats.json`, `/api/spots`, `/api/wspr`, `/api/ft8` and `/api/voacap` answer 401 `{"error":"login"}`,
the waterfall's socket is closed with "login".

A client from outside — not free in the sense above, signed in or not, and
whether sign-in is on or off — gets no machine readings either: in
`status.json` the CPU (total and per mode), IQ lost and packets/s are
`null` (the workers' status the hub passes on too), and in `stats.json` the
`cpu`, `cpu_cw`, `cpu_rtty` and `lost` series are `null`; the page leaves
those out (Dan, 2026-11-20: how hard the box runs is nobody else's
business). The CPU temperature and the thermal guard's temperatures go to
everyone (Dan, 2026-11-21): the visitor sees why the guard took bands OFF. `[feed] address` — the telnet address the
header shows — goes to everyone on purpose, added after the address
rule, so an IP:port written there reaches the visitor as written. `rtty_palette` — the
RTTY palette's settings (`[rtty_palette]`: numbers and switches, nothing
about the machine) — goes to everyone the same way.

The callsign is checked on the server (`src/headless/visitors.c`): 3 to 15
characters of A–Z, 0–9 and `/`, at least one digit and one letter. It comes
back as an HttpOnly, SameSite=Strict cookie `skv=CALL.ISSUED.HMAC` valid 30
days, signed (HMAC-SHA256) with a key made once in the state directory
(`visitor.key`, 0600). A forged, altered or expired cookie is refused; the
skimmer keeps no session table, so a restart signs no one out.

This is an introduction, not a password: anyone may type any callsign. It
keeps the page from being scraped anonymously and gives the station a log
of who watched.

`POST /api/visitor` is the one POST open to viewers — it must be, a visitor
is not a manager. It still refuses a page from another origin (the Origin
check every POST has), takes a body of at most 256 bytes (judged by its
length before it is read), 10 sign-ins a minute from one address (through
a proxy: one address and what the proxy says it forwarded for), 300 in
all, and changes nothing but the caller's own cookie. At most 5000 visits
are kept open at once, 200 frequencies each. A refused sign-in is logged at most 30 times a minute,
the rest only counted, so a script cannot fill the disk.

The logs (state directory, rolled to `.1` at 5 MB each): `visitors.tsv` — a
line a visit: start, end, seconds, call, the connection's address, what a
proxy said it forwarded for (its word, never used for a decision), the
waterfall windows and audio frequencies watched for 10 s or more;
`visitors-failed.tsv` — time, address, forwarded-for, what was typed
(control characters escaped, 32 characters at most), why. The sign-in form
tells the visitor what is logged. Managers read both in the Log tab
(`/api/visitors`). Since 2026-11-21 (Dan) Statistics lists the visitors
under its table from the same endpoint, by who asks: at home (a manager, an
address in free_from without a proxy) the whole log — addresses, what was
watched, the refusals; from outside, signed in, only the calls of the last
24 h with their start and how long they stayed (no address, nothing
watched); not signed in, 401.

## What a viewer gets

| | viewer | manager |
|---|---|---|
| Status (map, DX cluster, bands), Statistics, Waterfall with audio | yes | yes |
| Settings and Log — in the menu and in the page's HTML | no (cut out on the server) | yes |
| `GET /api/config`, `/api/log`, `/api/spotters`, `/api/skimsrv` (CW Skimmer's band keys from its SkimSrv.ini on this PC — never its [User]), `/api/update` (the running AppImage's path, the update state), `/api/redpitaya` (the managed board: its addresses, what it runs, the agent's status), `/api/goodcalls` (how many good calls the list and the file add, the database's size; `?text=1` the file itself, for the setup's export), `/api/speedtest` (the last connection test: speeds, M-Lab's server town) | 403 | yes |
| every `POST` (config, import, restart, rollback, DeepCW fetch, `/api/update`: check, install, back to the kept version; `/api/redpitaya`: connect, install, uninstall, inputs; `/api/phase`: a phased band's combiner mode, live — the waterfall's Φ, for decoding too; `/api/goodcalls`: the good-calls file's text, 8 MB at most, callsigns only taken, or remove=1; `/api/speedtest`: a connection test with M-Lab's ndt7, one at a time — it reaches the internet, so managers only) | 403 | yes |
| `POST /api/visitor` (sign in with a call, sign out) | yes (same origin) | yes |
| `POST /api/seat` (`leave=<id>`: a window closed, its seat given back — the page's beacon; only a seat of the same address and id, never one holding a waterfall socket) | yes (same origin, 256 B) | yes |
| `GET /api/banner` (the page's words, `[page] banner_text`, and whether a picture is uploaded), `GET /banner.img` (that picture, else the built-in block diagram) | yes — before signing in too: the sign-in shows them | yes |
| `POST /api/banner` (upload the page's picture: PNG, JPEG, WebP or GIF by its first bytes, never SVG — it could carry a script on this origin —, 4 MB at most; `?remove=1`) | 403 | yes |
| `/api/visitors` (the visitors' log) | from outside: the last 24 h's calls, start and length only (signed in); from the LAN (free_from): whole | yes |
| `status.json` | without addresses, file paths and the `SKIM_*` values; from outside also without the CPU load and lost | whole |
| `stats.json` | yes (from outside: once signed in, without the CPU load and lost series) | yes |
| `/api/spots`, `/api/wspr` (the WSPR stations of 24 h: calls and locators heard on the air), `/api/ft8` (the FT8/FT4 messages of 15 min as heard on the air — calls, locators, reports; the page escapes them), `/api/phase` (a phased band's line: one number a channel, the mode — no address, no machine reading), `/api/phase_hist` (its history: the same numbers by the minute), `/api/voacap` (the VOACAP prediction: REL/SNR/MUF numbers a DXCC, band and hour, the DXCCs' map points, the month and SSN — nothing of this station's place but what the prediction itself is; the page works out distance and bearing from the centre it already has), `/ws/waterfall` | yes (from outside free_from: once signed in) | yes |

The station's locator goes to a viewer as its square only — the first
four characters (JN18), in `status.json` and `/api/spots` (and
`status.json`'s `wspr` and `pskreporter` blocks, for a manager too: the
Settings form has the whole one): a six-character locator is a few kilometres, nearly an address. A manager
gets it whole there too. The map's centre goes apart, as numbers
(`/api/spots` `centre`, 2026-11-28 at Dan's request — a map on the square's
centre sat up to ~70 km off the station): the locator whole to a manager
and the LAN, from outside the centre of its cell of 3 × 3 subsquares
(15' × 7.5', ~18 × 14 km at 50° N; at most ~8 km off). The map is right to
a few pixels, and neither the page nor its data say the subsquare.

Each answer carries a Content-Security-Policy (the page's own scripts,
styles, fonts; sockets to the `Host` asked for only; no framing),
`X-Frame-Options: DENY`, `X-Content-Type-Options: nosniff` and
`Referrer-Policy: no-referrer`. One answer may be framed, by the pages named
and no other: `link.html`, the bridge of the link to another web application
(`[link] origins`, off by default — [LINK.md](LINK.md)); it goes out with
`frame-ancestors <those origins>` and without `X-Frame-Options`, which knows
no list. The bridge has no settings and no sign-in on it, and it hands a
listed page only what the spotter's own page would show that browser: its
requests are the spotter's ordinary `/api/spots` and `status.json`, with the
sign-in, the seats and the cuts of this page. `GET /api/link` (the listed
origins, the application to open) is for everyone — the bridge's header says
the same. With `origins = *` any page a visitor has open can frame the
bridge and read that browser's spots; the page itself stays unframable. The waterfall's WebSocket refuses a page
from another origin. At most 8 waterfall viewers and 4 listeners at once,
3 sockets from one address outside free_from.

## What one client may hold

(2026-12-03; `web.c`, `rbn_feed.c`, `discovery.c`)

- **Seats** (`[access]`, 2026-12-04, Dan): a window of the page from
  outside free_from (the manager and the LAN are never counted) holds a
  seat — its id from the page (`X-Sk-Seat`, `?seat=` on the waterfall's
  socket; letters, digits, `-`, `_`, 40 at most; none = one for the
  address), counted under the address and a proxy's word. `per_ip` (1)
  windows an address, `users` (20) in all, `max_min` (0 = no limit)
  minutes each, `busy_min` (5) while every seat is taken and someone was
  refused in the last 30 s — the oldest seat first, one at a time. A seat
  not asked for 30 s is free; a socket keeps it. A refused window gets
  429 `{"error":"seat","why":"ip"|"full"|"time",…}` (a socket closes with
  `seat:<why>`) and the page explains why, with the project's link; a
  seat whose time ran out is told so for an hour, the page comes back as
  a new window on a click. 4096 seats at most. An id is the page's word
  only: a client that makes up ids gets no more than per_ip from its
  address — a proxy's word splits that, as for the waterfall's sockets.

- **Bodies** are judged by their length before they are read (libsoup's
  early handler): `/api/visitor` 256 B, `/api/manager` 1 kB, `/api/banner`
  4 MB, a manager's other POSTs 1 MB, everything else none; a body without
  a length (chunked) is refused (411); a POST other than these two from a
  client that is not the signed-in manager is refused before its body. The
  audit sent 1.5 GB to `/api/visitor` and the process grew by 2.5 GB.
- **Connections** are accepted by `web.c`, not libsoup's listener: 1024 at
  once, 24 from one address (loopback has no limit: a proxy on this
  machine limits its own); a request must be read whole within 15 s and
  answered within 120 s — the waterfall's socket excepted (half-open
  connections were kept for ever). The listen backlog is 128.
- **The telnet feed**: 64 clients, 8 from one address (loopback: no
  limit — the RBN Aggregator), a line of 512 B at most, a call within
  60 s (500 MB without a line break grew the process by 500 MB).
- **Discovery** (UDP 8075) answers the private networks only (10/8,
  172.16/12, 192.168/16, loopback, link-local, 100.64/10): 14 bytes asked, up to 8 kB answered — a reflector for anyone's
  flood, with the radio's address and the host's name.

The Red Pitaya's root password (`POST /api/redpitaya` action=connect) is
the one secret a form carries: it is typed once, used for one ssh run that
puts the skimmer's own key on the board, and never stored — the job keeps
a copy only until that run ends (then wiped), ssh gets it from its askpass
(this binary, over a 0600 unix socket checked for this user), never in
argv, the environment or a file. It crosses the LAN in plain HTTP like the
rest of a manager's form; type it at the machine or through the SSH tunnel
below when that matters. After that only the key (`<state>/rp/`, 0600)
reaches the board.

## Publishing it

- **Forward the port directly** (router → this machine's 8074). The
  skimmer then sees each visitor's own address, and they are viewers.
- **A reverse proxy is fine as long as it sends `X-Forwarded-For`** —
  Caddy and Apache's `mod_proxy` do by default; **nginx does not**: add
  `proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;` and
  `proxy_set_header Host $host;` (the waterfall's socket compares the
  page's origin with the Host), and for the socket `proxy_http_version
  1.1;` with the `Upgrade` and `Connection` headers. The skimmer then treats every request through it
  as a viewer, the manager's own included. Manage the skimmer
  on the machine itself, or through an SSH tunnel:
  `ssh -L 8074:127.0.0.1:8074 <host>`, then `http://localhost:8074/`.
- **A proxy that strips those headers** would make every visitor
  127.0.0.1 — a manager. Do not run one.
- Never put a public network in `settings_from`.
- There is no TLS in the skimmer: for `https://`, a proxy does it (with the
  headers above), and the page's socket follows (`wss:`).
- **Never a TCP tunnel** (`ssh -R`, frp, ngrok's TCP, socat, Docker's
  userland proxy on 127.0.0.1): every visitor comes from 127.0.0.1, an
  address that may manage — only the password stands then.

## What the audit of 2026-12-03 found (all fixed)

Tested on a mock instance from an address outside free_from:

- **Bodies read whole before any check**: 1.5 GB to `/api/visitor` →
  +2.5 GB resident. Now refused from their length (above).
- **The telnet feed kept a line without end**: 500 MB → +510 MB, no client
  limit, no login timeout.
- **Discovery answered the internet** (amplification ~43×, the radio's
  address).
- **Half-open connections kept for ever** (1100 held over 70 s).
- **A manager by address only**: a TCP tunnel made everyone one; any page
  open on this machine could make the costly managers' GETs. Now the
  password and `Sec-Fetch-Site`.
- **Anyone who typed a call could take every waterfall seat**, sign in
  without limit and grow the visits table without bound.
- **`status.json`'s rules named the keys of their day**: a new key with an
  address, an IPv6 address or a LAN name (`.local`) would have gone out.
  Now any key ending in host/addr/dir, IPv6 and LAN names too.
- **The error answers were not JSON** with a non-ASCII reason
  (`g_strescape` → octal escapes).
- **The updater ran a downloaded AppImage (`--version`) on the strength of
  the digest GitHub publishes** — whoever could publish a release could run
  anything on every IonoSpotter. Now a minisign signature with a key built
  in, checked before the file is ever run.
- **The libraries facing the network were frozen in the AppImage** (GLib,
  libsoup, curl, OpenSSL from the build's Debian 12): now the system's.
- **The ssh host** could have been read as an option (`--` now; a
  leading `-` refused).
- **The service ran as the user** (with its SSH/GPG keys and GitHub
  token): README.md now describes its own user, a sandbox and a firewall.

Not changed, on purpose: the Red Pitaya's root key stays with the program
(Settings → Receiver → Red Pitaya needs it); the spots, the statistics and the
waterfall stay public by nature.

## What the audit of 2026-11-19 found (all fixed)

- **DNS rebinding.** A site whose name resolves to 127.0.0.1, open in a
  browser on the skimmer's machine, was "this page" to the Origin check
  (its Origin matched its own Host) from a local address — it could change
  and restart the config. Fixed by the Host rule (3).
- **A reverse proxy on the same machine** made every visitor 127.0.0.1, a
  manager. Fixed by rule (2).
- **The config, the log and the LAN search were open to all.** The config
  shows the network's layout, the log the machine's paths; the LAN search
  holds the main loop 0.8 s per call — repeated from outside, it stalls the
  skimmer. Now 403 for viewers.
- **`status.json` told about the LAN and the machine**: the radio's
  address (also inside the status text), the peers' and workers'
  addresses, file paths with the user's name, the environment switches.
  Viewers get it without them (`status_public` in `headless_main.c`).
- **A peer's feed could put markup on the page**: a spot's mode was taken
  as written and shown as HTML. The skimmer keeps letters and digits only;
  the page escapes calls, modes and countries everywhere they are shown.
- **`stats.json` was computed afresh for every request** — up to two years
  of rings each time. The same question within 20 s now gets the same
  answer.

Not changed, on purpose: the spots, the statistics and the waterfall are
public by nature; the waterfall and its audio cost CPU (about 0.3 % of a
core a band, ~1–2 % a listener) and are capped by the viewer and listener
limits above.
