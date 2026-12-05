# Two-antenna phasing for the skimmer: the design

Status: a design for work still ahead (Dan, 2026-11-25). Built so far
(2026-11-25): the combiner and its meters in the engine
(`src/engine/combiner.c`, `phase_meter.c`, gate `phase`) and P0's tool
(`ionospotter-phase-bench`, gate `phase-bench`); the pipeline phases a band
when its config says so and is fed both antennas (`skim_pipeline_feed2`,
`ionospotter-replay` with `SKIM_REPLAY_B`). The agent pairs two streams and
stamps them with an epoch and a sample index (P1, agent 0.4, not on the
board yet). ionospotter runs a band from both inputs with `ip=ab`
(P2): `[phase]`, the client's stamps, a pairer per band, status.json's
`phase`; the band's own IQ (waterfall, FT8/JS8/WSPR) is the band-level
combination (P4), and the waterfall's Φ shows the band's mode and opens the phasing panel
(`POST /api/phase` from there, live; since 2026-12-04 the waterfall no
longer turns phasing off — A or B alone is a Settings choice, Dan). Tried on rp-f08908 (agent 0.4) 2026-11-26 with IN2
empty: both IPs paired, one epoch, coherence 0.00, gain 0 — MVDR gives A,
as it should. Since 2026-12-05 (Dan: "aby nebyla kontraproduktivní"): the
reference antenna, mode Auto (the default), the gain measured on the
decoders' own marks, the two guards and the watchdog, the waterfall's
monitor Σ | A | B — "The better antenna, Auto and the measured gain"
below, which wins where an older paragraph says otherwise. It is written so that another
agent can implement it phase by phase. Each phase ends with an offline gate, as the rest of the engine
does (CLAUDE.md). Sources: Linrad's phasing window (SM5BSZ, "Linrad phasing
window v6", sm5bsz.com/linuxdsp/run/phasing/), the F0 measurements in
`docs/REDPITAYA.md`, and the standard results for two-element arrays
(maximal-ratio combining, MVDR). A choice made here rests on one of these;
where a number is a guess it says so.

## The question

The board has two coherent inputs (IN1, IN2: two antennas, or one
antenna's two polarisations) and up to 16 DDCs. Where should the two be
combined, so that each signal is as strong as it can be and the
interference (a local noise source, a broadcast splatter, a powerline) as
weak as it can be?

- **In the FPGA.** It knows nothing about the signals. A combination there
  is one fixed weight (or one filter) for the whole band, and it has to be
  steered from outside. This is Linrad's "Fixed" and an MFJ-1026 in
  hardware. It can null one interferer for the whole band. It cannot make
  every station strong at once, because each station arrives with its own
  phase and amplitude difference between the antennas.
- **Before each decoder, one phaser per signal.** Correct in principle, but
  it raises the question of how many phasers and what happens to the rest
  of the band.
- **Inside the decoder** (diversity: decode A and B and pick, or combine
  the soft decisions). That is 2–3× the decoder CPU, and it is still worse
  than combining first.

**Answer: combine in the skimmer, per channelizer channel, with adaptive
weights. Then every channel of the band is phased at once.** The
channelizer already splits each band into 768 channels of 125 Hz (CW; 384
× 250 Hz for RTTY). Run it on both antennas' IQ. Then, in every channel,
combine the two channel signals with the weights that are best for that
channel. "One phaser per signal" then costs a few multiply-adds per
channel sample: 2 complex MACs for the output and 3 for the covariance.
That is tiny next to the decoders. No channel is left unphased, and none is
phased for a station it does not carry. A band-wide interferer is nulled
in the same step (MVDR below). The decoders stay as they are: they get one
channel signal, as today.

The consumers that read the band's IQ rather than the channels (the
waterfall, FT8/FT4, JS8 and WSPR through `digi_rx`, the recorder) get a
band-level combination: per-frequency weights W(f) on an FFT of the band,
derived from the same estimates. See "Band-level output".

## Why adaptive weights need no calibration

The F0 measurement on the stock bitstream (2026-11-25): RX1 of both
instances on IN1, one frequency, FIFOs reset back to back. The result was
sample lag 0, a phase difference of 39.7–40.3° that repeated over three
resets, a standard deviation ≤ 0.27° over 2 s, and equal levels. The
phase offset after a retune is not known: the NCO accumulators are not
reset.

Adaptive weights estimate the relative gain and phase of each channel
from the data itself. A constant offset, wherever it comes from (cables,
NCO phase, the antennas' own delays, which grow linearly with frequency),
is part of what they estimate, and it falls out. What the design needs
from the hardware is only this:

1. **One clock**: the board's single ADC clock, which is a given.
2. **Sample alignment** between the two streams, known to within a
   sample. Lag 0 after a common reset was measured. A drift or an unknown
   offset would decorrelate the channels.
3. **Stable offsets** over the estimation window (seconds). Measured
   drift was < 1° over 2 s.

So the stock bitstream is enough for phasing itself. The FPGA of our own
(`docs/FPGA.md`) comes for capacity — every HF band from both inputs needs
20–22 DDCs at a rate each — and it brings the three things below with it.

### Calibration: what needs it, and what the FPGA gives instead

The design needs no calibration of the two receive paths, and no injected
signal (a TX output fed back into the inputs, say). Every constant or
slowly changing difference between the paths — cables, input
transformers, the board's anti-alias filters, the NCOs' phase, the
antennas themselves — is inside what the weights estimate. The weights
do not separate "hardware" from "antenna and path"; they find the
combination that lifts a station or takes an interferer out, and the
hardware is part of what they measure. A cable-length difference turns
into a phase that grows with frequency (20 m of cable ≈ 14° across
384 kHz); the weights are per channel, so that is absorbed too.

Calibration would matter only for two things this design does not do or
does not depend on:

- **Steering by geometry** (a beam or a null "at azimuth X°" computed from
  where the antennas stand) needs the paths' absolute phase, cables
  included. The design never uses geometry: the steering vector comes from
  the signal itself.
- **Weights kept across a restart** (Fixed mode, the memories M1–M3, a
  learned null on a local interferer) are only valid while the two NCOs
  keep their phase relation. On stock the relation after a retune is not
  known, so a kept weight may need re-tuning; MVDR/MRC re-converge in a
  second or two.

What the hardware must give phasing, and the FPGA of our own provides by
construction:

1. **A fixed relation between the two inputs' DDCs**: one clock (given),
   both NCOs reset by one strobe and new frequencies applied by one strobe,
   and a hardware sample counter latched at that reset and stamped into
   the stream. The sample index then is exact by construction, not by the
   agent's bookkeeping. F0 measured lag 0 and ±0.27° within one run; it did
   not measure across restarts — the common reset makes that question go
   away.
2. **Equal frequency and rate on both inputs** for every phased band (two
   slots, one per input, written in one apply).
3. **ADC overload per input**: a peak register and a sticky clip flag for
   IN1 and IN2, stamped into the stream. Clipping breaks the linear
   relation between the inputs and every null with it; the skimmer must
   know, show it beside the coherence, and fall back to IN1 while it lasts.

**A test tone on OUT1 (optional, for the bench).** The STEMlab 122.88-16
has two DAC outputs, and a DDS → DAC tone costs the FPGA little (one NCO,
the DAC interface). It is for measurements on the bench, not operation:
OUT1 through a splitter into IN1 and IN2 measures both paths' phase and
gain against frequency, their stability across restarts and retunes (the
NCO reset's own test), and gives a self-test of the whole chain. Not in
operation: the inputs sit on antennas, so injecting needs a coupler on each
input; the tone would occupy a frequency, show up in the skimmer as a
carrier, and leak to the antenna as a (tiny) emission.
It was in bitstream 0.3 and left in 0.4 (2026-11-27): clocking the DAC
for it all the time heated a board that already ran at the Zynq's limit
(`docs/FPGA.md`, "Heat"), and nobody had a cable at the bench. Should the
bench measurement be wanted, it comes back as a bitstream of its own, the
DAC clocked only there.

## The combiner, per channel

Notation: in channel k, x(n) = [a(n), b(n)]ᵀ, the two antennas' complex
channel samples. The output is y(n) = wᴴ x(n).

### Estimates

Use exponentially averaged 2×2 covariances. The time constant T is 1 s to
start with, at the channel's sample rate.

- **R_s(k)**: covariance in channel k, updated only while the channel
  carries a signal (its power more than 6 dB over the noise — on either
  antenna against its OWN noise, or on both together, see "The gate" below:
  key-down for CW, both tones for RTTY), and held otherwise. CW keying
  would otherwise average the station with the noise between its
  elements.
- **R_n(k)**: covariance of the noise and interference near channel k,
  from the quiet channels of its neighbourhood: e.g. the 30 % lowest-power
  channels of a group of 32 (4 kHz), averaged, then interpolated across
  groups. A local broadband interferer dominates exactly these quiet
  channels. That is how R_n learns its spatial signature without being
  told. The phase of R_n varies slowly with frequency (the interferer's
  path difference is a delay). Groups of a few kHz keep up with that.
  Fitting a delay τ and a phase φ across the band is the refinement if
  groups prove too coarse.

### Weights

Use **MVDR / maximum SINR**, w(k) ∝ R_n(k)⁻¹ v(k), where v(k) is the
principal eigenvector of R_s(k) (the station's spatial signature).

Closed form for 2×2 Hermitian R = [[r11, r12], [r12*, r22]]: the largest
eigenvalue is λ = (r11 + r22)/2 + √(((r11 − r22)/2)² + |r12|²), and
v = [r12, λ − r11]ᵀ (or [λ − r22, r12*]ᵀ when that is better
conditioned), normalised. R_n⁻¹ for a 2×2 needs one division. Regularise
it (diagonal loading) so that a near-singular R_n (one overwhelming
interferer, or B a copy of A) does not blow the weights up. The loading is
0.1 % of the trace, not 1 %: at 30 dB INR the trace is the interferer's,
and 1 % of it costs ~4 dB of null depth, 0.1 % ~1 dB (gate `phase`: B a
copy of A stays finite with no gain).

What this does in each case:

| case | result |
|---|---|
| no interferer, noise equal and independent on the two antennas | R_n ∝ I, w = v: **maximal-ratio combining**, up to +3 dB SNR, much more when one antenna fades (QSB, polarisation) |
| one strong local interferer | R_n⁻¹ puts a null on it in every channel, and the station keeps as much of its signal as the null allows |
| the station and the interferer from the same "direction" (identical signatures) | nothing can separate them. MVDR then keeps the station, so it degrades to no gain rather than to a loss |

Other modes, as Linrad has them:

- **Fixed**: a manual gain (dB) and phase (°) of B against A for the whole
  band, the same weight in every channel. Linrad's procedure carries over:
  equalise the noise levels, then turn the phase towards the null. Keep
  Linrad's "O" (swap the outputs: the orthogonal combination, which
  carries what the null removed), "T" (A alone / B alone) and three
  memories.
- **A only / B only**: for comparison and diagnosis.
- **Adapt then fix** (Linrad's semi-automatic way): take the band-wide
  weight MVDR found on the interferer and hold it.

### Who decides between "enhance" and "null"? Nobody: one objective, two layers

There is no switch to choose between "enhance the signal" and "null the
interference". A decoder needs the highest **signal to interference plus
noise ratio** (SINR) at its input, and the max-SINR weight w ∝ R_n⁻¹ v
does both at once, in the proportion that pays:

- no interferer: R_n ∝ I, and the weight is MRC (enhancement);
- one interferer above the noise: R_n⁻¹ turns the weight towards its
  null, as far as the signal can afford;
- a weak signal next to an interferer: still the same formula. It may
  even lower the signal's power when it lowers the interference more,
  because the SINR is what decodes. Normalising the output noise keeps the
  levels the decoders and the gates expect.

What differs between signals is not the goal but **how well v and R_n can
be estimated**. A strong station gives v at once. A weak one does not:
from power alone, its marks cannot be told from the noise. Hence two
layers.

**Layer 1: the group's interference canceller, for everything.** Per group
of channels (a few kHz), R_n comes from the quiet channels, and the
weights null what dominates there. With no station known, the steering is
"no preference": antenna A, or the whitened sum. This layer runs on every
channel and on the band-level output. It lowers the floor everywhere, so
that weak stations rise out of it and get **detected** in the first
place. Detection, the waterfall and FT8/JS8/WSPR live on this layer.

**Layer 2: per decoder, decision-directed: we know what we decode.** Once
a decoder (CW v3/v4 on its channel, an RTTY pair) locks on a station, its
own decisions steer that channel's weights:

- The decoder's mark probability p(n) (CW: the keyed envelope / Viterbi
  path; RTTY: the tone decisions) gates the covariances in that very
  channel: R_s += α·p·x xᴴ during marks, R_n += α·(1 − p)·x xᴴ during
  spaces. R_n then holds exactly what disturbs this station at its
  frequency (in-channel QRM included). R_s − R_n is the station alone.
- Integrating over many marks (seconds; tens of seconds for a deep-weak
  station) gives v even where a power gate never could. That is where a
  weak station gains most.
- w = R_n⁻¹ v (max SINR), with the phase reference on antenna A and the
  output noise normalised as below.
- **Safety**: decision-directed loops can chase their own errors. Adapt
  slowly, weight by the decoder's confidence, fall back to layer 1 when
  the decoder loses lock or when the combined SINR estimate is not above
  layer 1's, and never let layer 2's weight leave the channel (each
  decoder steers only its own input).

So the channel in a group where a strong station, a weak one and an
interferer sit side by side gets: layer 1 for the whole group (the
interferer nulled), and each locked decoder's own refinement in its own
channel. The other channels keep layer 1. "One phaser per decoder input"
is exactly layer 2. Its cost is the same few MACs per channel sample, plus
a probability stream from the decoder to the combiner, which needs a small
hook in `decode.h` (an optional `mark_prob` output per sample block).
Implement layer 1 first (P3), then layer 2 (P3b).

**Built (2026-11-26).** `decode.h` `mark_prob`: each sample's mark
probability, −1 where the backend holds no keyed station, and how many
frames its envelope lags (the combiner keeps 64 frames of A and B to pair
them). CW v2 and v3: their soft envelope between their space and mark
levels while the lattice holds a station (lag 2). CW v4 (the network
decides nothing per sample): its front end's line bin (12.5 Hz) between
twice the floor and the peak while the line is keyed or in its hangover,
each 16 ms frame for the middle of its 80 ms window (lag N/2 + hop, 14
frames at 250 Hz). DeepCW v1 and RTTY give none yet. The combiner (`skim_combiner_mark`)
learns R_mark and R_space in the channel (p ≥ 0.75 / ≤ 0.25, τ 5 s); after
3 s of marks R_mark − R_space gives v, R_space⁻¹·v the weight, which
replaces layer 1's only while it promises 0.5 dB more SINR on the same
estimates, and lets go 30 s after the decoder lost the station.
`[phase] layer2` (default true); status.json's `phase.layer2` counts the
channels on it. What it is for, measured: with ONE strong interferer two
antennas have one null and nulling it fixes the weight's direction, so
layer 1 is already near the optimum there (a station 12° from a 40 dB
interferer: both ≈ 8 dB in theory; gate: layer 2 engages, decodes, no
worse). Its own case is the interference in the station's channel that
the group's quiet channels never see: as loud as the station, its own
signature — layer 1 −5.6 dB SINR, layer 2 +21.1 dB (gate `phase`, true
marks, measured on the components).

### What two antennas can and cannot do

Two antennas give two degrees of freedom **at each frequency**. Per
channel that means one null while the wanted signal is kept, or the
wanted signal maximised (MRC). Never two nulls in the same channel. What
the per-channel design adds over one band-wide weight (Linrad's Fixed, or
a weight applied in the FPGA):

- **Each station its own weight**: MRC/MVDR per channel lifts every
  station at once, each with its own arrival phase and amplitude
  (diversity against QSB and polarisation). A band-wide weight helps one
  direction and can hurt the rest.
- **Different interferers in different parts of the band**: each channel
  nulls whatever dominates its own neighbourhood (R_n is estimated in
  groups of a few kHz). Two sources that occupy different frequencies are
  both nulled, each where it is.
- **Not possible with two antennas**: two interferers on the same
  frequencies from different directions (e.g. two broadband noise sources
  both covering the whole band). The channel can null only one of them,
  and MVDR then finds the best compromise. More nulls at one frequency
  need more antennas (N antennas → N − 1 nulls), so a third input and
  another board.
- **Null depth** is limited by how well the estimate holds. Linrad's
  figure: a 1 % amplitude mismatch leaves about −40 dB. The interferer
  must also stand above the noise in the quiet channels to be learned at
  all.

### Continuity

The decoders see one stream, and the weights must not modulate it:

- **Phase reference.** A new weight is first turned to the one in use
  (wᴴ_old·w real and positive: an eigenvector's own phase is free), then
  towards its anchor — the reference antenna's component real and positive
  — by at most 10° an update (`TURN_MAX`). The output phase then follows
  the reference antenna's, continuously, as the weights move. RTTY (and any
  future PSK) needs this. Anchoring on A whatever the weight (before
  2026-12-05) turned the output by a random angle every second for a
  station A does not hear at all: that component's phase is the noise's.
- **Hold on key-up.** R_s is gated, so the weights do not move between
  elements.
- **Slow adaptation**: T ≈ 0.5–2 s, to be measured on recordings.
  Faster tracks QSB better but adds amplitude noise.
- **Normalise the output noise**, so that the band's noise floor, and
  with it the decoders' SNR thresholds and the gates, stays where it was
  with one antenna: the output's noise is scaled to antenna A's
  (s = √(R_n,aa / wᴴ R_n w)), whichever antenna the weight rests on.

### Cost

Per channel and sample: 2 complex MACs for y, about 3 complex
accumulations for R_s and R_n (gated), and a 2×2 eigen solve plus inverse
a few times a second, not every sample. Measured on hra2 with
`ionospotter-phase-bench` (a 48 kHz synthetic pair, 30 s): the second
channelizer costs 0.3 % of one core, the combiner with its three SNR
meters 0.8 %. Both scale with the rate (×4 at 192 kHz). The channelizer
is not what limits the number of phased bands; the board's DDCs are (8).

## Band-level output

For the waterfall, `digi_rx` (FT8, FT4, JS8), WSPR and `[record]`:

- **W(f) on an overlap-save FFT** of the band (N = 8192 at 96 kHz, as the
  waterfall uses), one complex weight per bin, applied as y(f) = W(f)ᴴ X(f).
- **Where W comes from**:
  - *interference null*: from R_n(f) alone, MVDR towards a "no preferred
    direction" signature, or simply the minimum-output-power combination
    in the bins where the coherence |γ(f)|² = |r12|²/(r11 r22) is high,
    smoothed over frequency;
  - *Fixed*: the manual weight;
  - *follow the channels*: W interpolated from the per-channel weights
    (smoothed so that the band output has no steps).
- **Per digital dial (optional, later)**: FT8, JS8 and WSPR each look at a
  3 kHz window. A small dedicated combiner per dial (the same MVDR on the
  window's FFT bins of each period) is cheap and gives every station of
  that window its own phasing in one go.

Diagnostics: the **coherence spectrum |γ(f)|²** across the band is the
picture of the common interference (near 1 = one source both antennas
hear alike: nullable). Show it in the waterfall as an extra trace, beside
A / B / combined selectors.

## Measuring what it gives

The combiner has both antennas' channels and its output at the same
instants, so A alone, B alone and the combination are compared on the same
stations at the same time — no second decoder (Dan, 2026-11-25: no shadow
decoder). `src/engine/phase_meter.c` runs three shadow SNR meters
(SNR_2500, each against its own band floor) on A, B and Y.

Locally (a station, a channel):

- **G = SNR_Y − max(SNR_A, SNR_B)**, the gain over the better antenna,
  where the channel carries a station; **G_A = SNR_Y − SNR_A**, the gain
  over today's skimmer (IN1 only). Each spot of a phased band carries its
  station's G and G_A as the spot went out (the DX cluster's Φ dB column,
  G_A in its tip; never in the telnet line).
- **share_B**: B's part of the output noise (which antenna "carried" it).
- **align = |vᴴ·u_n|²**: the station's signature against the noise's
  principal direction. Near 1, nothing can separate the two.
- Estimates from the combiner's own covariances, of the adaptive weight
  whatever the mode applies (**gain_est**, **drop_est**): in modes A, B
  and Fixed they show what phasing *would* give while the operator compares
  by ear.

Broadly (a noise group of 32 channels, the band):

- **|γ|²**, the coherence of the quiet channels, and **D_max =
  −10·log10(1 − |γ|²)**: the deepest null the interference allows.
- **drop**: the floor the weight takes off antenna A's, A's own signals
  kept at their gain — the interference suppression actually reached.
  drop / D_max is how much of the possible the estimate gets.
- A band summary a minute: medians of G, G_A, drop (and p90), the share of
  groups whose drop is ≥ 3 dB, |γ|², D_max, share_B, same_dir (the share of
  stations with align > 0.99).

What the numbers tell (gate `phase`, all against the synthetic truth within
1 dB): no interferer → G ≈ +3 dB on equal antennas, drop 0, |γ|² 0; a
coherent interferer → drop ≈ D_max; IN2 empty → |γ|² ≈ 0 and G ≈ 0 (the
page can say so); B a copy of A (a splitter) → |γ|² ≈ 1, same_dir ≈ 1 and
G ≈ 0 — drop then reads huge but means nothing, since every signal comes as
the noise does. The per-channel "stations" include a band-limited
interferer's edges (they look like signals against the quiet neighbours;
same_dir tells them); the statistics of stations therefore count the spots,
each with its channel's numbers.

Where they show:

- **A second line in the waterfall's spectrum** for a phased band: per
  channel, Gain (G where a station is) / Interference (drop) / Coherence,
  one byte a channel (0.25 dB) once a second over the waterfall socket.
- **A coarse waterfall in Statistics** (built: `src/headless/phase_hist.c`,
  `GET /api/phase_hist`, Statistics → Phasing): channel = pixel, row =
  minute, two planes (G, drop), 7 days by the minute and 90 days by the
  quarter hour, `<state>/phase-<band>.bin`, only for phased bands (≈ 30 MB
  a band at 768 channels); rows in modes A or B are estimates and
  drawn greyed. The band's summary of each row (medians of gain, gain over
  A, drop and its p90, coherence, D_max, B's share, stations) lives in the
  same file and is drawn beside it — not in stats.bin (no stats v9: the
  history concerns phased bands only, and stats.bin's 84 MB need no
  migration for it).
- The spots: SNR_A, SNR_B and G with each spot (the station table, the
  archive's extra columns, a tooltip in the DX cluster).

`ionospotter-phase-bench A.cf32 B.cf32` prints the same numbers for a recorded
pair (rp-spike pair or `[record]`): summary lines in time for MVDR and MRC
side by side, the groups, the stations, the measured lag and the CPU.

## The better antenna, Auto and the measured gain (2026-12-05)

Dan, 2026-12-05: phasing must be effective and never counter-productive,
and the page must say plainly whether it pays. A week on the air with a TX
antenna on IN1 and a wideband RX loop on IN2 showed where the first design
lost; each point below is one of those places and what replaced it. The
constants are in `combiner.c`, each with the measurement it came from.

### The reference antenna

Everything the combiner did not steer on a station was **antenna A**,
whatever A heard: the channels where nobody is held yet (the weakest
stations, before a decoder locks) and the band's own IQ. With the better
antenna on IN2 that is the worse half of the band.

Now it is `e_ref`, the antenna the band's stations are better on:

- each update, the median over the steered channels of the station's power
  on B against A (10·log10(λ|v_B|² / λ|v_A|²)), from updates that hold at
  least 3 stations (`REF_MIN_N`), averaged over 30 s (`REF_TC_S`), used
  after 10 s of them (`REF_MIN_S`);
- per noise group, plus that group's noise on A against B: the stations'
  SNR on B against A there. Past +1 dB the group's reference is B, past
  −1 dB it is A (`REF_HYST_DB`); in between it stays. Nothing learnt: A;
- a group that itself holds 3 stations goes by its own median (an FT8
  window can prefer the other antenna than the band's CW stations — 30 m,
  2026-11-26: CW alike on both, the FT8 window 40 messages on B against 27
  on A), until 600 s without (`REF_IDLE_S`);
- a channel keeps its reference while it holds a station, layer 2 or a
  measurement, and takes the group's when it is empty.

With a correlated noise the unsteered weight is the reference antenna's
canceller (what that antenna hears kept at its gain, what dominates the
quiet channels taken out). Reference B is scaled by √(R_n,aa / R_n,bb): the
floor stays A's.

### The gate

A signal sample was one standing `gate_db` over the group's noise **summed
over both antennas**. An antenna whose floor lies 10 dB under the other's
never passed it — its stations taught R_s nothing. Now a sample passes on
either antenna against its own noise (|a|²/R_n,aa or |b|²/R_n,bb over the
gate), or on both together (the sum of the two over 1.5 × the gate,
`SUM_REL`: as rare in noise alone as the one-antenna test, and it takes a
station 3 dB on each). The quiet channels of a group are picked the same
way, each antenna against its own noise, and the diagonal loading is each
antenna's own (0.1 % of its noise, not of the trace: the trace's loading
halved the weight of an antenna 30 dB quieter).

### Mode Auto

MVDR on a diffuse noise is the trap: the noise of every direction leaves a
weak group correlation that wanders past the old 0.3 for seconds, MVDR
"cancels" it, and the stations lose (80 m, 2026-12-05: |γ|² 0.31, MVDR
3.4 dB under the better antenna). MRC never nulls, and loses where a real
interferer sits (40 m, 7053–7077 kHz).

`[phase] mode=auto` (the default for a config without the key; an explicit
`mode=mrc` stays MRC) is MRC, and a group's noise is taken as one source —
its correlation used: a null — only once its coherence held **0.4 for 2 s**
(`COH_ON`, `COH_ON_S`), until it falls under 0.3 (`COH_MIN`). Layer 2's own
spaces (another station on the frequency) are used the same way from 0.4.
The proposal said 0.5 for 10 s; the bench below chose: FT8 messages / CW v4
calls over eight pairs — 0.5 / 10 s 1253 / 35, 0.5 / 2 s 1265 / 35,
0.4 / 2 s 1276 / 36 (an interferer that comes and goes by the quarter
minute is gone before 10 s are over).

MVDR, MRC, Fixed, A and B stay as they were, for trying things out.

### Never below the better antenna

Two guards, both per channel, both only in the adaptive modes and never
over a hand-set weight:

- **by the estimates**: a weight that leaves the noise's correlation out
  (no null) and that its own estimates (λ, v, R_n) put under one antenna
  alone gives way to that antenna, the same update;
- **by the measurement**: the output measured 1 dB under the better
  antenna (`GUARD_DB`) for 5 s (`GUARD_BAD_S`) puts the channel on that
  antenna alone for 60 s (`GUARD_HOLD_S`), then the weight is tried again
  (the average starts anew first). chan_info `guard`, status `guarded`.

### The band's own IQ: two sets of coefficients

The band-level combination feeds two kinds of listener, and they want
different things (`skim_combiner_band_coef` / `skim_combiner_digi_coef`,
`phase_bc` holds both, `headless_main.c` makes each only while someone
takes it, and one when they are identical):

- **the waterfall and its sound**: in MRC and Auto the channel's own
  weight — a station stands in the picture as it is decoded;
- **FT8/FT4, JS8, WSPR, JTTY**: never a station's weight. An FT8 window
  holds several senders a channel, each from its own direction; a weight
  steered on the loudest takes the others down, and one that changes every
  second marks every signal it carries. Eight pairs, 2026-12-05: the
  per-station weights decoded 2–5 % FEWER messages than one antenna alone
  on 160 and 80 m. They get the reference antenna, and its canceller only
  where the group's noise is one source.

### Measured on the keying

The three shadow SNR meters each keep their own floor, peak and history,
and on a station that comes and goes they part by dBs: G read +1.5 dB on
bands where nothing was gained. The number the page leads with is now
measured with no model in it (`skim_combiner_mark`, chan_info `meas_*`):

- the channel's CW decoder says which samples were key-down (p ≥ 0.75) and
  which key-up (p ≤ 0.25); on those very samples the power of A, of B and
  of the output Y is summed; (mark − space) / space is each one's SNR;
- averaged over 10 s (`MEAS_TC_S`), told after 3 s of marks, only where the
  best of the three reaches −6 dB;
- **meas_gain** = SNR_Y − max(SNR_A, SNR_B), **meas_gain_a** = SNR_Y −
  SNR_A, **meas_ab** = SNR_B − SNR_A; the band's medians over the stations
  measured in status.json `phase.meas_db`, `meas_a_db`, `meas_b_db`,
  `meas_ab_db`, `meas_n`, `meas_lost` (the share measured 0.5 dB or more
  under the better antenna).

Its two known biases, both towards "phasing helps less than it does" or
neutral, never a made-up gain:

- **towards 0 on strong stations**: the channel filter rings past a
  key-up and the decoder calls those samples a space already; that leak is
  in the output more than in one antenna. A space therefore counts for the
  noise only within 4 × the running mean of the spaces that counted
  (`SPACE_TRIM`, the mean clipped at 2 ×, 0.5 s). Gate `phase`: +2.0 …
  +2.3 dB read where the truth is +3.0 (without the trim: +1.1);
- **towards the output at the edge of copy**: the decoder heard Y, so the
  marks it found are the ones Y carried; a station on the edge reads a
  little in Y's favour.

CW stations only (v2, v3, v4 give `mark_prob`); a band with no CW held has
no measured number, and the page says so instead of showing an estimate as
one. The spots' Φ dB carries a `meas` flag when it is the measured one.

### The watchdog

`phase_watch_tick` (headless_main.c, the main loop): a band in an adaptive
mode whose measured gain, over 600 measured seconds with 3 stations or
more each (`WATCH_S`, `WATCH_MIN_N`), averages −0.5 dB or worse
(`WATCH_BAD_DB`) runs on the better antenna alone for 30 minutes
(`WATCH_HOLD_S`; the better one by `meas_ab`), then phased again. Not
while a manager tries a mode from the waterfall, not while B is missing; a
manager's change clears it. status.json `phase.watchdog` {ant, until,
gain_db}; Status says "Φ → IN2 alone" with the reason; the history marks
the minutes (flag 4, `held`).

### The verdict

`<state>/phase-<band>.bin` is version 2: 14 summary series a row (the
measured ones added: `meas_db`, `meas_a_db`, `meas_b_db`, `meas_lost`,
`meas_n`, `ref_b`); a version-1 file is carried over (`carry_v1`), the new
series empty. `GET /api/phase_hist?verdict=1&hours=168` gives each phased
band's means over the window (the minutes in modes A or B and with B
missing left out) and the minutes the watchdog held it. Statistics →
Phasing leads with that table: measured hours, the gain over the better
antenna, over IN1, over IN2, and one sentence — it pays / nothing either
way / it costs — against what a phased band costs (a second receiver of
the board, about twice the band's CPU). Where it does not pay, a manager's
button sets that band's antenna column in Settings → Bands & modes to the
better antenna, unsaved.

### The waterfall

- **Φ is one number**: the measured gain over the better antenna ("Φ
  +1.3 dB": green from +0.5, red from −0.5, grey between; smoothed over the
  status polls, 3 stations at least), "Φ → B" while the watchdog holds,
  "try" while a manager's change from the panel is on, ✎N for N channels
  with a hand-set weight.
- **The monitor Σ | A | B** beside it: what THIS viewer sees and hears —
  the combination as it is decoded, or one antenna alone. `src=s|a|b` on
  `/ws/waterfall`; `waterfall.c` keeps a picture per source and band
  (`skim_hd_waterfall_push3`, computed only while someone asks for it) and
  answers `{"type":"src","band":N,"src":"a"}` where the new rows begin.
  Never the decoding, never another viewer. Holding the A or B key is a
  quick listen; a coloured edge and a badge mark one antenna's rows. This
  is how antennas are compared by ear — "Φ is a sign, not a switch" (Dan,
  2026-12-04) holds.
- **The panel** floats over the waterfall in three layers: for everyone the
  tuned station on A, on B and combined (three bars, dB in 500 Hz: measured
  on its keying, else the combiner's estimate, said which); for a manager a
  try of Auto / MRC / MVDR on this band (it changes the decoding while the
  band is watched, then goes back — labelled TRY — with the link to the
  setting); folded, the expert's Fixed weight, the memories and the phasor
  ("Find the null" = the weight that takes the most out of the band's
  noise now, offered from coherence 0.3; a click in the phasor needs "edit
  by a click" ticked).
- **The Φ line** defaults to the gain: thick where it is measured, thin
  where it is the estimate; the interference line is not offered while no
  null can exist (MRC, or Auto with none steered).

### The standing bench: counted in calls

`tools/phase-calls-bench.sh BUILDDIR PAIRDIR [OUTDIR]` replays every
recorded pair of a directory as antenna A alone, antenna B alone and
phased in each mode through the whole CW pipeline, and the band's own IQ
of each through the FT8 decoder (`SKIM_REPLAY_PHASE`, `SKIM_REPLAY_BAND_OUT`;
`ENGINES`, `MODES`, `JOBS`). It counts what a spotter is for: the calls in
the station table and on the feed, the FT8 senders and messages, and what
each phased mode lost or won against A ∪ B. No SNR meter answers "should
this band be phased"; this does. A change to the combiner is run through
it before it is kept. `DIGI="window merged"` (the default) adds the two
other ways of `[phase] digital` (below) to the FT8 tables, each run on the
pair as the product runs it (`ionospotter-ft8-replay A.cf32 --b B.cf32
--phase auto --digital window|merged`).

Eight pairs of 3 minutes (rp-f08908, 2026-11-26; 160, 80, 40 and 30 m; CW
v4), 2026-12-05:

| | A alone | B alone | Auto | MVDR | MRC |
|---|---|---|---|---|---|
| CW calls in the table | 36 | 32 | 36 | 37 | 35 |
| CW calls on the feed | 13 | 12 | 15 | 16 | 15 |
| FT8 senders | 356 | 341 | 364 | 362 | 359 |
| FT8 messages | 1254 | 1224 | 1276 | 1275 | 1264 |

FT8 messages by band (A / B / Auto / MVDR / MRC): 160 m 294 / 292 / 291 /
287 / 295; 80 m 654 / 665 / 642 / 621 / 652; 40 m 271 / 218 / 302 / 326 /
276; 30 m 27 / 40 / 31 / 31 / 31. Read: the whole gain is 40 m's
interfered window (MVDR's case, and Auto follows most of it); on 160 and
80 m nothing is gained over one antenna and MVDR costs; on 30 m B alone
beats every combination — the group's own reference did not switch there
in 3 minutes (too few stations steered). The sample is small (24 minutes
of one evening): it ranks the modes, it does not prove a dB.

### FT8, FT4 and JS8 on both antennas: `[phase] digital` (2026-12-05)

The digital modes' combination is the reference antenna (and its
canceller where the group's noise is one source), and the reference is
learnt from the CW stations the decoders hold. An FT8 window holds none,
and it can prefer the other antenna: on 30 m B alone decoded 40 messages
and every combination 31. `[phase] digital` (Settings → Bands & modes,
"FT8, FT4 and JS8 on both antennas"; a restart) is what the digital modes
do about it on a phased band:

- **`combined`** (the default): the combination alone, as before.
- **`window`** (FT8 and FT4; JS8 stays on the combination): each dial
  takes antenna A's and antenna B's IQ through a
  front end of its own beside the combination's
  (`skim_hd_ft8_push_div`), and every cycle the window's stations are
  measured on B against A without a decoder (`src/headless/win_snr.c`):
  bins of 23 Hz over the seconds the stations send, each bin's mean power
  over its own floor — the 20th-percentile bin within ±375 Hz, the floor
  between the stations, as WSJT-X's decoder takes its baseline — and the
  median, over the bins a station holds on either antenna, of
  SNR_B / SNR_A. The pipeline averages the cycles (a quarter of each new
  one) and after three of them, past ±2 dB, gives the window's channels
  that antenna as the digital modes' reference
  (`skim_pipeline_phase_ref_hint` → `skim_combiner_set_digi_ref`; only
  `skim_combiner_digi_coef` takes it, the CW decoders and the waterfall do
  not; inside ±2 dB what it had, first the group's; a window not measured
  for 5 min is forgotten). Cost: two more front ends a dial, about 1.5 %
  of a CPU core each at 96 kHz.
- **`merged`**: … and both antennas are decoded beside the combination
  (three decoder runs a cycle), a message kept once — the same dial,
  cycle and text — with who decoded it (`/api/ft8` `"src":"sab"`) and its
  best SNR, spotted once; an a-priori decode of one stream is made good by
  a clean one of another. What each stream gave is counted over the cycles
  all three decoded (status.json `ft8.rx[].div`: all, sum, a, b, only_*;
  Statistics → Phasing shows it), so the gain is read off the running
  station, not assumed. JS8 is merged the same way (below).

Measured against the decoder's own SNR of the messages both antennas
decoded (the medians of the cycles): 30 m FT8 +6.8 dB (the decoder +6.5),
40 m FT8 −3.2 (−2.0), 40 m FT4 −2.5 (−2.0), 80 m FT8 +0.9 (+1.0), 80 m FT4
+2.1 (+3.2), 160 m FT8 +1.8 (+1.0): the same sign everywhere, within
1.2 dB; one cycle alone scatters (30 m: 2 to 14 dB with 5 to 11 stations).
Two floors that do not work: the slot's silent gap (the last second of an
FT8 cycle) reads the thermal noise — right on a sparse window (30 m +5.6),
wrong on a full one, where what limits a station is the others (40 m +1.8
where A decodes more, single slots from −14 to +19); and one floor for the
whole window, whose empty top (few stations send above 3 kHz) is the
thermal noise again (40 m −0.2).

FT8 + FT4 messages of the five bands' pairs (3 minutes each; mode Auto,
`ionospotter-ft8-replay --b`):

| | combined | window | merged | A alone | B alone |
|---|---|---|---|---|---|
| 160 m | 288 | 288 | 317 | 294 | 292 |
| 80 m | 649 | 651 | 726 | 654 | 665 |
| 40 m | 308 | 307 | 323 | 271 | 218 |
| 30 m | 31 | 39 | 41 | 27 | 40 |
| 20 m | 9 | 9 | 11 | 8 | 9 |
| all | 1285 | 1294 | 1418 | 1254 | 1224 |

Read: merging gives 10 % more messages than the combination alone (+133),
on every band — on 160 and 80 m from the other antenna's own catch (only
B decoded 16 and 46), on 40 m the canceller's (only the combination 40);
the window's own antenna is 30 m's whole case (31 → 39, B alone 40) and
changes nothing elsewhere. The windows decided B on 30 m FT8 (+6.5 dB),
20 m FT8 (+2.8) and 80 m FT4, A on 40 m (−4.6, −4.1), and stayed with
their group's on 160 m and 80 m FT8 (+1.8, +1.1). Merging costs the FT8
decoders' CPU three times: 76 → 203 s of `ionospotter-ft8d` for the five
bands' 180 s (0.42 → 1.13 of a core; 80 m, the fullest window, 17 → 49 %).

**JS8, merged** (Dan, 2026-12-05: "finish merged decoding for JS8";
`src/headless/js8.c`). A JS8 dial of a band on both antennas takes antenna
A's and antenna B's IQ beside the band's own (`skim_hd_js8_push_div`),
each through a front end and a kept-running `ionospotter-js8d` of its own
— the decoder's soft combining over a dial's earlier periods is a stream's
own — and every period of every submode is decoded three times. A frame is
kept once: the same dial, period, submode, frame (its 12 characters and
transmission bits) and frequency (within 4 tones: a data frame names
nobody, so two stations may send the same one), with who decoded it
(`/api/js8` `"src":"sab"`), its best SNR and its best quality. The
deep-frame rule (docs/JS8.md) holds across the streams: a frame deep in
one stream and clean in another is clean — its call confirmed, to the
feed; the same deep frame on two or three streams of one period confirms
nothing, because the combination is made of the two antennas and a false
decode of one is the other's too. That still takes another period,
MASTER.SCP or js8-known.tsv. A compound call's two frames may come from
different streams. What each stream gave is counted over the periods all
three decoded (status.json `js8.rx[].div`, FT8's fields and `snr_ba_db`;
Statistics → Phasing, the JS8 table). While antenna B does not come, the
periods are decoded from what came and not counted.

What it gives on JS8 is **not measured on air**: the eight recorded pairs
hold one JS8 frame in 24 minutes — 40 m, G5NGL at −14 dB, a deep frame.
Only antenna A decoded it; the combination did not, so `combined` gives 0
frames there and `merged` 1 (`ionospotter-js8-replay A.cf32 --b B.cf32
--digital merged`, the pair the product's way). FT8's +10 % is the
nearest figure — JS8 normal is the same 8-FSK at the same rate, in a far
emptier window — and no measurement of JS8; the page's count on the
running station is one. The cost is measured: `ionospotter-js8d` 4.7 →
14.1 s of CPU for the pair's 180 s (2.6 → 7.8 % of a core a dial, all four
submodes), two more front ends a dial (about 1.4 % of a core each at
96 kHz), three kept-running helpers a dial instead of one. The js8 gate
has the mechanism on three synthetic streams: a station on all three, one
on each alone, a frame deep on two and clean on the third, the same deep
frame on all three, antenna B missing.

WSPR is not merged (one cycle a pair recorded: nothing to measure);
JTTY is a stream — nothing to merge by message. The `[datalog]` item
`phase` keeps a `digi` line a cycle (the window's measure, the reference,
and merged: the messages by who decoded them; for JS8 a line for each
period that held a frame, `"mode":"JS8"` with its `sub`) beside the
combiner's states and events.

## Settings and coexistence

- **Off by default.** A band without `ip=ab` is byte for byte as before:
  no second channelizer, no meters, no history file, nothing extra on the
  waterfall socket (the golden gate).
- `[bands] 20m=14045500 cw ip=ab`: one receiver
  on IP A (IN1) and one on IP B (IN2) at one centre; `in=` not allowed on
  that line.
- `[bands] 20m=14045500 cw in=12` (2026-11-26; `ip=b in=12` on IP B): two
  receivers of ONE IP at the centre, IN1 and IN2. One stream, so the two
  are aligned by themselves (the same packets, the same FIFO reset), and
  the other IP stays free — SkimSrv keeps IP B. It costs two of that IP's
  eight receivers; `[rp] mode=extended` (an input per IP) refuses it. The
  pairer, the pipeline and everything after are the same. Settings →
  Bands & modes: antenna "both — combined Φ" with IP "A · 2 receivers" (or B). `[phase]`: mode, digital, layer2, tc_s, gate_db, history, wf_line.
  `[phase.<band>]`: the Fixed weight and its memories (the panel writes
  them).
- Refused by the config check (exit 2; greyed out in the form with the
  reason): no skimmer agent on the board, different rates on the two IPs,
  no free receiver on either IP (a phased band takes one on each: 8 at
  most), `ip=ab` with `@worker` (v1 phases locally only).
- Settings → Bands & modes: one antenna column — IN1, IN2, or "both —
  combined Φ"; for a band on both, the IP column offers "A + B · 1 on each"
  (`ip=ab`; refused while the two IPs run two rates) beside "A · 2
  receivers" / "B · 2 receivers" (`in=12`). On IonoSpotter's own bitstream
  there is no IP column (two slots, `in=12`). A band's `phase=` is kept
  through the form.
- The waterfall's phasing panel (a click on Φ; its layout: "The waterfall"
  above): a try of Auto / MRC / MVDR (A and B alone only in Settings since
  2026-12-04), the Fixed weight as Linrad has it (gain dB and phase °, fine
  and coarse steps, the mouse wheel; "Find the null" takes the weight that
  takes the most out of the band's noise now as the fixed one — adapt, then
  fix), three memories, Save: `[phase.<band>]` (fixed_gain_db,
  fixed_phase_deg, m1..m3) into the config with a backup, no restart —
  never the mode. In Fixed the line shows what the hand-set weight does; in
  A and B what phasing would give.
- Adding or removing `ip=ab` is a settings change (a restart). The mode and
  the Fixed weight change live from the panel (POST `/api/phase`,
  managers), saved to the config only on Save; the meters keep running in
  mode A, so the line and the history show what phasing would give.
- **The mode's preset and the waterfall's change** (2026-12-04, Dan):
  `[phase] mode` (auto | mvdr | mrc | fixed | a | b; **Auto** since
  2026-12-05, MRC from 2026-12-04 until then) is set in Settings → Bands &
  modes, under the bands' table (shown while a band is on both antennas),
  for every phased band; a band's own `phase=` is read and dropped since
  2026-12-05. A change from the
  waterfall (Φ, the panel without Save) is one band's and lasts while
  someone watches that band there: 15 s after its last viewer left
  (`PHASE_REVERT_S`, the main loop's tick) the band is back to its preset.
  status.json `phase.mode` (now), `preset`, `live` (changed, not saved);
  the Status bands table says it quietly in its status column (ΦMRC, a star
  while live).
- **The waterfall's line, fitted** (2026-12-04, Dan): its scale is no longer
  a fixed +40 … −10 dB (a few dB hugged the 0 line and every line looked
  like the spectrum) but the visible channels' 2nd … 98th percentile, 0
  always in, at least 4 dB tall, an area filled from 0; the label names the
  top and bottom dB.
- **The phasor and a channel's own weight** (2026-12-04, Dan: "vizualizace
  na způsob osciloskopu nebo vektoru … ladit i klepnutím do obrazce"): the
  panel draws the tuned channel (`GET /api/phase?band=&hz=` → `chan`: the
  station's power on A and on B — λ|v_A|², λ|v_B|² —, each antenna's noise,
  B's phase against A, the coefficients applied, `gain_db` = the SINR the
  APPLIED weight gives over the better antenna, `gain_est_db` the adaptive
  one's, `manual`). A along +x, B turned by its phase, B' = (cb/ca)·B, Σ =
  A + B'. A click puts Σ's tip there: `POST /api/phase chan=set hz= gain_db=
  phase_deg=` gives that channel alone y = a + g·e^{jφ}·b, g·e^{jφ} = (P −
  A)/B (`skim_combiner_set_manual`; scaled to A's noise as every weight;
  over MVDR, MRC and Fixed, not in A or B), in the decoders and in the
  band-level coefficients (the waterfall, its sound). The pipeline keeps
  them by frequency (`skim_pipeline_phase_manual`, at most 16, re-applied
  at every update, so a reset or a retune keeps them); `chan=clear` /
  `clear_all` free them. Never saved: they go with the band's other
  waterfall changes 15 s after nobody watches it. The arrows are the
  signal's amplitude only; Σ dB counts the noise too.
- **MRC in the band's own IQ** (2026-12-04, Dan): with MRC the default, the
  band-level coefficients (`band_weight`: the waterfall, its sound,
  FT8/JS8/WSPR) were A alone — MRC has no null to steer without a station.
  Now a channel with a station takes its MRC weight scaled to A's noise
  (the floor stays A's, the station stands higher by MRC's gain); one
  without stays A.
- **The band never fails because of B**: IP B taken by another client, its
  stream lost, or the alignment lost (a new epoch) → the band decodes A,
  the weights reset, and phasing resumes when B is back and aligned. The
  status says which ("Φ → A (IP B busy)"). An empty IN2 needs no rule:
  MVDR degrades to A by itself.
- Thermal guard / v4_guard: a new first step — a phased band drops to A
  (stops its second channelizer) before any band is paused.
- Downstream: decoders, feed and statistics count the band once (spots
  from Y). Until the band-level W(f) (P4), FT8/JS8/WSPR and the waterfall
  take A; `[record]` writes the pair.

## What changes where

### The board (agent, `rp/agent/ionospotter-rp.c`)

1. **Paired streams.** When one marked (SKRP) client asks for the same
   frequencies on both instances (A on IN1, B on IN2), the agent resets
   both FIFO sets in one register sequence (as `rp-spike pair` did, lag 0)
   and starts both EP6 threads at once.
2. **A sample index in the stream**, for marked clients only (built in
   agent 0.4: the wire format is in `docs/REDPITAYA.md`). Pavel's EP6
   C&C bytes are constant, and CW Skimmer reads some of them, so the
   index must not appear for anyone else. Put a 48–64-bit "samples since
   the paired reset" counter, plus an epoch number, in the C&C bytes of a
   frame. The client then aligns the two streams exactly, whatever the
   packet loss or start skew. A FIFO overflow on either side resets both
   and bumps the epoch, and the client restarts the alignment and the
   weights' averages.
3. **Rates**: both streams of a phased band at one rate (any of
   48–384 kHz). The ARM budget from F0 applies to each IP: with agent 0.3,
   8 × 192 kHz on each. That allows 8 phased bands at 96–192 kHz, using
   all 16 DDCs.
4. **The FPGA of our own (`docs/FPGA.md`)**: NCO phase reset and a
   hardware sample counter make the index exact by construction, and
   per-input ADC peak/overload registers tell whether one antenna is
   overdriven ("Calibration" above). Phasing works without it on stock;
   the FPGA is planned for capacity and brings these with it.

### The skimmer

1. **Config**: a band taken from both inputs, e.g. `20m=14045500 cw
   ip=ab` (IP A on IN1 and IP B on IN2 at one centre). `SkimHdBand`
   already has room for this (`stream[2]` was planned). `[phase]` holds the
   defaults: mode = mvdr | mrc | fixed | a | b, T, the gate in dB; and per
   band overrides with the Fixed weight and its memories.
2. **Source** (`source_hpsdr_p1.c`): start A and B as a pair, align by
   the sample index, and hand the band two IQ blocks with one timestamp
   (a new callback `iq2_cb`; a band from one input keeps `iq_cb`). Loss is
   zero-filled on both, aligned.
3. **Engine**: a `SkimCombiner` between two channelizers and the band's
   decoders (`src/engine/combiner.c`, GLib-only). `decode.h` is
   unchanged. The pipeline gets "two channelizers + combiner" in place of
   one channelizer when the band is phased.
4. **Band level**: `src/engine/band_combine.c` (overlap-save W(f)) feeds
   `waterfall`, `digi_rx`, `wspr` and `record`.
5. **Recording**: `[record]` writes both inputs (a .cf32 pair with one
   .meta). Recorded pairs are what every later measurement and gate runs
   on.
6. **Web**: a phasing panel per band, modelled on Linrad's window: gain
   dB, phase °, slow and fast arrows, O / T / − / I, three memories, and
   Adapt / Fixed per band. The waterfall gets A / B / combined and the
   coherence trace.
7. **Statistics**: see "Measuring what it gives" below.

## An FPGA of our own: what changes, what does not

The design runs on the stock bitstream, and nothing in it waits for an
FPGA of our own. Since 2026-11-27 one is planned anyway (`docs/FPGA.md`:
every HF band from both inputs does not fit the stock 16 DDCs), and it
comes in behind the same interfaces. Required of it for phasing: the
common NCO reset and apply strobe, the hardware sample counter in the
stream, equal frequency and rate for a pair, ADC overload per input
("Calibration" above); optional: the OUT1 test tone for the bench (in
0.3 only, removed for its heat).

- **The sample index is an interface, not an implementation.** The
  skimmer aligns the two streams by (epoch, sample index) from the stream.
  Today the agent counts samples since the paired FIFO reset. A future
  bitstream would latch a hardware counter at the common reset. The client
  and the combiner do not change.
- **Adaptive weights make the NCO phase irrelevant.** On stock, the phase
  offset between the instances after a retune is unknown, and the weights
  absorb it in a second or two. An FPGA that resets both NCOs together
  would make the offset reproducible. That serves **Fixed** mode and
  memories (a manual null stays put across retunes) and saves the
  re-convergence after a retune. It is not needed for MVDR/MRC.
- **More phased bands, wider bands.** A phased band takes two DDCs, one on
  each IP. On stock, with agent 0.3, that means 8 phased bands at up to
  192–384 kHz. DMA in our own FPGA would make 16 × 384 kHz cheap for the
  ARM. Wider DDCs (768 kHz – 3 MHz) would phase a whole band in one go
  (10 m, 80 m). The skimmer side already works per band and per rate, so
  it only sees more or wider streams.
- **ADC overload per input.** It does not change the combining, but it
  tells when one antenna overdrives the ADC: an overdriven input ruins
  every null. Show it beside the coherence.
- **Combining in the FPGA (a hybrid, considered and not chosen as the
  base).** The skimmer would estimate a band-wide weight W (or a short
  FIR, for the frequency-dependent phase) and the FPGA would apply it
  before the DDC output. That sends one stream per band instead of two,
  halving the link load, the ARM load and the channelizers. But it gives
  up per-channel MVDR/MRC: one weight for the band can null one
  interferer, not lift every station. It is worth having **as an option**
  for bands that only need an interference null when the board runs out
  of DDCs or the PC out of CPU. The weights come from the same R_n
  estimate, through the agent (a register write), so it is an
  "apply here or apply there" switch, not another design.
- **What the FPGA cannot do** is the per-station part. It sees no signal,
  and that is why the base design combines in the skimmer.

## Phases, each with its gate

| | what | gate (offline) |
|---|---|---|
| P0 | **Measure first.** Record pairs on real air with `rp-spike pair` (longer, 96 kHz, two real antennas, or the antenna and its interference); `ionospotter-phase-bench` (built) computes MRC and MVDR per channel, the groups' coherence and the measured lag | numbers: the SNR gain and null depth on real air (if both are small for the station's antennas, stop here) |
| P1 | agent: paired start, sample index, epoch — **built** (agent 0.4, `docs/REDPITAYA.md`; not on the board yet) | `rp-agent`: both sim streams carry one epoch and a contiguous index, the same index is the same instant (phase 0.000°, a sample off = 3.75°); an overflow on A starts a new epoch on both, aligned again; an unmarked stream keeps Pavel's C&C; a paired start beside it resets nothing |
| P2 | config `ip=ab`, `[phase]`, `phase=`; the client's paired start and stamps (`set_rx_iq_ix_cb`: blocks with epoch + index, loss filled by the index); a pairer per band in `source_hpsdr_p1.c` (same epoch, same index → `iq2_cb`; A's unmatched front and A while B is missing, late past 0.25 s or unstamped go alone); status.json `phase` — **built**. `[record]` writes the pair (`-b.cf32`, each .meta naming the other: replay and bench find B from A's file) | `rp-two-ip`: a phased band streams paired from both IPs (one epoch, IN1 at A, IN2 at B); the agent sim's noise (a function of the sample number, on both inputs) stays coherent end to end (\|γ\|² 0.99, nulled 47 dB — a pairer off by 4096 samples reads 0.00); IP B taken → IN1 alone, said so; B back → phased again; two rates refused. `config`: ip=ab and its refusals |
| P3 | `SkimCombiner` (MVDR/MRC/fixed, gating, phase reference, noise normalisation), `SkimPhaseMeter`, and the pipeline (`SkimPipelineConfig.phased`: B's channelizer, the combiner in the drain, the Y meter as the band's shadow SNR, B missing → A, `push2`/`feed2`, a snapshot for the page, the spots' SNR_A/SNR_B/gain) — **built** | gate `phase`: MRC ≥ 2.5 dB, one interferer nulled ≥ 20 dB, two in two halves each where it is, B a copy of A, empty IN2, mode A bit for bit, Fixed, the meters against the truth; the whole pipeline spots a CW station 8 dB under a common interferer on each antenna (neither alone does), B missing decodes A, mode A shows the estimates. **Golden byte-identical** |
| P4 | band-level W(f): waterfall, digi_rx, WSPR — **built** (`band_combine.c`: WOLA, √Hann, half overlapping, N = 2048 at 96 kHz; the weights per channel from the combiner's group canceller, MVDR towards e_A with no station steering, scaled to w_A = 1 so A's signals keep their gain and the interference leaves the floor; interpolated to every bin; A itself while the weights are A alone). The waterfall's Φ shows the band's mode and opens the panel, the line over the spectrum shows gain / interference / coherence per channel (`GET /api/phase`) | gate `phase`: unit weights give A back exactly (2048 frames late), mode A changes nothing, MVDR takes a 30 dB interferer 18.6 dB off the band. Still to do: the FT8/WSPR gates on a synthetic pair |
| P5 | web panel, coherence trace, stats v9 | headless Chrome screenshots; stats migration test |
| P6 | live: one band phased against the same band single (skimmer-compare: spots, calls, SNR) — offline first on the P0 pairs (2026-11-26, CW v3, 3 min, 160/80/40 m open): calls spotted IN1 alone 27, IN2 alone 25, MRC 30, MVDR 32 (+19 % over IN1; a small sample) | Dan's verdict on air |

## P0 on the air (rp-f08908, 2026-11-26 19:22Z)

IN1 = the station's antenna, IN2 = a wideband receive antenna (Dan,
2026-11-26). Eight segments 160–10 m phased at once for 3 min (agent 0.4,
[record] pairs in `/var/tmp/skimmer-iq/phase-p0/`), ionospotter-phase-bench on
each pair; the medians of 5-s snapshots (SNR_2500, the stations' gain):

| band | over IN1 alone | over the better antenna | B carries | MVDR: the drop in the worst groups |
|---|---|---|---|---|
| 160 m | +2.9 dB | +0.9 dB (MRC) | 67 % | 6 dB |
| 80 m | +1.6 dB | +0.6 dB (MRC) | 34 % | 5 dB |
| 40 m | +1.5 dB | +1.1 dB (MVDR) | 5 % | 12 dB |
| 30 m | +0.7 dB | +0.4 dB | 88 % | — |
| 20 m | +1.6 dB | +0.7 dB | 72 % | — |
| 17 m | +0.4 dB | −0.1 dB | 79 % | 3 dB |
| 15 m | −0.1 dB | −0.1 dB | 48 % | — |
| 10 m | +1.3 dB | +1.3 dB | 100 % | — |

What the air taught, and what changed for it:
- **The noise is diffuse.** Most groups' coherence is 0.01–0.2: noise from
  every direction, whose group correlation fits no channel. "Cancelling"
  it added B's noise (80 m: the floor 0.6 dB up, the stations 2 dB down
  against MRC). Now a group below |γ|² 0.3 (D_max 1.5 dB) — on its average
  or on the last tick — takes the antennas' noise as independent: MVDR
  becomes MRC there, the canceller A.
- **Interference comes and goes.** On 80 m a common interferer came up
  every ~40 s (coherence 0.01 ↔ 0.5): nulled while there (1.7–3.3 dB),
  but for a second after it went the weight still nulled nothing and
  added B's noise. Hence the last tick's coherence too. Still, on such a
  band MRC is the better default (`phase=mrc`); MVDR earns its keep where
  the interference sits steady (40 m: up to 12 dB in the worst groups).
- **A rising broadband noise is no station.** When it came up, its
  samples crossed the gate of the averaged floor in every channel and
  700+ channels "steered" on it. A channel's gated samples now teach R_s
  only while the channel stands 2× over its group's quiet channels in the
  same tick.
- **A noise channel reads 3–4 dB SNR_2500** (a held peak): the meter
  counts a station from 6 dB.
- **The lag between A and B** cannot be measured on the air by
  correlation: the strongest signals dominate it, and the cross-spectrum's
  phase follows each station's direction. The agent (0.5) now releases
  both FIFO resets together, as rp-spike pair did when F0 measured lag 0
  on a common signal.
- **What it gives on this pair**: +1.5 dB over IN1 alone on most bands,
  +3 dB on 160 m, and the wideband antenna is the better one for most
  stations on 160, 30, 20, 17 and 10 m. Modest — two antennas this
  different give diversity more than nulls.

## Open questions for P0

- IN2 carries a wideband receive antenna since 2026-11-26 (P0 above).
- Does the phase offset between the two instances change at a retune? F0
  could not tell. With adaptive weights it does not matter, but Fixed mode
  would need re-tuning after each retune. The FPGA of our own resets both
  NCOs together (from 0.4 a pair switched on together starts at phase 0
  on one clock); measuring it on the bench needs the OUT1 tone, which
  left with 0.4 (above).
- The channelizer's real CPU cost per band, measured on this machine:
  that decides how many bands can be phased at once.
