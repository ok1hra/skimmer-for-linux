# The evidence extractor (CW v4, DeepRTTY)

`src/engine/callev.c` decides a CW v4 band's spots from v4's words — each with when it was keyed, its own
frequency and level and the network's log-posterior rows under it — instead of from the text the decoder
prints. `[decode] extractor = fast | balanced | strict` (default `balanced`). `current`, the text extractor
(`callsign.c`) of before, left the choices on 2026-12-04 (Dan; "Off a contest" below: it spots callers and busts):
a config that still names it gets `balanced`, `SKIM_EXTRACT=current` keeps it for the benches. v2, v3 and DeepCW
v1 always use the text extractor.

## Why

CQWW 2026 (46.4 h, the live skimmer L on v4 against CW Skimmer Server W, `skimmer-compare`): L found more real
stations than W (recall 91.8 % vs 68.4 %) and busted fewer (1.3 % vs 3.0 %), but **34.9 % of its spot episodes
were "held"** — a pileup's caller spotted as if he called CQ on the runner's frequency — against W's 2.3 %.

Text rules did not get there: dropping a call followed by a name or a report (TRAILNAMED) 30.9 %, a frequency
owner rule 28.9 %, both 24.1 % at the cost of a real station for every 3.6 callers removed. The text has lost what
tells a runner from a caller:

- **time** — the gaps between words and turns; a trailing CQ "blessed" a call 30 s old;
- **voice** — a caller is a few Hz to 40 Hz off the runner and/or 5–25 dB apart; v4's words carry that (their
  own offset to < 1 Hz, their level), the 6-s window's SNR and offset do not; a glued word ("TESTF4LXP") holds
  two voices, its characters' own level and offset split it;
- **certainty** — the network's posteriors; one character between two calls is a coin toss the text hides.

## How it decides

1. **Tracks and voices.** A band's words gather into tracks (±60 Hz). In a track a word joins the voice nearest
   in offset (2.5 Hz scale) and level (8 dB scale), or starts one; a word whose characters change voice (8 Hz,
   or 15 dB over ≥ 3 characters) is cut there. A voice's run of words is a turn; a turn ends on another voice or
   1.5 s of silence.
2. **The call.** Every call-like token joins its voice's group (a call within two edits, 10 min). Each reading is
   scored by free-ends CTC (`skim_dcw4_kws_score`: the call anywhere in the rows, a filler around it — so K5GN
   scores inside TESTK5GN) against its own reading, the call reader's FIX, MASTER.SCP within two edits and the
   group's other candidates; the scores sum over the readings. A call outside MASTER.SCP needs its group's
   posterior ≥ 0.95; a MASTER.SCP call read once on the track needs the group to read it so with a calibrated
   P ≥ 0.85 / 0.90 / 0.95 (the preset) — the logistic over MASTER.SCP, ln(reads) and the margin, fitted on the
   dev band-hours against RBN (1 read of an SCP call 82 % right, 2 reads 94 %, 4+ 99.6 %).
3. **The role.** Owner evidence: the call in a turn with CQ/TEST/QRZ (only the turn's first call — a zero-beat
   caller glued on gets none), after TU, or a compatible voice's bare calls next to its marker turn. Caller
   evidence: "<call> 5NN", "R/RR <call>", a bare call answering another voice. A call spots when its owner
   evidence (10 min) is at least twice its caller evidence and, where the track is a pileup (a caller addressed
   in the last 3 min) or another MASTER.SCP call runs it (read ≥ 2–3 times and 2–3× as often lately), when the
   owner evidence came in two cycles ≥ 8 s apart. A look-alike read more on the track wins; the call's voice must
   be the track's runner; the same call again after 10 min.
4. **Corrections.** A group that read call A, spotted, and now reads B better sends a new spot B (the same
   frequency); A is not spotted there again.

The words go in as v4 hands them over (a pipeline block at a time, ordered by when they were keyed); a turn no
word can join any more (≥ 12 s + the turn gap after its end) is closed by the clock too, so a quiet band does
not wait for the next word.

## Measured

Every number: compare's per-episode analysis (`skimmer-compare/skimcmp`), RBN as the referee, L = the variant,
W = CW Skimmer Server live at the same time. held = held episodes as a share of L's spot episodes; recall = of
the real stations (RBN-confirmed or both skimmers); bust = mangled calls.

**The whole contest** (`ionospotter-callev-replay` over the word dumps of every CQWW band-hour with IQ: 254
pieces, 159.6 band-hours, 15–160 m):

| extractor | recall L / W | held L / W | bust L / W | first L / first W |
|---|---|---|---|---|
| current (text) | 91.6 / 62.8 | 28.1 / 0.8 | 0.9 / 3.0 | 7085 / 5533 |
| fast | 87.1 / 80.6 | 1.6 / 1.1 | 0.2 / 3.0 | 6880 / 3902 |
| **balanced** | **86.8 / 81.1** | **1.2 / 1.1** | **0.2 / 3.0** | **6388 / 4301** |
| strict | 86.7 / 81.1 | 1.2 / 1.1 | 0.2 / 3.0 | 6106 / 4524 |

Since 2026-12-04 (the off-contest fix and a quiet band's rules, below; the same pieces):

| extractor | recall L / W | held L / W | bust L / W | first L / first W |
|---|---|---|---|---|
| fast | 87.7 / 79.8 | 2.3 / 1.1 | 0.3 / 3.0 | 6730 / 4315 |
| **balanced** | **87.5 / 80.4** | **1.7 / 1.1** | **0.3 / 3.0** | **6291 / 4790** |
| strict | 87.4 / 80.5 | 1.7 / 1.1 | 0.3 / 3.0 | 6032 / 5069 |

Without the 18 band-hours it was tuned and chosen on: balanced 87.1 / 81.1, held 1.2 / 1.1 — no overfit. By
band (balanced, recall L / W): 15 m 84.6 / 73.3, 20 m 84.6 / 77.6, 40 m 86.2 / 76.7, 80 m 89.5 / **92.1**,
160 m 92.3 / 91.6 — W still reads more of 80 m. (W's recall moves with the variant: the real stations are
those RBN confirms or both skimmers found.)

**How it got there** (dev / 6 Saturday band-hours, the first variants dev only; the last ones dev / holdout /
holdout 2, 6 band-hours each, never tuned on):

| variant | held | recall | bust | |
|---|---|---|---|---|
| text extractor on the same replay | 34.9 | 88.4 | 1.5 | |
| voices + turns + owner/caller, text calls | 17.0 | 89.6 | 43 | garbage inflated the denominator |
| + CTC call groups deciding (l2) | 10–12.5 | 77–81 | 0.3–3.7 | groups absorb junk: real SCP calls lost |
| CTC groups as a filter, SCP calls pass (p13) | 29.2 | 87.3 | 2.5 | |
| + fold (a voice's group reads another SCP call) | 26.0 | 86.8 | 0.9 | |
| + near (a look-alike read ≥ 2× as often) | 15.6 | 85.7 | 0.5 | |
| + pileup persistence 8 s, 180 s (p25) | 7.1 / 7.9 / 7.3 | 84.7 / 86.9 / 85.4 | 0.6 / 0.1 / 0.6 | |
| + R/RR, the marker turn's first call, dominance 3/3× (q8) | 5.0 / 5.8 / 5.3 | 84.6 / 86.8 / 85.4 | 0.5 / 0.1 / 0.6 | |
| + an SCP call read once needs P ≥ 0.9, dominance 2/2× (q12) | 2.0 / 1.9 / 2.5 | 83.9 / 86.4 / 84.3 | 0.5 / 0.1 / 0.5 | old referee |

The last row in compare's old referee; the referee fix below brings q12 to 0.9 / 1.2 / 1.0 (W 1.1 / 1.1 /
0.6). Taking the words in the order they reach the extractor, as live (the prototype took them by keying time):
recall −0.8, held unchanged, earlier than W more often.

## Off a contest (2026-12-04)

Live 0.10.0 (balanced) against CW Skimmer Server, 80/40/20/160 m, Russia left out of both sides (the live
`[filter] bad=Russia`): of W's CQ stations it caught 72 % over 12-02/03 where the text extractor had caught
84–86 % (11-24/25, 11-30); an A/B on 12-03, the same hours of the day: current 84 %, balanced 55 %. CQWW never
showed it. A 2.5-h recording of 80 and 40 m that evening (`[record]`, 18:23Z) replayed through v4 and both
extractors, RBN the referee:

| 80 + 40 m, 2.5 h | recall L / W | held L / W | bust L / W |
|---|---|---|---|
| live (current) | 85.9 / 68.6 | 8.5 / 0.0 | 8.2 / 1.6 |
| current, replayed | 86.8 / 67.9 | 9.2 / 0.0 | 7.1 / 1.5 |
| balanced before | 59.4 / 83.2 | 3.1 / 0.0 | 0.0 / 1.5 |
| **balanced since 2026-12-04** | **70.7 / 78.7** | **4.7 / 0.0** | **0.0 / 1.5** |
| … and a non-SCP call at P ≥ 0.70 (`tau`) | 77.6 / 75.9 | 3.4 / 0.0 | 3.5 / 1.5 |
| **+ a quiet band's rules (`qso`, below)** | **79.9 / 74.1** | **5.1 / 0.0** | **1.3 / 1.5** |

Why the calls were lost (`SKIM_CALLEV_WHY=1`: each call not spotted and the rule, each turn's tokens): a
station calling CQ was never its frequency's owner. v4 glues a quick "CQ CQ CQ DE" into one word —
"CQCQCQDE", "CQDEEA1EYL" — which was no marker; a weak station's QSB (offset 3–5 Hz, level 10–15 dB from word
to word) split it into two voices, and a voice change ends a turn; its own 2-s pauses ended turns too. The CQ
and the call fell into different turns. The fix (CW presets; RTTY unchanged): a glued CQ run is a marker and
one or "DE" glued before a call is taken off it (`cq_glue`), voices 5 Hz / 15 dB apart (`vf`, `vl`, were
2.5 / 8), a turn spans 3 s (`turn_gap`, was 1.5). CQWW, the whole contest (as above): recall 86.9 → 87.5 (W
81.0 → 80.4), held 1.2 → 1.7, bust 0.2 → 0.3, the median spot 2 s → 1 s before W's.

What was still lost after that (45 stations, `SKIM_CALLEV_WHY`): 21 read but under `tau` — calls MASTER.SCP
does not know (it is made of contest logs; a ragchewer is seldom in it); 18 never the frequency's owner —
stations in a QSO ("DE ON7DQ GE DR MATS UR", "SQ6JAN SQ6JAN SQ6 AN K" after "CQ CQ CQ DE"); 6 never read by v4.
A non-SCP call simply at P ≥ 0.70 caught 6 points and busted 3.5 % (CQWW: bust 0.3 → 0.7, held 1.7 → 2.2).

### A quiet band (2026-12-04, Dan)

"The lower proof tied to the band's spots of the last five minutes; who calls whom in a QSO; a delay is
better than a call thrown away." The band's activity is the extractor's own spots in the last `q_win` (300 s):
the recording's two bands had 2–5 (at most 13), CQWW 70 (10 % under 26). At `q_lo` (10) or fewer the band is
quiet, at `q_hi` (25) or more it is a contest's and every rule is as it was; in between the proof slides; the
first 300 s after a start count as busy (no count yet). On a quiet band (CW presets, `qso` bits; RTTY off):

- `QSO_CQX`: a word starting with CQ is a marker — "CQSKCC", "CQDX", "CQCQPOTA" (v4 glues them).
- `QSO_ONLY`: a turn of calls and the words that say nothing about who sends (K, KN, BK, AR, SK, PSE, DE, a
  fragment of ≤ 3 characters — "SQ6 AN") counts as calls only, so it links to its voice's CQ before it.
- `QSO_DE`, `QSO_PDE`: "<whom> DE <who>" (or "<whom> DE" closing the turn before) — who sends, whom it works.
  Who runs this frequency of late: its own. Whom runs it: who called it — a caller, as "<call> 5NN". Neither
  has: the one heard on the frequency 30 s earlier holds it ("ON5UK DE OZ7AEI" after ON5UK's CQs). No whom
  named ("DE YO8DOH", "… ON5UK ON5UK" | "DE OZ7AEI K": the turn before names it) and another call ran the
  track in the last 90 s: not its own. Undecided: the rules of before. Whom is "named by its partner".
- `QSO_TAU`: a non-SCP call needs P ≥ `tau` − quiet × (`tau` − `tau_q` 0.60) — and was read in `q_turns` (2)
  turns of its own or named by its partner. A clean non-SCP call has P 0.18 / 0.50 / 0.82 / 0.95 after 1 / 2 /
  3 / 4 reads (its prior −3 against "each read its own string"): three reads instead of four. A call starting
  with DE is not taken on it (rare on the air — Germany gives DE numbers to listeners; "DE03T" was "DE 03T").

The recording: recall 70.7 → 79.9 (W 74.1 on the same stations), held 4.7 → 5.1, bust 0.0 → 1.3 — one station
(H3GU for HA3GU: v4 lost the A, three turns alike) and EA3I, which RBN has and the referee does not pair. Of
the 67 calls the lower proof let out, 65 are in RBN or W's CQ spots. CQWW, the whole contest: recall 87.5,
held 1.7 (331 spots of 19949, was 330), bust 0.3, the median spot 1 s before W's — the contest bands stay
busy. The `callev` gate's fixtures were regenerated (20 m CQWW: two calls a turn earlier, 177 → 181 spots;
40 m: 70 → 89).

Still missed there (40): v4 never read the call (EC1EE, HA3GU, T5ZZ…), calls read once or twice only, and a
QSO's stations that never called CQ while we listened.

## Rejected
- A quiet band's "DE <call>" as the sender's own, whoever it worked (2026-12-04): a station answering a CQ
  says "ON5UK DE OZ7AEI" — held 3.5 → 11.4 % on the recording. Who calls whom (above) decides it.

- **Text rules** (TRAILNAMED, a frequency owner from the text): 24 % held at best, a real station lost for
  every 3.6 callers.
- **The CTC groups deciding every call** (l2): a group absorbs junk and the posterior is shared among near SCP
  calls — recall 77–81. As a filter (non-SCP calls only, fold, near) they keep recall.
- **A calibrated gate on every SCP call** (p20, P ≥ 0.9): held 5.0, recall −3.2. Only a call read once needs it.
- **Hopping** (a call read on another track ≥ 400 Hz away lately is hunting, not running; also only when it was
  addressed as a caller there): held −10 to −50 %, recall −5 to −13 points — S&P stations that run later
  lose.

- **A word closes only its own track's turn** (`turn_own`, others by the clock after `turn_lag`; 2026-12-04):
  words reach the extractor by emission time, up to 8 s late, so another track's later word closed a turn too
  early. Off a contest +9 stations of 143 on the recording, but on CQWW a quarter of the spots ≥ 9 s later
  (p90 +24 s) whatever the lag (2–12 s). Kept as a knob, off.

## The referee fix (skimmer-compare)

An episode joins one call's spots by time only. A call spotted at two places (a QSY, or a run and its own S&P
calls) had its median frequency between them: the referee looked where neither spot was, missed RBN's spots at
both, and the held rule found whoever RBN heard in between — 32 of one variant's 71 held episodes, W's held
halved the same way. Since 2026-12-01 the verdict and the held rule look at every place the episode spotted
(`arbiter.places`).

## RTTY (DeepRTTY)

`[decode] rtty_extractor = fast | balanced | strict | current` (default `balanced`) decides an `rtty:deep` band's
spots the same way (`skim_callev_new_rtty`); the classic RTTY engine always uses the text extractor. DeepRTTY's
words carry 33 classes in ITA2 code space at 66.7 frames/s (`nc`, `fps`): a call is scored by free-ends CTC over
its code sequence with the shifts (`skim_drtty_kws_score`, a lost shift 3 nats), and a call's other-shift reading
(JAQABC for JA1ABC) is one more hypothesis. Each character carries its own level and pair centre (`cl`, `co`:
the IQ under it, a DFT ±60 Hz around the pair) — without them a 12-s window's runner and caller had one level and
one offset and were one voice.

RTTY's own knobs (against CW's): a 100 Hz track; voices 20 Hz / 8 dB apart (a character's pair centre scatters
more than a CW tone's); a word cut at a 20 Hz jump (8 Hz cut callers' calls into fragments that went out as
busts: L2KF, F5I, OK2H). RTTY's turns: "TU DE <call> QRZ?" and "CQ TEST DE <call>" — the call after DE owns
the frequency (and is the turn's first call: the one before TU is the caller just worked); "DE <call>" opening a
turn, "<call> DE <call2>" and "599 52 52 DE <call2>" — a caller. A DE-turn as the owner's whatever came before
it raised held 8.9 → 12.5 % (dev) — S&P callers open with "DE <call> <call>". The calibration (`PCAL_W_RTTY`)
is CW's: the presets differ by under a point, the read-once gate decides a handful of spots.

**JARTS 2026, 40 m, 13 band-hours (21Z–09Z) against RBN** (`rtty_referee.py`: recall of RBN's RTTY stations in
7002–7089 kHz, |Δf| ≤ 1 kHz; strong = ≥ 3 RBN spotters; held = our spot where RBN has another call within
0.25 kHz ±2 min by ≥ 2 spotters and not ours within 0.5 kHz ±10 min; bust = no RBN spot ±1 h, not in
MASTER.SCP). Dev hours 0 2 4 6 8 10, holdouts 1 5 9 12 and 3 7 11; the knobs chosen on dev only.

| | recall | strong | held | busts |
|---|---|---|---|---|
| classic engine, text extractor | 31.3 % | 46.9 % | 25.9 % | 1 |
| DeepRTTY, text extractor | 35.9 % | 52.9 % | 28.6 % | 4 |
| DeepRTTY, evidence fast | 30.8 % | 48.6 % | 4.7 % | 1 |
| **DeepRTTY, evidence balanced** | 30.6 % | 48.3 % | **4.0 %** | 1 |
| DeepRTTY, evidence strict | 30.5 % | 48.2 % | 4.5 % | 1 |

Holdouts (balanced): strong 44.7 / 42.7 %, held 5.7 / 2.4 % (text extractor 47.8 / 46.2, held 30.0 / 26.7). The
one bust (E2BKC) was corrected to IZ2BKC 8 s later. What the text extractor spots and the evidence one does not
are mostly S&P callers ("DE K0JJR K0JJR", "K0JJR 599 72 72") that RBN spots from one or two of its skimmers — on
the runner's frequency: the held rule's own kind, refused on purpose. The steps on dev (balanced, strong /
held): CW's knobs on window-wide levels 53.5 / 8.9; per-character levels 49.0 / 2.2; voices 20 Hz 51.2 / 4.6;
the 20 Hz cut 53.5 / 3.8. A 60 or 150 Hz track, own_ratio 1 or 3, link_gap 5 s, vl 12 dB: within a spot.

**20 m, the same 13 hours** (14002–14089 kHz — the recording's edge: JARTS ran mostly 14079–14120, so 321
strong RBN stations, few of them each hour): strong recall classic 23.4 %, DeepRTTY text 30.2, evidence
balanced 25.9 %; held 22.5 / 27.9 / 2.4 %; busts 1 / 2 / 0 — the same picture as on 40 m (text − evidence
4.3 points of strong recall there, 4.6 here).

## Reproduce

- `SKIM_DCW4_WTAP=words.wtap ionospotter-replay …` (with `SKIM_DCW4_SYNC=1`) writes a band-hour's words and their
  map (`words.wtap.map`); the dump is byte-identical run to run and with any replay speed.
- `ionospotter-callev-replay [--preset P] [--scp FILE] DIR` = what the live pipeline decides on those words
  (`SKIM_CALLEV_TRACE=1` prints the pipeline's own decisions: identical, 163 of 163 on a full IQ replay);
  `--proto-dedup` drops a word two slots took as the prototype did.
- `SKIM_EXTRACT=current|fast|balanced|strict` overrides the config (replays, the bench).
- Gate `callev`: synthetic scenes, and with `/var/tmp/skimmer-iq/callev/<hour>/` real band-hours byte for byte
  (CQWW 20 m 2026-11-28 19Z; 40 m off a contest 2026-12-03 18:23Z, 2.5 h).
- `SKIM_CALLEV_WHY=1` (stderr): every turn (`turn <t> <Hz> v<voice> <kinds> | <tokens>`) and every call heard
  but not spotted with its rule (`why <t> <call> own|busy|dom|once|unknown|best-nodict|near|runner|glued …`;
  `unknown <reads> <P×100>`); `qtau <turns> <named×1000 + P×100>` = let out on a quiet band's lower proof.
- The off-contest recording and its scripts: `/mnt/sda/skimmer-noncontest-20261203` (IQ),
  `/var/tmp/extract/nc` on hra2 (`run.sh` replay + extractors, `score_nc.py` against RBN, `proxy.py`),
  `qv.sh NAME --knob …` (both bands, with WHY), `bad.py NAME` (its held and busts);
  `/var/tmp/extract/evalknobs.sh NAME --knob …` (or `BIN=… PRESET=… evalbin.sh NAME`) + `scorefull.py
  full/NAME` for CQWW.
- RTTY: `SKIM_DRTTY_WTAP=words.wtap` (replays: `SKIM_DRTTY_SYNC=1` is set) dumps DeepRTTY's words;
  `ionospotter-callev-replay --rtty` (or any dump of `"nc":33` words) runs the extractor on them, `--knob
  NAME=V` sets any of its knobs (`pcal0`…`pcal5` the calibration). The JARTS dumps, RBN's raw archive of
  2026-10-17/18 and the scripts (dumps, referee, scoring, the synthetic CER sweep) are in
  `/var/tmp/skimmer-iq/f8c` (`tools/`) and `/var/tmp/skimmer-iq/rbn` on hra2.
- The prototype (Python: `ev.py`, `l2.py`, `words.py`), the bench, the calibration and the full-contest scripts
  lived in `/var/tmp/extract` on hra2 (2026-11-30 … 12-01); the C port matched the prototype on 13 863 of 13 863
  spots of the 18 bench band-hours.
