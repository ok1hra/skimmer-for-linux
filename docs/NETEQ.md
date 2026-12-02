# The waterfall's audio through NetEq

Dan asked for this on 2026-12-02. Before it, the page scheduled each audio
packet as its own `AudioBufferSourceNode`, a fixed 200 ms ahead, and jumped
back to 200 ms whenever the schedule fell under 50 ms or went over 800 ms.
That had three faults:

- A stalled link left a hole, followed by a jump.
- The Red Pitaya's 8 kHz and the sound card's 8 kHz never agree, so the
  buffer crept towards one of its limits and then jumped audibly.
- 200 ms plus the server's 100 ms tick put ~0.3 s between a turn of the wheel
  and the new note.

The audio now goes through WebRTC's NetEq, the jitter buffer every WebRTC
call uses:

- the delay follows the link (the 95th percentile of the arrival delays);
- the clocks' drift is taken out a pitch period at a time (Accelerate /
  PreemptiveExpand) instead of in jumps;
- what comes too late is concealed (Expand), and the return is smoothed
  (Merge).

## Decisions

- **NetEq translated to JavaScript, checked bit for bit** (`web/neteq/`,
  `VENDOR.md`). Rejected:
  - *Using the browser's own NetEq through WebRTC.* The server would need
    ICE, DTLS-SRTP and Opus (libdatachannel, libsrtp, usrsctp, OpenSSL in the
    AppImage), plus UDP and STUN for visitors from outside.
  - *NetEq built to WebAssembly.* That needs the WebRTC tree (gn, abseil,
    rtc_base) to build, and the page takes no wasm and no libraries; it must
    work offline.

  The translation is the same code in the page's own language. The C++ in
  `tools/neteq-ref/` shows it is equal.
- **The palettes do not hear NetEq.** The RTTY and CW palettes get the
  samples as they came. Time stretching changes timing: a removed pitch
  period shortens an RTTY bit or a CW element. The loudspeaker can take
  that; a decoder should not have to.
- **NetEq's clock is the sound card's.** One tick per 10 ms pulled, a packet
  stamped with the tick of the last pull, as upstream's TickTimer does. A
  first version stamped packets with wall-clock time. Its bursty pulls (a
  ScriptProcessor block of 64 ms) were then invisible to the delay
  estimate, and the buffer ran dry once per block: 34 frames concealed per
  10 minutes at −300 ppm, against 0 with ticks.
- **Packet v4** (`waterfall.h`): version byte 4, because 3 is the
  waterfall's history; a u32 timestamp; one packet every 20 ms, where it
  was 100 ms. Over 2 s waiting, the oldest 10 ms go and the timestamp
  moves past them, so NetEq sees a gap and conceals it. Before, the newest
  were dropped, invisibly. The timestamp is one count per viewer across
  retunings. A count that restarted at 0 would put a retune's first
  packets behind NetEq's playout point, and NetEq drops old packets: there
  would be silence until the count caught up. A click or a new start
  resets NetEq in the page instead.
- **AudioWorklet where it exists, a ScriptProcessor where it does not.**
  `audioWorklet` needs a secure context, and http from the LAN is not one.
  There the same code (`puller.js`) runs on the page's thread with ~50 ms
  blocks, and NetEq's target rises by about that much: 120 ms against 80 ms
  on the worklet in the headless test.
- **An AudioContext at 8 kHz where the browser allows it.** The browser
  resamples for the device. Elsewhere `puller.js` interpolates (windowed
  sinc, 16 taps × 128 phases; the image at 8 kHz − f is under −94 dB).

## Measured (`tests/neteq-js.js`, headless Chrome on the mock)

- ±300 ppm for 10 min: no concealment once settled; the stretching matches
  the drift (180 ms against 180 ms drift); the buffer stays at the target.
- 300 ms stalls every 5 s: the target learns them (40 → 320 ms) and forgets
  them once they stop (back to 40 ms). A single stall does not move it:
  NetEq's histogram weighs one event at 1.7 %.
- A 617 Hz tone across every stretch: the worst 30 ms window is 36 dB clean,
  with no step larger than the tone's own.
- Headless Chrome on the mock, worklet and ScriptProcessor: the keyed
  600 Hz tone reaches the loudspeaker clean (100 % of a keyed window's
  energy at 600 Hz). Retunes with the wheel bring no concealment.

Needs a live check: listening from outside (a real link with real jitter)
and on the LAN, with the speaker tip's figures (concealed < 1 %).
