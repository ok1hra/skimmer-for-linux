project('ionospotter', 'c',
  version : '0.11.1',
  license : 'GPL-3.0-or-later',
  default_options : [
    'c_std=c11',
    'warning_level=2',
    'buildtype=debugoptimized',
  ],
)

add_project_arguments('-D_GNU_SOURCE', language : 'c')
# GLib 2.74 is the floor (Debian 12 — the AppImage's base): newer API is a
# compile error, not a crash on the target.
add_project_arguments('-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_74',
                      '-DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_2_74',
                      '-Werror=deprecated-declarations', language : 'c')
add_project_arguments('-DSKIMMER_VERSION="@0@"'.format(meson.project_version()),
                      '-DSKIMMER_BUILD="@0@"'.format(get_option('build_suffix')),
                      language : 'c')

# --- Dependencies -----------------------------------------------------------
# GLib only — no GUI: the engine (src/engine/) and ionospotter
# (src/headless/ + src/headless_main.c). libwebsockets is the TCI client's
# transport, fftw3f the channelizer FFT (+ the vendored WDSP resampler).
cc        = meson.get_compiler('c')
gnome     = import('gnome')  # GResource: the built-in weights
glib_dep  = dependency('glib-2.0', version : '>=2.74')  # headless engine
gio_dep   = dependency('gio-2.0', version : '>=2.74')   # sockets, GResource
m_dep     = cc.find_library('m', required : false)
lws_dep   = dependency('libwebsockets')       # M1: TCI client transport
fftw3f_dep  = dependency('fftw3f')            # M2: channelizer FFT (float)
fftw3_dep   = dependency('fftw3')             # WDSP fir.c min-phase path (double)
threads_dep = dependency('threads')
curl_dep  = dependency('libcurl', version : '>=7.85')  # MASTER.SCP updater
soup_dep  = dependency('libsoup-3.0', version : '>=3.0') # the web page
crypto_dep = dependency('libcrypto', version : '>=3.0')  # the manager's password (scrypt), release signatures (Ed25519, BLAKE2b)

# WDSP subset (FIR designer + resampler) — declares wdsp_dep. VENDOR.md there
# records provenance and the subset rationale.
subdir('vendor/wdsp')
# WSJT-X's wsprd (the WSPR decoder, a helper program) — VENDOR.md there.
subdir('vendor/wsprd')
# WSJT-X's FT8/FT4 decoders (Fortran, a helper program) — VENDOR.md there.
subdir('vendor/wsjtx-ft')
subdir('vendor/wsjtx-jtty')
# JS8Call-improved's JS8 decoder (C++20, a helper program) — VENDOR.md there.
subdir('vendor/js8call')

engine_inc = include_directories('src/engine', 'vendor/onnxruntime')
# ONNX Runtime is NEVER linked: decode_deepcw dlopen()s it at run time
# (vendor/onnxruntime/VENDOR.md) — only dlopen/dlsym are needed.
dl_dep = cc.find_library('dl', required : false)

# --- Engine (headless, GLib-only) -------------------------------------------
# Grows milestone by milestone. M0: skeleton modules that build
# and expose the architecture; no pipeline wired yet.
engine_sources = [
  'src/engine/tci_client.c',   # M1: WS client, IQ ingest, conjugate, outgoing SPOT
  'src/engine/hpsdr_p1.c',     # HPSDR Protocol 1 IQ source (Red Pitaya), no TCI
  'src/engine/rp_stream.c',    # SKRS: every slot of the skimmer's own bitstream
  'src/engine/channelizer.c',  # M2: polyphase filter bank → complex channels
  'src/engine/fftw_lock.c',    # FFTW planner is not thread-safe: one lock
  'src/engine/decode_cw.c',    # M3: CW backend (implements decode.h)
  'src/engine/decode_cw_v2.c', # CW v2: semi-Markov Viterbi (QSB-proof)
  'src/engine/decode_cw_v3.c', # CW v3: matched front end, calibrated LLR, kws reader
  'src/engine/decode_rtty.c',  # M7: RTTY backend (Baudot FSK)
  'src/engine/rtty_pairs.c',   # RTTY pairs held → the band's CW stays off them
  'src/engine/ort_shim.c',     # ONNX Runtime C API behind dlopen (optional)
  'src/engine/decode_deepcw.c',# DeepCW v1 neural CW backend (Conformer + CTC)
  'src/engine/decode_cw_v4.c', # CW v4: DeepCW v2 narrow on the CPU (dcw4_*)
  'src/engine/dcw4_stitch.c',  # CW v4: e04's posterior stitcher
  'src/engine/dcw4_callread.c',# CW v4: CTC call reader against MASTER.SCP
  'src/engine/nn_pool.c',     # the neural decoders' shared worker threads
  'src/engine/drtty_front.c',  # DeepRTTY: e04's spectrogram from a channel's IQ
  'src/engine/drtty_merge.c',  # DeepRTTY: e04's tokens, overlap merger, ITA2
  'src/engine/rtty_pairscan.c',# DeepRTTY: the pair finder (decode_rtty.c's, parameters)
  'src/engine/decode_rtty_deep.c', # the DeepRTTY engine (rtty:deep)
  'src/engine/drtty_kws.c',    # DeepRTTY: calls on the posteriors in ITA2 code space
  'src/engine/callev.c',       # CW v4: the evidence extractor (voices, roles)
  'src/engine/cw_reader.c',    # neural over re-reader (TCN+CTC, pane-only)
  'src/engine/tone_split.c',   # per-channel carrier splitter (multi-signal)
  'src/engine/snr_meter.c',    # shadow SNR against the band floor
  'src/engine/station.c',      # M5: per-frequency station tracker
  'src/engine/callsign.c',     # M4: extraction + validation
  'src/engine/spot_out.c',     # M5/M6: spot policy — dedup, rate, sinks
  'src/engine/rbn_feed.c',     # M6: RBN telnet server (CW Skimmer dialect)
  'src/engine/pipeline.c',     # M5: the engine assembled end to end
  'src/engine/gatelog.c',      # feed-gate learning logs (decode tap + rows)
  'src/engine/feed_gate.c',    # the learned feed gate (shadow mode)
  'src/engine/feed_fold.c',    # RBN feed: busted twins of a sent call
  'src/engine/oracle.c',       # measurement only: R's stations → v2 (SKIM_ORACLE)
  'src/engine/combiner.c',     # two antennas per channel (docs/PHASING.md)
  'src/engine/phase_meter.c',  # … and what the combination gives
  'src/engine/band_combine.c', # … and a phased band's own IQ (waterfall, FT8)
]
engine_deps = [glib_dep, gio_dep, lws_dep, wdsp_dep, fftw3f_dep, m_dep, dl_dep]

# CW v4's network (src/engine/dcw4_kernel.h): e04's DeepCW v2 narrow model
# as a hand-written forward pass, its weights built in (weights/dcw4.*).
# The encoder (conformer.inc) is compiled once per instruction set and
# picked at run time: AVX2 + FMA in a library of its own (only that file
# may hold AVX2 code), SSE2 (x86-64's baseline) and plain arrays beside the
# loader. -ffp-contract=off: the front end must round as ONNX Runtime does.
dcw4_res = gnome.compile_resources('ionospotter-dcw4-weights',
  'weights/dcw4.gresource.xml',
  source_dir : 'weights',
  c_name : 'skim_dcw4_weights',
)
# The DeepRTTY engine's network (src/engine/drtty_kernel.h): e04's DeepRTTY
# model the same way — the same encoder source with its own shapes
# (drtty_cf.h), its weights built in (weights/drtty.*), in the same two
# libraries.
drtty_res = gnome.compile_resources('ionospotter-drtty-weights',
  'weights/drtty.gresource.xml',
  source_dir : 'weights',
  c_name : 'skim_drtty_weights',
)
dcw4_x86_64 = host_machine.cpu_family() == 'x86_64'
dcw4_avx2_lib = static_library('dcw4-avx2',
  ['src/engine/dcw4_enc_avx2.c', 'src/engine/drtty_enc_avx2.c'],
  c_args : dcw4_x86_64 ? ['-mavx2', '-mfma'] : [],
)
dcw4_lib = static_library('dcw4',
  ['src/engine/dcw4_kernel.c', 'src/engine/dcw4_enc_sse.c',
   'src/engine/dcw4_enc_generic.c', dcw4_res,
   'src/engine/drtty_kernel.c', 'src/engine/drtty_enc_sse.c',
   'src/engine/drtty_enc_generic.c', drtty_res],
  c_args : ['-ffp-contract=off'],
  dependencies : [glib_dep, gio_dep, m_dep],
  link_with : dcw4_avx2_lib,
)

engine_lib = static_library('ionospotter-engine',
  engine_sources,
  include_directories : engine_inc,
  dependencies : engine_deps,
  link_with : dcw4_lib,
)

# --- Gates (offline tests + live probes, sdr-for-linux house style) ---------
# M1: offline gate — mock TCI server + skim_tci_client round-trip (handshake,
# Stream reassembly, conjugate orientation, spot plumbing).
ionospotter_tci_test = executable('ionospotter-tci-test',
  ['src/tci_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('tci-client', ionospotter_tci_test, timeout : 60)

# M1: live gate — IQ ingest + orientation eyeball check against a running
# sdr-for-linux (ws://host:40001).
executable('ionospotter-tci-probe',
  ['src/tci_probe_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)

# Offline gate — mock Red Pitaya sdr-receiver-hpsdr (UDP) + skim_hpsdr_client:
# discovery, EP2 bytes (rate, one RX, ppm-corrected word), RF-inverted wire
# conjugated on ingest, gap zero-fill, busy/take-over etiquette, stop, watchdog.
ionospotter_hpsdr_test = executable('ionospotter-hpsdr-test',
  ['src/hpsdr_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('hpsdr-client', ionospotter_hpsdr_test, timeout : 60)

# Offline gate — the skimmer's Red Pitaya agent (rp/agent/ionospotter-rp.c: plain
# C + pthreads, the board's build is static armhf via rp/build-arm.sh) built
# for this machine and run in --sim on two loopback addresses, driven by
# skim_hpsdr_client: Pavel's discovery byte for byte, the SKRP marker, two
# streams (96 + 384 kHz), inputs switched live, ctl status, the orphan stop.
ionospotter_rp_host = executable('ionospotter-rp-host',
  ['rp/agent/ionospotter-rp.c'],
  dependencies : [threads_dep, m_dep],
)
ionospotter_rp_agent_test = executable('ionospotter-rp-agent-test',
  ['src/rp_agent_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('rp-agent', ionospotter_rp_agent_test, args : [ionospotter_rp_host], timeout : 60)
# SKRS (src/engine/rp_stream.c) from the agent on the skimmer's own
# bitstream, simulated: 20 streams at every rate, a pair aligned by the
# hardware index, beside P1, the stop and the keep-alive timeout.
ionospotter_rp_stream_test = executable('ionospotter-rp-stream-test',
  ['src/rp_stream_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('rp-stream', ionospotter_rp_stream_test, args : [ionospotter_rp_host], timeout : 60)
# … and the same on the skimmer's own bitstream (docs/FPGA.md), simulated:
# slots, the ring, hardware indices
test('rp-agent-skrf', ionospotter_rp_agent_test, args : [ionospotter_rp_host, '--sim-skrf'], timeout : 60)

# … and the same source for the board: static armhf (Pavel's Alpine is musl,
# so nothing shared), shipped in the AppImage for rp_manage to install.
# The skimmer's own bitstream (docs/FPGA.md): built with Vivado by hand
# (fpga/build.sh), kept in git with its sha256; copied beside the binaries
# for rp_manage (skim_hd_rp_bit_path) and into the AppImage.
ionospotter_rp_bit = configure_file(input : 'fpga/bin/ionospotter_rp_122_88.bit',
  output : 'ionospotter_rp_122_88.bit', copy : true)

arm_cc = find_program('arm-linux-gnueabihf-gcc', required : get_option('rp_agent'))
if arm_cc.found()
  ionospotter_rp_armhf = custom_target('ionospotter-rp-armhf',
    input : 'rp/agent/ionospotter-rp.c',
    output : 'ionospotter-rp-armhf',
    command : [arm_cc, '-O2', '-Wall', '-Wextra', '-static', '-march=armv7-a', '-mfpu=neon',
               '-mfloat-abi=hard', '-s', '-o', '@OUTPUT@', '@INPUT@', '-lm'],
    build_by_default : true,
  )
endif

# Live gate — discovery + IQ ingest straight from an HPSDR Protocol 1
# receiver (Red Pitaya sdr_receiver_hpsdr); records cf32 + .meta for replay.
executable('ionospotter-hpsdr-probe',
  ['src/hpsdr_probe_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)

# M3 A/B harness: offline decode of a probe-recorded cf32 sample through the
# full pipeline — decoder versions diff on the same off-air corpus.
ionospotter_replay = executable('ionospotter-replay',
  ['src/replay_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)

# Feed-gate learning: replay a decode tap (headless [feed] tap=) through the
# extractor → station table → RBN gate, offline, on the tap's own clock.
ionospotter_tap_replay = executable('ionospotter-tap-replay',
  ['src/tap_replay_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)

# The evidence extractor (callev.c) over a v4 word dump (SKIM_DCW4_WTAP):
# a spot line a decision, the prototype's format — the bench and the gate.
ionospotter_callev_replay = executable('ionospotter-callev-replay',
  ['src/callev_replay_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)

# Gate callev: the evidence extractor on synthetic words (runner, caller,
# glued word, a call read once) and, when /var/tmp/skimmer-iq/callev holds a
# real band-hour's word dump, its decisions byte for byte.
ionospotter_callev_test = executable('ionospotter-callev-test',
  ['src/callev_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('callev', ionospotter_callev_test, args : [ionospotter_callev_replay], timeout : 120)

# Decoder benchmark: the CW backend alone on dumped channelizer channels
# (ionospotter-replay SKIM_DUMP_CHAN) — skimmer-compare/cqww/corpus.py.
executable('ionospotter-cw-bench',
  ['src/cw_bench_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)

# M2: WDSP subset smoke — headers compile against our c11, fir_bandpass +
# create_resample link and behave (the sdrfl-wdsp-smoke counterpart).
ionospotter_wdsp_smoke = executable('ionospotter-wdsp-smoke',
  ['src/wdsp_smoke.c'],
  dependencies : [wdsp_dep, m_dep],
  # includes WDSP's comm.h, which needs the GNU dialect (see vendor/wdsp/meson.build)
  override_options : ['c_std=gnu11'],
)
test('wdsp-smoke', ionospotter_wdsp_smoke, timeout : 30)

# M2: offline gate — polyphase channelizer on synthetic tones (isolation,
# alias rejection, phase preservation, CPU headroom).
ionospotter_chan_test = executable('ionospotter-chan-test',
  ['src/chan_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('channelizer', ionospotter_chan_test, timeout : 120)

# M3: offline gate — CW backend on synthetic keying (speeds, SNR, jitter,
# QSB, speed change, squelch-on-noise, channelizer integration).
ionospotter_cw_test = executable('ionospotter-cw-test',
  ['src/cw_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('cw-decode', ionospotter_cw_test, timeout : 120)

# M7: offline gate — RTTY backend on synthetic Baudot FSK (ITA2 bit-vector
# truth, offsets, figures/UOS, reversed polarity, AWGN/QSB/selective fade,
# squelch on noise/CW/two-carrier, wide-passband channelizer integration).
ionospotter_rtty_test = executable('ionospotter-rtty-test',
  ['src/rtty_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('rtty-decode', ionospotter_rtty_test, timeout : 120)

# DeepCW: offline gate — tile builder (bin seating, +30 Hz offset sign,
# level, gate on keyed vs noise), the pure commit rule on synthetic CTC
# matrices, and — only when SKIM_ORT_LIB / SKIM_DEEPCW_MODEL resolve — the
# real model on a synthetic keyed tone (exit 77 = SKIP otherwise).
ionospotter_deepcw_test = executable('ionospotter-deepcw-test',
  ['src/deepcw_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
# SKIM_DEEPCW_SYNC=1: the backend batches inference on worker threads, so in
# async mode it is the scheduler that decides whether a character was already
# committed when the TX hold cuts in -- the "flush" checks then compare two
# snapshots that both move, and the gate failed 17 runs in 20. Inference
# inline makes the gate a test of the decode logic, which is what it asserts.
test('deepcw-decode', ionospotter_deepcw_test, timeout : 300,
  env : ['SKIM_DEEPCW_SYNC=1'])

# CW v4's network: the built-in blob and its pin, every encoder this CPU
# runs against the plain-array one (|Δ logp| ≤ 1e-4, the same greedy text),
# a keyed tile read back; with SKIM_DCW4_ONNX=<model_narrow.onnx> and an
# ONNX Runtime also against the model itself (said SKIP otherwise).
ionospotter_dcw4_kernel_test = executable('ionospotter-dcw4-kernel-test',
  ['src/dcw4_kernel_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('dcw4-kernel', ionospotter_dcw4_kernel_test, timeout : 120)

# The DeepRTTY network (drtty_kernel.h): the built-in blob, every encoder
# against the plain-array one, all of them against ONNX Runtime's log-probs
# of tests/drtty/ (tools/deeprtty_extract.py --fixture), the text read back.
ionospotter_drtty_kernel_test = executable('ionospotter-drtty-kernel-test',
  ['src/drtty_kernel_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('drtty-kernel', ionospotter_drtty_kernel_test,
  args : [meson.current_source_dir() / 'tests' / 'drtty'], timeout : 300)

# The web page's CW palette: the same network in JavaScript
# (web/cw/deepcw-net.js) against the C kernel's plain-array encoder on
# synthetic CW through the palette's own front end — the probabilities within
# 1e-4, the same text. Needs node; without it the gate is not defined.
ionospotter_dcw4_ref = executable('ionospotter-dcw4-ref',
  ['src/dcw4_ref_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
node_prog = find_program('node', required : false)
if node_prog.found()
  test('cw-palette-net', node_prog,
    args : [files('tests/cw-palette-net.js'), files('web/cw/deepcw-net.js'),
            files('weights/deepcw-v4-narrow.bin'), ionospotter_dcw4_ref],
    timeout : 120)
  # The RTTY palette's DeepRTTY in JavaScript (web/drtty/deeprtty.js): the
  # network against ONNX Runtime's log-probs of tests/drtty/, and the
  # palette's path on synthetic 8 kHz audio (IQ, windows, merger, ITA2).
  test('rtty-palette-net', node_prog,
    args : [files('tests/rtty-palette-net.js'), files('web/drtty/deeprtty.js'),
            files('weights/deeprtty.bin'), meson.current_source_dir() / 'tests' / 'drtty'],
    timeout : 600)
  # The waterfall's audio through WebRTC's NetEq in JavaScript (web/neteq/):
  # drift, stalls, gaps, the tone across stretches, and its DSP parts
  # bit-exact with upstream's C++ (tools/neteq-ref/compare.sh).
  test('neteq-js', node_prog,
    args : [files('tests/neteq-js.js'), files('web/neteq/neteq.js')],
    timeout : 120)
  # The link to another web application in the browser (web/link.js,
  # docs/LINK.md) between made-up windows: who is answered, what goes out.
  test('link-js', node_prog,
    args : [files('tests/link-js.js'), files('web/link.js')],
    timeout : 30)
endif

# CW v4 from the network's output on: the normalisation, the posterior
# stitcher on synthetic CTC streams, the CTC call reader against a test
# MASTER.SCP, the backend on synthetic keyed IQ (inference inline).
ionospotter_dcw4_stream_test = executable('ionospotter-dcw4-stream-test',
  ['src/dcw4_stream_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('dcw4-stream', ionospotter_dcw4_stream_test, timeout : 120)

# What CW v4's network costs here: windows/s per encoder on 1 and N threads,
# keyed channels carried, CPU per channel-second.
executable('ionospotter-dcw4-bench',
  ['src/dcw4_bench_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
executable('ionospotter-drtty-bench',
  ['src/drtty_bench_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)

# e04's rtty_stream.py on our code: a 3200 S/s recording through e04's front
# end, our kernel and merger (tools/deeprtty-ref/compare.sh holds it to the
# Python with ONNX Runtime).
ionospotter_drtty_front_test = executable('ionospotter-drtty-front-test',
  ['src/drtty_front_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('drtty-front', ionospotter_drtty_front_test, timeout : 300)

# The DeepRTTY engine's backend (decode_rtty_deep.c) on synthetic channels:
# acquisition, windows, polarity, an over's end, ownership, noise.
ionospotter_drtty_stream_test = executable('ionospotter-drtty-stream-test',
  ['src/drtty_stream_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('drtty-stream', ionospotter_drtty_stream_test, timeout : 300)

# Calls scored on DeepRTTY's posteriors in ITA2 code space (a lost shift
# included) and the call reader against MASTER.SCP.
ionospotter_drtty_callread_test = executable('ionospotter-drtty-callread-test',
  ['src/drtty_callread_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('drtty-callread', ionospotter_drtty_callread_test, timeout : 60)

executable('ionospotter-drtty-ref',
  ['src/drtty_ref_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)

# Tone splitter: offline gate — sideband immunity, Δf 50/30 Hz splits with
# both texts copied, Δf 15 Hz contested, slot TTL collapse/re-engage, and the
# WHOLE offline pipeline with SKIM_TONE_SPLIT=1 (both calls, no mutations).
ionospotter_split_test = executable('ionospotter-split-test',
  ['src/split_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('tone-split', ionospotter_split_test, timeout : 120)

# Shadow SNR meter: a keyed carrier of known SNR_2500 in white noise
# through the CW channelizer reads back — -10..+40 dB, off centre, busy band.
ionospotter_snr_test = executable('ionospotter-snr-test',
  ['src/snr_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('snr-meter', ionospotter_snr_test, timeout : 120)

# Two-antenna phasing (docs/PHASING.md): the combiner and its meters on a
# synthetic pair whose truth is known per channel — MRC gain, one and two
# interferers nulled, B a copy of A, an empty IN2, mode A bit for bit,
# Fixed; the per-channel gain, floor drop and D_max against the truth.
ionospotter_phase_test = executable('ionospotter-phase-test',
  ['src/phase_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('phase', ionospotter_phase_test, timeout : 300)

# What phasing gave, kept: minute rows, quarter-hour rows, a reopen, a new
# layout (headless/phase_hist.h).
ionospotter_phase_hist_test = executable('ionospotter-phase-hist-test',
  ['src/phase_hist_test.c', 'src/headless/phase_hist.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('phase-hist', ionospotter_phase_hist_test, timeout : 60)

# P0's tool: what phasing gives on a recorded pair (rp-spike pair or
# [record]), the same code as the skimmer; gated on a synthetic pair.
ionospotter_phase_bench = executable('ionospotter-phase-bench',
  ['src/phase_bench_main.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('phase-bench', find_program('tests/phase-bench.sh'),
  args : [meson.current_build_dir()],
  depends : [ionospotter_phase_test, ionospotter_phase_bench], timeout : 300)

# M4: offline gate — callsign validity (ITU allocation), labelled-corpus
# precision/recall, fragment feeds, dictionary boost, noise fuzz.
ionospotter_call_test = executable('ionospotter-call-test',
  ['src/call_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('callsign', ionospotter_call_test, timeout : 60)

# Learned feed gate: a known ini gives a known p, bad inis are refused,
# the tracker's window/neighbour features, likeness as skimcmp's similar().
# The learned weights built into ionospotter (weights/: a new model is a
# new commit of its ini; --feed-gate overrides it for one start).
weights_res = gnome.compile_resources('ionospotter-weights',
  'weights/weights.gresource.xml',
  source_dir : 'weights',
  c_name : 'skim_weights',
)

ionospotter_feed_gate_test = executable('ionospotter-feed-gate-test',
  ['src/feed_gate_test.c', weights_res],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('feed-gate', ionospotter_feed_gate_test, timeout : 60)

# RBN feed twin fold: a glued/cut twin of a call sent lately on the
# frequency is held back unless it is the better-attested call.
ionospotter_feed_fold_test = executable('ionospotter-feed-fold-test',
  ['src/feed_fold_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('feed-fold', ionospotter_feed_fold_test, timeout : 60)

# M5: offline gate — station tracker units, spot policy units, and the WHOLE
# pipeline over a real WebSocket against a mock TCI server (spots come back).
ionospotter_spot_test = executable('ionospotter-spot-test',
  ['src/spot_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('spot-pipeline', ionospotter_spot_test, timeout : 120)

# M6: offline gate — the RBN telnet feed: login handshake, cluster line
# format, multi-client broadcast; then the OFFLINE pipeline against a local
# telnet sink (CQ-only etiquette, dedup, exact kHz, no unvalidated calls).
ionospotter_rbn_test = executable('ionospotter-rbn-test',
  ['src/rbn_test.c'],
  include_directories : include_directories('src'),
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('rbn-feed', ionospotter_rbn_test, timeout : 120)

# headless.ini parsing: defaults, band modes, host@ppm, refusals with reasons.
ionospotter_config_test = executable('ionospotter-config-test',
  ['src/config_test.c', 'src/headless/config.c', 'src/headless/schedule.c', 'src/headless/dxcc.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('config', ionospotter_config_test, timeout : 30)

# [peers]: other skimmers' feeds read, their CQ spots handed on; the line parser.
ionospotter_peers_test = executable('ionospotter-peers-test',
  ['src/peers_test.c', 'src/headless/peers.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('peers', ionospotter_peers_test, timeout : 60)

# The hub's side of the hub ↔ worker link: handshake, int24 IQ, lines, lag.
ionospotter_hub_test = executable('ionospotter-hub-test',
  ['src/hub_test.c', 'src/headless/hub.c', 'src/headless/config.c', 'src/headless/schedule.c', 'src/headless/dxcc.c', 'src/headless/web.c',
   'src/headless/visitors.c', 'src/headless/manager.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps + [soup_dep, crypto_dep],
)
test('hub', ionospotter_hub_test, timeout : 60)

# PSK Reporter: the datagram byte for byte against pskreporter.info/pskdev.html,
# split under the limit; the uploader against a local UDP listener.
ionospotter_pskreporter_test = executable('ionospotter-pskreporter-test',
  ['src/pskreporter_test.c', 'src/headless/pskreporter.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('pskreporter', ionospotter_pskreporter_test, timeout : 60)

# The 7-day history: buckets, reopen with re-ordered bands, a foreign file.
ionospotter_stats_test = executable('ionospotter-stats-test',
  ['src/stats_test.c', 'src/headless/stats.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('stats', ionospotter_stats_test, timeout : 30)

# The spot archive: a gzip file a UTC day, one member a flush, a refused disk.
ionospotter_archive_test = executable('ionospotter-archive-test',
  ['src/archive_test.c', 'src/headless/archive.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('archive', ionospotter_archive_test, timeout : 30)

# The page's spots across a restart: saved, read back, old ones and bad lines left out.
ionospotter_spotlog_test = executable('ionospotter-spotlog-test',
  ['src/spotlog_test.c', 'src/headless/spotlog.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('spotlog', ionospotter_spotlog_test, timeout : 30)

# The waterfall's DSP: a tone lands in its pixel at its level, zoom, edges.
ionospotter_waterfall_test = executable('ionospotter-waterfall-test',
  ['src/waterfall_test.c', 'src/headless/waterfall.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps + [soup_dep],
  link_with : engine_lib,
)
test('waterfall', ionospotter_waterfall_test, timeout : 30)

# The decoder helpers' runner: side by side in four threads with one
# cancellable (GLib's own cancellable path corrupted the heap there), a failed
# exit, a cancel that kills.
ionospotter_helper_run_test = executable('ionospotter-helper-run-test',
  ['src/helper_run_test.c', 'src/headless/helper_run.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('helper-run', ionospotter_helper_run_test, timeout : 60)

# WSPR: the dials, wsprd's lines, the WSPRnet form; two synthetic WSPR
# signals at 48 and 192 kHz through the shift, the resamplers, the capture,
# the .c2 file and ionospotter-wsprd; the decoder thread, the stations of 24 h,
# the upload to a local stand-in for WSPRnet.
ionospotter_wspr_test = executable('ionospotter-wspr-test',
  ['src/wspr_test.c', 'src/headless/wspr.c', 'src/headless/helper_run.c'],
  include_directories : [include_directories('src'), engine_inc, wsprd_enc_inc],
  dependencies : engine_deps + [soup_dep],
  link_with : wsprd_enc_lib,
)
test('wspr', ionospotter_wspr_test, args : [ionospotter_wsprd], timeout : 120)

# FT8/FT4: ionospotter-ft8d (WSJT-X's decoders, vendor/wsjtx-ft) on synthetic
# air — tones from upstream's ft8code/ft4code (so our CRC-14 stub is checked
# by the decoder's Fortran one), two messages a cycle with their SNR, DT and
# frequency, two cycles in one run, noise alone, a WAV at the wrong rate.
if ft8_enabled
  # The whole [ft8]: the dials, the lines and each message's sender; FT8 and
  # FT4 in IQ at 48 and 192 kHz through the DSP, the cycles, the WAV and
  # ionospotter-ft8d — decodes, no mirror from below the dial, the spots folded;
  # a decoder slower than the cycles skips the waiting ones.
  ionospotter_ft8_test = executable('ionospotter-ft8-test',
    ['src/ft8_test.c', 'src/headless/ft8.c', 'src/headless/win_snr.c', 'src/headless/digi_rx.c', 'src/headless/helper_run.c'],
    include_directories : [include_directories('src'), engine_inc],
    dependencies : engine_deps,
    link_with : engine_lib,
  )
  test('ft8', ionospotter_ft8_test,
       args : [ionospotter_ft8d, ionospotter_ft8code, ionospotter_ft4code], timeout : 240)
  # The bench on real air: a recorded cf32 through the whole [ft8] (and with
  # --keep the cycles' WAVs, for WSJT-X's own jt9).
  executable('ionospotter-ft8-replay', ['src/ft8_replay_main.c', 'src/headless/ft8.c', 'src/headless/win_snr.c', 'src/headless/digi_rx.c', 'src/headless/helper_run.c'],
    include_directories : [include_directories('src'), engine_inc],
    dependencies : engine_deps,
    link_with : engine_lib,
  )
  ionospotter_ft8d_test = executable('ionospotter-ft8d-test', 'src/ft8d_test.c',
    dependencies : [glib_dep, m_dep])
  test('ft8d', ionospotter_ft8d_test,
       args : [ionospotter_ft8d, ionospotter_ft8code, ionospotter_ft4code], timeout : 120)
  # the OSD in C (vendor/wsjtx-ft/osd174_91_c.c) against upstream's Fortran, bit for bit; one k a process
  test('osd-c', ionospotter_osd_test, args : ['91'], timeout : 120)
  test('osd-c-k77', ionospotter_osd_test, args : ['77'], timeout : 120)
  # JTTY: WSJT-X's modulator (sjtty) → a band's IQ → digi_rx's stream →
  # ionospotter-jttyd → the sender spotted; the helper's line, the senders
  ionospotter_jtty_test = executable('ionospotter-jtty-test',
    ['src/jtty_test.c', 'src/headless/jtty.c', 'src/headless/digi_rx.c'],
    include_directories : [include_directories('src'), engine_inc],
    dependencies : engine_deps,
    link_with : engine_lib,
  )
  test('jtty', ionospotter_jtty_test, args : [ionospotter_jttyd, ionospotter_sjtty], timeout : 120)
endif

# JS8: ionospotter-js8d (JS8Call-improved's decoder, vendor/js8call) on synthetic
# air — frames of our packer, tones from upstream's own encoder; and the whole
# [js8] (dials, lines, unpacking against WIFILT's js8-protocol.js, senders,
# deep-frame confirmation, IQ at 48 and 192 kHz through the DSP and every
# submode's periods).
if js8_enabled
  js8_sources = ['src/headless/js8.c', 'src/headless/js8_unpack.c', 'src/headless/digi_rx.c',
                 'src/headless/helper_run.c']
  ionospotter_js8_test = executable('ionospotter-js8-test', ['src/js8_test.c'] + js8_sources,
    include_directories : [include_directories('src'), engine_inc],
    dependencies : engine_deps,
    link_with : engine_lib,
  )
  test('js8', ionospotter_js8_test, args : [ionospotter_js8d, ionospotter_js8code], timeout : 300)
  # The bench on real air: a recorded cf32 through the whole [js8] (and with
  # --keep the periods' WAVs, for JS8Call).
  executable('ionospotter-js8-replay', ['src/js8_replay_main.c'] + js8_sources,
    include_directories : [include_directories('src'), engine_inc],
    dependencies : engine_deps,
    link_with : engine_lib,
  )
endif

# [schedule]: windows parsed and written back, the sun against the almanac,
# midnight, polar day and night.
ionospotter_schedule_test = executable('ionospotter-schedule-test',
  ['src/schedule_test.c', 'src/headless/schedule.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : [glib_dep, m_dep],
)
test('schedule', ionospotter_schedule_test, timeout : 30)

# The clock's ppm against the RBN: the trimmed mean, a fake RBN telnet, the pairs.
ionospotter_ppm_rbn_test = executable('ionospotter-ppm-rbn-test',
  ['src/ppm_rbn_test.c', 'src/headless/ppm_rbn.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : [glib_dep, gio_dep, m_dep],
)
test('ppm-rbn', ionospotter_ppm_rbn_test, timeout : 60)

# The connection's speed (M-Lab ndt7): the parts, and a whole test against a
# stand-in on 127.0.0.1 (no internet).
ionospotter_speedtest_test = executable('ionospotter-speedtest-test',
  ['src/speedtest_test.c', 'src/headless/speedtest.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : [glib_dep, gio_dep, soup_dep, m_dep],
)
test('speedtest', ionospotter_speedtest_test, timeout : 60)

# The governor: adaptive RTTY's hourly test (and the thermal guard).
ionospotter_governor_test = executable('ionospotter-governor-test',
  ['src/governor_test.c', 'src/headless/governor.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('governor', ionospotter_governor_test, timeout : 30)

# [cpu]: the CPU's turbo and top frequency on a stand-in sysfs — read, set,
# clamped, refused without the right, the one-time root command.
ionospotter_cpu_ctl_test = executable('ionospotter-cpu-ctl-test',
  ['src/cpu_ctl_test.c', 'src/headless/cpu_ctl.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('cpu-ctl', ionospotter_cpu_ctl_test, timeout : 30)

# The visitors: the callsign check, the signed cookie, visits and what they
# watched, the refused sign-ins and their cap, the web's sign-in gate.
ionospotter_visitors_test = executable('ionospotter-visitors-test',
  ['src/visitors_test.c', 'src/headless/visitors.c', 'src/headless/web.c', 'src/headless/manager.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps + [soup_dep, crypto_dep],
)
test('visitors', ionospotter_visitors_test, timeout : 60)

# [datalog]: what= parsed, the session, meta and spots files, the RBN reader
# against a fake feed on loopback.
ionospotter_datalog_test = executable('ionospotter-datalog-test',
  ['src/datalog_test.c', 'src/headless/datalog.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('datalog', ionospotter_datalog_test, timeout : 60)

# SkimSrv.ini under wine: found, the newest wins, only the band keys leave.
ionospotter_skimsrv_test = executable('ionospotter-skimsrv-test',
  ['src/skimsrv_test.c', 'src/headless/skimsrv.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('skimsrv', ionospotter_skimsrv_test, timeout : 30)

# The Red Pitaya over SSH against a fake board (a fake ssh, the real agent
# in --sim): the password once through the askpass and never in argv or a
# file, the key, the probe, install refused while another client streams,
# Pavel's start.sh kept and put back, the inputs live and kept, the status.
ionospotter_rp_manage_test = executable('ionospotter-rp-manage-test',
  ['src/rp_manage_test.c', 'src/headless/rp_manage.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
  link_with : engine_lib,
)
test('rp-manage', ionospotter_rp_manage_test, args : [ionospotter_rp_host], timeout : 120)

# Golden gate: real-air IQ + decode-tap slices through the whole engine with
# no SKIM_* switches — every output byte-identical to tests/golden/
# expected.sha256. Inputs live outside git (tests/golden/README.md); without
# them the gate SKIPs.
test('golden', find_program('tests/golden/run.sh'),
  args : [ionospotter_replay, ionospotter_tap_replay],
  timeout : 1800,     # CW v4 on the generic encoder: ~10 min a slice
)

# A band's channels on several threads ([decode] engine_threads): a phased
# 384 kHz-wide band's work on 1 and on 4 threads gives the same bytes — CW
# v4, v3 and DeepRTTY over a recorded A+B pair (skips without it).
test('engine-threads', find_program('tests/engine-threads.sh'),
  args : [ionospotter_replay],
  timeout : 600,
)

# gh#15: offline gate — the MASTER.SCP updater against a mock HTTP server:
# the good path, every way a server or a download can be wrong (the old file
# and the loaded dictionary must survive each), the persisted rate limits,
# and the app handle (main loop never blocked, teardown never waits).
ionospotter_scp_test = executable('ionospotter-scp-test',
  ['src/scp_test.c', 'src/headless/scp_update.c'],      # MASTER.SCP updater
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps + [curl_dep],
  link_with : engine_lib,
)
test('scp-update', ionospotter_scp_test, timeout : 180)

# [update]: versions, the release JSON (a real API answer), a file:// mirror
# with a fake AppImage — the swap and .prev, every refusal (digest, none,
# size, the preflight's version and config), the install hour, a crash loop
# rolled back, the rollback asked for.
ionospotter_update_test = executable('ionospotter-update-test',
  ['src/update_test.c', 'src/headless/update.c', 'src/headless/minisign.c', 'src/minisign_testkit.c'],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : [glib_dep, gio_dep, curl_dep, crypto_dep],
)
test('update', ionospotter_update_test,
  args : [meson.current_source_dir() / 'tests' / 'update'], timeout : 120)

# A release's signature (minisign's format, Ed25519 + BLAKE2b): the right key
# takes it, another key, a changed file or comment, junk do not.
ionospotter_minisign_test = executable('ionospotter-minisign-test',
  ['src/minisign_test.c', 'src/headless/minisign.c', 'src/minisign_testkit.c'],
  include_directories : [include_directories('src')],
  dependencies : [glib_dep, crypto_dep],
)
test('minisign', ionospotter_minisign_test, timeout : 30)

# Multi-band skimmer without a GUI: one HPSDR P1 receiver (Red Pitaya) with
# up to 8 RX, one pipeline per band, one telnet feed, console + web status.
# The product layer (src/headless/): config, IQ sources, recording, switches.
headless_sources = files(
  'src/headless/config.c',          # headless.ini, parsed and checked
  'src/headless/schedule.c',        # [schedule]: UTC and sun windows
  'src/headless/ppm_rbn.c',         # the clock's ppm measured against the RBN
  'src/headless/speedtest.c',       # the connection's speed: M-Lab ndt7
  'src/headless/deepcw_model.c',    # the DeepCW model: check, fetch
  'src/headless/dxcc.c',            # a call's DXCC, from the map's data
  'src/headless/discovery.c',       # instances finding each other on the LAN
  'src/headless/governor.c',        # adaptive RTTY, the thermal guard
  'src/headless/hub.c',             # the hub: bands passed to workers on other PCs
  'src/headless/logring.c',         # the last log lines (/api/log)
  'src/headless/archive.c',         # [archive]: every spot, a gzip file a day
  'src/headless/datalog.c',         # [datalog]: what the decoders saw and decided, for development
  'src/headless/spotlog.c',         # the page's spots, kept across a restart
  'src/headless/peers.c',           # [peers]: other skimmers' feeds, aggregated
  'src/headless/record.c',          # [record]: a band's IQ to disk
  'src/headless/scp_update.c',      # MASTER.SCP updater
  'src/headless/service.c',         # --install-service: the systemd user unit
  'src/headless/cpu_ctl.c',         # [cpu]: the CPU's turbo and top frequency
  'src/headless/skimsrv.c',         # CW Skimmer Server's bands, from its SkimSrv.ini
  'src/headless/source.c',          # IQ sources: the interface
  'src/headless/source_hpsdr_p1.c', # … a Red Pitaya (HPSDR P1)
  'src/headless/source_hub.c',      # … a worker: the bands its hub passes on
  'src/headless/source_mock.c',     # … synthetic CW (the headless gate)
  'src/headless/stats.c',           # the 7-day per-minute history
  'src/headless/phase_hist.c',      # what phasing gave, kept (docs/PHASING.md)
  'src/headless/update.c',          # [update]: a newer release swapped in
  'src/headless/minisign.c',        # … only if signed with a key built in
  'src/headless/switches.c',        # the SKIM_* switches a start runs with
  'src/headless/visitors.c',        # the page's visitors: sign-in, their log
  'src/headless/manager.c',         # the manager's password, sessions
  'src/headless/waterfall.c',       # the page's waterfall (only while watched)
  'src/headless/web.c',             # the web page (libsoup 3)
  'src/headless/wspr.c',            # [wspr]: WSPR decoded beside, WSPRnet
  'src/headless/ft8.c',             # [ft8]: FT8/FT4 decoded beside, to the feed
  'src/headless/win_snr.c',         # a digital window on antenna B against A, without a decoder
  'src/headless/digi_rx.c',         # a dial's 12 kHz USB audio in UTC periods (FT8, JS8)
  'src/headless/js8.c',             # [js8]: JS8 decoded beside, to the feed
  'src/headless/jtty.c',            # JTTY (a band's `jtty`): WSJT-X's receiver beside, to the feed
  'src/headless/js8_unpack.c',      # what a JS8 frame says (callsigns, grid)
  'src/headless/helper_run.c',      # the decoder helpers run (ft8d, wsprd)
  'src/headless/voacap.c',          # [voacap]: the VOACAP prediction (the system's voacapl)
  'src/headless/pskreporter.c',     # [ft8] upload: to PSK Reporter (IPFIX/UDP)
  'src/headless/rp_manage.c',       # the Red Pitaya over SSH: key, install, inputs, status
)

# Data built in, not served (data/): NOAA's sunspot prediction for VOACAP.
data_res = gnome.compile_resources('ionospotter-data',
  'data/data.gresource.xml',
  source_dir : 'data',
  c_name : 'skim_data',
)

# The web page's static files (web/), built in.
web_res = gnome.compile_resources('ionospotter-web',
  'web/web.gresource.xml',
  source_dir : 'web',
  c_name : 'skim_web',
)

# A call's DXCC from the map's data (dxcc.c = SkMap.locate) and the bad
# calls of [filter] by prefix, call and country name.
ionospotter_dxcc_test = executable('ionospotter-dxcc-test',
  ['src/dxcc_test.c', 'src/headless/config.c', 'src/headless/schedule.c', 'src/headless/dxcc.c', web_res],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps,
)
test('dxcc', ionospotter_dxcc_test, timeout : 30)

# [voacap]: the locator, the card, the parser on a real voacapl output, NOAA's
# SSN; with the system's voacapl the card's run and the whole thread (every
# DXCC, the kept prediction after a restart) — skipped, said so, without it.
ionospotter_voacap_test = executable('ionospotter-voacap-test',
  ['src/voacap_test.c', 'src/headless/voacap.c', 'src/headless/dxcc.c', 'src/headless/helper_run.c', web_res, data_res],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps + [curl_dep],
)
test('voacap', ionospotter_voacap_test, args : [files('tests/voacap/zd7-jo60wa-202612-ssn50.out')], timeout : 400)

ionospotter = executable('ionospotter',
  ['src/headless_main.c', headless_sources, weights_res, web_res, data_res],
  include_directories : [include_directories('src'), engine_inc],
  dependencies : engine_deps + [curl_dep, soup_dep, crypto_dep],
  link_with : engine_lib,
)

# Headless gate: the whole ionospotter on the mock source (no radio) —
# config, two bands, telnet spot, /status.json, SIGTERM, a refused config.
test('headless-mock', find_program('tests/headless-mock.sh'),
  args : [ionospotter], timeout : 300)   # FT8, JS8, v4 and the rest: over 120 s in the AppImage's container

# Two-IP gate: ionospotter on both IPs of a board that runs the agent
# (ionospotter-rp-host --sim): B named by the agent, b_rate, in=2 through P1;
# a phased band (ip=ab): paired, aligned, Φ live, B lost and back.
test('rp-two-ip', find_program('tests/rp-two-ip.sh'),
  args : [ionospotter, ionospotter_rp_host, ionospotter_phase_bench], timeout : 180)
# SKRS gate: [rp] stream=skrs on the skimmer's own bitstream (simulated):
# every band its own rate and input, a phased band from both inputs lined
# up by the hardware index, the slots' limit.
test('rp-skrs', find_program('tests/rp-skrs.sh'),
  args : [ionospotter, ionospotter_rp_host], timeout : 120)
# … with the agent on the skimmer's own bitstream (simulated: docs/FPGA.md)
test('rp-two-ip-skrf', find_program('tests/rp-two-ip.sh'),
  args : [ionospotter, ionospotter_rp_host, ionospotter_phase_bench], timeout : 180,
  env : ['RP_SIM=--sim-skrf'])

# Hub gate: a hub and a worker on this machine (mock source) — a band
# passed on, decoded there, spotted on the hub's feed; the peer duplicate;
# a reassignment the worker follows by itself.
test('hub-mock', find_program('tests/hub-mock.sh'),
  args : [ionospotter], timeout : 240)

# The known SKIM_* switches (src/headless/switches.c) = the ones the sources read.
test('switches', find_program('tests/switches.sh'),
  args : [ionospotter, meson.project_source_root()], timeout : 30)
