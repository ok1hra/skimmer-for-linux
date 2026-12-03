# DeepRTTY (rtty:deep)

e04's neural RTTY decoder ([e04/DeepRTTY](https://github.com/e04/DeepRTTY), MIT) as an RTTY engine beside the
classic one: `rtty:deep` on a band, or `[decode] rtty_engine=deep` for every band that says plain `rtty`. The
default stays the classic decoder until DeepRTTY is proven on the air. Built the way CW v4 was
([DEEPCW-V4.md](DEEPCW-V4.md)): our own C forward pass, no ONNX Runtime, the weights built in, every step held to
e04's reference.

## Provenance

- Model: `model.onnx` of e04/DeepRTTY `8374bf8c41babdbbcedcc92196036fc2f51f3317`, sha256 `0a77a50d…c8e6`, MIT.
- `tools/deeprtty_extract.py` → `weights/deeprtty.bin` (sha256 `f40416f1…`, the model's sha256 inside, the
  licence as its `notice` tensor; `weights/deeprtty.NOTICE`). `--check`: a NumPy forward pass against ONNX
  Runtime; `--decode`: synthetic RTTY through e04's front end; `--fixture tests/drtty`: the C gate's answers.
- The read-out (`drtty_merge.c`) is a port of `examples/python/rtty_stream.py` (greedy CTC tokens with sample
  times, `_align`, `OverlapMerger`, the ITA2 decoder).

## The network

A Conformer like DeepCW v2 narrow, larger: QDQ uint8 input (scale 0.018831) → conv 1→24 stride (2, 2) +
GroupNorm 8 + ReLU → QDQ (0.025360) → conv 24→48 stride (1, 2) + GroupNorm 8 + ReLU (13 bins → 7 → 4) → 192 →
linear 144 + LayerNorm + sinusoidal position code → 4 blocks (d 144, FFN 288 at a half step, 4 heads of 36 with
q and k each scaled by 1/√6, a GLU + depthwise k15 + SiLU conv module, final LayerNorm) → LayerNorm → 33 classes
(32 ITA2 codes + blank) → log-softmax; 1 311 657 parameters, one output frame per 15 ms.

Its input: 3200 S/s audio, the pair centred at 800 Hz with the mark at 715 and the space at 885 Hz (LSB audio:
the mark low), STFT of 128 points with a periodic Hann of 96 centred in it, a frame every 24 samples (7.5 ms),
the 13 bins of 650–950 Hz; e04's normalisation `noise_q25_active_log1p`. 45.45 Bd and 170 Hz only.

The encoder is CW v4's, shared: `conformer.inc` takes the model's shapes as macros (`dcw4_cf.h`, `drtty_cf.h`);
a head of 36 is padded to 40 lanes (zero values, zero outputs, out_proj's weight given 4 zero rows a head), so
every loop stays on whole 8-lane vectors. DeepCW's encoders give the same bits as before the change (all three
ISAs, windows of 9 to 2100 frames; golden byte-identical).

## From IQ, not audio

The DeepRTTY pipeline takes a bank of 400 Hz spacing: complex channels at **800 S/s = 3200 / 4**, passband
±360 Hz. A pair's centre is within ±200 Hz of some channel's (a channel owns ±220), so the model's ±150 Hz view
stays inside the passband — a 250 Hz bank (500 S/s) would cut a straddler's edge bins. On 800 S/s the model's
window is exact: a periodic Hann of 24 is the Hann of 96 sampled every 4th point, a frame every 6 samples is
7.5 ms, a 32-point DFT gives 25 Hz bins; the channel is mixed to the pair's centre and the 13 bins k = −6…+6 are
laid out as the model wants them (a normal station's mark, the higher RF tone, to the low bin).

Measured (gate `drtty-front`): the same FSK as IQ and as audio through e04's own front end — the normalised
features 0.0066 apart on average (a third of the input QDQ step), 0.053 at most, where a keying transition's
splatter reaches the edge bins.

## The engine

`decode_rtty_deep.c`, per channel: a pair finder (`rtty_pairscan.c`: the classic engine's, with its numbers as
parameters — acquired at a weaker tone 7 dB over the median, the classic 9 dB; released after 3 s under 4 dB;
a new pair only within ±200 Hz of the channel's centre, half the bank's spacing — with the tracking limit of
±220 Hz for both, a pair between two channels was read by both: every word twice, twice the CPU, about one
station in ten); the channel's last 22 s of IQ kept (a window, its lag, and a word's oldest character, whose own
level and pair centre the word's record carries for the evidence extractor — docs/EXTRACTOR.md, RTTY); once a pair is acquired, windows of the last 12 s (from 1 s before the
acquisition) every `[decode] rtty_deep_hop` s (4–10.5, default 8 — e04's; the merger needs two characters of
overlap past both 0.5-s edge guards, so 10.67 at most), one more when the pair is let go; the tokens through the
merger and one ITA2 decoder a pair. The network is its own squelch: a pair whose first window reads no token
over 0.5 is let go and the channel rests 10 s (doubling to 60 while it repeats); two empty windows in a row end a
pair that read. The model does not read a reversed station (CER 82 % at −6 dB) — but in the wrong polarity it
still finds tokens, unsure ones (synthetic: 8 of 16 over 0.9 against 19 of 19 right): a pair is read normal, and
a strong one (13 dB) read unsure (under 80 % over 0.9) is tried reversed and keeps the polarity with more sure
tokens; a pair back within 20 Hz in 10 min keeps its last. Windows run on the worker pool
CW v4 uses (`nn_pool.c`, `[decode] v4_workers`), inline with `SKIM_DRTTY_SYNC=1` (replays, gates).

Not built, on purpose: a hybrid with the classic decoder (Dan, 2026-12-02).

## In the RTTY palette

The waterfall's RTTY palette (⚙ → Decoder → DeepRTTY, per browser) runs the same network in plain JavaScript
(`web/drtty/deeprtty.js` in a Web Worker, `deeprtty-worker.js`; the engine's blob served as `drtty/deeprtty.bin`):
the audio (the tuned frequency at the 600-Hz tone, the mark 85 Hz above it) mixed down by the tone, a 121-tap
Blackman low-pass at 380 Hz, every 10th sample kept — complex 800 S/s, the engine's channel rate — then the
engine's front end and read-out. The window: the last 12 s, every 4 s, or 1.3 times the last run when that is
longer (10.5 s at most: the merger's overlap). Its text goes on the tape's first line, the classic decoder on the
second (DEC 2); AFC's offset is the window's centre, REV its polarity (no election in the palette: one station,
tuned by AUTOTUNE).

Measured: the JavaScript network within 1e-6 of ONNX Runtime's probabilities, the greedy path the same (gate
`rtty-palette-net`, node); synthetic 8-kHz audio through the palette's path — whole at +6 and −6 dB, a reversed
station with REV, 84 % CER without; a 12-s window 6.6 s in node and 4.6–5.1 s in headless Chrome on hra2 under
load (doubles instead of float32 in the inner loops and four output columns a pass took node from 9.5 s); the
mock's OK1RTY read clean on the tape where the classic decoder prints noise between the overs.

## The kernel tuned (F1b)

On DeepRTTY's shapes (a 12-s window, T1 = 801) the encoder spent ~56 % in the attention (12 ms a layer, ~15
GMAC/s) and ~42 % in the GEMMs (~27 GMAC/s, 70 % of an AVX2 core's FMA peak at hra2's 2.4 GHz). A head of 36
lanes is 5 vectors, so a query block that sums the values can hold 2 queries (10 accumulators), and the scores
were computed 2 queries at a time too — 2 key loads per 4 FMAs. `conformer.inc` now takes the two apart
(CF_ATT_ROWS for the scores, CF_AV_ROWS for the values) and the GEMM block's width (CF_GEMM_NV); DeepRTTY's AVX2
encoder runs scores 4 queries at a time, values 2, GEMM blocks of 4 rows × 3 vectors (conv 0's outputs padded
to 48 for it). Each output's sum keeps its order, so the bits do not move: DeepRTTY's and CW v4's outputs are
the same as before on every ISA. Measured on thread CPU time in a harness: attention 10.5 → 9.3 ms a layer,
the FFN 2.8 → 2.4 ms, a window ~80 → ~73 ms; the bench, wall time, interleaved A/B on a loaded hra2: 116 → 112
ms (old 113–120, new 102–121). About 5–10 %: what is left is the FFN at ~75 % of peak and an attention whose
values phase is bound by loads; a larger step needs fewer operations (a shorter window: 8 s costs 0.66 of 12 s,
at a hop of 6.6 s at most), not a better loop.

## Measured

- **Against ONNX Runtime 1.32** (gate `drtty-kernel`): |Δp| ≤ 6.9e-7 on every ISA, the same greedy path on every
  frame — also on the −6 dB tile where a NumPy reference had moved one QDQ step.
- **Against `rtty_stream.py`** (`tools/deeprtty-ref/compare.sh`, ONNX Runtime): the same ITA2 codes and text on
  both synthetic recordings tried (47.5 s, overs from +10 to −10 dB).
- **Synthetic AWGN**, e04's front end, SNR in 2500 Hz: CER 0 % to −6 dB, 0.3 % at −8, 4.6 % at −10, 12.4 % at −11
  (10 % near −10.7 dB; e04's benchmark −11.1 dB against fldigi −7.4, MMTTY −6.5).
- **Synthetic AWGN through the whole pipeline against the classic engine** (96 kHz IQ, 12 stations at −16…+6 dB
  SNR in 2500 Hz, 2 min of random 5-character groups each, three seeds; CER over A–Z 0–9 of the decode log):

  | SNR | −12 dB | −10 dB | −8 dB | −6 dB | −4 dB | ≥ −2 dB |
  |---|---|---|---|---|---|---|
  | classic | 100 % | 58–69 % | 34–40 % | 12–20 % | 4–7 % | ≤ 2 % |
  | DeepRTTY | 36–38 % | 12–15 % | 1–4 % | 2–5 % | 0–2 % | 0–5 % |

  About 4 dB deeper, as e04 measured. (Before the ±200 Hz acquisition the stations between two channels read
  every word twice: up to 23 % "CER" at +2 dB.)
- **Cost** (`ionospotter-drtty-bench`, hra2 i5-1135G7, turbo off, the live service beside it): a 12-s window
  107 ms on AVX2 (SSE2 ~300, plain arrays ~790); 4 threads 19 windows/s — 156 stations at a window every 8 s,
  20 ms of CPU per station-second. An 8-s window 71 ms. JARTS 40 m held ~23 pairs at once (the classic engine,
  10 min): one busy band ≈ 0.5–1 core here, a 16-core desktop carries a contest on every band.
- **JARTS 40 m, 10 min** (`g40m-rtty`, replay through the pipeline, the text extractor and the feed policy, hop
  8 s): calls spotted — classic 40, DeepRTTY 46 (33 both; DeepRTTY's 13 more all in MASTER.SCP; the one call outside
  it, GI3PXT, spotted by both). The 7 the classic engine spots alone are read by DeepRTTY too (2–10 decodes each)
  but not spotted — the extractor's and the feed's part, for the evidence extractor (plan F7). CPU on one hra2
  thread: classic 26 s (4 % of a core), DeepRTTY 370 s (0.62 of a core; 4394 windows, 1619 pairs, 752 let go by
  the squelch).
- **The window step** (`rtty_deep_hop`; JARTS 40 m, 21Z, 03Z, 07Z — 281 strong RBN stations; the evidence
  extractor, balanced): 4 s — strong recall 61.2 %, held 3.4 %, spots a median 4–8 s earlier than at 8 s; 8 s —
  58.4 %, 3.3 %; 10 s — 58.0 %, 2.5 %, 4 s later. CPU on 10 min of 21Z alone on one hra2 thread (the whole
  pipeline): 386 s at 4 s (0.64 of a core), 237 s at 8 (0.39), 203 s at 10 (0.34). A shorter step catches an
  over that falls between two windows (an S&P call): 3 points of recall for 1.6× the CPU. The default stays 8;
  4 where the CPU is there (one RTTY band, a desktop).
- **How the CPU came down** (2 min of the same slice, CPU on one thread): both polarities on every pair's first
  window, the pair finder's 3-s hangover — 166 s (471 pairs, 268 that read nothing took half the windows); a 10-s
  hangover — more (the windows run on through silence); the network as the squelch — 130 s; the polarity read
  lazily, the rest doubling — 96 s; the first window at the hop instead of 4 s — 107 s (fewer, longer windows),
  rejected. Acquiring at 9 dB (the classic engine's) instead of 7: 92 s, as many calls on 2 min — kept at 7, the
  network reads below the classic engine's floor.
