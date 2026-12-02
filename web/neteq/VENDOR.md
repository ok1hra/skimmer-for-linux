# web/neteq — WebRTC's NetEq in JavaScript

The waterfall's loudspeaker plays the audio socket through NetEq, the
adaptive jitter buffer and packet-loss concealment of every WebRTC call.
`neteq.js` translates it from the C++. It is a translation, not a
re-implementation: the same classes and the same fixed-point arithmetic, and
the output is checked bit for bit against the original (below).

- Upstream: https://webrtc.googlesource.com/src
- Pinned commit: `5c2114e251ee274c81be973d6fb09032e9cb83b4` (2026-12-02)
- Licence: BSD-3-Clause, The WebRTC project authors (`LICENSE`), with the
  WebRTC patent grant (`PATENTS`). `WebRtcSpl_SqrtFloor` (from
  `common_audio/third_party/spl_sqrt_floor`) is Wilco Dijkstra's and public
  domain. Our own files here (`puller.js`, `player.js`,
  `player-worklet.js`) are GPL-3.0-or-later, like the rest of IonoSpotter.

## What was translated

| upstream file | in `neteq.js` |
|---|---|
| `modules/audio_coding/neteq/neteq_impl.cc` | `NetEqImpl`: `InsertPacket`, `GetAudio(Internal)`, `GetDecision`, `ExtractPackets`, `DoNormal/Merge/Expand/Accelerate/PreemptiveExpand` |
| `decision_logic.cc`, `delay_manager.cc`, `underrun_optimizer.cc`, `reorder_optimizer.cc`, `histogram.cc`, `packet_arrival_history.cc`, `buffer_level_filter.cc`, `delay_constraints.cc` | the controller, with the defaults of `DelayManager::Config` |
| `expand.cc`, `merge.cc`, `normal.cc`, `background_noise.cc`, `random_vector.cc` | concealment and the return from it |
| `time_stretch.cc`, `accelerate.cc`, `preemptive_expand.cc` | the time stretching |
| `dsp_helper.cc`, `cross_correlation.cc`, `audio_vector.cc`, `sync_buffer.cc`, `packet_buffer.cc` | helpers and buffers (one channel, PCM frames) |
| `common_audio/signal_processing/*.c` (the C versions), `third_party/spl_sqrt_floor` | the SPL routines these call |

The audio is 8 kHz mono, and the payload is PCM: the page decodes µ-law
before NetEq. A packet is split into frames the way G.711's
`LegacyEncodedAudioFrame::SplitBySamples` splits it.

Left out because nothing here uses them: codecs and the decoder database,
RED, DTMF, comfort noise (RFC 3389 and codec-internal), the muted state,
stereo, sample rates other than 8 kHz, field trials, and the statistics
calculator (`stats()` keeps a few counters instead).

The clock is NetEq's own `TickTimer`: one tick per `GetAudio`, so 10 ms of
output, so the sound card's clock. A packet's arrival is stamped with the
tick of the last `GetAudio`, as upstream does. The browser asks for audio in
bursts (a 128-frame worklet quantum, or a ScriptProcessor block), and those
bursts show up as jitter exactly as they would in a call. Upstream also
spells some buffers for `kMaxSampleRate` (48 kHz). The translation keeps
those sizes, because the arithmetic reads a sample past what an 8 kHz sizing
would hold.

## How it was checked

`tools/neteq-ref/` builds upstream's NetEq from the pinned commit (a sparse
checkout, nothing of it in this tree) with small stub headers. It then
compares that build with `neteq.js`:

1. **The DSP parts.** BackgroundNoise, Expand (7× in a row), Merge, Normal
   after an Expand, Accelerate (normal and fast), PreemptiveExpand (4
   lengths of old data) and the sync buffer, on six signals: a tone, tone +
   noise, noise, enveloped noise, silence, and a clipped tone. Twin:
   `tests/neteq-twin.js`. Result: 66 696 values, **all equal**. The gate
   `neteq-js` keeps the sha256 of upstream's output.
2. **The controller.** Three recorded runs of the JS NetEq are replayed call
   by call into upstream's `DecisionLogic` + `DelayManager`: every
   `PacketArrived`, `GetDecision`, sample-memory change and soft reset. The
   runs are a LAN with drift; jitter of 60 ms with stalls; and jitter of
   150 ms at +400 ppm with pulls in fours. Result: 107 957 answers
   (operation, target delay, filtered buffer level), **none differ**.

What the gate does not compare with the C++ is `NetEqImpl`'s own glue:
`GetDecision`, `ExtractPackets` and the `Do*` operations. The scenario
checks in `tests/neteq-js.js` cover it instead: ±300 ppm drift, repeated
stalls, a timestamp gap, the tone across every stretch, and determinism.

One upstream oddity was found on the way.
`Merge::CorrelateAndPeakSearch` reads past its correlation buffer when the
sync buffer's future reaches 1260 samples or more (an unsigned
subtraction wraps). NetEq never gets near that, because the future is a
few tens of samples. The JS reads `undefined` there instead of memory.

## A new pin

Change the commit in `tools/neteq-ref/build.sh` and here, then port the
upstream diff of the files above into `neteq.js`. Run
`tools/neteq-ref/compare.sh WORKDIR` until it says all equal, and put the
sha256 it prints into `tests/neteq-js.js`.
