# IonoSpotter — project context

Instructions and context for Claude Code working in this repo. (Richard's global
`~/.claude/CLAUDE.md` rules also apply — consent before major/irreversible
changes, work in Czech with Richard, etc.)

## What this is

**This is Dan OK1HRA's fork** (ok1hra/ionospotter) of Richard OK1BR's
GTK4 skimmer. The fork has **dropped the GUI** (2026-10-22): it is
`ionospotter`, a multi-band skimmer without a GUI — a Red Pitaya (HPSDR
Protocol 1) streams up to 8 receivers, one pipeline per band decodes CW (v2,
or DeepCW) and feeds one telnet cluster feed; status on the console and a web
page. The plan for turning it into the product (web settings and statistics,
RTTY beside CW, AppImage, systemd service) is
`~/.claude/plans/headless-product.md` on hra2. The engine is still Richard's
and still has its TCI client.

**The name is IonoSpotter since v0.10.0** (2026-12, Dan; was "Skimmer for
Linux" / `skimmer-headless`, repo ok1hra/skimmer-for-linux): "Skimmer" left
the product's name out of respect for CW Skimmer (VE3NEA). Every binary,
path, unit, file on the Red Pitaya (agent `ionospotter-rp`, bitstream file
`ionospotter_rp_122_88.bit` — the same bytes) and UI text was renamed; no
compatibility with 0.9.x (a 0.9.x does not update itself to it — reinstall).
The word stays where it is not ours or not this program: RBN's
`SKIMMER/SETT`, CW Skimmer / SkimSrv / `[Skimmer]`, the Aggregator's "Skimmer
IP/Port/Call", the tap files' `# skimmer tap` header, Richard's upstream
(OK1BR/skimmer-for-linux, `src/engine/` headers), released release notes,
`skimmer-compare/`, C macros (`SKIMMER_VERSION`), `/var/tmp/skimmer-iq`
fixtures, and comments/docs about RBN skimmers in general. A new UI text says
IonoSpotter (the program) or spotter (a kind of program), never skimmer.

## Ground rules

- **Language: C** (GLib only — no GUI since 2026-10-22), built with **meson**. All of OK1BR's Linux apps are C so DSP/render code is shared
  across projects. Do not introduce Rust/Go/Python as a primary language.
- **Don't reimplement DSP — reuse WDSP** (in-tree `vendor/wdsp`, same policy as
  `sdr-for-linux`: a copy, not a submodule; `VENDOR.md` records upstream +
  pinned commit). Use its FFT + `create_resample`.
- **Engine is headless and GLib-only** (`src/engine/`), so every milestone has an
  offline gate binary. The product layer is `src/headless/` +
  `src/headless_main.c`.
- **The golden gate** (`meson test golden`, `tests/golden/`) replays recorded
  real air (CW, and RTTY from the JARTS contest) through the whole engine with
  no `SKIM_*` switches. A refactor must
  leave it byte-identical; a deliberate behaviour change regenerates the
  reference (`--update`) in its own commit and says why.
- **The channelizer is complex/phase-preserving and mode-agnostic** from the
  start (RTTY/PSK need phase). Decode backends implement the `decode.h` interface.
- **Read-only to the radio — except an explicit user tune.** The skimmer
  consumes IQ and sends spots; it never keys and never changes radio state on
  its own. The single deliberate write is `vfo:0,0,<hz>` when the USER
  activates a station row (added 2026-07-15 at Richard's request).
  The HPSDR P1 source (Red Pitaya, `docs/HPSDR-P1.md`) is not the operator's
  radio but the skimmer's own receiver: it sets that receiver's DDC centre,
  rate and RX count, never keys, and never touches a receiver another
  client is streaming from unless the user presses "Take over". The one
  stream it stops by itself is its own orphan — still coming to the port of
  a run of ours that died, or of a stream this run lost (a stall), which
  nothing on this machine holds any more (`docs/HPSDR-P1.md`).
  Since 2026-11-25 (Dan) the skimmer may also run that board's software: a
  manager's explicit action in Settings (or `--redpitaya`) connects with the
  root password typed once and never stored, installs the skimmer's agent in
  place of Pavel Demin's servers, sets each receiver's input, and uninstalls
  it again (Pavel's start.sh back) — never on its own, and never while
  another client streams from the board unless the manager confirms it
  (`docs/REDPITAYA.md`).
- **RBN feed must never emit unvalidated callsigns** — M4 (validation) gates M6
  (RBN).
- **Every commit and tag is GPG-signed** (`commit.gpgsign=true`, key
  35AE58A8…B33931; gpg signs without a prompt). Never override with
  `-c commit.gpgsign=false` / `--no-gpg-sign`; verify `git log --format=%G? -1`
  = `G` after each commit. Richard, 2026-09-13, after one unsigned commit
  (60fe31f) slipped in — that one stays as is, on his word.

## Work queue — GitHub Issues (since 2026-09-18)

Bugs, ideas, debt and anything still waiting for a live check are **GitHub
Issues** (`gh issue list -R OK1BR/skimmer-for-linux`), not a file in `docs/`.
`docs/BACKLOG.md` (SKM-1…SKM-20) left the tree on 2026-09-18: eight items were
done, the rest became #3–#16 — every "BACKLOG" / "SKM-N" mention below refers
to its last version, commit 96606bf. SKM-3's measured record (DeepCW) moved to
`docs/DEEPCW.md`. Richard's reason: finished and long-verified items kept
sitting there as "open", and nobody could see what was really left.

- Labels: type `bug` / `enhancement` / `debt`; `severity: high` = wrong data
  or something that leaves the machine wrong, `medium` = gets in the
  operator's way, `low` = cosmetic or log noise; `needs-live-check` = done in
  code, gates green, but the issue **stays open until the behaviour was seen
  live**; `at-the-radio` = the check needs the rig; `deferred` = parked on
  purpose.
- A commit closes its issue with `Fixes #N` only when nothing is left to
  verify live — otherwise `Refs #N`, and the issue is closed by hand once the
  check passed. Before filing a "needs live check", look for evidence that
  real operation already proved it (logs, contest data).
- Issue text is public and goes out under Richard's name: English, never
  hard-wrapped, shown to him (with a Czech translation) before it is posted.
- `docs/` keeps only what can have value in the future (Richard, 2026-09-18):
  binding rules, decisions with their rationale, hard-won protocol/DSP facts,
  measured numbers that justify a choice, rejected approaches, plans for work
  still ahead. Build diaries, gate counts, "state at the end of the day"
  blocks and old contest notes do not belong there — git keeps them. Notes
  from live operation may start in `docs/CONTEST-NOTES-<date>.md`, are triaged
  into issues, and then the file leaves the tree.

## TCI facts that matter (from sdr-for-linux `docs/TCI-SCOPE.md`)

- Server: `ws://<host>:40001`, `PROTOCOL:ExpertSDR3,1.9`.
- IQ: `iq_samplerate:{48,96,192,384};` + `iq_start:0;`. Binary Stream header
  `type=0`, float32, 2 ch, `length = frames×2`.
- **The wire carries TRUE spectrum orientation — do NOT conjugate on ingest.**
  The server conjugates its RF-inverted raw HPSDR DDC feed on send (that is the
  ExpertSDR convention SDC/CW Skimmer consume as-is). The TCI-SCOPE line
  "a +12 kHz DDC tone lands at −12 kHz on the wire" is relative to the raw DDC
  feed, *not* to RF. A client-side conjugate mirrors every frequency around the
  DDC centre — live-caught 2026-07-15 (spots landed out of band).
- `iq_samplerate` is device-global radio state, announced in the init block.
- Spots back: `SPOT:call,mode,freq,ARGB,text;` / `SPOT_DELETE:call` /
  `SPOT_CLEAR`. A click on the radio issues `rx_clicked_on_spot:0,0,call,hz`.

## Current state

What the tree does today. Anything still to DO is a GitHub Issue, not a line
here; what was done and why is in git.

- **Milestones M0–M7 are in the engine:** TCI ingest, channelizer, CW (v1
  classical, v2 semi-Markov Viterbi), callsign extraction/validation, the spot
  pipeline, the local telnet feed, RTTY (45.45 Bd). M8 (the waterfall) went
  with the GUI, and so did the engine's spectrum tap.
- **CW backend: v3.1 is the default (v0.8.1).** v3 = v2 verbatim for stations
  above 8 dB SNR500 plus a weak view (carrier detector, matched filter,
  calibrated LLR) and an audio-confirmed call reader (FIX tokens to the
  extractor); v3.1 = v3 with the precision rules on (`SKIM_V3_KR_RIVAL`,
  `SKIM_V3_KR_TWO`, `SKIM_GATE_HEAD` for CW v3 only; `=0` = v0.8.0's v3),
  reported as `cw-v3.1`; `docs/CW-V3.md`. `cw:v2` / `[decode] engine=v2` keep v2, and
  the golden gate runs v2 and v3 jobs side by side. `SKIM_CW_V1=1` selects
  the classical v1. DeepCW (neural, ONNX Runtime via `dlopen`, model outside
  git), is chosen per band (`cw:deepcw`) or with `[decode] engine=deepcw`;
  without the runtime or the model the pipeline falls back to v3 and the
  status says why. The model (AGPL) is never shipped: `--fetch-deepcw-model`
  / the web page fetch e04/deepcw-engine at a pinned commit, sha256-checked
  (`src/headless/deepcw_model.c` — a new model = a new pin there).
- **CW v4 ("v4.1 DeepCW" since v0.10.1 = v4 + the evidence extractor, reported
  `cw-v4.1`; with the text extractor, `SKIM_EXTRACT=current`, it is `cw-v4`;
  `[decode] engine=v4` / `cw:v4`, 2026-11-22 at
  Dan's request; default stays v3.1)**: e04's DeepCW v2 narrow network
  (MIT) as a C forward pass on the CPU — a bit-exact port of SDRIAK's
  fused kernel, AVX2/SSE2/generic picked at run time, the weights built in
  (`weights/deepcw-v4-narrow.bin`, `dcw4_kernel.c`); e04's posterior
  stitcher at L1/G2/S3 (`dcw4_stitch.c`); words go out whole with a CTC
  call reader against MASTER.SCP as FIX tokens (`dcw4_callread.c`), the
  over break, frequency and SNR per keyed window (`decode_cw_v4.c`). A
  compute check (Settings, `/api/v4bench`, cached in the state dir) warns,
  `[decode] v4_guard` pauses the quietest v4 band when the worker pool
  (`v4_workers`, 0 = half the CPUs) falls behind. The old DeepCW backend is
  shown as "DeepCW v1" (key `deepcw`). `docs/DEEPCW-V4.md`; needs a live
  check on air.
- **A CW spot's speed** under the evidence extractor is the word's `dit`
  (decode_cw_v4.c `word_dit_text`, 2026-12-05): the call's own text over its
  length — from the first character's CTC spike to the last one's the
  station sent every further character and the 3 dits before it — pooled
  with the channel's last words of the same speed (±20 %, 20 s). Never back
  to runs of the line over a threshold: they fall apart on a weak or fading
  station and read 46–75 WPM for 30–37 (one call's ten readings 35–75, now
  37–37). Gate `dcw4-stream` [C]: 18/28/38 WPM ± 6 %, also fading to 30 %.
- **The evidence extractor** (`[decode] extractor`, default `balanced`; CW v4 only;
  `src/engine/callev.c`, `docs/EXTRACTOR.md`, 2026-12-01 at Dan's request): v4's
  words as events — keyed time, their own offset and level, the network's rows
  (`skim_decode_cw_v4_words` / `_take_word`, parsed from the SKIM_DCW4_WTAP
  record) — into tracks, voices and turns; calls by free-ends CTC summed over
  repeats (`skim_dcw4_kws_score`), the frequency's owner from CQ/TEST/TU vs
  "<call> 5NN"/"R <call>"; its spots go to the station table, the TCI sinks and
  the feed without the RBN gate. Presets fast / balanced / strict (how long a
  call read once waits); `current` (the text extractor) left the choices
  2026-12-04 (Dan) — a config naming it gets balanced, `SKIM_EXTRACT=current`
  is the benches' way to it. CQWW 2026, 160 band-hours: held 1.2 % (W 1.1, text 28.1), recall
  86.8 (W 81.1), bust 0.2 (W 3.0). `ionospotter-callev-replay DIR` = the pipeline's
  decisions on a word dump (`SKIM_CALLEV_TRACE`); gate `callev`. Off a contest
  it lost a station calling "CQ CQ DE <call>" (live 0.10.0 vs CW Skimmer
  12-03, the same hours: balanced 55 %, the text extractor 84 %): v4 glues
  "CQCQCQDE", QSB split a weak station into two voices — since 2026-12-04
  (CW presets) a glued CQ run is a marker, voices 5 Hz / 15 dB, a turn
  spans 3 s: a 2.5-h 80/40 m recording, recall 59.4 → 70.7 (text 86.8, held
  4.7 vs 9.2, bust 0 vs 7.1); CQWW recall 87.5, held 1.7, bust 0.3. A quiet
  band (2026-12-04, Dan; `qso` bits, CW only): under 25 of its spots in
  5 min (CQWW ~70, off a contest 2–5) "CQSKCC" is a CQ, "<whom> DE <who>"
  says who calls whom (who runs the frequency, else the one heard first),
  and a non-SCP call needs P down to 0.60 (three clean reads, not four) in
  two turns or named by its partner — the recording 70.7 → 79.9 (W 74.1),
  held 5.1, bust 1.3; CQWW unchanged (EXTRACTOR.md "A quiet band");
  `SKIM_CALLEV_WHY=1` says why a call was not spotted. hra2 runs
  `extractor=current` since 2026-12-03 until a build with this (which reads
  it as balanced). Its spot
  SNR is the word window's SNR in 500 Hz (`wsnr`, as the text path) since
  2026-12-03; a bin's level over the floor (`lvl − flo`) read 7–9 dB over CW
  Skimmer on the same stations. `skim_callev_set_callers` adds the callers it
  sees ("<call> 5NN", "R <call>", a bare call answering another voice;
  SkimCallevSpot.caller) for the pipeline's `heard_cb` only.
- **Stations heard not calling** (2026-12-02, Dan; CW): the pipeline's
  `skim_pipeline_set_heard_cb` — the text path's records with cq FALSE that
  pass the RBN gate but for the CQ, the evidence extractor's callers — go to
  the page's spot log (`nocq`, spots.tsv a 9th field) and the archive
  (source "(not CQ)"), once a call and band in 10 min, NEVER the telnet feed,
  the RBN port or PSK Reporter. The DX cluster marks them ·DE (italic call)
  with a "not calling CQ" switch, the map draws a ring; gates `callev`,
  `spotlog`.
- **IQ sources: TCI, or HPSDR Protocol 1 direct** (Red Pitaya
  `sdr_receiver_hpsdr`, 48/96/192/384 kHz, clock ppm correction; the wire is
  RF-inverted and ingest conjugates — `docs/HPSDR-P1.md`). `ionospotter`
  runs up to 16 receivers: 8 an IP of the board, `ip=b` bands from its
  second IP, `in=2` from IN2 (one pipeline per band and mode — CW, and RTTY
  beside it on the same IQ where `[bands]` says `rtty`; one telnet feed,
  console + web status). `[radio] host=auto` (the default) takes the
  first idle Red Pitaya a broadcast discovery finds — sent on every IPv4
  interface's broadcast and 255.255.255.255 (2026-12-04, Dan: a board on a
  second LAN was never heard); `--find-radios` lists them. RTTY spots skip the learned gate (a CW model).
  The RTTY pipeline publishes the pairs it copies (`rtty_pairs.c`); with
  `[decode] suppress_cw_on_rtty` (default off) the band's CW drops decodes
  on them — without it the CW pipeline is byte-for-byte unchanged. The FFTW planner is not thread-safe:
  plan create/destroy goes through `skim_fftw_lock()`. The FT8/FT4,
  JS8 and WSPR front ends run off the source's thread (2026-11-28, Dan):
  `rx_iq2_cb` copies a band's block into its queue, its own thread
  (`skim-digi-<band>`, `digi_thread`) pushes it with its arrival time; more
  than 2 s behind drops the block, counted (`digi_dropped`). The UDP
  receive buffer asks 16 MB (SO_RCVBUFFORCE, else ≤ rmem_max), P1 and SKRS.
- **A band's threads** (2026-12-05, Dan: "nepotřebovali by také více
  vláken?"; `[decode] engine_threads`, Settings → Decoders, advanced;
  `SkimPipelineConfig.threads`, `SKIM_ENGINE_THREADS` overrides): one
  `skim-engine` thread a band × mode was the ceiling — hra3 12-05 06:56Z,
  10 m opening at sunrise (384 kHz, phased, 3072 channels) dropped 21 k
  blocks, 15 m 3 k, the machine ¾ idle. Now a block's work runs on the
  engine thread + helpers (`skim-engine-h`, `pf_for` in pipeline.c): A's and
  B's channelizer side by side, then the channels in chunks of 32
  (`chan_pass`), each chunk's decodes in its own array, joined in channel
  order — byte for byte the single thread's (gate `engine-threads`: a
  phased 20 m pair, v4/v3/DeepRTTY on 1, 3, 4 threads; the whole golden
  ran identical on 4). 0 = auto (`skim_pipeline_auto_threads`): one a 1536
  channels, phased counts twice — 1 up to 192 kHz, 2 at 384 kHz, 4 at
  384 kHz phased, ≤ ¼ of the CPUs. DeepCW v1 (its `g_band_floor`) and the
  tone splitter stay on one. Every helper acknowledges every round
  (`pf_acked`) — a helper waking late once read one round's task count
  against the next's counter (a hang under load). Phased 20 m replay, v4
  async: 6.8 s on 1 thread, 3.6 on 4. The helpers' CPU is in
  `cpu_cw`/`cpu_rtty`; status.json bands `threads`, ×N in the Status table.
- **The managed Red Pitaya** (`docs/REDPITAYA.md`, branch redpitaya
  2026-11-25): the skimmer's agent `rp/agent/ionospotter-rp.c` (static armhf,
  `-Drp_agent`, shipped in the AppImage) replaces Pavel Demin's two
  servers on the same bitstream — Protocol 1 as his on both IPs, each
  receiver's input live (the Hermes ADC word from the skimmer's own
  client only), its orphan stop, `ctl status`, NEON FIFO reads and UDP
  GSO. `src/headless/rp_manage.c` runs the board over the system's ssh:
  the root password once (askpass = this binary over a unix socket, never
  stored), the skimmer's key, the board's host keys kept on the card,
  install / uninstall (Pavel's start.sh kept as start.sh.pavel),
  `/api/redpitaya` (managers), `--redpitaya CMD [HOST]`. `[rp] mode`
  p1 | extended (IN1 → IP A, IN2 → IP B), `b_host`, `b_rate`; 384 kHz
  takes 4 receivers an IP and ~7× the PC's CPU a band. Settings → Receiver →
  Red Pitaya (diagram, buttons), Statistics → Red Pitaya. After any change on
  the board, re-run the new-user install check (REDPITAYA.md). Two-antenna
  phasing (`docs/PHASING.md`): the engine's combiner (`combiner.c`: per
  channel Auto/MVDR/MRC/Fixed/A/B) and its meters (`phase_meter.c`: gain over
  the better antenna, floor drop, coherence, estimates) are built with
  gate `phase`, P0's tool `ionospotter-phase-bench A.cf32 B.cf32` with gate
  `phase-bench`; the pipeline phases a band with `cfg.phased` and
  `skim_pipeline_feed2/push2` (B NULL = decode A; `SKIM_REPLAY_B` replays a
  pair) — unphased it is byte for byte as before; agent 0.4 pairs two
  streams (one FIFO reset for both, epoch + sample index in a marked
  stream's C&C — REDPITAYA.md; not on the board yet); a `[bands]` line
  with `ip=ab` (`[phase]`, `phase=`) takes a receiver on each IP, paired;
  the client's indexed blocks go to a pairer per band
  (`source_hpsdr_p1.c`) that hands A+B to `iq2_cb` → `push2`, A alone
  while B is missing; status.json bands carry `phase` (null when not
  phased). The band's own IQ (waterfall, FT8/JS8/WSPR) is the band-level
  combination (`band_combine.c`, the combiner's group canceller, w_A = 1);
  the waterfall's Φ shows what phasing gives, measured ("Φ +1.3 dB",
  2026-12-05) and opens the phasing
  panel — it no longer turns phasing off (2026-12-04, Dan; A/B alone only
  in Settings) (`in=12` phases on ONE IP — two of its
  receivers, IN1 and IN2, the other IP left free), its line shows gain / interference /
  coherence per channel (`GET /api/phase`). The antennas' names (`[rp]
  in1_name`, `in2_name`, ≤ 24 characters; status.json `antennas`, for
  everyone; `antIn`/`antAB` in app.js) label IN1/IN2 and A/B wherever
  phasing is switched or shown. Statistics → Phasing: a coarse
  waterfall of what it gave (`phase_hist.c`, `<state>/phase-<band>.bin`,
  a minute × 7 d + a quarter hour × 90 d, `GET /api/phase_hist`). Settings
  → Bands & modes: antenna "both — combined Φ" (IP "A + B · 1 on each"). The waterfall's Φ opens the phasing
  panel (a try of Auto/MRC/MVDR; folded: Fixed gain/phase, "Find the null",
  M1–M3, Save →
  `[phase.<band>]` in the config, no restart — since 2026-12-05 (Dan) never
  the mode: every phased band runs `[phase] mode`, an old band `phase=` is
  read and dropped; `[phase] mode` default **auto** since 2026-12-05 (MRC
  from 2026-12-04; an explicit `mode=mrc` in a config stays MRC),
  Settings → Bands & modes (under the bands' table); a waterfall change
  lasts while the band is watched there, 15 s after it goes back — status
  `phase.preset`/`live`, "ΦAuto +1.3 dB" in the Status table; the panel's
  phasor of the tuned channel, a click (with "edit by a click" ticked) =
  that channel's own weight, `chan=set`, never
  saved — PHASING.md). `[record]` of a phased band
  writes the pair (`YYYYMMDD-<band>-HHMMZ-b.cf32`, each .meta names the other;
  since 2026-12-02 a file a UTC hour, `[record] enabled`).
  Layer 2: CW v2/v3/v4 give `mark_prob` (decode.h), the combiner steers a
  locked station's channel from its marks/spaces (`skim_combiner_mark`,
  `[phase] layer2`, default on).
  rp-f08908 runs agent 0.5 since 2026-11-26 (both FIFO resets released
  together); IN2 has a wideband RX antenna since then — P0 on the air:
  +1.5 dB over IN1 on most bands, +3 dB on 160 m (PHASING.md).
- **Phasing that pays** (2026-12-05, Dan: "aby byla efektivní, nebyla
  kontraproduktivní"; PHASING.md "The better antenna, Auto and the measured
  gain"). The combiner: a **reference antenna** per noise group — the one
  the band's stations are better on, learnt from the held stations (median
  B/A, 30 s, 1 dB hysteresis; a group with 3 stations of its own goes by
  them), A until learnt — for every channel nobody holds and for the
  band's own IQ; the gate and the quiet channels each antenna against its
  OWN noise; mode **Auto** (`SKIM_PHASE_AUTO` = 5, `[phase] mode=auto`):
  MRC, a null only where a group's coherence held 0.4 for 2 s, until under
  0.3; two guards per channel — by the estimates, and by the measurement
  (1 dB under the better antenna for 5 s → that antenna for 60 s). **Measured
  gain** (`skim_combiner_mark`, chan_info `meas_*`; status `phase.meas_db`,
  `meas_a_db`, `meas_b_db`, `meas_n`): the power of A, B and the output on
  the samples the channel's CW decoder called key-down and key-up — the
  number every page leads with; it reads low on strong stations (+2.2 for
  +3.0), CW only. The band's own IQ has two sets of coefficients
  (`skim_combiner_band_coef` the waterfall's, `skim_combiner_digi_coef`
  FT8/JS8/WSPR/JTTY's: never a station's weight — per-station weights
  decoded 2–5 % fewer FT8 messages than one antenna). The **watchdog**
  (`phase_watch_tick`): 10 measured minutes at −0.5 dB or worse → the
  better antenna alone for 30 min (`phase.watchdog`, "Φ → IN2 alone" on
  Status). The waterfall: Φ is the measured number, **Σ | A | B** beside it
  is this viewer's monitor (`src=` on the socket, `skim_hd_waterfall_push3`
  — picture and sound only, never the decoding; the A or B key held = a
  quick listen), the panel floats in three layers (bars A/B/Σ of the tuned
  station; a manager's try; the expert's fold). Statistics → Phasing leads
  with the **verdict** (`GET /api/phase_hist?verdict=1`, phase history v2
  with the measured series, v1 carried over): 7 days, does it pay, and a
  button that sets the band to its better antenna in Settings (unsaved).
  **Any change to the combiner goes through `tools/phase-calls-bench.sh
  BUILDDIR PAIRDIR`** (recorded pairs as A / B / each mode: CW calls, FT8
  messages) — eight pairs 2026-12-05: A 36 calls / 1254 messages, B 32 /
  1224, Auto 36 / 1276, MVDR 37 / 1275, MRC 35 / 1264. **FT8/FT4 on both
  antennas** (`[phase] digital`, Dan 2026-12-05; Settings → Bands & modes;
  default `combined` = as before): `window` — each dial takes A's and B's
  IQ beside the combination (`skim_hd_ft8_push_div`), every cycle the
  window is measured on B against A (`src/headless/win_snr.c`: 23-Hz bins
  while the stations send, each over its LOCAL floor — the slot's gap and
  a whole-window floor both read 40 m wrong), averaged in the pipeline
  (`skim_pipeline_phase_ref_hint`: 3 cycles, ±2 dB) into the digital
  modes' reference antenna of the window's channels
  (`skim_combiner_set_digi_ref`); `merged` — … and A and B are decoded
  beside the combination, a message once (`SkimFt8Decode.src`), counted by
  who decoded it (status `ft8.rx[].div`, Statistics → Phasing, datalog
  `digi`). Five pairs: combined 1285 messages, window 1294 (30 m 31 → 39),
  merged 1418 (+10 %) for 3× the FT8 decoders' CPU.
  `ionospotter-ft8-replay A.cf32 --b B.cf32 --digital …` runs a pair the
  product's way. **JS8 is merged too** (v0.11.1, Dan 2026-12-05: "finish
  merged decoding for JS8"; `window` leaves it on the combination): a dial
  takes A's and B's IQ beside the band's own (`skim_hd_js8_push_div`), each
  with a front end and a kept-running helper of its own (the decoder's
  soft combining is a stream's own); a frame once — dial, period, submode,
  raw + type, frequency within 4 tones — with `SkimJs8Decode.src`, the
  best SNR and quality; deep in one stream + clean in another = clean
  (`merge_frame`), the same deep frame on several streams of ONE period
  confirms nothing (the combination is made of the two antennas);
  status `js8.rx[].div`, Statistics → Phasing's JS8 table, datalog `digi`
  `"mode":"JS8"` for a period that held a frame. NOT measured on air: the
  pairs hold one JS8 frame (40 m, only A decoded it: combined 0, merged 1;
  `ionospotter-js8-replay A.cf32 --b B.cf32 --digital merged`); js8d CPU
  4.7 → 14.1 s on 180 s. The js8 gate's merged part uses a fake decoder
  that answers by the stream's work dir for the deep-then-clean case — a
  frame on the edge of decoding (deep at −19 dB, clean at −17, nothing at
  −20) is no gate. WSPR not merged. The page was looked
  at in headless Chromium (`chromium-headless-shell` on hra2, driven over
  its DevTools port) against the simulated board, as `tests/rp-two-ip.sh`
  starts it — Status, the waterfall's bar, panel and monitor, Statistics →
  Phasing, the seven Settings panes; the simulated board plays noise only,
  so the measured numbers there were put into the JSON the page fetched.
  Not tried: the sound, dragging the panel, a phone's width.
- **The page for a newcomer** (2026-12-05, Dan: "očima uživatele, který o
  věci nic neví"). Status: the header says "receiving N bands" and the CPU
  as a share of the machine (status.json `cpus`); a visitor's one-sentence
  what-is line (`#whatis`, localStorage `skwhat`); the first-visit dialog
  is two coach marks on the page — the eye, the speaker — shown once calm
  (`coachSync`, `skhints`); the filters on now are chips with their own ×
  beside "clear all" (`Dxc.chips`; clear = every mode on) — since v0.11.2 a
  mode left out says so under itself in the bands' legend, "hidden ×" in its
  own column (`.lg-col`, `.lg-tag`; Dan chose it of three drawn designs,
  2026-12-05), and the chips beside are the other filters ("also:"), a mode
  only where the legend has none for it (a peer's; `chips(modes, true)`); the engine's
  counters live under Details; the DX cluster shows one phasing column by
  default (Φ dB; A|B % and the A/B bar under "columns"). Settings: seven
  tabs (below). The waterfall's bar is four named groups — View (the
  picture's own settings under ⚙), Listen, Decode here, Antennas — and a
  first look gets one line on what the mouse does (`#wf-hint`,
  `skwfhint`). A new control goes into the group whose question it
  answers; a new setting into one of the seven panes, its note's first
  sentence standing alone.
- **The skimmer's own FPGA** (`docs/FPGA.md`, branch fpga 2026-11-27):
  `fpga/` (red-pitaya-notes' build, pinned; `fpga/build.sh`, Vivado 2025.2
  on hra2 with the service stopped) builds `ionospotter_rp_122_88`: 24 slots,
  each its own input, frequency and rate, two CICs + time-shared FIR and
  half-bands at unity gain, a DMA ring, a hardware index in every word,
  ADC peaks/clips (0.5: no DAC, a 16-bit mixer into a 3-stage CIC, an
  unused slot's DDS held — it ran the Zynq past 85 °C: FPGA.md "Heat").
  Agent 0.6 (`--fpga auto|stock|skrf`, `--sim-skrf`) serves P1 on its
  slots and SKRS (`src/engine/rp_stream.c`: recvmmsg + 4 work threads;
  `[rp] stream=skrs`, a band's `rate=`). A band the skimmer does not use
  costs the board nothing (Dan, 2026-11-27): `bands_in_use()` (a decoder
  running, an FT8/JS8/WSPR dial, a waterfall viewer, a worker, a
  recording) → the source → SKRC 4, the slot off. A band's schedule
  (`[schedule]`, `utc=` of before) pauses it outside the window ("schedule"); `[thermal] fpga_limit_c` (82)
  is the thermal guard once more on the board's FPGA reading (a second
  governor, "fpga-hot"; the guards skip a band the other has off);
  `[idle]` (Settings → System → Closed bands, off by default) parks a band without
  a spot for after_min (60), tested every 30 min for 5 ("idle").
  Statistics → Red Pitaya shows each band's slots on/off (`rp_bands`) and
  the board's restarts as ↻ on its temperature chart (stats `rp_boot`: its
  uptime fell, or both IPs silent ≥ 90 s and back — 2026-12-02, four in four
  days, nothing in its temperature, load or traffic before them).
  The PC needs `net.core.rmem_max` ≥ 8 MB (16 MB in
  /etc/sysctl.d; `--install-service` offers it, the page warns locally). Settings → Receiver → Red Pitaya installs it
  (the .bit in `fpga/bin/`, shipped like the agent; `--redpitaya
  install-fpga|install-stock`); Statistics shows the ADC peaks and clips.
- **The band × mode matrix** (2026-11-27 at Dan's request; Settings →
  Bands & modes → Modes and schedules, `drawMatrix` in app.js; since v0.11.2
  under a digital mode's tick stands how deep it decodes — FT8/FT4 Fast /
  Normal / Deep, JS8's submodes and "restarted" while its decoder is not
  kept running, WSPR Normal / Deep, with "×3" or "A·B" on a band on both
  antennas (`digDepth`; the button opens `#mx-pop-dig`, which writes the
  Decoders tab's own fields), and Phasing's method and "on both antennas"
  get an amber edge and "back to …" off their recommended setting,
  `recShow`; a setting that costs CPU as it stands carries a "CPU" mark and
  what it costs, and stays in sight without "advanced settings" — index.html
  `data-cost="VALUE=what;;…"` on the rate, the CW and RTTY engine, FT8's
  depth 3, JS8 not kept running, the digital modes merged; `costShow`, the
  matrix's engine and depth names in amber with it — Dan, 2026-12-05:
  "nastaveni, ktera maji negativni dopad na vykon maji byt zvyraznene"): a `[bands]` line
  names its modes — cw[:engine], rtty, ft8, ft4, js8, wspr, `none` (only
  received); `[schedule]` `<band>=` / `<band>.<mode>=` windows
  (`src/headless/schedule.c`: HHMM-HHMM, A..B with sunrise/sunset ±N[h],
  night/day/grayline; the sun from `[station] locator`'s 4 characters,
  NOAA's formulae; gate `schedule`); `utc=` is the band's schedule. Every
  mode a band decodes off = the band off (`sched_off`, slot off); a mode
  off = `mode_off` (paused_why "schedule", `skim_hd_ft8_pause`, JS8/WSPR
  not pushed). No digital token in any line = the old way (`[ft8]`/`[js8]`
  enabled + bands, `[wspr]` enabled → per band in config.c); the page keeps
  those keys in step when it saves. FT8/FT4/JS8/WSPR report under `[feed]
  call` and `[station] locator`[0..3] (the decoders' own call/locator keys
  are read and left). status.json `sun` {rise_min, set_min}, `sched_off`
  {band: ["band"|mode…]}; /api/config bands carry ft8/ft4/js8/wspr and
  `sched`. The default ini: every mode on every band. A new viewer's map:
  calls and SNR off. A portable call's DXCC is its shorter part (9A/OK1XYZ
  = Croatia; map.js `locate`, dxcc.c the same).
- **Where each mode goes** (2026-11-28 at Dan's request; Settings → Spots out →
  Where the spots go, `drawRoutes` in app.js): `[feed] telnet=`, `rbn=`,
  `pskreporter=`, `wsprnet=`, `archive=` — mode names (CW, RTTY, FT8, FT4,
  JS8, WSPR), `none` = nothing, blank = the default; what each can take is
  `SKIM_HD_TO_CAN` (RBN port CW/RTTY, WSPRnet WSPR, telnet, archive and
  PSK Reporter all — PSK Reporter's default stays FT8/FT4/JS8; its CW/RTTY
  are the feed tap's spots of our own pipelines and workers, never a peer's
  (`spot_peer`), WSPR from `wspr_spot`, `cfg.pskr_more`; 2026-11-30, Dan). A key left out takes the switches of
  before (`[feed] rtty`, `[ft8]`/`[js8]` `feed`/`upload`, `[wspr]
  upload`; an upload never asked about = on), the page writes both in step
  and the new keys win; cfg.route[] as wanted, the old booleans derived. The
  telnet feed and the RBN port are `SkimRbnFeed`s with a mode mask
  (`skim_rbn_feed_set_modes`): it stops the line only — the tap (page,
  archive, hub) and the relay see every spot, so RTTY now always reaches
  the feed object; the archive filters in `spot_log_add`, PSK Reporter in
  ft8_spot/js8_spot. An upload without [feed] call and [station] locator
  is no longer a config error: nothing is sent, `upload_no_station`, the
  log and the page say so. Gates `config`, `rbn-feed`.
- **Settings → Receiver (the Red Pitaya), the guide, the clock** (2026-11-27, Dan's test
  rounds): Stream = Original from Pavel Demin (P1) | IonoSpotter's own
  bitstream (SKRS; "Decoder bitstream" until 2026-12-04); Inputs = Custom | Split (`rp.mode` p1 | extended); *Install the
  agent* takes the bitstream Stream asks for (fpga=ionospotter|stock) and the tab
  warns when the board runs another. The board's diagram (`boardSvg` in
  app.js, in Receiver and Bands & modes): antennas in their input's colour, a cell
  a receiver/slot in its band's colour with the input's stripe, Φ joining a
  phased band's cells, the IPs and who takes them (another program holding
  IP B = phasing on IN1 alone, also "⚠ Φ off" in Bands and on Status); an
  IP this decoder leaves to another program (or free) is fed by a dashed
  line from the input its receivers take (`otherInputs`: Split → IN2 on B,
  else the agent's `sel=`, else Pavel's start.sh = IN1 on both IPs). The
  setup guide (`wzOpen`/`wzPlan`/`wzApply`/`wzFinish`): call/locator first (2026-12-05), source, antennas + phasing,
  board shared or not, the receiver (Pavel Demin's P1 or the decoder's
  bitstream SKRS — asked since 2026-11-30, Dan; SKRS only with the board
  not shared; a bitstream other than the board's is installed by the guide
  itself at its end — connect with the root password if needed, then
  install, `wzFpga`/`wzInstallFpga`, 2026-12-04), bands + width
  (SKRS: each band as wide as its CW + digital part, `WZ_FIT` from
  FPGA.md, the centre from the band's low edge — or one width), modes +
  CW engine (a new spotter: v4.1 DeepCW) → a plan (P1 shared: in=12 on IP A, max 4
  phased; P1 alone: ip=ab, max 8) → "Save and start" (the form filled, the
  bitstream install awaited, then the form's own submit: checks, the summary
  of what changes, the restart) or "review first" (the form, unsaved); "recommended" marks (`.rec`). The clock against the RBN
  (`src/headless/ppm_rbn.c`, /api/ppm, gate `ppm-rbn`): RBN telnet under
  [feed] call, pairs = same call ≤ 2 min and 1 kHz, trimmed mean → ppm to
  use (into host@ppm or clock_ppm); `SKIM_PPM_RBN_HOST=host:port` a
  stand-in. The FPGA thermal guard runs on SKRS only (on Pavel's bitstream
  a pause did not cool the board: 82.6 → 82.8 °C). The waterfall's RTTY,
  FT8, JS8 and WSPR buttons are always there (2026-11-30, Dan): a dial the
  skimmer does not decode opens with the view on its window and "not
  decoded" (`Wf.idleDials` from app.js's dial lists); JS8 and WSPR put the
  dial's window in the waterfall's left half and the palette in its right
  (`ft8Focus(d, true)`, `Wf.rightHalf`); the WSPR palette
  (`web/wspr-palette.js`) lists `/api/wspr?dial=&since=` (3 h) as WSJT-X.
- **Each tile its switch** (2026-12-04, Dan: "není zřejmé, jak se zapíná"):
  `[access] enabled` (default on; off = no seats), `[archive] enabled` (on
  without a dir = `~/ionospotter-spots`), `[filter] call_enabled` (the DX
  filter and my call's busts), `bad_enabled`, `good_enabled` (the list and
  the file), `[hub] enabled`, `[peers] enabled`, `[status] console` (the
  terminal's line; the tile is "Web port and console"). Off keeps the values;
  without the key each reads as before (on while its value says so —
  config.c and the page's `DERIVED` in fillSettings, as `[record] enabled`);
  a tile off is dimmed (`data-tile`, `tileSwitches`). Gate `config`.
- **The connection's speed** (2026-12-04, Dan; Settings → Visitors → Access
  → Measure the connection; `src/headless/speedtest.c`): M-Lab's ndt7 —
  locate API, a WebSocket download and upload (~10 s each, libsoup, its own
  thread; the upload's speed = the server's TCPInfo count), never Ookla
  (its terms forbid other clients); `/api/speedtest` GET/POST managers, the
  last result `<state>/speedtest.json`; the page fills Visitors in all =
  ¾ of the upload / 0.4 Mbit/s a window (and From one address 1 under 10),
  unsaved. M-Lab publishes each test with the PC's IP — the tile says so.
  `SKIM_NDT7_LOCATE` = the gate's stand-in; gate `speedtest`.
- **The top bar** (2026-12-04, Dan): the logo or the call opens the logo's
  card (`#brand-card`, the sign-in's look, the tip's words); a click
  anywhere else on the bar but a link, button or the menu folds/unfolds the
  page's picture as the arrow (which sits right after the locator).
- **Settings for a newcomer** (v0.9.1, 2026-11-27, Dan's picks A B C E G H
  I of a novice review): class `adv` marks the expert settings, hidden
  until "advanced settings" (`advApply`, localStorage `skadv`; hidden ones
  keep their values; a tab left empty hides); the guide opens by itself
  while `feed.call` is empty (and a manager's new page goes straight to
  Settings, once a browser tab; the offline card never covers Settings —
  2026-12-02); GET `/api/radios` (managers, a broadcast, 1 s
  on the main loop) behind Settings → Receiver → Find Red Pitayas and the
  guide's receiver step; a band ticked on with IP A full goes on IP B when the
  board has one (agent or b_host) and nothing else holds it (`b8Room`);
  `inlineWarn` puts a warning beside an upload/RBN without call or
  locator, a sun schedule without a locator, SKRS on Pavel's bitstream;
  the RTTY palette's ⚙ keeps its settings per browser over the
  [rtty_palette] defaults (Settings keeps open_on_spot only); CW v2 and
  DeepCW v1 are advanced choices (DeepCW v1 left every engine list on
  2026-12-02, Dan — never tested; the backend and `cw:deepcw` in a config
  still work). Since 2026-12-02 (Dan) each column of the band × mode matrix
  has its own switch (all bands on / off, half-checked when mixed); Spots
  out starts with Where the spots go; since 2026-12-05 (Dan) a band's
  antenna is one column — IN1, IN2, both — and for both the IP column picks
  one way (A · 2 receivers, B · 2 receivers, A + B · 1 on each), so the two
  ways of phasing cannot be mixed.
- **`meson test` = 58 gates** (DeepCW skips without the model, golden skips
  without its inputs in `/var/tmp/skimmer-iq/golden`; `ft8d` and `ft8` exist
  only with gfortran, `cw-palette-net`, `neteq-js` and `link-js` only with node, `js8` only with C++20 + Boost headers). `headless-mock` runs
  the whole ionospotter on `[radio] type=mock` (no radio).
- **Hub, workers, peers** (`docs/HUB.md`): the PC with the radio passes the
  IQ of `@name` bands as int24 over TCP :7380 (`src/headless/hub.c`) to
  workers (`[radio] type=hub`, `source_hub.c`) whose bands and policy come
  from the hub's config; `[peers]` reads other feeds (`peers.c`); all of it
  leaves on the hub's feed under its call, deduplicated
  (`skim_rbn_feed_spot_external`); UDP 8075 discovery (`discovery.c`).
- **The web page** (libsoup 3, `src/headless/web.c`, static files in `web/`
  built in as a GResource, plain JS/SVG — no libraries, it must work
  offline; the look of IP-rotator/wifilt, Roboto Condensed built in):
  status = an azimuthal map of the last 30 min of spots, a call once at its
  newest spot (`web/map.js`, data
  `web/map/` from IP-rotator) + the DX cluster with column filters
  (`web/dxc.js`), both from `/api/spots`, + the bands table (10 m on top:
  two stacked bars a band, spots of the map's age and active decoders, each
  mode — CW, RTTY, FT8, FT4, JS8, WSPR — its part in its colour; FT8/FT4 (and JS8) active =
  the senders of the last minute, WSPR = its newest cycle's stations) with
  a heat map of the continents each band is open to (the modes counted,
  the map's age; how open, not how busy — two loud stations are an open
  band; `web/cont.js`: a call's continent from the map's DXCC labels). One
  mode filter and one age (5/10/15/30 min) for the page: the legend's eyes
  and the age buttons over the map set the DX cluster's Mode and UTC
  filters (`Dxc.setMode`/`setAge`, kept in `skdxc`); a mode left out stays
  grey in the bars and leaves the numbers, the heat map, the map and the
  cluster; the ladder's "clear filters" (on the modes'
  line) clears every filter of the page, the DX cluster's "clear column
  filters" only its own columns (2026-12-02); the ladder's band eye IS the
  DX cluster's band filter
  (`Dxc.setBand`, one filter for the map, the cluster, the counts and the
  heat map), the eyes over the heat map's continents are one more
  (`Dxc.setCont`, in the Country column's menu too; a call of no known
  continent stays), and the counts and the heat map pass the cluster's other
  filters too (`Dxc.passes`); a click on any of these eyes opens a small
  menu by it (`openEyeMenu`, 2026-11-28, Dan): OFF (ON while it is out),
  ONLY (the rest of its group out — `Dxc.setOnly`), ALL (`Dxc.setAll`);
  since 2026-12-05 (Dan; skdxc v5, applied once) the modes stand CW RTTY
  JTTY JS8 WSPR FT8 FT4 (ladder, legend, filter), a first look has only
  CW, RTTY, JTTY, JS8 on and the columns From, WPM, Band off; the Mode cell
  is in its mode's colour (not CW); a digital spot's message (`msg` —
  FT8/FT4, JS8, JTTY, WSPR; `spot_msg` around the feed call, /api/spots
  `msg`, spots.tsv a 10th field; a JS8 frame's without its "CALL: " —
  `skim_js8_body`, the call stands in its own column) spans the phasing
  columns where they stay empty; A↔B carries the band's phasing mode as an icon (MRC / MVDR, from
  status.json) in place of the phase's arrow; the DX cluster's columns are wifilt's, in its
  alignment (UTC, kHz, DX, km with the bearing's arrow, From, SNR (was dB), WPM,
  then Band, Mode, Country — Mode after Band since 2026-11-27, Dan; Φ dB after SNR while a phased band's
  spot is listed: G of the spot's station, G_A in its tip — the pipeline
  hands them to the feed's tap only, `skim_rbn_feed_spot_phased`, the line
  unchanged; /api/spots `phase`, `phase_a`, spots.tsv an 8th field; then A|B % — each antenna's part of the station in the output, |ca|²·P_A vs |cb|²·P_B, `share_a`, 2026-12-04, Dan, also in [datalog] spots; since 2026-12-05 A↔B is the combiner's own B − A where it held the station (`held`, the one A|B % follows — MRC squares it), the meters' longer view in the tip (`ab_meter`); not held = "A" (MRC sends A alone) or –; since v0.11.2 (2026-12-05, Dan: "muze byt v sloupci A↔B namisto auto skutecne pouzita metoda?") A↔B's icon is what the combiner applied to this spot's station, Auto resolved — `how`: mrc, mvdr, a, b (one antenna alone: mode A/B, the guard, "never below the better antenna"), fixed (`SkimPhaseHow`, `skim_combiner_chan_info` → `SkimStation.phase_how` → `SkimRbnPhase.how`; /api/spots `how`, the spot log's 9th phased field, spots.tsv's last column) — the band's mode only for a spot without it on a band that is not Auto; and Φ dB, A|B %, A↔B are all on at a first look (dxc.js `F.v` 7 turns them on once for a stored state)); the map's wheel zooms only inside
  its circle; a newly opened page starts on Status (the tab is kept in
  sessionStorage, for a reload); scrolled, an arrow up (`#to-top`) on the
  line between the map and the bands at the window's bottom edge (one
  column: at the right) takes the page back to its top; About (a `<dialog>`, everyone) names the
  authors and decoders, README's Credits every licence;
  the table's status column says what a worker or a guard does
  with the band; statistics (`stats.c`, three
  rings: 1 min × 7 d, 15 min × 90 d, 1 h × 2 y, saved in place; file
  version 12 (2026-12-05, Dan: "samotne cislo nevypovida o tom zda jde o
  polovinu nebo promile") = what the losses are out of — `pipe_blocks`,
  `ft8_cycles`, `js8_periods`, `rp_pkts` (sums, the LAN only): the Losses
  table writes a count as "12 / 346k" (`lossCell`: only where every bucket
  of the column has its total — history before 12 has none; the Red
  Pitaya's overflows stand beside the packets its agent sent); version 11 (2026-12-02, Dan) = the CW v4 guard's pauses a band
  (`load_shed`, the share of the minute its CW was off — amber over the
  CW strip in "active decoders"; the thermal guard's stay red); the Losses
  table's % is of its column's whole time (the `lost_mean`,
  `digi_drop_mean`, `v4_late_mean` twins in stats.json), the worst minute
  and the busiest bucket in each value's tip; version
  10 (2026-11-28, Dan) = what the decoders let go a minute:
  `digi_drop` (% of the FT8/JS8/WSPR front ends' IQ dropped, worst),
  `pipe_drop` (CW/RTTY pipeline blocks), `ft8_skip`, `js8_skip` (cycles,
  periods), `v4_late` (% of CW v4 windows late, worst) — the LAN only, as
  `lost`; Statistics' head is a summary — a row a mode (now, spots,
  calls), Station, Losses (`renderStatsSummary`) — and "What the decoders
  let go" a chart while the range has any (`renderLoss`); version 9 = 16
  bands and the Red Pitaya's series (FPGA °C, its load,
  Mb/s each IP; since 9 its FIFO overflows, each input's ADC peak and
  clipped 5.3-ms windows — the agent's `clip_n1/2`; version 7 = 8 bands) and four modes, CW, RTTY, FT8 (FT8 + FT4) and JS8 (every
  submode; for both: spots, senders that appeared, as "active" the senders
  heard a minute, SNR), and the helper programs' CPU (`cpu_helpers`:
  ionospotter-ft8d, ionospotter-js8d — a kept-running one read from /proc —,
  ionospotter-wsprd — outside the process's own; since v0.11.2 every helper,
  the running ones too — `helper_ticks`: the children waited for + each
  running child from /proc/self/task/*/children, so ionospotter-jttyd, which
  never ends, counts; status.json `cpu_helpers_pct` is the same over the last
  half minute (the LAN only) and the header's CPU is the process + its
  helpers, of the machine, the tip says them apart (`cpuLoad`, a worker's
  row too) — Dan, 2026-12-05: "CPU 16 %, 87 °C" was the process alone, the
  helpers were another 8 cores); version 5 added the thermal
  guard's pauses per band (`thermal`, the share of the bucket off — red in
  "active decoders by band"), 6 FT8; a version 3–6 file is carried over and
  kept as `stats.bin.v3` … `.v10` for an older build; ≈ 97 MB), settings (one parser:
  `skim_hd_config_apply_form` → `skim_hd_config_parse` → save with a
  backup → restart: exit 75 under `SKIM_SUPERVISED=1`, else exec) in
  seven tabs by the manager's questions (2026-12-05, Dan; pane ids
  station = call, locator, telnet address, the antennas' names, the page;
  receiver = source + hosts, stream, rate, ppm, inputs, IP B + the board;
  bands = the table with ONE antenna column (IN1 / IN2 / both — combined Φ;
  P1 keeps an IP column that says where the receivers are taken, SKRS has
  none — the file's `ip=`/`in=` as before, `antPicked`), `phase.mode` under
  it while a band is on both, + the matrix (the engine's name under a CW or
  RTTY tick opens that band's engine); decoders = CW, RTTY, FT8 · JS8 ·
  WSPR; spots = routes, telnet port, RBN, archive, the filters; visitors =
  sign-in, seats, the manager's password; system = CPU, thermal guard,
  closed bands, propagation, updates, recording, datalog, hub/peers, web
  port; a tab name of before maps over, `PANE_WAS`; one form, Save
  takes every tab; a dot marks a tab edited, a red one a tab with a wrong
  field; a note shows its first sentence, the rest under "(i) more" (the i drawn by the stylesheet) —
  `noteFold`, `data-nofold` keeps one whole; Save first lists what changed,
  "tab › tile › label: before → now" — `saveSnap` at fillSettings,
  `saveChanges`, `<dialog id="save-sum">`; the "?" tour covers Settings,
  a step's `pane` opens its tab — `showPane` in app.js), log.
  Managers only (settings_from, no proxy headers, a Host that is this
  machine — DNS rebinding): Settings and Log (cut out of index.html for the
  others), /api/config, /api/log, /api/spotters, every POST; viewers get a
  status.json without addresses, paths and switches; the locator leaves
  the skimmer as its square only (4 characters, everyone but a manager);
  the map's centre goes apart as numbers (`/api/spots` `centre`,
  `map_centre()`, 2026-11-28, Dan): the locator whole for a manager and
  the LAN, from outside its cell of 3 × 3 subsquares (~18 × 14 km) — else
  the call's DXCC. A blank config value is the default (the
  form sends empty fields; `given()` in config.c). Settings → Bands & modes lists
  the Rate's segments as CW Skimmer has them (45.5/91/182 kHz from each
  band's low edge, `segments()` in app.js; a second one is `80m-2`; 60 m
  too from 5330 kHz — not CW Skimmer's, 2026-12-04, Dan), up to
  8 on, plus bands of the user's own; off segments with nothing set are no
  [bands] line. *From CW Skimmer* takes SkimSrv's rate and ticked segments
  (`/api/skimsrv`, `skimsrv.c`: its SkimSrv.ini under wine on this PC, the
  band keys of [Skimmer] only; else a file chosen in the browser). Rules and the audit:
  `docs/WEB-SECURITY.md` — keep them when adding an endpoint. Frequencies show
  with a space after the MHz (`fmtKhz` in app.js); the charts share one plot
  frame and one crosshair. The "?" in the menu (Status, Statistics,
  Waterfall; `web/tour.js`, 2026-11-24 at Dan's request) runs a guided tour:
  the page dimmed and blurred around one part at a time, a card with what
  it is — "Got it" next, Back, "End the tour"/Esc; parts not shown now are
  skipped.
- **The page's picture** (2026-11-30, Dan): unfolded over the top of the
  page (`#banner`, at most 2/3 of the window, "fold" — localStorage
  `skbanner`) and behind the sign-in: the picture a manager uploads in
  Settings → Station → The page (`POST /api/banner`, PNG/JPEG/WebP/GIF by
  magic, ≤ 4 MB, `<state>/banner.img`, at once — not part of Save; unfolded it
  is never cropped since 2026-12-02: as tall as its aspect allows, the sides a
  blurred copy, the fold a round ⌃ in the middle of its lower edge), else
  the block diagram (`docs/block-diagram.svg` built in as
  `banner-default.svg` — offline, nothing from GitHub); its words
  `[page] banner_text` (≤ 600 characters, lines kept as \n; the first line a
  title, the rest smaller — `bannerWords`, 2026-12-04). `GET
  /api/banner`, `/banner.img` are public (web.c; WEB-SECURITY.md).
  Unfolded (a page's first look or the arrow) it rolls itself up after 5 s,
  slowly (`bannerAuto`, not while hovered, not remembered — 2026-12-04, Dan).
- **The waterfall** (`src/headless/waterfall.c`, `web/waterfall.js`, WS
  `/ws/waterfall`): `rx_iq_cb` pushes every band's IQ, which returns at once
  while nobody watches it; a watched band runs FFTs of 8192 (16384 at
  192 kHz), half overlapping, into a 32-frame ring; each viewer asks for
  band/lo/hi/w/rate and gets bytes (0.5 dB from -160 dBFS), acks each row
  (no ack → fewer rows); `p=N` every 2 s is answered `{"type":"pong"}` at
  once — the bar shows kB/s · the round trip (smoothed) · while listening
  the sound's delay (half of it + NetEq's buffer; 2026-12-02, Dan). The fast top (Quisk's waterfall_scroll_mode, 2026-11-28 at
  Dan's request; `opt.fast`, "fast top" in the bar, off by default since
  2026-11-30, localStorage v3): the ramp as deep as the spectrum (`SPEC_H`,
  K = 14 px a row at the top down to 1); while it is on the page asks
  M = min(4, 20 / speed) rows for each row of the picture (`fineM`,
  `askRate` — the link carries M × more), draws the ramp from those fine
  rows (`fine.cv`, ~3.5 px each) and builds the picture's row from their
  mean power (`coarseRow`); only the view (`compose()`), the picture `cv`
  stays a row a pixel at the speed. Gate `waterfall`: a tone's pixel and level. While WSPR decodes, each
  WSPR passband of the band shown is dark red with "WSPR RX" (status.json
  `wspr.dials[].lo_hz/hi_hz`); the calls near the cursor show in a tip at
  the mouse. The audio's modes (2026-12-02, Dan; the passband list): CW
  50–500 Hz at a pitch (300–1200, `#wf-pitch`, default 600 — a palette
  always 600), SSB 2.4/2.7 kHz (auto: LSB under 10 MHz) / USB / LSB — the
  tuned frequency is the dial, the passband from 300 Hz off it — and stereo
  I/Q 3/6 kHz (version-5 packets, int16 I+Q, 32 kB/s) played by
  `web/neteq/iqplayer.js` (one jitter buffer for both channels, the drift a
  ratio ≤ 1 % off — NetEq would break the phase); gate `waterfall`. The audio packet ends with an f32: the passband's loudest
  10 ms in dBFS before the AGC — the ICOM-style S-meter (dBm = dBFS + 10,
  the Red Pitaya's full scale; S9 = −73 dBm). Listening from another tab,
  the pill in the corner carries a live cut-out (±1 kHz, the passband's
  edges): meanwhile the socket asks for that window only, and back on the
  tab `hist` redraws the full picture. The audio (2026-12-02, Dan; `docs/NETEQ.md`): packet v4 (byte 3 is
  the history) every 20 ms with a u32 timestamp — one count a viewer across
  retunings, over 2 s waiting drops the oldest and the count jumps — played
  through WebRTC's NetEq translated to JavaScript (`web/neteq/neteq.js`,
  bit-exact with the C++: `tools/neteq-ref/compare.sh`, VENDOR.md; its clock
  NetEq's TickTimer = 10 ms pulled); `puller.js` pulls it at the card's rate,
  `player.js` runs it in an AudioWorklet (`player-worklet.js`) where the
  page is a secure context, else a ScriptProcessor on the page's thread;
  the AudioContext at 8 kHz where allowed. The RTTY/CW palettes get the
  samples unstretched. The speaker's tip shows NetEq's buffer, target and
  shares. Gate `neteq-js` (node). Needs a live check.
- **The RTTY palette** (`web/rtty-palette.js`, `[rtty_palette]`): decodes
  the waterfall's audio (8 kHz µ-law, the tuned frequency at the 600 Hz BFO,
  so mark = +85 Hz) in the browser with WIFILT's RTTY-ICOM modules, copied
  unchanged into `web/rtty/` (`VENDOR.md`: a fix goes to ok1hra/wifilt
  first). A click on an RTTY spot (the DX cluster's speaker, a call over the
  waterfall) or RTTY in the bar opens it; while open the audio takes its
  passband, AUTOTUNE centres a steady pair once after each tuning, AFC
  follows. Its decoder is DeepRTTY by default (e04's network in a Web
  Worker, `web/drtty/`; classic the choice — 2026-12-04, Dan). Its settings reach the page in status.json (`rtty_palette`);
  the engine never reads them.
- **The CW palette** (`web/cw-palette.js`, 2026-12-02 at Dan's request —
  "ideally the original DeepCW for the web"): CW in the waterfall's bar or a
  click on a CW spot decodes the frequency heard in the browser with e04's
  DeepCW v2 narrow network — CW v4's weights (`cw/deepcw-v4-narrow.bin`, an
  alias in web.gresource.xml), the C kernel ported to plain JavaScript
  (`web/cw/deepcw-net.js`, no ONNX Runtime/wasm/library; a Web Worker
  `web/cw/deepcw-worker.js`), e04 web-deep-cw-decoder's front end at 8 kHz
  (640/120: 80 ms Hann, 15 ms hop, 12.5 Hz bins, the tone's bin ± 1). The
  last 8 s every second (or 2× the last run's time), what lies 2 s before
  the window's end written, the rest grey; the tone = the loudest keyed bin
  within 100 Hz of 600, AUTOTUNE once after a tuning; a new line after 2.5 s
  key-up, a space after 0.75 s. Settings per browser (localStorage `skcw`).
  It and the RTTY palette close each other (`apal`/`openAudioPal` in
  waterfall.js). Gate `cw-palette-net` (needs node): JS vs the C kernel's
  plain-array encoder, |Δp| ≤ 1e-4, the same text (`ionospotter-dcw4-ref`).
  The strip's noise (the picture's floor and AUTOTUNE's SNR) is the median
  of the bins inside the audio's passband (`passBins`/`passMedian`,
  2026-12-05): over the whole 200–1000 Hz strip it was the filter's
  stopband once the passband became 250 Hz, and a band without a station
  was drawn white, 44 dB of "SNR" on noise.
- **The link** (`[link] origins`, `app`; Settings → Spots out → Link; off by
  default; `docs/LINK.md`, Dan 2026-12-05 — "two web applications, not their
  servers"): the page and another web application in the same browser
  exchange `window.postMessage` messages `{ionospotter: 1, type, …}` —
  `ready`/`hello`, `spots` (every spot the page shows, new ones within ~10 s,
  up to 60 min back on hello), `click` (the DX cluster's row marked or its
  speaker: `sk-spot` in dxc.js), `tune` in (→ `linkTune`: the waterfall
  there), `tuned`, `error`. `web/link.js` (`IonoLink`) serves both shapes:
  the page (`role: page` — one window opened by the other, the header's
  `#link-app`) and the bridge `web/link.html` (`role: bridge`, spots only —
  framed by the application; it polls with a seat id of its own). Only the
  origins of `GET /api/link` are answered, each answer addressed to its
  origin; an origin is normalised as a browser writes it
  (`skim_hd_config_origin`). **Only link.html is framable**, by those
  origins (`harden(msg, ancestors)` in web.c) — the page keeps
  `frame-ancestors 'none'`: never loosen it for the page, Settings lives
  there. Gates `link-js` (node), `config`, `headless-mock`.
- **VOACAP** (2026-12-04, Dan; `[voacap]`, default on; `src/headless/voacap.c`,
  `docs/VOACAP.md`): the system's voacapl (Debian `voacapl`, install.sh
  installs it — not built in) from every DXCC point of the map to
  `[station] locator`, 24 h × 160–10 m, method 30, isotropic, 100 W, CW 24 dB
  in 1 Hz, the short and the long path (CIRCUIT `L 1`) × a small / medium /
  big station (−10 / 0 / +10 dB; SP/LP and SMALL/MEDIUM/BIG on the wheel and
  the map's bar, `skvoa`, default SP medium; `&path=&size=`; 2026-12-04, Dan); NOAA SWPC's predicted SSN of the month (`ssn.json`; NOAA out of
  reach: the kept one, else `data/swpc-predicted-solar-cycle.json` built in —
  works offline from the first start; or `[voacap] ssn`); once a day, 5 s, kept in `<state>/voacap/pred.bin`. The page: the
  map's VOACAP layer (band, UTC hour now or a slider; one at a time with HEAT),
  an icon after a DX cluster call → its DXCC's wheel (`web/voacap.js`), Settings →
  System → Propagation. `/api/voacap`, status.json `voacap`; gate `voacap`
  (runs skipped without voacapl). Needs a live check.
- **The spot archive** (`[archive] dir=`, `src/headless/archive.c`): every
  spot the feed tap sees, a gzip file a UTC day (`YYYYMMDD-spots.gz`, TSV),
  one more gzip member a minute from the main loop; a refused disk keeps
  the lines for the next try.
- **Data for development** (`[datalog]`, 2026-12-04, Dan; default off;
  `src/headless/datalog.c`, Settings → System, advanced): a session dir a start under
  `dir` — meta.jsonl (start: config text, bands; status.json a minute),
  the v4/DeepRTTY word dumps (`skim_decode_cw_v4_set_wtap` /
  `_rtty_deep_set_wtap`, the env vars win) + a map per band
  (`SkimPipelineConfig.wmap_path` — the env's single "<wtap>.map" was
  clobbered by several bands), callev decisions (`ev_trace_path`), the
  tap, decodes, every spot (spot_log_add) and the RBN telnet feed raw
  (`rbn=` host:port list, a thread each, [feed] call); every file line
  buffered. status.json `datalog` for the manager. Item `phase`
  (2026-12-05): `phase-<band>.jsonl` of a phased band — a `state` line
  every 10 s (phase_json, the noise groups, the held channels:
  `phase_dlog_tick`), a line per event (mode, watchdog, b_missing, ref,
  corr, guard, manual) and `digi` per FT8/FT4 cycle (`ft8_cycle`).
- **Good calls** (2026-12-02, Dan; Settings → Spots out → Good calls): `[filter] good=`
  (calls, spaces or commas) and `<config>/ionospotter/good-calls.txt`
  (uploaded on the page — `POST /api/goodcalls` text= / remove=1, managers,
  taken at once; MASTER.SCP's format) are added to MASTER.SCP at every
  load (`skim_callsign_dict_set_extra`, gate `callsign`): known calls to the
  extractor and the decoders' re-reads. They pass no filter of their own.
- **Watch calls** (2026-12-02, Dan; Status, the DX cluster's second line,
  `dxc.js` W, localStorage `skwatch`): calls typed there (a /part matches
  too) are gold in the cluster and on the map (`watch`, map.js `WATCH`), a
  spot not met before beeps (WebAudio, 🔔/🔕) and fires `sk-watch`;
  "only these" is one more filter (the counts and heat map too; clear
  filters puts it off).
- **The callsign filter** (`[filter] call=`, `regex=`; IP-rotator's DX
  filter, `data/dxc.html` of ok1hra/IP-rotator: substring any case, or a
  caseless GRegex — its RU/BY preset left the page in 2026-11 at Dan's
  word, it missed calls; `bad=` = **Bad calls**, comma-separated prefixes
  or whole calls, and a word of ≥ 4 letters matched against the call's
  DXCC name — `src/headless/dxcc.c` parses the page's own map data
  (map50.js labels + IP-rotator's aliases, from the web GResource) and is
  SkMap.locate in C, equal on all of MASTER.SCP; extra names: Belarus =
  Belorussia, Kaliningrad and Franz Josef Land = Russia; the tile's text
  names only prefixes and calls, on purpose; gate `dxcc`): a call that
  does not match is dropped in `take_text` right after the extractor names
  it (`SkimPipelineConfig.call_pass`, NULL = byte-identical), so it never
  reaches the station table, the stats, the map or any feed; `peer_spot` and
  `hub_spot` hold peers' and workers' spots to it.
- **Exit codes are the service contract:** 0 stopped, 2 bad config, 3 no
  radio ever (a source's gave_up — none sets it now), 75 restart for a
  `SKIM_SUPERVISED=1` supervisor. `--install-service` (`src/headless/service.c`)
  writes the systemd user unit on them (RestartSec=60 for 3 and crashes, 2
  stays down); a web restart execs in place even under systemd, so it never
  waits out RestartSec.
- **The receiver offline** (2026-12-01, Dan): a busy or silent Red Pitaya,
  or a lost stream, no longer exits 3 — the source searches again every
  minute (`RADIO_RETRY_S`), the process and its page stay up; status.json
  `offline` {why: busy|silent|lost|search|hub, since} (null while it
  streams). The page (`offlineShow` in app.js) puts a card over the page's
  picture (the banner's, else the block diagram): the logo, "The receiver
  is offline", the reason by `why` (or "down" after 6 s without an answer),
  an apology, since when; "show the page anyway" hides it until the
  receiver is back; a start's first search (< 20 s) shows nothing.
- **Security for a public address** (2026-12-03, Dan's audit; `docs/WEB-SECURITY.md`,
  README "Running it on a public address"): a manager = an address in
  `settings_from` (no proxy, Host this machine) AND the manager's password
  (`src/headless/manager.c`: scrypt in `<state>/manager.pw`, a setup code in
  the log until one is set, `--set-password`, cookie `skm`, 5 wrong a minute
  an address) — mandatory, a TCP tunnel made everyone a manager. `web.c`
  accepts its own connections (24 an address, 1024 in all, a request whole
  in 15 s, answered in 120 s, WS excepted, 3 WS an address outside), judges
  bodies by their length in libsoup's early handler, refuses a manager's
  request another site made (`Sec-Fetch-Site`); the telnet feed 64 clients,
  8 an address, 512-B lines, a call in 60 s; discovery answers the private
  networks only. The updater installs only a release signed with minisign
  (`src/headless/minisign.c`, keys in `release_keys.h` + `packaging/install.sh`,
  checked before the file is ever run). The AppImage no longer bundles GLib,
  libsoup, curl, OpenSSL (+ their deps): the system's, `packaging/install.sh`
  installs them, `packaging/appimage/AppRun` names what is missing (exit 127);
  libwebsockets stays bundled (soname 17 vs 19). The sandbox, own user,
  nftables and Caddy are README only — the system's, not the program's.
- **GLib 2.74 is the floor** (Debian 12, the AppImage's base):
  `GLIB_VERSION_MAX_ALLOWED` makes newer API a compile error. It does NOT relink
  every binary — `ninja -C builddir` first.
- **The learned feed gate** is built in (`weights/feed-gate.ini`, GResource)
  and runs in shadow; `--feed-gate FILE` / `--feed-gate-mode off|shadow|on`
  override it per start.
- Dan's live instance on hra2 is the systemd **user service**
  `ionospotter` (since 2026-11-22, as `skimmer-headless` until the rename;
  `--install-service`, linger on, so it
  starts at boot; a drop-in `ionospotter.service.d/limits.conf` sets
  LimitNOFILE=65536). It runs the released AppImage under a stable name,
  `~/ionospotter/ionospotter-x86_64.AppImage`, with `[update]
  mode=auto` (03 UTC): a new release swaps itself in, the old file stays as
  `.prev`. Log: `journalctl --user -u ionospotter -f` (tmux main:1 shows
  it); `systemctl --user restart|stop ionospotter` (from a Claude shell
  export `XDG_RUNTIME_DIR=/run/user/1000` first). A build by hand: stop the
  service, copy it to the stable name, start it — never a second instance
  beside it (`start.sh` refuses while the service runs). Dan's how-to:
  `~/ionospotter-navod.txt`. Work on the product goes in a worktree,
  never in the main clone's `builddir`. Recorded IQ fixtures live in
  `/var/tmp/skimmer-iq/` (a fresh one takes minutes:
  `ionospotter-tci-probe <host> <port> <rate> <secs> <dump.cf32>`).
- **Decoder and feed defaults (v0.6.0) come from live air** against CW
  Skimmer Server: 45 Hz carrier envelope, word re-read against MASTER.SCP,
  fused/torn run reading, TU blesses the next call only, min_score 0.90,
  unknown calls held 60 s, fresh 120 s, fold 600 s; edge model / Rayleigh
  fade off. Numbers, bench and rejected tries: `docs/LIVE-AIR.md`.
- **Visitors sign in** (`[visitors] login`, default on; `src/headless/visitors.c`,
  the gate in `web.c`): a client that is neither a manager nor from
  `free_from` (default the private nets) without a proxy gets the page but
  401 on status/stats/spots and a closed waterfall until it signs in with a
  call (3–15 of A–Z0–9/, a digit and a letter) — an HMAC-signed HttpOnly
  cookie, 30 days, key in the state dir. Visits (call, address, time, the
  waterfall windows/audio watched ≥ 10 s) go to `visitors.tsv`, refusals to
  `visitors-failed.tsv` (≤ 30/min); the Log tab shows both, and Statistics
  lists the visitors under its table: whole at home (LAN, manager), from
  outside the last 24 h's calls and how long they stayed only. The visitor's
  call is in the header and, from another DXCC, a star on the map that AUTO
  zooms to. From outside (signed in or not) the status and history come
  without the machine readings — CPU load, IQ lost; the CPU temperature
  and the thermal guard go to everyone since 2026-11-21 (`SkimHdWebWho`
  PUBLIC / LOCAL / MANAGER in the GET hooks). `[feed] address` (host:port or
  a telnet/http(s) URL) is the feed's address in the header, for everyone.
  Rules: `docs/WEB-SECURITY.md`.
- **Seats** (`[access]`, 2026-12-04, Dan; `web.c` seat_*, Settings → Visitors
  → Access): a window of the page from outside free_from (never a manager
  or the LAN) holds a seat — its id sent by app.js's wrapped `fetch`
  (`X-Sk-Seat`, sessionStorage `skseat`) and `?seat=` on the waterfall's
  socket; `per_ip` 1, `users` 20, `max_min` 0 (= no limit), `busy_min` 5
  while full and someone was refused (the oldest first); idle 30 s = free,
  `POST /api/seat leave=` (pagehide beacon). Refused: 429 `seat` + why
  (ip/full/time) → the `#access` card (why, the GitHub link, retry every
  15 s; "time" comes back as a new window on a click); status.json
  `access`. Gate `visitors` (its seats part, the clock moved by
  `skim_hd_web_access_skew`).
- **Adaptive RTTY** (`[decode] rtty_adaptive`, default off;
  `src/headless/governor.c`): the RTTY decoders are on at each full UTC
  hour and at start for `rtty_adaptive_minutes` (2); more than
  `rtty_adaptive_spots` (100) RTTY spots on all bands keeps them on, else
  off till the next hour. A paused mode gets no IQ (`Dec.paused` in
  `rx_iq_cb`; its engine thread idles) and is NaN in the stats.
- **The CPU's turbo and top frequency** (2026-11-28 at Dan's request;
  `[cpu] turbo=on|off`, `max_mhz=` (0 = the CPU's own top), empty = left
  as it is; `src/headless/cpu_ctl.c`, Settings → System → CPU, gate
  `cpu-ctl`): set at the start (`skim_hd_cpu_apply`), nothing put back —
  intel_pstate's no_turbo, else cpufreq/boost; every policy's
  scaling_max_freq, clamped to cpuinfo after the turbo. Root's files: a
  one-time `/etc/tmpfiles.d/ionospotter-cpu.conf` (`z … 0664 root <group>`,
  `skim_hd_cpu_grant_command`) lets the user's group write them at every
  boot; /api/config `cpu` shows the state and the command, the log warns,
  `--install-service` offers it. `SKIM_CPU_SYSFS` = the gate's stand-in.
  hra2 (i5-1135G7, intel_pstate) had no_turbo=1 set by hand on 2026-11-28.
- **The thermal guard** (`[thermal] enabled`, default off; `governor.c`):
  the 5-min mean of the hottest CPU sensor over `limit_c` (empty = the
  sensor's crit − 15 °C, 85 on coretemp; else 80) now and for 3 of the
  last 5 min (counted in a window — a dip under the limit does not restart
  it; counted on end, 2026-11-20 it held one band off for 70 min at minute
  peaks of 85–100 °C and never paused the next) pauses the
  local band with the fewest spots a minute (CW + RTTY, over the minutes
  of the last 30 it decoded), 10 min later the
  next; one always stays. The drop each pause brought (10 min after) is
  its hysteresis: it comes back (LIFO) once the mean holds ≤ limit −
  max(drop, 5) − `restore_margin_c` (3) for 20 min. hra2 (2026-11-20):
  mean ~78 °C, minute peaks up to 100 — so the mean, never the peak.
  The rotation (2026-11-22 at Dan's request; `probe_every_min` 30, 0 =
  off, `probe_min` 5): a paused band has no spots, so on a machine hot
  all day it never came back; one paused that long is on for 5 min in
  place of the weakest band decoding (same CPU) and stays if it spotted
  more a minute (≥ 2 spots), else each goes back. 5 min, because an open
  band spots in its first minute (hra2 11-22 after a restart). The
  Status table marks it TEST; pause/restore wait during a test.
- **WSPR** (`[wspr] enabled`, default off — since v0.9.0 the matrix decides its bands, and it reports under [feed] call / [station] locator, see the matrix bullet; `src/headless/wspr.c`,
  2026-11-21 at Dan's request): every WSPR-2 dial (WSJT-X's list) whose
  dial + 1500 ± 150 Hz lies inside 45 % of the rate around a received
  band's centre (the first receiver once) — at 96 kHz from the low edge
  that leaves out 20/15/10 m. `rx_iq_cb` → shift, WDSP to 12 kHz, then 375 Hz;
  a 114 s capture from each even UTC minute (the wall clock, the arrival
  smoothed) → a `.c2` file → `ionospotter-wsprd` (WSJT-X 3.0.2's wsprd,
  `vendor/wsprd/`, C only: the Fortran OSD is a stub, never called; `-C 500
  -w`, `deep=true` adds -d, `subtract=false` adds -s; nice 10) on one thread, band after band. Spots 24 h in memory +
  `<state>/wspr.tsv`; `/api/wspr` = the stations (Statistics, under the
  bands' table, and the ladder's WSPR part); each decode also goes to the
  page's spot log (`wspr_spot`: [filter], once a call and band in 10 min,
  through the telnet feed as `WSPR -21 dB DE` when [feed] telnet has WSPR,
  never the RBN port) — the map and the DX cluster
  show WSPR as FT8 (2026-11-28, Dan); the heat map keeps counting the
  stations, not those spots; [feed] wsprnet (the matrix) posts each spot to WSPRnet
  (`function=wspr`, as WSJT-X) under `[wspr] call`/`locator` (empty = the
  feed's call, the station's locator — needed then); a failed post waits
  for the next cycle. The `.c2` stores Q negated (wsprd's convention) —
  the `wspr` gate decodes two synthetic signals at 48 and 192 kHz, so a
  mirrored spectrum fails it. Needs a live check on air.
- **FT8/FT4** (`[ft8] enabled`, default off — since v0.9.0 the matrix decides its bands, and it reports under [feed] call / [station] locator, see the matrix bullet; `src/headless/ft8.c`,
  2026-11-22 at Dan's request; the decoders — also JS8's and JTTY's — are
  built `-O3 -funroll-loops` since v0.11.2: the same messages for 59 % of the
  CPU, the LDPC code's OSD search is 70–80 % of a cycle; -march, -flto gave
  nothing, measured on recorded 40, 80, 160 m 2026-12-05. What else was
  measured that day, the eight phase-p0 pairs, 3 min each, FT8, messages
  and the decoder's CPU: the combination at depth 1 / 2 / 3 = 884 / 1110 /
  1169 for 12 / 32 / 94 s; merged at depth 1 / 2 / 3 = 1022 / 1251 / 1314
  for 32 / 94 / 277 s — merged at depth 2 costs what the combination does
  at depth 3 and decodes 7 % more; depth 3 on a band with nothing costs
  0.5 s a cycle and stream (syncmin 1.3: noise candidates through the OSD)
  against 0.05 at depth 2. Tried and NOT worth it: the antennas at depth 1
  beside the combination at 2 (1172 for 53 s: −6 % for −43 %, the crowded
  80 m pays), one decode of the whole cycle in place of jt9's three stages
  (55 % of the CPU, but −6…−10 % on a crowded 80 m — depth 2 in three
  stages decodes more than depth 3 in one for the same CPU), one process
  kept over the cycles (−5…−10 % CPU and the hashed calls resolved, the
  same messages otherwise), and for merged "the combination first, its
  messages subtracted from each antenna's audio before that is decoded"
  (ft8d_main with `subtractft8`, 40/30/80 m: 95 % of the CPU and 95 % of
  the messages — the time is not in the signals that decode, it is the OSD
  on the candidates that do not). What did pay: the OSD itself in C —
  `vendor/wsjtx-ft/osd174_91_c.c`, upstream's `osd174_91.f90` step for step
  on bit-packed words, linked in its place (the Fortran file stays,
  unpatched, for the gates `osd-c`, `osd-c-k77`, which run both on the same
  inputs): the decoder's output byte for byte the same, its CPU 76 % at
  depth 2 and 57 % at depth 3 on top of -O3 — Dan, 2026-12-05: "navrhy na
  zmeny v workflow dekodovani, pripadne prekladu do C". Not the whole
  decoder: gfortran's code is gcc's, only that routine was the time; what
  leads the profile now is `gen_ft8wave` (the waveform for subtraction).
  Never -ffast-math on that file: its sums are upstream's, in order): every FT8/FT4 dial (WSJT-X's list) whose
  dial + `lo_hz`…`hi_hz` (200–3500) lies inside 45 % of the rate around a
  received band's centre (`bands=`: only the [bands] names listed —
  2026-11-22, Dan: one band first, hra2 runs hot). `rx_iq_cb` → shift, WDSP to 12 kHz (240 taps),
  a sharp 12 k → 12 k filter (800 taps: nothing below the dial, or USB's
  mirror hears it), back up and the real part = USB audio, the dial at 0 Hz;
  each UTC cycle (15 s / 7.5 s) → a WAV → `ionospotter-ft8d` (WSJT-X 3.0.2's
  classic ft8_decode / ft4_decode in Fortran, `vendor/wsjtx-ft/`, driven as
  jt9 does from disk; not ft8_lib — half the decodes on a busy band) on a
  pool of `threads` (2), nice 10; a cycle still waiting when its dial's next
  one is done is skipped (counted). Every station that sends (CQ caller, the
  2nd call of a standard message; no hash `<…>`, no AP decode) is a spot
  once a call+band+mode in 10 min, at dial + its audio frequency, on the
  telnet feed as `FT8  -12 dB  CQ` / `DE` (`skim_rbn_feed_spot_digital`, the
  CW line byte-identical) — never on the RBN Aggregator's port (RBN takes
  FT8 its own way); [feed] telnet without FT8/FT4 = the page only. Off on a worker (the hub
  decodes its IQ), off with the thermal guard's band. Decodes of 15 min for
  the page (`skim_hd_ft8_decodes_json`); status.json `ft8`. Real air
  (golden, depth 2): busy 20m ≈ 41 FT8 decodes a cycle, the decoder ≈ 16 %
  of a core for 20m FT8+FT4, the DSP ≈ 3 % a band. `ionospotter-ft8-replay
  FILE.cf32 [--keep DIR]` is the bench. The page: Settings → Decoders → FT8 / FT4
  (the dials the bands take, live), FT8 and FT4 parts in the
  bands' ladder, FT8/FT4 in the heat map (weighed as WSPR) and the DX
  cluster's mode filter (its dB floor −30 since FT8), the windows violet on
  the waterfall ("FT8 RX"); the FT8 palette (`web/ft8-palette.js`; FT8 in
  the bar, a click on an FT8/FT4 spot) is WSJT-X's Band Activity from
  `/api/ft8?dial=&since=` — it narrows the waterfall to the dial's window,
  draws each cycle's start and stamps each sender upright on its trace into
  the picture, and gives the view back on close. [feed] pskreporter
  (`src/headless/pskreporter.c`) reports the stations heard to PSK Reporter
  as WSJT-X does: IPFIX over UDP to report.pskreporter.info:4739 (the page's
  templates: receiver R1, sender with sNR/iMD/locator), one source port, a
  datagram every 5 min (not on the clock's minute) or when full (1400 B),
  the templates in the first three and hourly, each call once an hour a
  band and mode, its locator from any message it sent; under `[ft8]
  call`/`locator` (empty = [feed] call, [station] locator — needed then);
  `pskreporter=host:port` is the gates' stand-in (a datagram a second).
  While it uploads, Status links the spotter's own PSK Reporter map beside
  the WSPR link (status.json `pskreporter` call + square: callsign, azcenter,
  mapCenter 27° S / 20° E of the square as Dan's JO60 link; links in the
  links' colour, not red — 2026-12-02).
  Needs a live check on air.
- **JS8** (`[js8] enabled`, default off — since v0.9.0 the matrix decides its bands, and it reports under [feed] call / [station] locator, see the matrix bullet; `src/headless/js8.c`, 2026-11-24
  at Dan's request — "deep detection below the noise, no compromise"; plan
  `~/.claude/plans/vytvor-navrh-implementace-dala-noble-cascade-of-00096061-18cd-49d6-99b5-04c8ff11949c.md`,
  decisions and numbers `docs/JS8.md`): every JS8 dial (JS8Call's list,
  `SKIM_JS8_DIALS`) a received band holds (`bands=` as [ft8]), in all four
  submodes at once — normal 15 s, fast 10 s, turbo 6 s, slow 30 s — from
  one front end a dial (`src/headless/digi_rx.c`: ft8.c's DSP lifted out,
  several UTC periods from one dial; FT8 stays byte-identical). Each period
  → a WAV (a subdir per submode: periods start together) →
  `ionospotter-js8d` = JS8Call-improved's decoder core (`vendor/js8call/`:
  WIFILT's pinned upstream subset + its Qt-free decoder_shim, JS8.cpp
  sha256-pinned and cut by `extract_core.py`; C++20, Boost headers,
  Eigen's Dense part), one process a dial kept running (`--serve`,
  `SkimHdHelperServer` in helper_run.c: jobs on stdin, every answer ends
  with `<DecodeFinished>`) — its soft combining sees earlier periods, and
  it costs a tenth of one run a period (golden 20 m: 14 s vs 144 s CPU for
  600 s, all four submodes). The helper prints raw frames (12 alphabet72
  characters + 3 transmission bits + quality = 1 − hard errors/60);
  `js8_unpack.c` reads the sender (heartbeat/CQ, compound, directed from,
  compound-directed via the compound before it), checked against WIFILT's
  js8-protocol.js. A frame under `clean` (0.80) is deep: its call goes to
  the page at once, to the telnet feed (`JS8  -18 dB  CQ|DE`, never the
  RBN port) and PSK Reporter (`upload`, under [ft8] call/locator) only once
  confirmed — a second decode in another period within 30 min, MASTER.SCP,
  or `<state>/js8-known.tsv` (confirmed on JS8 in 90 days). Once a call and
  band in 10 min. status.json `js8`, `/api/js8?dial=&since=` (raw frames),
  stats v7 mode 3. The page: JS8 (gold) in the ladder, heat map, DX
  cluster, Statistics (the digital chart FT8 up / JS8 down), the waterfall
  ("JS8 RX" windows, a JS8 button) and Settings → Decoders → JS8; the JS8 palette
  (`web/js8-palette.js`) puts the frames back into messages with WIFILT's
  `web/js8/js8-protocol.js` + JSC dictionary (copied unchanged —
  `web/js8/VENDOR.md`). Off on a worker and with the thermal guard's band.
  `ionospotter-js8-replay FILE.cf32` is the bench (`--b B.cf32 [--digital
  merged]`: a recorded pair the product's way). Needs a live check on air.
- **JTTY** (2026-11-30 at Dan's request; a band's `jtty` in [bands], the
  matrix's JTTY column; `src/headless/jtty.c`): WSJT-X 3.3's asynchronous
  keyboard mode (4-GFSK, 31.25 Bd, 1.888 s frames). Every JTTY dial
  (WSJT-X's FrequencyList, `SKIM_JTTY_DIALS`) a band holds (dial + 200…2800
  Hz inside 45 % of the rate) is decoded all the time: digi_rx's stream
  mode (`skim_digi_rx_set_stream`: 100 ms blocks, a slow AGC) → a queue →
  a writer thread → `ionospotter-jttyd`'s stdin (one process a dial, kept
  running; an IQ gap becomes silence, over a minute a new helper) → a
  reader thread. `ionospotter-jttyd` = WSJT-X's own receiver
  (`vendor/wsjtx-jtty`, v3.3.0-beta5 d89fe30ca — WIFILT's port's pin — 25
  files byte-identical) driven by our `jttyd_main.c` over the receive
  context's C entry points as WSJT-X's stream session does; it searches
  1500 ± 300 Hz (the calling window) and the fixed 1350/1650 Hz channels;
  lines `U id state freq snr start latest text` (growing → complete /
  expired / ended). A message naming its sender ("… DE CALL", "CQ …
  CALL", "CALL CQ"; a valid call) is a spot once a call+band in 10 min, at
  dial + freq + 47 Hz; to the telnet feed as `JTTY -12 dB CQ|DE` (route
  bit `SKIM_HD_R_JTTY`; never the RBN port nor PSK Reporter — no ADIF
  mode), the map, the DX cluster, the archive. status.json `jtty`,
  `/api/jtty?dial=&since=` (messages, 15 min). The JTTY palette
  (`web/jtty-palette.js`) shows them with WIFILT's receive log
  (`web/jtty/jtty-rxlog.js`, unchanged — `web/jtty/VENDOR.md`), the window
  left, the palette right. Per-mode schedules (`20m.jtty=`) and Statistics
  rings are not there yet. Gate `jtty` (upstream's sjtty → IQ → spot).
  ~8 % of a core a dial on noise. Needs a live check on air.
- **Updates** (`[update]`, default `mode=auto`, `hour_utc=3`;
  `src/headless/update.c`, 2026-11-22 at Dan's request): once a day the
  GitHub API's latest release of ok1hra/ionospotter; a newer one is
  downloaded beside `$APPIMAGE`, checked against the asset's `digest`
  (none = refused) and run once (`--version`, `--check-config`), then at
  the hour renamed over the running file (old one `.prev`) and exec'd
  (`skim_hd_update_exec`: every fd close-on-exec, so the old FUSE mount
  goes). Three crashes before 15 min of running roll back and skip that
  version. Only a release AppImage updates — `-Dbuild_suffix` (build.sh
  sets `-g<commit>`) marks a dev build, which only reports. Managers only:
  GET/POST `/api/update`. Gate `update` (file:// mirror, fake AppImage).
- Opt-in and without a live verdict: the tone splitter (`SKIM_TONE_SPLIT=1`)
  and the narrow focus slot (`SKIM_TONE_FOCUS=1`, implies the splitter).

## Releasing

One artifact: the AppImage (`packaging/appimage/`; deb, rpm and the AUR
package went with the GUI, 2026-10-22). Running skimmers update themselves
from it (`[update]`): the asset must be named exactly
`ionospotter-X.Y.Z-x86_64.AppImage` and the release must be neither
a draft nor a prerelease (a prerelease = testing by hand). Tag first; `gh release create
--verify-tag --notes-file` right after the tag push, so CI (build.yml) builds
the AppImage in debian:12, smoke-tests it in a clean debian:12 and attaches
it to the curated release instead of an empty one. Release titles carry no
epithet: "IonoSpotter 0.7.0", tag message "release: v0.7.0". A new
pinned download (linuxdeploy, ONNX Runtime) = new URL + sha256 in
`packaging/appimage/build.sh`. Before tagging, `tools/update-ssn.sh` renews
the built-in NOAA sunspot prediction (`data/`, VOACAP offline) — commit it
with the release. After CI attached the AppImage, Dan signs the
attached file with the release key (minisign, its own password on it; never
on GitHub or CI, never readable by a user that runs IonoSpotter) and
uploads the `.minisig` (README "Making a release"); without it every
IonoSpotter refuses the release.

A version tagged anywhere — a worktree on hra2 included — goes into main
and to GitHub (main + the tag) the same day, even when it is only built and
run by hand: v0.9.0 and v0.9.1 were tagged, built and running on hra2
(branch release-0.9.0, worktree skimmer-rel-wt) while main moved on
without them and GitHub stayed at 0.8.15 — merged and pushed 2026-11-28.
Before a release, `git log origin/main..` and `git branch --no-merged main`
in every clone and worktree (hra2 too) show what is still only local.

## Layout

```
src/engine/   headless, GLib-only:
  tci_client   WS client, IQ ingest (true orientation), outgoing SPOT
  hpsdr_p1     HPSDR Protocol 1 UDP client (Red Pitaya) — the non-TCI IQ source
  fftw_lock    the one lock around FFTW plan creation/destruction
  channelizer  polyphase filter bank → complex baseband per channel
  decode.h     backend interface: channel → { text, confidence, freq, wpm/baud }
  decode_cw    CW backend (phase 1: v1 classical + v2 Viterbi)
  decode_rtty  RTTY backend (M7: Baudot FSK 45.45 Bd); later decode_psk
  decode_deepcw  DeepCW neural CW backend (Conformer + CTC via ort_shim/dlopen)
  station      per-frequency station tracker
  callsign     extraction + validation (RBN-grade)
  spot_out     TCI SPOT feed + RBN telnet feed
src/headless/ the product layer: config (headless.ini, one parser), source
              (IQ source interface) + source_hpsdr_p1 / source_mock /
              source_hub (a worker), hub (bands to workers), peers (other
              feeds), discovery (UDP 8075), record ([record] IQ to disk),
              switches (SKIM_* visibility), stats (7-day history), web
              (libsoup server), logring, scp_update (MASTER.SCP updater),
              wspr ([wspr]: WSPR beside, WSPRnet), ft8 ([ft8]: FT8/FT4
              beside, to the feed), digi_rx (a dial's 12 kHz USB audio in
              UTC periods), js8 + js8_unpack ([js8]: JS8 beside, deep
              frames confirmed), update ([update]: a
              newer release swapped in), rp_manage (the Red Pitaya
              over ssh: key, install, inputs, status)
rp/agent/     ionospotter-rp: the agent on the Red Pitaya (C, POSIX, static armhf)
rp/spike/     rp-spike: measurements on the board (F0), its PC-side scripts
web/          the web page (HTML, CSS, JS — built in as a GResource);
              web/neteq/ = WebRTC's NetEq in JS (the waterfall's audio)
tools/neteq-ref/  upstream NetEq built from the pin with stubs: compare.sh
              checks web/neteq/neteq.js against it bit for bit
logo/         the IonoSpotter logo (SVG); the GResource serves the icon (top
              left, a card on hover) and -logo-dark (the sign-in) as logo/…
src/headless_main.c  ionospotter: multi-band, no GUI (HPSDR P1 → N pipelines)
weights/      learned weights built into ionospotter (feed-gate.ini)
tests/golden/ the golden gate: real-air replay, byte for byte
vendor/wdsp/  in-tree WDSP copy (FFT + resampler)
vendor/wsprd/ WSJT-X's wsprd (the WSPR decoder → ionospotter-wsprd, a helper)
vendor/wsjtx-ft/ WSJT-X's FT8/FT4 decoders (Fortran → ionospotter-ft8d, a helper)
vendor/js8call/  JS8Call-improved's JS8 decoder via WIFILT's shim (C++20 → ionospotter-js8d)
vendor/onnxruntime/  ONNX Runtime C API header only (MIT) — dlopen at run time
```
