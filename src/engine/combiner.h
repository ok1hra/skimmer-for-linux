/* combiner.h — two antennas' channels into one, per channel (docs/PHASING.md).
 *
 * The band's IQ from antenna A (IN1) and antenna B (IN2) goes through two
 * identical channelizers; in every channel k the combiner forms
 *   y(n) = c_a(k)·a(n) + c_b(k)·b(n)
 * with weights estimated from the data, so a constant offset between the
 * inputs (cables, the NCOs' phase, the antennas' own delays) needs no
 * calibration — it is part of what the estimates hold.
 *
 * Estimates (2×2 covariances, R = E[x xᴴ], x = [a, b]ᵀ):
 *   R_n  the noise and interference around a channel: per group of
 *        `group` channels (32 = 4 kHz at 125 Hz), the quietest
 *        `quiet_frac` of them averaged each update, exponentially
 *        averaged over tc_s, interpolated between the groups' centres;
 *   R_s  the channel's own covariance while it carries a signal (the
 *        samples that stand gate_db over the noise on either antenna —
 *        each against its OWN noise, |a|²/R_n,aa and |b|²/R_n,bb — or on
 *        both together), held through key-up, dropped after hold_s
 *        without one.
 * Weights, w ∝ R_n⁻¹·v (max SINR; diagonal loading 0.1 % of the trace):
 *   v = the principal eigenvector of R_s − R_n where the channel carries a
 *   station (layer 1 of PHASING.md, "steered"), else e_ref — the band's
 *   reference antenna alone (with a correlated noise: its canceller, which
 *   keeps what that antenna hears and takes out what dominates the quiet
 *   channels). MRC uses diag(R_n) instead of R_n.
 * The reference antenna (Dan, 2026-12-05): the one that hears the band's
 *   stations better — the median of the held stations' power on B against
 *   A, averaged over half a minute, with each group's noise on A against
 *   B; a group changes it only past 1 dB either way. Nothing learnt yet: A.
 *   What nobody holds yet (the weakest stations) and the band's own IQ
 *   (the waterfall, its sound, FT8/JS8/WSPR) so listen on the better
 *   antenna, not on A whatever it hears.
 * Mode AUTO: MRC, and a group's noise is taken as one source (MVDR: a
 *   null) only after its coherence held 0.4 for 2 s, until it falls under
 *   0.3 — a diffuse noise's weak, wandering correlation never is (the
 *   numbers: combiner.c COH_ON, counted in calls on recorded pairs).
 * Never below the better antenna: an adaptive weight that its own
 *   estimates put under one antenna alone gives way to that antenna, and so
 *   does one that the MEASURED powers do (below) — for a minute, then it is
 *   tried again.
 * Measured (skim_combiner_mark): the power of A, of B and of the output in
 *   the samples the channel's decoder called key-down and in those it
 *   called key-up — (mark − space) / space is each one's SNR on the very
 *   same samples, no model in it. The decoder heard the output, so a
 *   station at the edge of copy reads a little in its favour.
 * Continuity: a new weight is turned to the one in use (wᴴ_old·w real and
 *   positive — an eigenvector's phase is free), then towards its anchor —
 *   the reference antenna's component real and positive — by at most 10° an
 *   update: a station one antenna does not hear at all leaves that
 *   component's phase to the noise, and anchoring on it turned the output
 *   by a random angle every second. Scaled so that the output's
 * noise is A's noise (s = √(R_n,aa / wᴴR_n w): the decoders' thresholds and
 * the band floor stay where they were with one antenna), and moved
 * linearly over one update interval, never in a step.
 *
 * Channel order is the channelizer's (index 0 = the stream centre, 1..M/2
 * above, M/2+1..M-1 below), so cyclic index neighbours are frequency
 * neighbours; groups are taken in frequency order.
 *
 * Threading: skim_combiner_process() and skim_combiner_mark() touch their
 * own channel's state only, so the pipeline's helper threads may run them
 * for different channels at once (never two for one channel); everything
 * else — update, reset, the setters, the readers — on the engine thread,
 * with no process() or mark() running.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#ifndef SKIMMER_COMBINER_H
#define SKIMMER_COMBINER_H

#include <glib.h>

G_BEGIN_DECLS

typedef enum {
  SKIM_PHASE_MVDR = 0,     /* max SINR: nulls + enhancement (this struct's
                            * default; the product's is AUTO)               */
  SKIM_PHASE_MRC,          /* maximal-ratio combining, noise taken as
                            * independent between the antennas              */
  SKIM_PHASE_FIXED,        /* one manual weight for the whole band (Linrad)  */
  SKIM_PHASE_A,            /* antenna A alone: y = a, bit for bit            */
  SKIM_PHASE_B,            /* antenna B alone, scaled to A's noise floor     */
  SKIM_PHASE_AUTO,         /* MRC; MVDR in the groups whose noise stays one
                            * source (the product's default)                */
} SkimPhaseMode;

/* What a channel's weight is, whatever the band's mode asks for — AUTO
 * resolved to what it does there (chan_info's how; a spot's "how", the DX
 * cluster's A↔B — Dan, 2026-12-05: "namísto auto skutečně použitá metoda").
 * One antenna alone: the mode A or B, the measured guard, the better
 * antenna by the estimates, or a channel nobody holds where no null is
 * steered (its reference antenna). */
typedef enum {
  SKIM_PHASE_HOW_NONE = 0,   /* not known: an older record, antenna B's stream  */
  SKIM_PHASE_HOW_A,          /* antenna A alone                                */
  SKIM_PHASE_HOW_B,          /* antenna B alone                                */
  SKIM_PHASE_HOW_MRC,        /* both added, their noise taken as independent   */
  SKIM_PHASE_HOW_MVDR,       /* both, with the noise's correlation: a null     */
  SKIM_PHASE_HOW_FIXED,      /* a hand-set weight: the mode Fixed, the Φ panel */
} SkimPhaseHow;

/* "" | "a" | "b" | "mrc" | "mvdr" | "fixed"; anything else parses as NONE.
 * In the header: the spot log and the data log write it without the engine. */
static inline const char *skim_phase_how_name(SkimPhaseHow h) {
  static const char *const N[] = { "", "a", "b", "mrc", "mvdr", "fixed" };
  return (guint)h < G_N_ELEMENTS(N) ? N[h] : "";
}

static inline SkimPhaseHow skim_phase_how_parse(const char *s) {
  for (guint i = SKIM_PHASE_HOW_A; s && i <= SKIM_PHASE_HOW_FIXED; i++) {
    if (g_strcmp0(s, skim_phase_how_name((SkimPhaseHow)i)) == 0) { return (SkimPhaseHow)i; }
  }
  return SKIM_PHASE_HOW_NONE;
}

/* MVDR, MRC and AUTO estimate their weights; A, B and Fixed do not. */
#define SKIM_PHASE_ADAPTIVE(m) \
  ((m) == SKIM_PHASE_MVDR || (m) == SKIM_PHASE_MRC || (m) == SKIM_PHASE_AUTO)

typedef struct {
  SkimPhaseMode mode;
  double tc_s;             /* averaging time constant (1 s)                   */
  double gate_db;          /* a signal sample: this much over R_n (6 dB)      */
  double hold_s;           /* R_s forgotten after this long without one (30)  */
  guint  group;            /* channels a noise group (32)                     */
  double quiet_frac;       /* the quietest share of a group = its noise (0.3) */
  double fixed_gain_db;    /* FIXED: B's gain against A, dB                   */
  double fixed_phase_deg;  /* FIXED: B's phase against A, degrees             */
  gboolean layer2;         /* the decoders' marks steer their own channels
                            * (skim_combiner_mark; default TRUE)             */
  double tc2_s;            /* layer 2's time constant (5 s)                  */
} SkimCombinerConfig;

/* The defaults above, mode MVDR. */
void skim_combiner_config_default(SkimCombinerConfig *cfg);

/* Parse "auto" | "mvdr" | "mrc" | "fixed" | "a" | "b"; FALSE when unknown. */
gboolean skim_phase_mode_parse(const char *s, SkimPhaseMode *out);
const char *skim_phase_mode_name(SkimPhaseMode m);

typedef struct _SkimCombiner SkimCombiner;

/* nchan channels (the channelizer's count), each sampled at rate Hz. NULL
 * on a bad geometry. */
SkimCombiner *skim_combiner_new(guint nchan, double rate,
                                const SkimCombinerConfig *cfg);
void          skim_combiner_free(SkimCombiner *c);

/* Live changes (the phasing panel): the new weights take effect at the next
 * update, ramped as always. */
void skim_combiner_set_mode(SkimCombiner *c, SkimPhaseMode mode);
void skim_combiner_set_fixed(SkimCombiner *c, double gain_db, double phase_deg);
SkimPhaseMode skim_combiner_mode(const SkimCombiner *c);

/* One channel's own hand-set weight, y = a + g·e^{jφ}·b (scaled to A's
 * noise as every weight), over whatever MVDR, MRC or Fixed would apply —
 * its decoder and the band-level coefficients (the waterfall, its sound)
 * take it; modes A and B stay one antenna. on FALSE = back to the mode's.
 * Taken at the next update. skim_combiner_clear_manual: every channel. */
void skim_combiner_set_manual(SkimCombiner *c, guint chan, gboolean on, double gain_db,
                              double phase_deg);
void skim_combiner_clear_manual(SkimCombiner *c);

/* The digital modes' reference antenna of one channel, told from outside —
 * a digital window measured by itself (headless/win_snr.h: an FT8 window
 * can prefer the other antenna than the band's CW stations, and holds no
 * station the combiner could learn it from): 0 = A, 1 = B, −1 = the
 * channel's group's, as without it. Only skim_combiner_digi_coef takes it
 * (and the band-level coefficients where they are the same: MVDR), at the
 * next update; the decoders' channels do not. A reset forgets it — the
 * owner tells it again each update. skim_combiner_clear_digi_ref: every
 * channel. */
void skim_combiner_set_digi_ref(SkimCombiner *c, guint chan, int ref);
void skim_combiner_clear_digi_ref(SkimCombiner *c);

/* Hold the weights where they are ("adapt, then fix"): updates keep
 * measuring (the meters' numbers stay live) but no longer move a weight. */
void skim_combiner_hold(SkimCombiner *c, gboolean hold);

/* One block of channel chan: a and b (interleaved I/Q, n frames each, the
 * same instants) in, y out. y may be a or b (each sample is read before it
 * is written). */
void skim_combiner_process(SkimCombiner *c, guint chan, const float *a,
                           const float *b, float *y, guint n);

/* Layer 2 and the measured gain (docs/PHASING.md): after the channel's
 * decoder ran on the block, the same n samples of A, of B and of the
 * output y that process() gave (NULL: taken as the weight in use makes it)
 * and the decoder's mark probability
 * of each (decode.h mark_prob: 0..1, -1 = no keyed station held; they
 * describe the samples delay frames before, ≤ 64 — the combiner keeps that
 * much of A, B and y to pair them with). The powers of A, B and y in the
 * marks and in the spaces are the measured SNRs (chan_info meas_*), whether
 * layer 2 is on or not. Marks
 * (p ≥ 0.75) teach the station's covariance, spaces (p ≤ 0.25) what
 * disturbs it in its own channel; integrated over seconds, R_mark − R_space
 * gives its signature even where no power gate could, and R_space⁻¹·v
 * its max-SINR weight. It replaces the layer-1 weight only while it
 * promises a better SINR on the same estimates (by 0.5 dB), and lets go
 * hold_s after the decoder lost the station. */
void skim_combiner_mark(SkimCombiner *c, guint chan, const float *a, const float *b,
                        const float *y, const float *p, guint n, guint delay);

/* Re-estimate every channel's weight from what process() saw since the
 * last update. The owner calls it about once a second (stream time). */
void skim_combiner_update(SkimCombiner *c);

/* Forget every estimate (a retune, a new epoch of the paired stream): the
 * output is antenna A until the next updates have learnt again. */
void skim_combiner_reset(SkimCombiner *c);

/* What the meters and the page read about one channel. */
typedef struct {
  float    ca[2], cb[2];   /* the coefficients the ramp is heading for:
                            * y = ca·a + cb·b ({re, im})                     */
  gboolean steered;        /* the channel carries a station (R_s valid): the
                            * adaptive weight follows it                     */
  double   drop_db;        /* the floor this weight takes off antenna A's,
                            * with A's own signals kept at their gain: on the
                            * last update's noise covariance (NAN: the weight
                            * barely uses A, or nothing learnt yet)          */
  double   share_b;        /* B's part of the output noise, 0..1             */
  /* What the adaptive weight (MVDR; MRC in mode MRC) gives, whatever the
   * mode applies — in modes A, B and Fixed "what phasing would give": */
  double   drop_est_db;    /* its floor drop, as drop_db                     */
  double   gain_est_db;    /* its SINR over the better antenna's, from the
                            * estimates (λ·v·vᴴ the station, R_n the rest);
                            * NAN where no station steers                    */
  gboolean layer2;         /* the weight follows the decoder's marks         */
  double   align;          /* |vᴴ·u_n|²: the station's signature against the
                            * noise's principal direction, 0..1; near 1 = it
                            * comes as the interference does (B a copy of A,
                            * or the interferer's own direction): nothing can
                            * separate them. NAN: no station                 */
  double   sig_phase_deg;  /* the station's phase on B against A, −180..180:
                            * arg(v_B / v_A) of its signature (0 = in phase);
                            * NAN: no station                                */
  /* the phasor (the waterfall's panel): the station's power on A and on B
   * (λ·|v_A|², λ·|v_B|²) and each antenna's noise in the channel (R_n's
   * diagonal), NAN where no station steers; the SINR the weight APPLIED
   * gives over the better antenna's (dB, NAN: no station) */
  double   sig_a, sig_b, noise_a, noise_b;
  double   gain_db;
  gboolean manual;         /* a hand-set weight holds this channel          */
  double   manual_gain_db, manual_phase_deg;   /* y = a + g·e^{jφ}·b         */
  gboolean ref_b;          /* the channel's reference antenna is B           */
  gboolean corr;           /* its weight uses the noise's correlation (a
                            * null): MVDR, or AUTO where the group's noise
                            * stays one source                              */
  /* measured on the decoder's marks and spaces (skim_combiner_mark): each
   * stream's (mark − space) / space in the channel, dB — A, B, the output;
   * the output's over the better antenna's, over A's, and B's over A's.
   * meas FALSE (and NAN): no keyed station held for 3 s, or too weak to
   * tell */
  gboolean meas;
  double   meas_snr_db[3];
  double   meas_gain_db, meas_gain_a_db, meas_ab_db;
  gboolean guard;          /* measured under the better antenna: the channel
                            * is on that antenna alone for now               */
  SkimPhaseHow how;        /* what the weight the ramp is heading for is     */
} SkimCombinerChanInfo;

gboolean skim_combiner_chan_info(const SkimCombiner *c, guint chan,
                                 SkimCombinerChanInfo *out);

/* The band-level coefficients of a channel (y = ca·a + cb·b, as chan_info) —
 * what band_combine.h applies to the band's own IQ (the waterfall,
 * FT8/JS8/WSPR). MRC and AUTO: the channel's own weight (a station's
 * where one is held, else the reference antenna scaled to A's noise).
 * MVDR: the group's interference canceller with no station steering
 * (towards the reference antenna, its own signals at their gain), so they
 * vary smoothly across the band and the interference leaves the floor.
 * Mode A: A; B: B scaled to A's floor; Fixed: the manual weight; a
 * channel's own hand-set weight wins (skim_combiner_set_manual). */
gboolean skim_combiner_band_coef(const SkimCombiner *c, guint chan, float ca[2], float cb[2]);

/* The same for the digital modes' decoders (FT8/FT4, JS8, WSPR, JTTY off
 * the band's own IQ): never a station's weight — an FT8 window holds
 * several senders a channel, each from its own direction, and a weight
 * steered on the loudest takes the others down, and one that changes
 * every second marks every signal it carries (2026-12-05, eight pairs:
 * the per-station weights decoded 2–5 % FEWER messages than one antenna
 * alone on 160 and 80 m). The reference antenna, its own signals at their
 * gain (B: at the gain B scaled to A's floor has), and with a correlated
 * noise (MVDR; AUTO where the group's is one source) its canceller — on
 * 40 m that took 17 % more messages than either antenna. Modes A, B and
 * Fixed, and a hand-set channel: as skim_combiner_band_coef. */
gboolean skim_combiner_digi_coef(const SkimCombiner *c, guint chan, float ca[2], float cb[2]);

/* Noise groups: their number, a channel's group, and a group's coherence
 * |γ|² = |R_ab|² / (R_aa·R_bb) of its quiet channels (0..1; NAN before the
 * first update). Near 1 = one source both antennas hear alike: it can be
 * nulled, as deep as D_max = −10·log10(1 − |γ|²) dB. */
guint  skim_combiner_groups(const SkimCombiner *c);
guint  skim_combiner_group_of(const SkimCombiner *c, guint chan);
double skim_combiner_coherence(const SkimCombiner *c, guint group);

/* The reference antenna: a group's (TRUE = B), and what it was learnt
 * from — the band's stations' power on B against A, dB (NAN: not learnt
 * yet, every group's is A). */
gboolean skim_combiner_group_ref_b(const SkimCombiner *c, guint group);
double   skim_combiner_ref_ba_db(const SkimCombiner *c);
/* AUTO: the group's noise is taken as one source (a null is steered). */
gboolean skim_combiner_group_corr(const SkimCombiner *c, guint group);

/* A noise group as the data log keeps it ([datalog] phase): its coherence,
 * its reference antenna and whether its noise's correlation is used (MVDR;
 * AUTO where it stays one source), what the reference was decided from —
 * its own stations' power on B against A (NAN: it holds too few, the
 * band's is used: skim_combiner_ref_ba_db) and its noise on A against B,
 * dB (NAN: none learnt). FALSE: no such group. */
typedef struct {
  double   coherence;
  gboolean ref_b, corr;
  double   ba_db, noise_ab_db;
} SkimCombinerGroupInfo;
gboolean skim_combiner_group_info(const SkimCombiner *c, guint group, SkimCombinerGroupInfo *out);

/* The one weight y = a + g·e^{jφ}·b that takes the most out of the band's
 * noise as it is now, whatever the mode: the groups' cancellers
 * (−R_n,ab / R_n,bb), each weighed by its coherence; coh = how much of one
 * source the noise is (the coherence of the same average, 0..1 — under
 * about 0.3 there is nothing to null). FALSE before the first update. */
gboolean skim_combiner_null_weight(const SkimCombiner *c, double *gain_db, double *phase_deg,
                                   double *coh);

/* Updates done since creation / the last reset. */
guint64 skim_combiner_updates(const SkimCombiner *c);

G_END_DECLS

#endif /* SKIMMER_COMBINER_H */
