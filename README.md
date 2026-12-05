# IonoSpotter — multi-mode, multi-band phased SDR spotter with neural decoders and a web receiver, for Linux

<img src="docs/cw-skimmer.jpg" alt="IonoSpotter" width="100%">

*IonoSpotter was called Skimmer for Linux (`skimmer-headless`) until
v0.9.3; it was renamed in v0.10.0, December 2026 — see the release notes.*

## Your own IonoSpotter — what you need

<!-- the Red Pitaya's photo: docs/red-pitaya.jpg (Dan's board, to be added) -->

1. **A Red Pitaya STEMlab 122.88-16 SDR** — the receiver. Pavel Demin's
   `sdr_receiver_hpsdr` on its card is enough to start; IonoSpotter can
   install its own agent and bitstream on it later, from the web page.
2. **An HF antenna** into its IN1 — a wideband receive antenna is fine — and,
   for two-antenna phasing, a second one into IN2. A low-pass filter
   (≤ 30 MHz) in front of the inputs keeps strong FM and TV signals out.
3. **An Ethernet cable** from the Red Pitaya to the PC, in the same subnet
   (gigabit for more than a few bands; not Wi-Fi). **Reserve its addresses
   on your DHCP server** (your router: "DHCP reservation" / "static lease",
   by the board's MAC address): the Red Pitaya takes its address by DHCP,
   and with IonoSpotter's agent it has two — IP A (eth0) and IP B (a second
   MAC on the same port). An address that changes after a reboot or a lease
   leaves the configuration pointing at nothing. `--find-radios` (or Settings
   → Receiver → Find Red Pitayas) lists both with their MACs.
4. **A Linux PC** (x86_64, Debian 12/13 or Ubuntu) — a mini-PC is enough for
   CW and RTTY on eight bands; the neural CW v4 and many bands want more
   cores.
5. **One command to install it**: the [installer](#install) puts in the
   libraries, the AppImage, the manager's password and the service.
6. **Your call and locator** — the setup guide on the web page asks for
   them, then for the bands and modes.

That is all: no Windows, no GPU, no cloud. Everything runs on your PC; its
web page (`http://<the PC>:8074/`) shows the spots, the map, the waterfall
with audio and the settings.

A CW, RTTY and digital-mode spotter that runs as a server: it takes up to sixteen
bands at once straight from a **Red Pitaya** SDR, decodes every signal on
them, and puts the spots out on a **telnet feed** (DX cluster format) and to
the **Reverse Beacon Network**. Everything is seen and set from a **web
page** — no desktop, no Windows, no GPU. The aim is the performance of the
legendary CW Skimmer Server by VE3NEA (TNX!).

*Built on the foundations of the Linux skimmer by Richard, OK1BR (a GTK4
desktop application, TCI client) — TNX! This fork by Dan, OK1HRA, has
grown far from it:*

- **Its own CW decoder, v3.1** — the classical decoder plus a weak-signal
  path (carrier detector, matched filter, calibrated likelihoods) and a
  call reader that confirms MASTER.SCP calls in the audio, with precision
  rules against busts; tuned on live air against CW Skimmer Server. No
  neural network, low hardware needs. **v4.1 DeepCW** is the neural option
  for a machine with compute to spare: e04's DeepCW v2 narrow network on
  the CPU, built in — 3–5 dB deeper than v3, far better in fading.
- **Red Pitaya direct** (HPSDR Protocol 1, Pavel Demin's
  `sdr_receiver_hpsdr`): up to 8 receivers, 48/96/192 kHz, automatic
  discovery, clock correction — no other program in between.
- **RTTY beside CW** on the same bands (45.45 Bd).
- **A web interface**: an azimuthal map, the bands with a heat map of the
  continents heard and a DX cluster of the last half hour — one set of
  filters for all of them —, two years of statistics (spots, decoders, CPU
  and its temperature), a live **waterfall** of any band with audio and an
  S-meter, and all the settings — usable from afar, with the settings
  locked to the machine itself.
- **The feed**: RBN-grade call validation, a learned feed gate, a callsign
  filter (IP-rotator's DX filter, bad calls by prefix, call or country,
  and one that drops the busts of your own call), an RBN Aggregator port, and a daily archive of every spot.
- **Several PCs, one radio**: a hub passes bands to worker PCs and merges
  other skimmers' feeds into its own.
- **One file to run**: an AppImage for x86_64 Linux, and a systemd user
  service in one command.

## Quick start guide

**What you need**

- **A Red Pitaya** running Pavel Demin's `sdr_receiver_hpsdr`
  ([red-pitaya-notes](https://github.com/pavel-demin/red-pitaya-notes)). It
  is the only supported radio.
- **A wired network** to it. Automatic discovery works only in the same
  subnet.
- **A big enough UDP buffer** on the Linux machine: the kernel's default
  (`net.core.rmem_max`, 208 kB on Debian) holds only ~30 ms of the Red
  Pitaya's streams, and a short hiccup of the PC loses IQ. Set it once as
  root — `--install-service` offers to, and the web page reminds you while
  it is too small ([Install](#install)).
- **An x86_64 Linux machine** with glibc 2.36 or newer and the system's
  GLib, libsoup 3, libcurl and OpenSSL (the installer puts them in). Debian
  12 and 13 are tested; Debian 13 is the reference.

**Steps**

1. Install it with the [installer](#install) (Debian, Ubuntu): the system's
   libraries, the AppImage in `~/ionospotter/`, the manager's password, the
   service if you want it. Or by hand: the libraries (`sudo apt install
   libglib2.0-0t64 libsoup-3.0-0 libcurl4t64 libssl3t64`; on Debian 12
   without `t64`), then `ionospotter-*-x86_64.AppImage` from the
   [latest release](https://github.com/ok1hra/ionospotter/releases/latest),
   `chmod +x`.
2. `~/ionospotter/ionospotter-x86_64.AppImage --find-radios`. It should
   list your Red Pitaya as idle.
3. `~/ionospotter/ionospotter-x86_64.AppImage` — the first run writes
   `~/.config/ionospotter/headless.ini` and starts skimming eight bands
   (160–10 m), CW and RTTY.
4. Open `http://localhost:8074/`. Without a manager's password the page
   asks for one first, with the setup code from the program's log (or
   `--set-password` on the console) — Settings, the log and every change
   need it ([how](#settings-and-the-managers-password)). Then **Settings**:
   set your call. The telnet feed stays off
   without it. Then click *Save and restart*.
5. Point a logger or cluster client at `telnet localhost 7300`.
6. After a while, correct the Red Pitaya's clock (`clock_ppm`). See
   [First start](#first-start).
7. Choose how it runs. Started by hand in a terminal, it runs until Ctrl+C
   or until the terminal closes. As a systemd user service it starts at boot,
   comes back by itself after a crash or a lost stream, and logs to the
   journal (`--install-service`, [As a service](#as-a-service)).

**Limits — hardware (Red Pitaya)**

- **One Red Pitaya, up to 8 bands**, one receiver per band. All bands share
  one sample rate, which is also the width each band covers around its centre:
  48, 96 (default) or 192 kHz.
- **One client at a time.** The skimmer takes only an idle Red Pitaya and
  takes a busy one only with `--take-over`. If another program (Quisk, CW
  Skimmer Server) takes the radio over, the stream is lost; the skimmer
  keeps running and tries the radio again every minute, and its page shows
  every visitor that the receiver is offline and why.
- **The antenna input** (IN1/IN2) of each receiver is chosen on the Red
  Pitaya, on the `sdr_receiver_hpsdr` command line. The skimmer cannot set it.
- **The clock is off by a few ppm** and must be corrected in the config.
  Uncorrected, 4 ppm puts 10 m spots ~110 Hz off, more than the RBN accepts.
- **Network:** 8 bands at 96 kHz are about 40 Mb/s of UDP, at 192 kHz about
  77 Mb/s. Over Wi-Fi, 192 kHz lost about 30 % of the packets.

**Limits — software**

- **The AppImage is x86_64 only** (glibc ≥ 2.36, the system's GLib,
  libsoup 3, libcurl and OpenSSL, FUSE or `APPIMAGE_EXTRACT_AND_RUN=1`).
  Other architectures, such as a Raspberry Pi, can only build from source,
  untested.
- **No GUI.** It has a web page and a console table. Settings can be
  changed only by the manager: from an address in `[web] settings_from`
  (default the machine itself; from elsewhere, an SSH tunnel) and with the
  manager's password.
- **Modes: CW and RTTY** (45.45 Bd, 170 Hz) only — no PSK and no other RTTY
  speeds.
- **CPU:** six 96 kHz CW bands used 70–85 % of one core on an i5-10210U.
  RTTY adds about 7.5 % of a core per band. CW v4 costs about 0.6 ms of CPU
  per keyed channel and second of audio on AVX2 (about three times v3 on a
  busy band); Settings → Decoders measures what this machine carries. The
  older DeepCW v1 decoder needs far more (about 3 % of a core per decoding
  channel).

----

> **This is a fork.** It is maintained by Dan, OK1HRA, from
> [OK1BR/skimmer-for-linux](https://github.com/OK1BR/skimmer-for-linux).
> Skimmer for Linux is the work of Richard Fakenberg, OK1BR; the fork has
> dropped its GTK application. Please report problems with the fork here,
> not upstream.

`ionospotter` takes IQ from one **Red Pitaya** running Pavel Demin's
`sdr_receiver_hpsdr` (HPSDR Protocol 1), up to 8 receivers at once, one band
each. Every band runs its own pipeline: a channelizer splits the band into
125 Hz channels, each channel runs a CW decoder (and, on the bands that ask
for it, a second pipeline decodes RTTY from the same IQ), and validated
callsigns go through a station table and a feed policy. The CQ spots of all bands go to
**one** telnet feed in the cluster dialect, the CW Skimmer Server model.
Status comes as a table on the console and as a web page with `/status.json`.

<p align="center"><a href="docs/block-diagram.svg"><img src="docs/block-diagram.svg"
alt="Block diagram: two antennas into the Red Pitaya (IN1 → IP A, IN2 → IP B), one Ethernet cable into ionospotter: the clients and the pairer, phasing (channelizers, the combiner per channel, band combine), the decoders, callsigns, the station table, the spot policy and the feeds; the waterfall and the digital modes on the band's own IQ; the product layer" width="100%"></a></p>

The way of the signal, step by step, and where each step is in the code:

1. **IQ in** — UDP from the Red Pitaya, conjugated (the wire is RF-inverted),
   clock correction: [`src/engine/hpsdr_p1.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/hpsdr_p1.c),
   [`src/headless/source_hpsdr_p1.c`](https://github.com/ok1hra/ionospotter/blob/main/src/headless/source_hpsdr_p1.c).
2. **Bands out** — each receiver's IQ to its band's pipelines, and to the
   waterfall, a worker PC or a recording when asked:
   `rx_iq_cb` in [`src/headless_main.c`](https://github.com/ok1hra/ionospotter/blob/main/src/headless_main.c).
3. **Channelizer** — the band in narrow complex channels (CW 125 Hz, RTTY
   250 Hz), each channel's noise floor and SNR:
   [`src/engine/channelizer.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/channelizer.c),
   [`src/engine/snr_meter.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/snr_meter.c); the pipeline
   itself: [`src/engine/pipeline.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/pipeline.c).
4. **Decoders** — CW v3.1
   ([`decode_cw_v3.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/decode_cw_v3.c),
   [`cw_reader.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/cw_reader.c)), CW v2
   ([`decode_cw_v2.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/decode_cw_v2.c)), DeepCW
   ([`decode_deepcw.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/decode_deepcw.c)), RTTY
   ([`decode_rtty.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/decode_rtty.c)).
5. **Callsigns read and validated** (MASTER.SCP, torn and fused reads):
   [`src/engine/callsign.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/callsign.c).
6. **Callsign filter** (Settings): `skim_hd_config_call_pass` in
   [`src/headless/config.c`](https://github.com/ok1hra/ionospotter/blob/main/src/headless/config.c).
7. **Station table** (snap 100 Hz, hold 30 s):
   [`src/engine/station.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/station.c).
8. **Feed policy** (CQ only, hearings, settle, fold, the learned gate):
   [`src/engine/feed_fold.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/feed_fold.c),
   [`src/engine/feed_gate.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/feed_gate.c).
9. **The feed** — all bands, peers and workers merged, duplicates dropped;
   the telnet cluster feed and the RBN Aggregator port:
   [`src/engine/rbn_feed.c`](https://github.com/ok1hra/ionospotter/blob/main/src/engine/rbn_feed.c),
   [`src/headless/peers.c`](https://github.com/ok1hra/ionospotter/blob/main/src/headless/peers.c). Every spot sent also
   goes to the web page ([`web.c`](https://github.com/ok1hra/ionospotter/blob/main/src/headless/web.c)), the statistics
   ([`stats.c`](https://github.com/ok1hra/ionospotter/blob/main/src/headless/stats.c)) and the archive
   ([`archive.c`](https://github.com/ok1hra/ionospotter/blob/main/src/headless/archive.c)).

The skimmer is **read-only towards the operator's radio**. The Red Pitaya is
the skimmer's own receiver: it sets that receiver's DDC centres, rate and
receiver count, never keys, and never takes a receiver another client is
streaming from unless told to (`--take-over`).

## What it does

- **CW**, decoded by decoder **v3.1** (the default: v2's soft-decision Viterbi
  decoder for stations it reads well, plus a weak-signal path with a matched
  filter on the carrier and a call reader that confirms MASTER.SCP calls in
  the audio, with the precision rules that keep its corrections from busting
  calls — [`docs/CW-V3.md`](docs/CW-V3.md)), by v2 itself (`cw:v2`,
  `[decode] engine=v2`), by the neural **v4.1 DeepCW** (`cw:v4`,
  `[decode] engine=v4`: e04's DeepCW v2 narrow network as a C forward pass
  on the CPU, its weights built in, with a call reader that confirms
  MASTER.SCP calls on the network's posteriors —
  [`docs/DEEPCW-V4.md`](docs/DEEPCW-V4.md)), or by **DeepCW v1** when an
  ONNX Runtime and its model are installed.
  The decoder and the RBN feed are tuned on live air against CW Skimmer
  Server (v0.6.0): IQ recorded beside live decoding was replayed and scored on
  the same antenna, and the winners became the defaults. Method, numbers and
  what was rejected: [`docs/LIVE-AIR.md`](docs/LIVE-AIR.md).
- **RTTY** (45.45 Bd, 170 Hz shift) beside CW on the bands that ask for it
  (`20m=14045500 cw,rtty`): a second pipeline on the same IQ, 250 Hz
  channels, its spots on the same feed as `RTTY … 45 BPS` (unless the
  matrix below keeps them off it). It costs about 7.5 % of one core per band
  at 96 kHz. `[decode] suppress_cw_on_rtty=true` keeps the band's CW
  decoders off the RTTY stations it copies (an FSK tone reads as junk CW);
  off until measured live. **DeepRTTY** (`rtty:deep` on a band, or
  `[decode] rtty_engine=deep` for all) reads RTTY with e04's neural network
  ([e04/DeepRTTY](https://github.com/e04/DeepRTTY), MIT) as a C forward pass
  on the CPU, its weights built in: about 4 dB below what the classic
  decoder copies, at about 1/75 of a core for each station it reads (the
  last 12 s every `[decode] rtty_deep_hop` seconds, 8 by default; a busy
  contest band takes one to two cores) — [`docs/DEEPRTTY.md`](docs/DEEPRTTY.md).
  Its spots are decided by the evidence extractor, as CW v4's (`[decode]
  rtty_extractor`, default `balanced`; `current` = the text extractor): on
  JARTS 2026 40 m 4 % of its spots were a caller on the runner's frequency,
  29 % with the text extractor — [`docs/EXTRACTOR.md`](docs/EXTRACTOR.md).
- **Which band decodes what, and when:** Settings → Bands & modes → *Modes and
  schedules* is a band × mode matrix (CW, RTTY, FT8, FT4, JS8, WSPR, JTTY; a
  new band has every mode on). In the file each `[bands]` line names its modes
  (`40m=7045500 cw:v4,rtty,ft8,ft4,js8,wspr,jtty`; `none` = received, nothing
  decoded), and `[schedule]` gives a band (`40m=`) or one of its modes
  (`40m.rtty=`) windows: UTC (`2000-0600`) or the sun at the station's
  locator (`sunset-60..sunrise+60`, `night`, `day`, `grayline`). A band
  whose modes are all off — ticked off or out of their windows — is not
  received (on IonoSpotter's own bitstream its slot is off too). JTTY follows the
  band's own window only (no `40m.jtty=` yet). A file whose
  lines name no digital mode is read as before (`[ft8] enabled` / `bands=`,
  `[js8] enabled` / `bands=`, `[wspr] enabled`). FT8, FT4, JS8 and WSPR
  report to PSK Reporter and WSPRnet under `[feed] call` and the first 4
  characters of `[station] locator`.
- **Where each mode goes:** Settings → Spots out → *Where the spots go* is a
  mode × destination matrix — the telnet feed (every mode), the RBN
  Aggregator's port (CW, RTTY), PSK Reporter (every mode but JTTY, which has
  no ADIF mode yet; FT8, FT4 and JS8 by default, CW, RTTY and WSPR when
  ticked — the CW and RTTY spots of this skimmer and its workers, never a
  peer's, each call once an hour a band), WSPRnet (WSPR) and the spot
  archive (every mode); a mode goes everywhere it can by default except
  CW/RTTY/WSPR to PSK Reporter. In the file:
  `[feed] telnet=`, `rbn=`, `pskreporter=`, `wsprnet=`, `archive=`, mode
  names comma-separated (`none` = nothing); a file without them is read from
  the switches of before (`[feed] rtty`, `[ft8]`/`[js8]` `feed` and `upload`,
  `[wspr] upload`). The web page shows every spot whatever is ticked. The
  uploads need `[feed] call` and `[station] locator` — without them nothing
  is sent, and the page and the log say so.
- **WSPR** beside it (Settings → Bands & modes → Modes): every WSPR-2
  frequency inside a band ticked for WSPR is decoded each even minute by WSJT-X's
  own decoder (built in as `ionospotter-wsprd`) from the same IQ — no extra
  receiver. The stations heard in the last 24 h are listed under
  Statistics, and they are on the map and in the DX cluster; the spots go
  to [WSPRnet](https://wsprnet.org) and the telnet feed (`WSPR -21 dB DE`)
  as the matrix says. At 96 kHz from each band's low edge
  this takes 160/80/40/30/17/12 m; 20, 15 and 10 m need 192 kHz or a centre
  of their own.
- **FT8 and FT4** beside it (Settings → Bands & modes → Modes; their settings in
  Settings → Decoders): every FT8/FT4 dial frequency inside a band
  ticked for them is decoded each cycle by WSJT-X's own decoders (built in
  as `ionospotter-ft8d`) from the same IQ. Each station that sends is a spot on
  the telnet feed once in 10 min a band and mode, at its own frequency
  (`FT8 -12 dB CQ`, `DE` for one not calling CQ) — never on the RBN
  Aggregator's port; the stations heard go to
  [PSK Reporter](https://pskreporter.info) as WSJT-X reports them (the
  matrix decides both). The waterfall's
  **FT8 palette** shows every message of a dial as WSJT-X's Band Activity.
  A busy band (FT8 + FT4, depth 2) costs about a fifth of a core (decoder
  and DSP), measured on recorded 20 m.
- **JS8** beside it (Settings → Bands & modes → Modes): every JS8 dial
  frequency inside a band ticked for JS8 is decoded
  in all four submodes at once — normal 15 s, fast 10 s, turbo 6 s, slow 30 s
  (the deepest, down to −28 dB) — by JS8Call-improved's own decoder (built in
  as `ionospotter-js8d`, one process a dial kept running so it combines repeated
  frames across periods). A heartbeat, a CQ or a directed frame names its
  sender: a spot once in 10 min a band (`JS8 -18 dB CQ`, `DE` for a directed
  frame), never on the RBN Aggregator's port. JS8 has only a 12-bit check, so
  a frame read with many errors is *deep*: its call is on the web page at
  once, on the telnet feed only once confirmed (a second decode within 30 min,
  MASTER.SCP, or confirmed on JS8 in the last 90 days); the confirmed
  stations go to PSK Reporter (the matrix decides both). The waterfall's **JS8 palette**
  shows what the frames say, put back together into messages (the compressed
  text too) as JS8Call shows them. All four submodes cost about 2.5 % of a
  core a band (the decoder) plus the DSP, measured on recorded 20/40/30 m.
- **JTTY** beside it (Settings → Bands & modes → Modes): WSJT-X 3.3's asynchronous
  keyboard mode (4-GFSK, 31.25 Bd, 1.9 s frames, no UTC cycles). Every JTTY
  dial frequency of WSJT-X's list inside a band ticked for JTTY (1839, 3572,
  7078, 10140, 14090, 18104, 21090, 24920, 28090, 50160 kHz; dial + 200–2800
  Hz inside the band) is decoded all the time by WSJT-X's own receiver (built
  in as `ionospotter-jttyd`, one process a dial kept running, fed the dial's
  audio as it comes); it searches the calling window, 1200–1800 Hz above the
  dial. A message that names its sender (`… DE CALL`, `CQ … CALL`, `CALL
  CQ`) is a spot once in 10 min a band (`JTTY -12 dB CQ`, `DE`), on the map,
  in the DX cluster and on the telnet feed — never on the RBN Aggregator's
  port nor to PSK Reporter. The waterfall's **JTTY palette** shows the
  messages growing frame by frame, as WSJT-X does (WIFILT's receive log).
  About 8 % of a core a dial.
- **The RBN feed** sends only validated CQ calls that were read twice (or are
  in MASTER.SCP), settled in the station table, and were read lately. A
  **learned feed gate** (a logistic model over what the pipeline knew when it
  spotted) is built in and runs in shadow: it scores every spot and reports,
  the hand gate decides. See [The feed gate](#the-feed-gate).
- **One station, several PCs:** a Red Pitaya streams to one client, so the
  PC that has it can be a **hub**: it passes the IQ of the bands marked
  `@pc2` (`20m=14045500 cw,rtty @pc2`) to a **worker** (`[radio]
  type=hub`) that decodes them and sends its spots back, ~4.6 Mb/s a band.
  Other skimmers' feeds (`[peers] hosts=`, also CW Skimmer Server) join in;
  everything goes out on the hub's feed under its call, duplicates dropped.
  Instances find each other on the LAN (`--find-spotters`, Settings →
  System → Spotters on the LAN). [`docs/HUB.md`](docs/HUB.md).
- **Two antennas, phased:** a band set to *both — combined Φ* (Settings →
  Bands & modes) is received from IN1 and IN2 at once and combined station
  by station. **Auto** (the default) adds the two for the most signal, puts
  a null only where a steady interferer sits, and puts a station back on
  its better antenna alone where combining measures worse. What it gives is measured on the
  stations' own keying: the waterfall's **Φ +1.3 dB** (green: it pays, red:
  it costs), **Σ | A | B** beside it to see and hear one antenna alone, and
  Statistics → Phasing says after a week whether a band's second receiver
  is worth it. The digital modes on such a band decode the combination;
  "FT8, FT4 and JS8 on both antennas" (`[phase] digital`) can put FT8 and
  FT4 on the antenna their own window hears better (`window`), or decode
  each antenna beside the combination and keep every message once
  (`merged`, FT8, FT4 and JS8: about 10 % more FT8 messages for three
  times those decoders' CPU — the page counts what each way decodes). A band that phasing costs for ten minutes runs on its better
  antenna alone for half an hour by itself. A phased band takes a second
  receiver of the board and about twice the band's CPU.
  [`docs/PHASING.md`](docs/PHASING.md).
- **To the Reverse Beacon Network:** the RBN takes spots from the RBN
  Aggregator, which connects to a skimmer's telnet port. `[rbn]
  enabled=true` opens a second port for it (`port=7550`) with the feed's
  spots under its call, each held `delay_s` seconds first (0–99, default 0)
  — the local feed on 7300 stays without delay. Settings → Spots out → Reverse Beacon
  Network on the web page.
- **The Super Check Partial call list keeps itself current** in the background.
- **It turns modes off by itself when it must** — see
  [When the skimmer turns a mode off](#when-the-skimmer-turns-a-mode-off).

### When the skimmer turns a mode off

Besides what Settings → Bands & modes ticks off, the skimmer pauses a band or one of
its modes on its own in the cases below. The Status page's bands table says
so in the band's status column — `OFF (…)`, the reason in brackets, a tooltip
with the whole story; Statistics shows the pauses in *Active decoders, by
band* (red: the thermal guard). Each comes back by itself.

| Status | What goes off | When | Back on | Setting |
|---|---|---|---|---|
| `(schedule)` | the band, or one of its modes | outside its window (`[schedule]`) | inside its window | Settings → Bands & modes → *Modes and schedules* (⏱) |
| `(CPU hot)` | the band — CW, RTTY, FT8/FT4, JS8, JTTY (not WSPR) | the thermal guard: the hottest CPU sensor's 5-minute mean over the limit now and for 3 of the last 5 min; it pauses the band with the fewest spots a minute (over the last 30 min it decoded), 10 min later the next one; one band always stays | once the mean holds under the limit by the drop that pause brought (at least 5 °C) + 3 °C for 20 min, the last paused first; every 30 min a paused band is tried for 5 min in place of the weakest one and stays if it spots more | `[thermal] enabled` (off by default), `limit_c` (empty = the sensor's critical − 15 °C), Settings → System |
| `(FPGA hot)` | the band, its slots on the board too (not WSPR) | IonoSpotter's own bitstream (`[rp] stream=skrs`) only: the Red Pitaya's FPGA over `[thermal] fpga_limit_c` (82 °C); the same steps as the CPU's guard | as the CPU's guard | `[thermal] fpga_limit_c` |
| `(closed)` | the band (not WSPR), its slots off on IonoSpotter's own bitstream | no CW or RTTY spot for `after_min` (60 min) | on for 5 min every 30 min; it stays on if it spotted | `[idle] enabled` (off by default), Settings → System → *Closed bands* |
| `(v4 load)` | CW only, on a band that decodes CW with v4.1 DeepCW | over 5 % of a minute's v4 windows late (the worker pool behind) for 3 of the last 5 min: the v4 band with the fewest spots, 10 min later the next; one v4 band always stays | no window late for 20 min, the last paused first | `[decode] v4_guard` (on by default), `v4_workers` (0 = half the CPUs); Statistics → Losses shows the late windows |
| `(no contest)` | RTTY, on every band | adaptive RTTY: RTTY decodes for 2 min at every full UTC hour (and at the start); with fewer than 100 RTTY spots on all bands it is off till the next hour | the next full hour's test, if it spots enough | `[decode] rtty_adaptive` (off by default), `rtty_adaptive_minutes`, `rtty_adaptive_spots` |

WSPR is paused by its schedule alone: it decodes once every 2 minutes and
costs next to nothing. Not a pause, but counted in Statistics → *Losses*
(the last hour and 24 h): an FT8/FT4 cycle or a JS8 period skipped because
the next one was ready while it still waited for a decoder, IQ the decoders
could not take in time, CW v4 windows late. `[decode] suppress_cw_on_rtty`
(off by default) does not turn CW off either — it drops the CW decodes on
the frequencies where RTTY copies a station.
- **Learning and measuring:** a decode tap per band (`[feed] learn=true`), raw
  IQ recordings (`[record]`), and `skimmer-compare/`, which scores the feed
  against another skimmer with the Reverse Beacon Network as the referee.

## Install

The release is an AppImage for x86_64 Linux with glibc 2.36 or newer —
tested on Debian 12 and 13 — attached to each
[GitHub release](https://github.com/ok1hra/ionospotter/releases) with its
minisign signature (`.minisig`). It brings the decoders' libraries and the
ONNX Runtime for DeepCW; the libraries that face the network — GLib/GIO,
libsoup 3, libcurl, OpenSSL — it takes from the system since 0.11, so their
security fixes come with the system's updates. The DeepCW model is fetched
on request ([DeepCW](#deepcw)).

**The installer** (Debian, Ubuntu; read it first — it is short):

```sh
curl -fsSLO https://raw.githubusercontent.com/ok1hra/ionospotter/main/packaging/install.sh
less install.sh
bash install.sh
```

It installs those libraries with apt (and `fuse3`, `minisign`, `curl`,
`ca-certificates`), downloads the latest AppImage to
`~/ionospotter/ionospotter-x86_64.AppImage`, checks its sha256 and its
signature, asks for the manager's password and offers the service
(`--install-service`). Nothing else on the system changes; hardening it for
a public address is [yours](#running-it-on-a-public-address).
`--deps-only` installs only the libraries.

**By hand:**

```sh
sudo apt install libglib2.0-0t64 libsoup-3.0-0 libcurl4t64 libssl3t64 fuse3   # Debian 12: libglib2.0-0 libcurl4 libssl3
chmod +x ionospotter-*-x86_64.AppImage
minisign -Vm ionospotter-*-x86_64.AppImage -P RWS8yfIV19p1zE5cWwa+Meoww5wy2LT9GzJqMwauyhByQYmUGysY7bE2   # its author (packaging/ionospotter.pub)
./ionospotter-*-x86_64.AppImage --find-radios      # the Red Pitayas on the LAN
./ionospotter-*-x86_64.AppImage --set-password     # the web page's manager password
./ionospotter-*-x86_64.AppImage                    # first run writes the config and starts
./ionospotter-*-x86_64.AppImage --install-service  # optional: run it as a service (see As a service)
```

A system without those libraries gets their names from the AppImage
(exit 127) instead of the loader's bare error.

**The manager's password.** Settings, the log and every change need the
manager: a client from an address in `[web] settings_from` (default the
machine itself) that signed in with the manager's password. Until one is
set, the program prints a setup code in its log (and keeps it in
`~/.local/state/ionospotter/manager-setup.code`); the page asks for it with
the new password — whoever can read the machine's log may set it, a
stranger who reached the page first may not. `--set-password` sets or
resets it on the console (every manager signs in again); Settings → Visitors
→ Manager changes it. It is kept as scrypt in `manager.pw`, never in the
config. Step by step: [Settings and the manager's password](#settings-and-the-managers-password).

**The UDP receive buffer.** The Red Pitaya sends up to ~7.6 MB/s of IQ
(13 streams of its own bitstream) to one socket. Linux lets a program
buffer only `net.core.rmem_max` of it — 208 kB on Debian, ~30 ms — so a
moment of a busy CPU drops datagrams (lost IQ on the Status page). Set it
to 16 MB once, as root; the file keeps it at every boot:

```sh
printf 'net.core.rmem_max=16777216\n' | sudo tee /etc/sysctl.d/90-ionospotter.conf >/dev/null && sudo sysctl -q -w net.core.rmem_max=16777216
```

`--install-service` checks it and offers to run this (sudo asks for your
password; nothing happens without your yes). While it is under 8 MB the
skimmer says so in its log at the start, and the Status page shows the
command to the users of this PC and its LAN (never to visitors from
outside). Restart the skimmer after setting it.

**The CPU's turbo and top frequency** (optional; Settings → System → CPU,
`[cpu] turbo=off`, `max_mhz=`): a PC that runs hot decodes as well a
little slower, and its thermal guard then pauses fewer bands. The skimmer
sets them at its start and leaves them so. The switches belong to root:
once, as root, this lets your user write them at every boot (Settings →
System shows the command for your machine, `--install-service` offers it):

```sh
printf '%s\n' 'z /sys/devices/system/cpu/intel_pstate/no_turbo 0664 root YOURGROUP -' 'z /sys/devices/system/cpu/cpufreq/policy*/scaling_max_freq 0664 root YOURGROUP -' | sudo tee /etc/tmpfiles.d/ionospotter-cpu.conf >/dev/null && sudo systemd-tmpfiles --create /etc/tmpfiles.d/ionospotter-cpu.conf
```

Then [First start](#first-start): your call, the clock correction. Without
FUSE (no `/dev/fuse` or `fusermount`), set `APPIMAGE_EXTRACT_AND_RUN=1`. Run
`--install-service` again after moving the file.

Name the file without its version, e.g. `ionospotter-x86_64.AppImage`:
it [updates itself](#updates) in place and keeps its name.

### Updates

Once a day the skimmer looks at its latest release on GitHub
(`[update]`, Settings → System → Updates). With `mode=auto` (the default) a newer
version is downloaded beside the running AppImage, checked against the
sha256 GitHub publishes for it and against its minisign signature (a key
built into the program — the release's author, not only its download),
and only then run once on this config (`--version`, `--check-config`) — a
release without the digest or the signature, a wrong file, a signature of
another key or a new version that refuses the config (or needs a system
library this machine lacks) is not installed. At `hour_utc` (default
03 UTC) the new file is renamed over the running one and the skimmer
restarts into it; the old file stays as `<file>.prev` (Settings → System → Updates →
*Back to*). A version that crashes three times right after an update goes
back to the one before it by itself — where something starts it again
after a crash: the service, or a supervisor. `mode=notify` only shows a
newer release (and *Install now*); `mode=off` never asks. Coming from 0.10 or older, the
first version with the manager's password updates by itself like any
other; only Settings and Log wait until the password is set once
([how](#settings-and-the-managers-password)).

Only a release AppImage in a directory it may write updates itself. A
development build (an AppImage built from a commit without its tag) or a
program from a build tree only reports a newer release. The state is in
`~/.local/state/ionospotter/update.state`.

## Build

Requirements: GLib/GIO ≥ 2.74, libsoup 3, libwebsockets, libcurl ≥ 7.85, OpenSSL ≥ 3 (libcrypto),
FFTW (single and double precision), `meson` and `ninja`; `gfortran` for FT8/FT4
(WSJT-X's decoders are Fortran — without it the build leaves FT8 out,
`-Dft8=enabled` makes it required); a C++20 compiler and Boost's headers
(1.81: `libboost1.81-dev` on Debian 12, `libboost-dev` on 13) for JS8
(JS8Call-improved's decoder — without them JS8 is left out, `-Djs8=enabled`
makes it required). On Debian 12/13:

```sh
sudo apt install meson ninja-build gfortran g++ libboost1.81-dev libglib2.0-dev libsoup-3.0-dev \
                 libwebsockets-dev libfftw3-dev libcurl4-openssl-dev libssl-dev
git clone https://github.com/ok1hra/ionospotter.git
cd ionospotter
meson setup build
meson compile -C build
meson test -C build            # offline gates, no radio needed
```

The build produces `build/ionospotter` and the tools below.
`packaging/appimage/build.sh` builds the AppImage in a Debian 12 container
(podman) and runs every gate there first; `packaging/appimage/smoke.sh`
checks the result, here or in a clean Debian 12 (`--container`). The `golden`
gate replays recorded real air through the whole engine and needs inputs
that are not in git; without them it reports SKIP
([`tests/golden/README.md`](tests/golden/README.md)).

### Making a release

1. Set the version in `meson.build` (`version : 'X.Y.Z'`), renew the
   built-in NOAA sunspot prediction (`tools/update-ssn.sh`, VOACAP without
   the internet) and commit.
2. `packaging/appimage/build.sh` — the AppImage in a Debian 12 container
   (podman), every gate run there first (the golden one where its inputs
   are); `packaging/appimage/smoke.sh dist/*.AppImage --container --fetch`.
3. Tag and push: `git tag -a vX.Y.Z -m "release: vX.Y.Z"`,
   `git push origin main vX.Y.Z`.
4. `gh release create vX.Y.Z --verify-tag --title "IonoSpotter X.Y.Z"
   --notes-file NOTES.md dist/ionospotter-X.Y.Z-x86_64.AppImage`.
   The running skimmers update to it ([Updates](#updates)) only from this
   asset, named exactly `ionospotter-X.Y.Z-x86_64.AppImage`, of a
   release that is not a draft or a prerelease — a prerelease is for
   testing by hand.
   CI (`.github/workflows/build.yml`) builds and smoke-tests the AppImage on
   the tag as well and attaches its own build to the release.
5. Sign the file the release finally holds (after CI, which replaces the
   asset with its own build) — with the release key: minisign's password on
   it, never on GitHub or CI, never readable by the user an IonoSpotter
   runs as. `tools/sign-release.sh` does all of it: it refuses while CI
   still runs, checks the download against the release's sha256, takes the
   secret key from the clipboard (else pasted into the terminal) and the
   password pasted into the terminal — not shown, answered with a star a
   character and the count, going on by itself when the paste ends, the
   clipboard cleared after each (`--ask` = minisign asks for the password),
   hands both to minisign through pipes, checks the signature
   and its trusted comment against `packaging/ionospotter.pub` and only then
   uploads the `.minisig` (`--dry-run`: nothing uploaded). By hand:

   ```sh
   gh release download vX.Y.Z -p 'ionospotter-X.Y.Z-x86_64.AppImage' -D /tmp/rel
   minisign -Sm /tmp/rel/ionospotter-X.Y.Z-x86_64.AppImage -s ~/.minisign/ionospotter.key
   gh release upload vX.Y.Z /tmp/rel/ionospotter-X.Y.Z-x86_64.AppImage.minisig
   ```

   The secret key need not be on this machine's disk: minisign reads it
   from a pipe as well as from a file. From the clipboard (Wayland:
   `wl-paste`, wl-clipboard; X11: `xclip -o -selection clipboard`):

   ```sh
   minisign -Sm /tmp/rel/ionospotter-X.Y.Z-x86_64.AppImage -s <(wl-paste)
   ```

   or pasted into the terminal — `-s <(cat)`, paste both lines of the key,
   Enter, Ctrl+D; then minisign asks for its password. Never put the key
   into the command line itself (`printf '…' | …`): it would stay in the
   shell's history. Clear the clipboard afterwards (`wl-copy --clear`) — a
   clipboard manager keeps a history. The key file is encrypted with its
   password (scrypt), so the password is what guards it: a strong one,
   never written next to the key.

   minisign's own trusted comment names the file — the updater requires
   that. Until the `.minisig` is there the running skimmers refuse the
   release and try again the next day. The public key (CC75DAD715F2C9BC) is
   in `src/headless/release_keys.h`, `packaging/install.sh` and
   `packaging/ionospotter.pub`; a new key goes into all three, beside the
   old one until every installation has it.

## Run

```sh
ionospotter [--config FILE] [--take-over] [--status-every S]
                 [--http-port N] [--feed-gate FILE]
                 [--feed-gate-mode off|shadow|on]
                 [--check-config] [--find-radios] [--list-switches]
                 [--fetch-deepcw-model]
                 [--install-service] [--uninstall-service]
```

(`ionospotter` = the AppImage, or `./build/ionospotter` from a build.)

### First start

1. **Find the radio.** `ionospotter --find-radios` lists the Red
   Pitayas on the LAN (they answer an HPSDR discovery broadcast) with their
   addresses, and whether another client streams from them.
2. **Run it once.** The first start writes
   `~/.config/ionospotter/headless.ini`, commented line by line, with
   the radios found on the LAN noted in it, and starts:
   - `host=auto` takes the first idle Red Pitaya on the LAN. To pin one, put
     its address there; a list is tried in order (`host=192.168.1.21,auto`).
     The broadcast goes out on every network of the PC (each interface's
     own); a radio behind a router is not reached by it — name it.
   - eight bands (160, 80, 40, 30, 20, 17, 15, 10 m), CW and RTTY on each —
     a Red Pitaya has eight receivers; 12 m is in the list too, `off`. A band
     with `off` among its modes stays in the file (and on the settings page)
     without a receiver: up to sixteen lines, eight of them on.
3. **Set your call** in `[feed] call=` — the telnet feed stays off until it
   is set — on the web page (`http://<host>:8074/`, Settings) or in the file.
4. **Correct the clock.** A Red Pitaya's clock is off by a few ppm and every
   spot lands `f × ppm` low (3.8 ppm = 53 Hz on 14 MHz; the Reverse Beacon
   Network wants less than 100 Hz). Run a while with `clock_ppm=0`, compare
   your spots with the RBN's spots of the same stations
   ([reversebeacon.net](https://www.reversebeacon.net)): yours `D` Hz low at
   `F` kHz on average gives `clock_ppm = D / F × 1000`. With a known carrier
   instead: `(true − shown) / true × 10⁶`. Several radios: `host=ADDRESS@ppm`
   gives each its own.

`--check-config` reads and checks the config and the feed gate, prints what
would run and exits — no radio is touched, nothing is written. A config that
does not parse stops the start with exit 2 and names the bad line.

Point a logger or a cluster client at `telnet <host> 7300`. Ctrl+C stops the
skimmer cleanly and frees the radio.

When every listed radio is busy, or none answers within 30 s, the skimmer
says which and tries again every minute — also when the stream is lost later.
Meanwhile its web page stays up: over the page's picture a window with the
logo says that the receiver is offline, why, and that the page comes back by
itself. Eight
receivers at 96 kHz are about 40 Mb/s of UDP, so **use a wired link**. Over
Wi-Fi, 192 kHz lost about 30 % of the packets. `[radio] type=mock` replaces
the radio with synthetic CW on every band (the headless gate uses it).

### As a service

There are two ways to run the skimmer:

- **In a terminal** (`./ionospotter-x86_64.AppImage`, in `tmux` or
  `screen` to leave it running). The console shows a table of the bands.
  Ctrl+C stops it. Nothing starts it after a reboot or a crash.
- **As a systemd user service.** It starts at boot, even before anyone logs
  in (with linger on). It starts again a minute after a crash or a lost
  stream. Its log is in the journal. An [update](#updates) that crashes
  goes back to the version before it, which needs exactly this restart.

To set it up:

```sh
ionospotter --install-service                # [--config FILE] to run another config
systemctl --user enable --now ionospotter    # start now and at every boot
loginctl enable-linger $USER                      # once: start at boot, keep running while logged out
```

`--install-service` writes `~/.config/systemd/user/ionospotter.service`
for this program (an AppImage puts its own path there) and an empty
`~/.config/ionospotter/headless.env` for `SKIM_*` variables. It starts
nothing. Name the AppImage without its version before you run it
(`ionospotter-x86_64.AppImage`). Updates keep that name, so the unit
always runs the current version. After moving the file, run
`--install-service` again.

Stop a skimmer running in a terminal before you start the service. Two of
them would fight over the radio and the web port.

To run it:

```sh
journalctl --user -u ionospotter -f          # the log, live
systemctl --user status ionospotter          # running? since when, which PID
systemctl --user restart ionospotter         # e.g. after editing headless.ini by hand
systemctl --user stop ionospotter            # stop; it starts again at the next boot
systemctl --user disable --now ionospotter   # stop, and no longer at boot
```

Settings of your own (e.g. `LimitNOFILE=`, `Nice=`) belong in a drop-in:
`systemctl --user edit ionospotter`. A new `--install-service`
rewrites the unit but keeps the drop-in. `--uninstall-service` stops the
service and removes the unit; the config and `headless.env` stay.

The exit codes drive the service:

| Exit | Meaning | The service |
| --- | --- | --- |
| 0 | stopped (SIGTERM, Ctrl+C) | stays stopped |
| 2 | the config is wrong | stays stopped — fix it, then `systemctl --user restart ionospotter` |
| 3 | no radio at all (no state causes it now: a busy, silent or lost radio is retried in the process) | starts again after a minute |
| 75 | restart, for a supervisor that sets `SKIM_SUPERVISED=1` | starts again |

A crash also starts it again after a minute. A restart the web page asks
for (after *Save*) re-executes the program in place without a minute's
wait, under the service as well. Under the service the console table is
off; the web page shows the same.

### DeepCW

A band can decode CW with the neural DeepCW model instead of v2:
`20m=14045500 cw:deepcw`, or `[decode] engine=deepcw` for every band that
names no engine. It needs two things this program does not contain:

- **The model** — by e04, AGPL-3.0-only, from
  [e04/deepcw-engine](https://github.com/e04/deepcw-engine). The skimmer pins
  one commit of it and checks the sha256 of every file it fetches.
  `--fetch-deepcw-model` (or *Download* under Settings → Decoders) puts it
  in `~/.local/share/ionospotter/models/deepcw/`, with its licence and
  a NOTICE beside it. A file that does not match is refused and nothing is
  written.
- **ONNX Runtime** 1.21 or newer. The AppImage brings it (CPU); a build
  from source needs it installed (Debian 13: `apt install libonnxruntime1.21`).
  For a GPU, point `SKIM_ORT_LIB` at a system ONNX Runtime with CUDA and set
  `SKIM_DEEPCW_DEVICE=cuda`.

Without either one, a DeepCW band still starts but runs v3. The log, the
web page (in red) and `--check-config` say why, and a restart picks DeepCW
up once both are in place. DeepCW uses far more CPU than v2 or v3: about 3 % of a
core for every channel it is decoding.

## Running it on a public address

The page is built to be watched from the internet; managing it stays on the
machine (and its LAN, `settings_from`) behind the manager's password. What
the program does by itself, and what is yours to set up, is below; the
rules and the audits behind them are in
[docs/WEB-SECURITY.md](docs/WEB-SECURITY.md).

**What IonoSpotter does by itself.** A request's body is judged by its
length before it is read (a visitor's sign-in 256 B, a manager's form 1 MB,
the page's picture 4 MB, nothing else takes one); 24 connections from one
address, 1024 in all; a request must arrive whole within 15 s and its
answer go within 120 s (the waterfall's socket excepted); 3 waterfall
sockets an address from outside; 10 sign-ins a minute an address; 5 wrong
passwords a minute an address, 30 in all; the telnet feed takes 64
clients, 8 an address, lines of 512 B and a call within 60 s; the LAN
discovery (UDP 8075) answers the private networks only; a
request another site's page makes (`Sec-Fetch-Site`) never manages.

**Forward only what visitors need.** 8074/tcp (the page) — better 443
through a proxy, below — and 7373/tcp (the telnet feed) if you publish it.
Never 7380 (the hub's IQ), 8075/udp (discovery) or the Red Pitaya.

**Never put a TCP tunnel in front of it** (`ssh -R`, frp, ngrok's TCP,
socat, Docker's userland proxy on 127.0.0.1): they bring every visitor from
127.0.0.1, an address that may manage — only the password stands then. An
HTTP proxy that sends `X-Forwarded-For` is fine (below).

The rest belongs to the system, and so to you. Each step stands alone; the
first gains the most.

### 1. Its own user and a sandbox

The service the installer offers runs as you — with your SSH and GPG keys,
your browser's profile and your GitHub token in reach of the program. A
system service under a user of its own, in systemd's sandbox, reaches only
its own directory:

```sh
sudo useradd --system --home-dir /var/lib/ionospotter --create-home --shell /usr/sbin/nologin ionospotter
sudo install -d -o ionospotter -g ionospotter -m 0750 /opt/ionospotter
sudo install -o ionospotter -g ionospotter -m 0755 ~/ionospotter/ionospotter-x86_64.AppImage /opt/ionospotter/
# your config and state, if you ran it before (stop the user service first)
systemctl --user disable --now ionospotter
sudo cp -a ~/.config/ionospotter      /var/lib/ionospotter/.config/
sudo cp -a ~/.local/state/ionospotter /var/lib/ionospotter/.local/state/
sudo cp -a ~/.local/share/ionospotter /var/lib/ionospotter/.local/share/
sudo chown -R ionospotter:ionospotter /var/lib/ionospotter
```

`/etc/systemd/system/ionospotter.service`:

```ini
[Unit]
Description=IonoSpotter
Wants=network-online.target
After=network-online.target
StartLimitIntervalSec=0

[Service]
User=ionospotter
Group=ionospotter
ExecStart=/opt/ionospotter/ionospotter-x86_64.AppImage
# setuid fusermount does not work under NoNewPrivileges: unpacked instead
Environment=APPIMAGE_EXTRACT_AND_RUN=1
RuntimeDirectory=ionospotter
Environment=XDG_RUNTIME_DIR=/run/ionospotter
Restart=on-failure
RestartSec=60
RestartPreventExitStatus=2
RestartForceExitStatus=75
TimeoutStopSec=20

NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
# its home, and the AppImage's directory (it updates itself there); add the
# [record] and [archive] directories when they are elsewhere
ReadWritePaths=/var/lib/ionospotter /opt/ionospotter
PrivateTmp=yes
PrivateDevices=yes
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectKernelLogs=yes
ProtectControlGroups=yes
ProtectClock=yes
ProtectHostname=yes
ProtectProc=invisible
RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6 AF_NETLINK
RestrictNamespaces=yes
RestrictRealtime=yes
RestrictSUIDSGID=yes
LockPersonality=yes
SystemCallArchitectures=native
SystemCallFilter=@system-service
SystemCallErrorNumber=EPERM
CapabilityBoundingSet=
AmbientCapabilities=
UMask=0077
LimitNOFILE=65536
MemoryHigh=3G
MemoryMax=4G
TasksMax=512

[Install]
WantedBy=multi-user.target
```

```sh
sudo systemctl daemon-reload && sudo systemctl enable --now ionospotter
journalctl -u ionospotter -f
sudo -u ionospotter /opt/ionospotter/ionospotter-x86_64.AppImage --set-password   # if it has none yet
```

What it costs: Settings → System → CPU (`[cpu]`) cannot write the kernel's
switches from the sandbox — set them at boot as root instead, or leave
them; *From CW Skimmer* cannot read your Wine prefix; the memory limits are
for 8 bands of CW v4 (about 0.9 GB resident, the page cache counted on
top) — raise them with more. `MemoryDenyWriteExecute=yes` is left out: the
FT8/JTTY decoders (Fortran) and ONNX Runtime are not tested under it.
`systemd-analyze security ionospotter` rates the unit.

### 2. A firewall for what it may reach

A program taken over could still reach your router, NAS and every service
on the machine. nftables, by the service's user — the Red Pitaya, the
internet, itself; nothing else on the LAN (your Red Pitaya's addresses):

```
table inet ionospotter {
  chain out {
    type filter hook output priority 0; policy accept;
    meta skuid "ionospotter" ct state established,related accept
    meta skuid "ionospotter" ip daddr { 192.168.1.21, 192.168.1.71 } accept
    meta skuid "ionospotter" ip daddr { 192.168.1.255, 255.255.255.255 } udp dport { 1024, 8075 } accept
    meta skuid "ionospotter" oifname "lo" tcp dport { 8074, 7373, 7380 } accept
    meta skuid "ionospotter" oifname "lo" drop
    meta skuid "ionospotter" ip daddr { 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 169.254.0.0/16 } drop
    meta skuid "ionospotter" ip6 daddr { fc00::/7, fe80::/10 } drop
  }
}
```

(`/etc/nftables.conf` or a file it includes; add `[peers]` and workers on
the LAN when you use them.)

### 3. A proxy for HTTPS and limits of its own

IonoSpotter has no TLS. Caddy (`apt install caddy`) gives the page a
certificate, limits of its own and `X-Forwarded-For`, so every visitor
through it is a viewer — the manager's own requests too: manage on the
machine, from the LAN or through `ssh -L 8074:127.0.0.1:8074 <host>`.

```
spotter.example.org {
  request_body { max_size 4MB }
  reverse_proxy 127.0.0.1:8074
}
```

Then forward 443 (and 80, for the certificate) instead of 8074. nginx needs
`proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;`,
`proxy_set_header Host $host;` and, for the waterfall's socket,
`proxy_http_version 1.1;` with the `Upgrade` and `Connection` headers.

### What stays

- The Red Pitaya: IonoSpotter keeps an SSH key that is root on the board
  (Settings → Receiver → Red Pitaya). Whoever takes the program over has the board too.
- The release key: an update is installed only if signed with the key
  built into the program, so a stolen GitHub account cannot ship one — keep
  that key off this machine.
- The libraries' fixes: GLib, libsoup, curl and OpenSSL come from the system
  — keep it updated (`unattended-upgrades`).

## The web page

`http://<host>:8074/` shows the skimmer: **Status** (radio, CPU, loss, the
feed, every band with its newest stations, the feed policy, the learned gate
and the `SKIM_*` switches), **Statistics** (seven days, one record a minute,
kept across restarts in `~/.local/state/ionospotter/stats.bin`: spots
per hour by band and mode — CW, RTTY, FT8/FT4, JS8 —, active decoders, CPU, CPU temperature, IQ loss, totals), **Waterfall**,
**Settings**, **Log** and **About** (the authors and the decoders the
skimmer runs on; every credit and licence is under [Credits](#credits)). A
newly opened page starts on Status. It needs no internet; the JSON behind it is `/status.json`,
`/stats.json`, `/api/log` and `/api/config` (and `POST /api/deepcw`, the
model fetch).

**Access** (Settings → Visitors → Access, `[access]`): how many windows of
the page visitors from outside may hold — one an address and twenty in all
by default, a visit as long as the visitor likes, but five minutes once
every place is taken and someone waits (the oldest visit goes first). The
manager and the LAN (`[visitors] free_from`) are never counted. A window
turned away says why, and that anyone can run their own IonoSpotter, and
tries again by itself; status.json `access` says how many places are taken.

**Link to another web application** (Settings → Spots out → Link, `[link]`,
off by default): a logger, a rig control or any other web application open
in the same browser gets this page's spots and the spot picked in the DX
cluster, and may ask the page to show a frequency on the waterfall. The two
pages talk in the browser (`window.postMessage`), not their servers: name the
application's origin under `origins` (`https://log.example.org
http://192.168.1.20:8080`; `*` = any page) and, to have the page's header open
it, its address under `app`. One window opens the other — or the application
frames the spotter's `link.html`, which gives it the spots without the page
being open. The messages, the limits a browser sets (an https application
and an http spotter; a spotter with a sign-in) and a client of forty lines:
[`docs/LINK.md`](docs/LINK.md), to try with `docs/link-demo.html`.

### Settings and the manager's password

Settings and Log are for the manager only: until you sign in they are not
in the page at all — not hidden, left out by the server. Two things make
the manager: the address (`[web] settings_from`, default the machine
itself) and the password.

**The first time — no password yet:**

1. Open the page from the machine itself: `http://localhost:8074/`. From
   another computer, through an SSH tunnel to it:
   `ssh -L 8074:127.0.0.1:8074 user@spotter-pc`, then
   `http://localhost:8074/` in that computer's browser. (Or add your LAN
   to `[web] settings_from` — never a public network.)
2. The *Manager* dialog opens by itself (else: **Manager** in the menu).
3. Type the setup code. It is in the program's log —
   `journalctl --user -u ionospotter | grep "setup code"` for the service,
   the terminal for a run by hand — and in the file
   `~/.local/state/ionospotter/manager-setup.code`. A new start makes a new
   code until a password is set.
4. The new password twice (8 characters at least) → *Set the password*.
   The page reloads with **Settings** and **Log**.

Or on the console, no code needed — as the user the service runs as:

```sh
~/ionospotter/ionospotter-x86_64.AppImage --set-password
```

A running IonoSpotter takes it at once; then **Manager** in the menu, the
password, *Sign in*.

**Afterwards:** **Manager** in the menu → the password → *Sign in*; the
browser stays signed in for 14 days. Settings → Visitors → Manager changes
the password or signs this browser out. Five wrong passwords a minute
from one address, then that address waits a minute.

**Forgotten:** `--set-password` on the console sets a new one; every
browser signs in again.

**After an update from 0.10 or older:** the update itself needs nothing —
it is installed by itself as before and the spotter decodes on. Only
Settings and Log stay closed until the password is set once, as above.

**Waterfall** shows one received band, live, the height of the page: the
whole band (96 kHz) or zoomed in (the span, the mouse wheel around the
cursor smoothly, a drag to move — the picture so far is redrawn sharp at the
new window from the skimmer's last 4 minutes, never stretched), at 1 to 20 rows a second, with a frequency scale,
the spectrum's envelope as an option, and the spotted calls upright where
they were heard. A click in it plays that CW signal in the browser: the
skimmer demodulates it (a passband of 50–500 Hz, shown as a trapezoid on
the scale, a 600 Hz tone) and sends only the audio, 8 kB/s; the speaker
icon mutes it, and the skimmer stops. An S-meter beside it, drawn as an
ICOM transceiver's (S1–S9, then +20 to +60 dB in red), shows the passband's
level before the AGC — dBm estimated as dBFS + 10, the Red Pitaya ADC's full
scale. Listening goes on from another tab until muted: a pill in the
corner says what is heard, with a live cut-out of the waterfall over it (the
frequency in the middle, 1 kHz either side, two lines at the passband's
edges). The skimmer computes a band only while someone watches it
(about 0.3 % of a core) and sends each viewer just its window, a byte a
pixel (about 7 kB/s at 1,400 px and 5 rows a second, less with the
WebSocket's compression); each row is acknowledged, so a slow link over
the internet gets fewer rows rather than a backlog. Eight viewers at most. The
**CW palette** (CW in the bar, or a click on a CW spot) decodes the signal
heard in the browser with e04's DeepCW — the narrow network of
[deepcw.cc](https://deepcw.cc), CW v4's own weights, run in plain JavaScript
in a Web Worker: the last 8 s every second, the text 2 s behind written for
good, the rest grey until the next window decides it; AUTOTUNE puts the
keyed signal on the 600 Hz tone. The **RTTY palette** decodes with WIFILT's
classic decoders, or (its ⚙ → Decoder → DeepRTTY) with e04's DeepRTTY in a
Web Worker — the engine's own network and weights in plain JavaScript, the
last 12 s every 4 s or as fast as the computer runs it (a 12-s window ~5 s
on hra2), its text on the tape's first line and the classic decoder's on
the second; AUTOTUNE and AFC keep the pair on the markers, REV is its
polarity.

**Settings** edits the radio, the bands (order, centre, CW engine, RTTY), the
feed's call and port, the callsign filter, the spot archive, the status
ports and the IQ recording, and fetches the DeepCW model. *Save and
restart* first lists what changed (each field, before → now), then checks the new config with the same parser the start uses — a bad
value is refused and nothing is written — keeps the previous file as
`headless.ini.bak-<UTC>` (the last 10; *Earlier configs* restores any of
them) and restarts the skimmer. A start that does not get the radio
streaming within a minute of a change offers the previous config back. The
feed policy, the learned gate and `[web]` are not editable on the page.

The **spot archive** (`[archive] dir=`, empty = off) keeps every spot the
feed sends: a gzip file a UTC day, `YYYYMMDD-spots.gz`, one tab-separated
line a spot (time UTC, kHz, call, mode, dB, WPM or baud, band, source — local,
or the worker or peer it came from), appended once a minute; `zcat` reads a
day whole, and a crash loses at most the last minute.

**Data for development** (`[datalog]`, Settings → System, advanced; off by
default): beside the IQ recording or without it, each start opens
`<dir>/YYYYMMDD-HHMMSSZ/` (`dir` default `/var/tmp/ionospotter-data`) with
what the decoders saw and decided, every line written at once —
`meta.jsonl` (the version, the config's text and the bands at the start,
then status.json once a minute), `words-cw.wtap` / `words-rtty.wtap` (every
CW v4 and DeepRTTY word as the evidence extractor gets it) with
`words-<band>.map` (which words each band took), `callev-<band>.jsonl` (the
extractor's decisions), `tap-<band>.log` (the text extractors' input,
`ionospotter-tap-replay`), `decodes-<band>.log`, `spots-YYYYMMDD.tsv` (every
spot, ms; its last two columns: antenna B over A in dB as the combiner
measured it on the station, and whether the station was held on one
antenna — 0, 1 the guard's, 2 the watchdog's), `rbn-<host>-<port>-YYYYMMDD.txt`
(the RBN's telnet feed under `[feed] call`, each line after its arrival in
unix ms) and, for a band on both antennas, `phase-<band>.jsonl`: a `state`
line every 10 s (the band's sums, every noise group, every channel that
holds something), a line at once for each event (the mode, the watchdog,
antenna B missing, a group's reference antenna or null, a channel's guard,
the hand-set channels) and a `digi` line for every FT8/FT4 cycle under
`[phase] digital` (merged JS8: for each period that held a frame) —
roughly 20–60 MB a day a band. `what=` picks some
(meta, words, trace, tap, decodes, spots, rbn, phase); `rbn=` other feeds
(`telnet.reversebeacon.net:7001` is the RBN's FT8). Nothing is deleted —
the words take a few GB a day on busy bands. To replay one band's
extractor: `words-cw.wtap` as `words.wtap` and `words-<band>.map` as
`words.wtap.map` in a directory for `ionospotter-callev-replay`.

The **callsign filter** (`[filter] call=`, `regex=`) is IP-rotator's DX
filter: part of a call (any case), or a regular expression (any case);
**Bad calls** (`[filter] bad=`) leaves calls out the other way:
prefixes or whole calls, comma-separated (`UA9, OK1ABC, 3B8` — a prefix
drops every call that starts with it, a whole call also drops it with a
/part), and a word of four letters or more is matched against the call's
DXCC name as the map has it (`Russia` drops European and Asiatic Russia,
Kaliningrad, Franz Josef Land and Belarus as Belorussia).
Only the calls that match go anywhere — the rest are dropped right where they
are decoded, so they make no spot on the telnet feed or to the RBN, no dot on
the map and no count in the statistics; peers' and workers' spots are held to
it too. Empty = every call passes.

Only the addresses in `[web] settings_from` (default `127.0.0.1,::1`) get
**Settings** and **Log** — everyone else sees Status, Statistics and the
Waterfall only, so the page can be published on a public address
([docs/WEB-SECURITY.md](docs/WEB-SECURITY.md): how, and what a visitor
does not see). From another machine
use a tunnel: `ssh -L 8074:127.0.0.1:8074 <host>`, then
`http://localhost:8074/`. A restart re-executes the skimmer; under a
supervisor that sets `SKIM_SUPERVISED=1` it exits with code 75 instead.

## The feed gate

The learned gate's weights are part of the code
([`weights/feed-gate.ini`](weights/feed-gate.ini)); a new model is a new
commit of that file. A start may run another model or another mode:

| Switch | Config | Effect |
| --- | --- | --- |
| `--feed-gate FILE` | `[feed] gate=FILE` | Run this model instead of the built-in one. It must name every feature, or the start stops (exit 2). |
| `--feed-gate-mode shadow` | `[feed] gate_mode=` | Default: score every spot and report, the hand gate decides. |
| `--feed-gate-mode on` | | Hold back the spots the model scores below its threshold. |
| `--feed-gate-mode off` | | No learned gate. |

The command line wins over the config. The log and `/status.json`
(`feed_gate.id`) name the model as `builtin:feed-gate.ini#<sha8>` or
`file:<name>#<sha8>`, so a measurement can tell its periods apart.

## Tools

| Binary | What |
| --- | --- |
| `ionospotter-hpsdr-probe` | Live check of a receiver: discovery, packet loss, effective rate, the strongest peaks at absolute frequencies, optional IQ dump |
| `ionospotter-replay` | Decode a recorded `.cf32` offline through the whole pipeline, with the feed traced |
| `ionospotter-tap-replay` | Replay a decode tap through the feed policy and the learned gate |
| `ionospotter-cw-bench` | CW decoder bench on synthetic keying |
| `ionospotter-phase-bench` | What two antennas give on a recorded pair: the combiner's numbers in time, MVDR and MRC side by side |
| `tools/phase-calls-bench.sh` | Recorded pairs replayed as antenna A, antenna B and each phasing mode: the CW calls and FT8 messages each way decodes — and FT8/FT4 on the antenna their window hears better, and merged (`[phase] digital`) |
| `ionospotter-tci-probe` | IQ ingest from a TCI server (the engine still has a TCI client) |

## Compare two skimmers (`skimmer-compare/`)

```sh
cd skimmer-compare
./capture-spots.sh -c YOURCALL -r <cw-skimmer-host>:<port>   # records local, remote and RBN feeds into logs/
./compare-web.py                                             # live comparison at http://localhost:8075/
```

`compare.ini` sets the labels, the remote's receive windows and the matching
defaults. `test-capture.py` and `test-compare.py` are offline self-tests.
It needs bash, curl and Python 3, standard library only.

## Files

| Path | What |
| --- | --- |
| `~/.config/ionospotter/headless.ini` | Settings (`headless.ini.bak-<UTC>`: the last 10 saved from the web page) |
| `~/.config/ionospotter/headless.env` | `SKIM_*` variables for the service (`--install-service`) |
| `~/.config/ionospotter/master.scp` | Super Check Partial call list (`.state` records the update rate limits) |
| `~/.local/share/ionospotter/headless/` | Decode logs (`[decode] log=true`), decode taps (`learn/`) |
| `~/.local/share/ionospotter/models/deepcw/` | DeepCW model (`--fetch-deepcw-model`), its LICENSE and NOTICE |
| `~/.local/state/ionospotter/stats.bin` | The statistics for the web page (a minute for 7 days, 15 min for 90 days, an hour for 2 years; `.v5` etc.: an older version's file, kept for an older build) |
| `~/.local/state/ionospotter/update.state` | [Updates](#updates): the last look at the releases, what is downloaded, kept, skipped |
| `<the AppImage>.prev` | the version an update replaced (*Back to* puts it back) |
| `~/.local/state/ionospotter/wspr.tsv`, `wspr/` | The WSPR spots of the last 24 h; the decoder's work directory (its hash table) |
| `~/.local/state/ionospotter/ft8/` | The FT8/FT4 decoder's work directory (a cycle's WAV while it is decoded) |
| `~/.local/state/ionospotter/js8/`, `js8-known.tsv` | The JS8 decoder's work directory (a period's WAV while it is decoded); the calls confirmed on JS8 in the last 90 days (a deep frame of one goes to the feed at once) |

## Environment variables

`--list-switches` prints every `SKIM_*` switch the engine reads. The ones set
at start are logged and listed in `/status.json` (`switches`); a `SKIM_*`
name the engine does not read is warned about.

| Variable | Effect |
| --- | --- |
| `SKIM_CW_V1=1` | Use the classical CW decoder |
| `SKIM_CW_ENGINE=v1\|v2\|v3\|deepcw` | Pick the CW engine for this run |
| `SKIM_TONE_SPLIT=1` | Decode two stations in one channel separately — opt-in, awaiting its live validation |
| `SKIM_TONE_FOCUS=1` | Narrow the channel filter onto a lone carrier (implies the splitter) — same status |
| `SKIM_ORT_LIB=<path>` | ONNX Runtime library for DeepCW (e.g. a system one with CUDA) |
| `SKIM_DEEPCW_DEVICE=cuda` | Run DeepCW on the GPU, when that library has CUDA |
| `SKIM_DEEPCW_MODEL=<path>` | Take the DeepCW model from somewhere else |
| `SKIM_SCP_URL=<url>` | Take the call list from somewhere else |
| `SKIM_UPDATE_URL=<url>` | Look for releases at a mirror of the GitHub API instead (a `file://` one for the gate) |

The decoder and the feed have more `SKIM_*` switches for the live-air work;
[`docs/LIVE-AIR.md`](docs/LIVE-AIR.md) describes them.

## Credits

IonoSpotter (this fork) is developed by **Dan, OK1HRA**, with the
generous support of **Vojtěch Bubník, OK1IAK**. It is built on the original
[Skimmer for Linux](https://github.com/OK1BR/skimmer-for-linux) by
**Richard Fakenberg, OK1BR** ([rifak.cz](https://rifak.cz)) — the engine, the
channelizer, the CW and RTTY decoders, callsign validation and the spot
pipeline are his. It runs on the decoders and the work of many other
authors; many thanks to all of them. The code changes of the fork were
written with the help of Claude Code.

### Decoders and code built in

| What | Used for | Authors | Licence |
|---|---|---|---|
| Skimmer for Linux engine | channelizer, CW v1/v2/v3, RTTY, callsigns, spots | Richard Fakenberg OK1BR | GPL-3.0-or-later |
| [WDSP](https://github.com/dl1ycf/pihpsdr) (subset, `vendor/wdsp/`) | FIR design, resampler | Warren Pratt NR0V; Linux port John Melton G0ORX/N6LYT; via piHPSDR (Christoph van Wüllen DL1YCF) | GPL |
| [WSJT-X](https://wsjt.sourceforge.io) 3.0.2 wsprd (`vendor/wsprd/`) | the WSPR decoder (`ionospotter-wsprd`) | Joe Taylor K1JT, Steven Franke K9AN; `fano.c` Phil Karn KA9Q; `nhash.c` Bob Jenkins | GPL-3.0 |
| [WSJT-X](https://wsjt.sourceforge.io) 3.0.2 FT8/FT4 (`vendor/wsjtx-ft/`) | the FT8 and FT4 decoders (`ionospotter-ft8d`) | Joe Taylor K1JT, Steven Franke K9AN, Bill Somerville G4WJS and the WSJT-X team | GPL-3.0 |
| [WSJT-X](https://github.com/WSJTX/wsjtx) 3.3 (v3.3.0-beta5) JTTY receiver (`vendor/wsjtx-jtty/`) | the JTTY decoder (`ionospotter-jttyd`, our C driver on its receive context) | Joe Taylor K1JT and the WSJT-X team | GPL-3.0 |
| [JS8Call-improved](https://github.com/JS8Call-improved/JS8Call-improved) decoder core (`vendor/js8call/`), built without Qt with [WIFILT](https://github.com/ok1hra/wifilt)'s decoder shim | the JS8 decoder (`ionospotter-js8d`) | JS8Call by Jordan Sherer KN4CRD; the C++ port by the JS8Call-improved team; the shim Dan OK1HRA | GPL-3.0 |
| [Eigen](https://eigen.tuxfamily.org) 3.4 (the part `<Eigen/Dense>` uses, in `vendor/js8call/`) | one small solve in the JS8 decoder | Benoît Jacob, Gaël Guennebaud and the Eigen contributors | MPL-2.0 |
| [WIFILT](https://github.com/ok1hra/wifilt) JS8 protocol module and JSC dictionary (`web/js8/`) | the JS8 palette: frames to messages, the compressed text | Dan OK1HRA; the dictionary from JS8Call | GPL-3.0 |
| [deepcw-engine](https://github.com/e04/deepcw-engine) narrow model (`weights/deepcw-v4-narrow.bin`) | the CW v4 network's weights, and the CW palette's | e04 | MIT |
| [web-deep-cw-decoder](https://github.com/e04/web-deep-cw-decoder) front end (`web/cw/deepcw-net.js`: the STFT and the narrow input, after its `spectrogramUtils.ts`) | the web page's CW palette | e04 | MIT |
| deepcw-engine's posterior stitcher (`dcw4_stitch.c`, a port) | CW v4: the network's output to characters | e04 | MIT |
| [SDRIAK](https://github.com/bubnikv/sdriak) fused DeepCW kernel (`dcw4_kernel.c`, `dcw4_enc_*.c`, a C port; its encoder now `conformer.inc`, shared with DeepRTTY) and `tools/deepcw_narrow_extract.py` | the CW v4 forward pass on the CPU | Vojtěch Bubník OK1IAK | GPL-3.0-or-later |
| [DeepRTTY](https://github.com/e04/DeepRTTY) model (`weights/deeprtty.bin`) and its stream read-out (`drtty_merge.c`, `web/drtty/deeprtty.js`: the tokens, the overlap merger, ITA2 — a port of `rtty_stream.py`) | the DeepRTTY engine (`rtty:deep`) and the RTTY palette's DeepRTTY | e04 | MIT |
| [deepcw-engine](https://github.com/e04/deepcw-engine) model — **not shipped**, fetched on request | DeepCW v1 (`cw:deepcw`) | e04 | AGPL-3.0-only |
| [WebRTC](https://webrtc.googlesource.com/src) NetEq (`modules/audio_coding/neteq/`) and the signal-processing routines it calls (`common_audio/signal_processing/`, `third_party/spl_sqrt_floor/`), translated to JavaScript (`web/neteq/neteq.js`; pinned in `web/neteq/VENDOR.md`, checked bit for bit against the C++ by `tools/neteq-ref/`) | the waterfall's audio: the adaptive jitter buffer, time stretching and concealment between the socket and the loudspeaker | the WebRTC project authors; WebRtcSpl_SqrtFloor Wilco Dijkstra | BSD-3-Clause + the WebRTC patent grant (`web/neteq/LICENSE`, `PATENTS`); SqrtFloor public domain |
| [WIFILT](https://github.com/ok1hra/wifilt) RTTY-ICOM modules (`web/rtty/`) | the web page's RTTY palette | Dan OK1HRA | GPL-3.0 |
| [WIFILT](https://github.com/ok1hra/wifilt) JTTY receive log (`web/jtty/`) | the JTTY palette: messages growing as WSJT-X shows them | Dan OK1HRA (RemoteQTH.com) | GPL-3.0 |
| [IP-rotator](https://github.com/ok1hra/IP-rotator) map data, DXCC prefix aliases, DX filter (`web/map/`) | the azimuthal map, a call's DXCC, the callsign filter | Dan OK1HRA | the author's own, here GPL-3.0-or-later |
| [red-pitaya-notes](https://github.com/pavel-demin/red-pitaya-notes) FPGA build (`fpga/`: cores, modules, cfg, scripts; pinned in `fpga/VENDOR.md`) | the base of IonoSpotter's own bitstream; the stock `sdr_receiver_hpsdr_122_88`, built from this tree | Pavel Demin | MIT |
| IonoSpotter's own bitstream (`fpga/projects/ionospotter_rp_122_88/`, its blocks; `ionospotter_rp_122_88.bit` shipped in the AppImage) | our modification of Pavel Demin's receiver: 24 slots, each its own input, frequency and rate, a DMA ring with a hardware index in every word, ADC peaks and clips (`docs/FPGA.md`) | Dan OK1HRA, on Pavel Demin's cores | GPL-3.0-or-later (his cores in it: MIT) |
| [Natural Earth](https://www.naturalearthdata.com) 1:50m countries and borders (in `web/map/map50.js`) | the map's land and borders | Natural Earth contributors | public domain |
| [Roboto Condensed](https://fonts.google.com/specimen/Roboto+Condensed) (`web/fonts/`) | the web page's font | Christian Robertson, Google | Apache-2.0 |
| [ONNX Runtime](https://onnxruntime.ai) C API header (`vendor/onnxruntime/`); the CPU runtime in the AppImage | DeepCW v1 (loaded with `dlopen`) | Microsoft | MIT |
| [RNNoise](https://github.com/xiph/rnnoise) header (`vendor/rnnoise/`) | needed to compile WDSP only, not built | Jean-Marc Valin, Xiph.Org | BSD-3-Clause |
| [libspecbleach](https://github.com/lucianodato/libspecbleach) header (`vendor/libspecbleach/`) | needed to compile WDSP only, not built | Luciano Dato | LGPL-2.1 |

### Libraries it links

[GLib/GIO](https://gitlab.gnome.org/GNOME/glib) (LGPL-2.1-or-later),
[libsoup 3](https://gitlab.gnome.org/GNOME/libsoup) (LGPL-2.1-or-later),
[FFTW 3](https://www.fftw.org) (GPL-2.0-or-later),
[libcurl](https://curl.se) (curl licence, MIT-like),
[OpenSSL's libcrypto](https://www.openssl.org) (Apache-2.0; the manager's
password, the releases' signatures),
[libwebsockets](https://libwebsockets.org) (MIT), libgfortran for
`ionospotter-ft8d` and libstdc++ for `ionospotter-js8d` (GPL-3.0-or-later with the
GCC runtime library exception); Boost's headers at build time (BSL-1.0).
The AppImage is put together with
[linuxdeploy](https://github.com/linuxdeploy/linuxdeploy) (MIT). The decoder
bitstream is built with AMD Vivado (`fpga/build.sh`; a build tool, nothing of
it is shipped but the `.bit` it makes).

### Data and services

- **MASTER.SCP** — the Super Check Partial database,
  [supercheckpartial.com](https://www.supercheckpartial.com), fetched and
  kept up to date at run time.
- **Pavel Demin** wrote [red-pitaya-notes](https://github.com/pavel-demin/red-pitaya-notes)
  (MIT) and its `sdr_receiver_hpsdr`, the receiver this skimmer talks to.
- **The [Reverse Beacon Network](https://www.reversebeacon.net)** takes the
  CW and RTTY spots through its RBN Aggregator (the `[rbn]` port), and its
  telnet feed (`telnet.reversebeacon.net`, under `[feed] call`) is what
  Settings → Receiver → *Measure against the RBN* measures the clock's ppm by.
- **Philip Gladstone, N1DQ** runs [PSK Reporter](https://pskreporter.info);
  [WSPRnet](https://www.wsprnet.org) takes the WSPR spots;
  [wspr.aprsinfo.com](https://wspr.aprsinfo.com) is linked from the Status
  page for WSPR on a map.
- **VOACAP** (Voice of America Coverage Analysis Program, NTIA/ITS — not
  subject to copyright in the U.S.) predicts the bands from every DXCC to the
  station (`[voacap]`, the map's VOACAP layer and a DXCC's day after a call
  in the DX cluster). It runs as the system's
  [voacapl](https://github.com/jawatson/voacapl), its Linux port by **James
  Watson HZ1JW** (his changes CC0; Debian package `voacapl`, installed by
  `packaging/install.sh`) — run, not built in. The sunspot number is **NOAA
  SWPC**'s predicted smoothed SSN
  ([predicted-solar-cycle.json](https://services.swpc.noaa.gov/json/solar-cycle/predicted-solar-cycle.json)),
  fetched once a month; the list as it was at the release is built in
  (`data/`, public domain), so it works without the internet too. The wheel
  of a DXCC's day follows the idea of
  [VOACAP Online](https://www.voacap.com) by **Jari Perkiömäki OH6BG**
  (no code or data of it is used).
- **NOAA**'s general solar position equations (the fractional-year series for
  the declination and the equation of time) give the sunrise and sunset of
  the schedules (`src/headless/schedule.c`; the formulae, no code taken).
- **Leif Åsbrink, SM5BSZ** — [Linrad](https://www.sm5bsz.com/linuxdsp/linrad.htm)'s
  phasing window is the model for the two-antenna phasing's Fixed mode, its
  way of setting it up and the phasing panel (the idea; no code taken —
  `docs/PHASING.md`).
- **James Ahlstrom, N2ADR** — [Quisk](https://james.ahlstrom.name/quisk/)'s
  `waterfall_scroll_mode` is the model for the waterfall's fast top: the
  newest rows drawn taller, slowing to the normal speed further down (the
  idea; no code taken).
- **VE3NEA** wrote CW Skimmer Server, the reference used for the
  comparisons.

## Licence

GPL-3.0-or-later. See [`LICENSE`](LICENSE).
