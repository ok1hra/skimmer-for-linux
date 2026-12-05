/* combiner.c — see combiner.h.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#include "combiner.h"

#include <complex.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Diagonal loading: keeps a near-singular R_n (one overwhelming interferer,
 * or B a copy of A) from blowing the weight up. 0.2 % of each antenna's
 * own noise (the same as 0.1 % of the trace where they are alike — but an
 * antenna whose floor lies 30 dB under the other's is not loaded with the
 * other's noise: that halved its weight): at 30 dB INR it costs ~1 dB of
 * null depth (1 % cost ~4 dB). */
#define LOADING        1e-3
#define LOAD(r) do { (r).r11 *= 1.0 + 2.0 * LOADING; (r).r22 *= 1.0 + 2.0 * LOADING; } while (0)
/* A tick's gated samples must add up to this before R_s learns from it. */
#define MIN_GATED_S    0.1
/* R_s − R_n's principal eigenvalue must reach this share of the noise per
 * antenna before its eigenvector steers (else: layer 1, e_A). */
#define MIN_SIG_REL    0.1
/* A channel's tick power over its group's quiet channels' (the same
 * tick) for its gated samples to teach R_s: a keyed station 6 dB over the
 * floor in its marks holds about 2.5 on average. */
#define STAND_OUT      2.0
/* Below this coherence of its group, a channel's weights take the noise
 * as independent between the antennas (r12 = 0: MVDR becomes MRC, the
 * canceller becomes A): a diffuse noise from every direction leaves a
 * weak group correlation whose phase fits no single channel, and
 * "cancelling" it only adds B's noise (rp-f08908, 80 m, 2026-11-26: the
 * floor 0.6 dB up, the stations 2 dB down against MRC). 0.3 = D_max
 * 1.5 dB, about what the estimates' noise eats. */
#define COH_MIN        0.3     /* (on the average and on the last tick)   */
/* The weight is "mostly the reference antenna" while that component holds
 * this share of |w|²: below it drop_db is not defined (the output is the
 * other antenna, turned). */
#define MIN_A_SHARE    0.05
/* The gate and STAND_OUT on both antennas together: this × the
 * one-antenna threshold on the sum of the two whitened powers. 1.5 is as
 * rare in noise alone as the one-antenna test (6 dB: 1.9 % of the samples
 * each), and takes a station that is 3 dB on each antenna. */
#define SUM_REL        1.5
/* AUTO: a group's noise is one source (its correlation used: MVDR, a null)
 * once its coherence held COH_ON for COH_ON_S, until it falls under
 * COH_MIN. The diffuse noise's correlation wanders past 0.3 for a second
 * (80 m, 2026-12-05: |γ|² 0.31 — MVDR 3.4 dB under the better antenna); an
 * interferer that comes and goes by the quarter minute (40 m, 7053–7077,
 * 2026-11-26) is over 0.4 while it is there. Counted in what was decoded
 * (tools/phase-calls-bench.sh, eight pairs of 3 min, FT8 messages / CW v4
 * calls): 0.5 for 10 s 1253 / 35, 0.5 for 2 s 1265 / 35, 0.4 for 2 s
 * 1276 / 36 — MRC 1264 / 35, MVDR 1275 / 37, antenna A alone 1254 / 36. */
#define COH_ON         0.4
#define COH_ON_S       2.0
/* The reference antenna: the median of the held stations' power on B
 * against A is averaged over REF_TC_S, taught by updates that hold
 * REF_MIN_N stations, used after REF_MIN_S of them; a group changes its
 * reference only past REF_HYST_DB either way. A group that holds
 * REF_MIN_N stations itself goes by its own (an FT8 window: 30 m,
 * 2026-11-26 — the band's CW stations alike on both antennas, its FT8
 * window 40 messages on B against 27 on A), until REF_IDLE_S without. */
#define REF_TC_S       30.0
#define REF_MIN_N      3
#define REF_MIN_S      10.0
#define REF_HYST_DB    1.0
#define REF_IDLE_S     600.0
/* Measured: the powers in marks and spaces averaged over MEAS_TC_S, told
 * after MEAS_MIN_S of marks, and only where the best of A, B and the
 * output reaches MEAS_MIN_SNR ((mark − space) / space, −6 dB) — below it
 * the ratio of two near-zero numbers. MEAS_EPS: the least an SNR counts as. */
#define MEAS_TC_S      10.0
#define MEAS_MIN_S     3.0
#define MEAS_MIN_SNR   0.25
#define MEAS_EPS       0.02
/* The measured noise is not every space: the channel filter rings past a
 * key-up, and the decoder calls those samples a space already — at 15 dB
 * (2500 Hz) that leak is several times the noise, in the output more than
 * in one antenna, and every measured SNR ends at mark / leak: the gain read
 * +1.1 dB where it was +3.0 (phase_test "measured"). So a space counts
 * for the noise only while its power (each antenna against its own noise,
 * summed) is within SPACE_TRIM × the running mean of the spaces that
 * counted; the mean follows a sample no further than SPACE_CLIP × itself,
 * so a rise of the channel's own noise is followed in a second and a leak
 * is not. In noise alone 0.5 % of the samples fall out (the same samples
 * of A, B and the output). Fewer than a quarter left: every space, as
 * before. */
#define SPACE_TRIM     4.0
#define SPACE_CLIP     2.0
#define SPACE_TC_S     0.5
/* The measured guard: the output GUARD_DB under the better antenna for
 * GUARD_BAD_S puts the channel on that antenna alone for GUARD_HOLD_S. */
#define GUARD_DB       1.0
#define GUARD_BAD_S    5.0
#define GUARD_HOLD_S   60.0
/* A weight turns towards its anchor by at most this an update (radians). */
#define TURN_MAX       (10.0 * G_PI / 180.0)

typedef double complex cplx;

typedef struct {
  double r11, r22;
  cplx   r12;              /* E[a·b*]                                       */
} Cov;

typedef struct {
  /* this tick */
  double sa, sb;
  cplx   sab;
  guint  n;
  double ga, gb;
  cplx   gab;
  guint  gn;
  /* estimates */
  Cov      rs;
  gboolean rs_ok;
  double   rs_idle_s;
  Cov      inst;           /* the last tick's covariance, all samples        */
  double   thr;            /* the gate: |a|²·ia or |b|²·ib over it, or their
                            * sum over SUM_REL × it; 0 = not yet             */
  double   ia, ib;         /* 1 / each antenna's noise here (0: none)        */
  gint8    ref;            /* the reference antenna here: 0 A, 1 B — the
                            * group's, kept while the channel holds a station */
  guint8   dref;           /* the digital modes' own, told from outside
                            * (skim_combiner_set_digi_ref): 0 = ref, 1 A, 2 B */
  gboolean corr;           /* the weight uses the noise's correlation        */
  /* weights: the ramp from c0 to c1 */
  cplx     c0[2], c1[2];
  guint    ramp_pos, ramp_len;
  gboolean steered;
  double   drop_db, share_b;
  double   drop_est_db, gain_est_db, align, sig_deg;
  /* layer 2: the decoder's marks and spaces in this channel */
  double   ma, mb, sa2, sb2;
  cplx     mab, sab2;
  guint    mn, sn;
  double   my, sy2;            /* the output's power in them, this tick    */
  double   qa, qb, qy;         /* … of A, B and the output in the spaces
                                * that count for the noise (SPACE_TRIM)     */
  guint    qn;
  double   sp_m;               /* their running mean, whitened and summed  */
  /* measured: A's, B's and the output's power in marks / in spaces       */
  double   pm[3], ps[3];
  double   meas_s, meas_idle_s;
  gboolean meas;
  double   meas_snr[3], meas_gain_db, meas_gain_a_db, meas_ab_db;
  double   bad_s, guard_s;     /* the measured guard                       */
  gint8    guard_ant;
  Cov      rm2, rs2;           /* exponentially averaged                   */
  double   l2_s;               /* seconds of marks learnt                  */
  double   l2_idle_s;
  gboolean l2_ok, layer2;
  float   *hist;               /* the last HIST frames of A, B and y       */
  guint    hpos;
  cplx     bw[2];          /* the band-level weight, turned and scaled:
                            * c = conj(w)                                  */
  cplx     bd[2];          /* … the digital modes' (no station steering)   */
  /* a hand-set weight (skim_combiner_set_manual) and the phasor's numbers */
  gboolean manual;
  double   man_g_db, man_ph_deg;
  double   sig_a, sig_b, nse_a, nse_b, gain_app_db;
} Ch;

typedef struct {
  double p;
  guint  ch;
} Quiet;

struct _SkimCombiner {
  guint   nchan, ngroup;
  double  rate;
  SkimCombinerConfig cfg;
  gboolean hold;
  Ch     *ch;
  Cov    *grp;             /* R_n per group (exponentially averaged)        */
  Cov    *grp_inst;        /* the last tick's, unaveraged                   */
  gboolean grp_ok;
  double *coh;             /* per group                                     */
  double *coh_inst;        /* … of the last tick alone                      */
  double *coh_hi_s;        /* AUTO: how long the group's coherence held COH_ON */
  gboolean *corr_on;       /* AUTO: the group's noise is one source          */
  gint8  *ref_b;           /* per group: the reference antenna is B          */
  double  ba_db;           /* the stations' power on B against A, averaged   */
  double  ba_s;            /* seconds that taught it                         */
  double  space_a;         /* SPACE_TC_S as a step a sample                  */
  double *ba_g, *ba_g_s;   /* … a group's own, where it holds enough stations */
  double *ba_g_idle_s;
  double *scratch;         /* nchan doubles                                  */
  Quiet  *qs;              /* scratch: a group's channels by power          */
  guint64 updates;
};

void skim_combiner_config_default(SkimCombinerConfig *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->mode       = SKIM_PHASE_MVDR;
  cfg->tc_s       = 1.0;
  cfg->gate_db    = 6.0;
  cfg->hold_s     = 30.0;
  cfg->group      = 32;
  cfg->quiet_frac = 0.3;
  cfg->layer2     = TRUE;
  cfg->tc2_s      = 5.0;
}

static const char *const mode_names[] = { "mvdr", "mrc", "fixed", "a", "b", "auto" };

gboolean skim_phase_mode_parse(const char *s, SkimPhaseMode *out) {
  for (guint i = 0; s && i < G_N_ELEMENTS(mode_names); i++) {
    if (g_ascii_strcasecmp(s, mode_names[i]) == 0) {
      *out = (SkimPhaseMode)i;
      return TRUE;
    }
  }
  return FALSE;
}

const char *skim_phase_mode_name(SkimPhaseMode m) {
  return (guint)m < G_N_ELEMENTS(mode_names) ? mode_names[m] : "?";
}

/* A channel's place in frequency order: the lowest offset first. */
static guint pos_of(const SkimCombiner *c, guint chan) {
  return (chan + c->nchan / 2) % c->nchan;
}

static guint chan_at(const SkimCombiner *c, guint pos) {
  return (pos + c->nchan - c->nchan / 2) % c->nchan;
}

static void ch_reset(Ch *h) {
  memset(h, 0, sizeof(*h));
  h->c0[0] = h->c1[0] = 1.0;
  h->drop_db = h->drop_est_db = h->gain_est_db = h->align = NAN;
  h->sig_a = h->sig_b = h->nse_a = h->nse_b = h->gain_app_db = NAN;
  h->meas_gain_db = h->meas_gain_a_db = h->meas_ab_db = NAN;
  h->meas_snr[0] = h->meas_snr[1] = h->meas_snr[2] = NAN;
  h->share_b = 0.0;
  h->bw[0] = 1.0;
  h->bw[1] = 0.0;
  h->bd[0] = 1.0;
  h->bd[1] = 0.0;
}

SkimCombiner *skim_combiner_new(guint nchan, double rate,
                                const SkimCombinerConfig *cfg) {
  if (nchan < 8 || rate <= 0)
    return NULL;
  SkimCombiner *c = g_new0(SkimCombiner, 1);
  c->nchan = nchan;
  c->rate  = rate;
  c->space_a = 1.0 - exp(-1.0 / (SPACE_TC_S * rate));
  if (cfg) { c->cfg = *cfg; } else { skim_combiner_config_default(&c->cfg); }
  if (c->cfg.group < 4) { c->cfg.group = 4; }
  if (c->cfg.group > nchan) { c->cfg.group = nchan; }
  if (c->cfg.quiet_frac <= 0 || c->cfg.quiet_frac > 1) { c->cfg.quiet_frac = 0.3; }
  if (c->cfg.tc_s <= 0) { c->cfg.tc_s = 1.0; }
  if (c->cfg.hold_s <= 0) { c->cfg.hold_s = 30.0; }
  if (c->cfg.tc2_s <= 0) { c->cfg.tc2_s = 5.0; }
  c->ngroup = (nchan + c->cfg.group - 1) / c->cfg.group;
  c->ch = g_new0(Ch, nchan);                   /* hist NULL: reset keeps it */
  c->grp = g_new0(Cov, c->ngroup);
  c->grp_inst = g_new0(Cov, c->ngroup);
  c->coh = g_new(double, c->ngroup);
  c->coh_inst = g_new(double, c->ngroup);
  c->coh_hi_s = g_new0(double, c->ngroup);
  c->corr_on = g_new0(gboolean, c->ngroup);
  c->ref_b = g_new0(gint8, c->ngroup);
  c->ba_g = g_new0(double, c->ngroup);
  c->ba_g_s = g_new0(double, c->ngroup);
  c->ba_g_idle_s = g_new0(double, c->ngroup);
  c->scratch = g_new(double, nchan);
  c->qs = g_new(Quiet, c->cfg.group);
  skim_combiner_reset(c);
  return c;
}

void skim_combiner_free(SkimCombiner *c) {
  if (!c)
    return;
  for (guint k = 0; k < c->nchan; k++) { g_free(c->ch[k].hist); }
  g_free(c->ch);
  g_free(c->grp);
  g_free(c->grp_inst);
  g_free(c->coh);
  g_free(c->coh_inst);
  g_free(c->coh_hi_s);
  g_free(c->corr_on);
  g_free(c->ref_b);
  g_free(c->ba_g);
  g_free(c->ba_g_s);
  g_free(c->ba_g_idle_s);
  g_free(c->scratch);
  g_free(c->qs);
  g_free(c);
}

void skim_combiner_reset(SkimCombiner *c) {
  for (guint k = 0; k < c->nchan; k++) {
    float *hist = c->ch[k].hist;               /* kept: the history buffer */
    ch_reset(&c->ch[k]);
    c->ch[k].hist = hist;
  }
  memset(c->grp, 0, c->ngroup * sizeof(Cov));
  memset(c->grp_inst, 0, c->ngroup * sizeof(Cov));
  for (guint g = 0; g < c->ngroup; g++) { c->coh[g] = c->coh_inst[g] = NAN; }
  memset(c->coh_hi_s, 0, c->ngroup * sizeof(double));
  memset(c->corr_on, 0, c->ngroup * sizeof(gboolean));
  memset(c->ref_b, 0, c->ngroup * sizeof(gint8));
  memset(c->ba_g, 0, c->ngroup * sizeof(double));
  memset(c->ba_g_s, 0, c->ngroup * sizeof(double));
  memset(c->ba_g_idle_s, 0, c->ngroup * sizeof(double));
  c->ba_db = NAN;
  c->ba_s = 0;
  c->grp_ok = FALSE;
  c->updates = 0;
}

void skim_combiner_set_mode(SkimCombiner *c, SkimPhaseMode mode) { c->cfg.mode = mode; }
SkimPhaseMode skim_combiner_mode(const SkimCombiner *c) { return c->cfg.mode; }
void skim_combiner_hold(SkimCombiner *c, gboolean hold) { c->hold = hold; }
guint64 skim_combiner_updates(const SkimCombiner *c) { return c->updates; }

void skim_combiner_set_manual(SkimCombiner *c, guint chan, gboolean on, double gain_db,
                              double phase_deg) {
  if (!c || chan >= c->nchan)
    return;
  Ch *h = &c->ch[chan];
  h->manual = on;
  h->man_g_db = on ? gain_db : 0.0;
  h->man_ph_deg = on ? phase_deg : 0.0;
}

void skim_combiner_clear_manual(SkimCombiner *c) {
  for (guint k = 0; c && k < c->nchan; k++) { c->ch[k].manual = FALSE; }
}

void skim_combiner_set_digi_ref(SkimCombiner *c, guint chan, int ref) {
  if (c && chan < c->nchan) { c->ch[chan].dref = ref < 0 ? 0 : ref ? 2 : 1; }
}

void skim_combiner_clear_digi_ref(SkimCombiner *c) {
  for (guint k = 0; c && k < c->nchan; k++) { c->ch[k].dref = 0; }
}

/* A channel's hand-set weight holds it (not in modes A and B). */
static gboolean manual_on(const SkimCombiner *c, const Ch *h) {
  return h->manual && c->cfg.mode != SKIM_PHASE_A && c->cfg.mode != SKIM_PHASE_B;
}

/* The hand-set weight as w (y = conj(w)·x = a + g·e^{jφ}·b). */
static void manual_w(const Ch *h, cplx w[2]) {
  const double g = pow(10.0, h->man_g_db / 20.0);
  w[0] = 1.0;
  w[1] = conj(g * cexp(I * h->man_ph_deg * G_PI / 180.0));
}

void skim_combiner_set_fixed(SkimCombiner *c, double gain_db, double phase_deg) {
  c->cfg.fixed_gain_db = gain_db;
  c->cfg.fixed_phase_deg = phase_deg;
}

void skim_combiner_process(SkimCombiner *c, guint chan, const float *a,
                           const float *b, float *y, guint n) {
  if (chan >= c->nchan)
    return;
  Ch *h = &c->ch[chan];
  /* antenna A alone, the ramp done: the output is a, bit for bit */
  const gboolean copy_a = h->ramp_pos >= h->ramp_len && h->c1[0] == 1.0 &&
                          h->c1[1] == 0.0;
  double sa = 0, sb = 0, ga = 0, gb = 0;
  cplx sab = 0, gab = 0;
  guint gn = 0;
  const double thr = h->thr, thr2 = SUM_REL * h->thr, ia = h->ia, ib = h->ib;
  for (guint i = 0; i < n; i++) {
    const float ar = a[2 * i], ai = a[2 * i + 1];
    const float br = b[2 * i], bi = b[2 * i + 1];
    const double pa = (double)ar * ar + (double)ai * ai;
    const double pb = (double)br * br + (double)bi * bi;
    const cplx ab = ((double)ar * br + (double)ai * bi) +
                    I * ((double)ai * br - (double)ar * bi);
    sa += pa;
    sb += pb;
    sab += ab;
    /* over the noise on either antenna — each against its own — or on
     * both together */
    const double wa = pa * ia, wb = pb * ib;
    if (thr > 0 && (wa > thr || wb > thr || wa + wb > thr2)) {
      ga += pa;
      gb += pb;
      gab += ab;
      gn++;
    }
    if (copy_a) {
      y[2 * i] = ar;
      y[2 * i + 1] = ai;
      continue;
    }
    cplx ca = h->c1[0], cb = h->c1[1];
    if (h->ramp_pos < h->ramp_len) {
      const double t = (double)(++h->ramp_pos) / h->ramp_len;
      ca = h->c0[0] + t * (h->c1[0] - h->c0[0]);
      cb = h->c0[1] + t * (h->c1[1] - h->c0[1]);
    }
    const cplx out = ca * (ar + I * ai) + cb * (br + I * bi);
    y[2 * i] = (float)creal(out);
    y[2 * i + 1] = (float)cimag(out);
  }
  h->sa += sa;
  h->sb += sb;
  h->sab += sab;
  h->n += n;
  h->ga += ga;
  h->gb += gb;
  h->gab += gab;
  h->gn += gn;
}

#define HIST 128

void skim_combiner_mark(SkimCombiner *c, guint chan, const float *a, const float *b,
                        const float *y, const float *p, guint n, guint delay) {
  if (!c || chan >= c->nchan || !p || delay > 64)
    return;
  if (n > 64) {                                /* the history holds 64 + 64 */
    for (guint o = 0; o < n; o += 64) {
      const guint m = MIN(64u, n - o);
      skim_combiner_mark(c, chan, a + 2 * o, b + 2 * o, y ? y + 2 * o : NULL, p + o, m, delay);
    }
    return;
  }
  Ch *h = &c->ch[chan];
  if (!h->hist) { h->hist = g_new0(float, 6 * HIST); }
  const guint start = h->hpos;                 /* the block's first frame  */
  for (guint i = 0; i < n; i++) {              /* A, B and y of this block in */
    float *x = h->hist + 6 * ((start + i) % HIST);
    x[0] = a[2 * i];
    x[1] = a[2 * i + 1];
    x[2] = b[2 * i];
    x[3] = b[2 * i + 1];
    if (y) {
      x[4] = y[2 * i];
      x[5] = y[2 * i + 1];
    } else {                                   /* as the weight in use makes it */
      const cplx o = h->c1[0] * (x[0] + I * x[1]) + h->c1[1] * (x[2] + I * x[3]);
      x[4] = (float)creal(o);
      x[5] = (float)cimag(o);
    }
  }
  h->hpos = (start + n) % HIST;
  for (guint i = 0; i < n; i++) {
    if (p[i] < 0)
      continue;
    const float *x = h->hist + 6 * ((start + i + HIST - delay % HIST) % HIST);
    const float ar = x[0], ai = x[1], br = x[2], bi = x[3];
    const double pa = (double)ar * ar + (double)ai * ai;
    const double pb = (double)br * br + (double)bi * bi;
    const double py = (double)x[4] * x[4] + (double)x[5] * x[5];
    const cplx ab = ((double)ar * br + (double)ai * bi) + I * ((double)ai * br - (double)ar * bi);
    if (p[i] >= 0.75f) {
      h->ma += pa;
      h->mb += pb;
      h->my += py;
      h->mab += ab;
      h->mn++;
    } else if (p[i] <= 0.25f) {
      h->sa2 += pa;
      h->sb2 += pb;
      h->sy2 += py;
      h->sab2 += ab;
      h->sn++;
      const double t = pa * h->ia + pb * h->ib;
      if (!(h->sp_m > 0)) { h->sp_m = 2.0; }   /* the group's noise: 1 an antenna */
      if (t <= SPACE_TRIM * h->sp_m) {
        h->qa += pa;
        h->qb += pb;
        h->qy += py;
        h->qn++;
      }
      h->sp_m += c->space_a * (MIN(t, SPACE_CLIP * h->sp_m) - h->sp_m);
    }
  }
}

/* SINR of weight w for a station λ·v·vᴴ in noise r. */
static double sinr_of(const Cov *r, double lam, const cplx v[2], const cplx w[2]) {
  const cplx wv = conj(w[0]) * v[0] + conj(w[1]) * v[1];
  const double q = creal(conj(w[0]) * w[0]) * r->r11 + creal(conj(w[1]) * w[1]) * r->r22 +
                   2.0 * creal(conj(w[0]) * r->r12 * w[1]);
  return q > 0 ? lam * creal(wv * conj(wv)) / q : 0;
}

static int cmp_quiet(const void *x, const void *y) {
  const Quiet *a = x, *b = y;
  return a->p < b->p ? -1 : a->p > b->p ? 1 : (a->ch > b->ch) - (a->ch < b->ch);
}

static void cov_ema(Cov *r, const Cov *x, double alpha) {
  r->r11 += alpha * (x->r11 - r->r11);
  r->r22 += alpha * (x->r22 - r->r22);
  r->r12 += alpha * (x->r12 - r->r12);
}

/* R_n at a frequency position: linear between the groups' centres. */
static Cov rn_at(const SkimCombiner *c, const Cov *grp, guint pos) {
  const double G = c->cfg.group;
  double x = ((double)pos + 0.5) / G - 0.5;  /* in units of group centres */
  if (x < 0) { x = 0; }
  if (x > c->ngroup - 1) { x = c->ngroup - 1; }
  const guint g0 = (guint)floor(x);
  const guint g1 = MIN(g0 + 1, c->ngroup - 1);
  const double t = x - g0;
  Cov r = grp[g0];
  if (g1 != g0 && t > 0) {
    r.r11 += t * (grp[g1].r11 - r.r11);
    r.r22 += t * (grp[g1].r22 - r.r22);
    r.r12 += t * (grp[g1].r12 - r.r12);
  }
  return r;
}

/* wᴴ R w */
static double quad(const Cov *r, const cplx w[2]) {
  return creal(conj(w[0]) * w[0]) * r->r11 + creal(conj(w[1]) * w[1]) * r->r22 +
         2.0 * creal(conj(w[0]) * r->r12 * w[1]);
}

/* w = R⁻¹ v for a 2×2 Hermitian R (loaded); FALSE when singular. */
static gboolean solve(const Cov *r, const cplx v[2], cplx w[2]) {
  const double det = r->r11 * r->r22 - creal(r->r12 * conj(r->r12));
  if (!(det > 0))
    return FALSE;
  w[0] = (r->r22 * v[0] - r->r12 * v[1]) / det;
  w[1] = (-conj(r->r12) * v[0] + r->r11 * v[1]) / det;
  return TRUE;
}

/* The principal eigenvector of a 2×2 Hermitian matrix; its eigenvalue. */
static double principal(const Cov *r, cplx v[2]) {
  const double m = 0.5 * (r->r11 + r->r22);
  const double d = 0.5 * (r->r11 - r->r22);
  const double lam = m + sqrt(d * d + creal(r->r12 * conj(r->r12)));
  const cplx u0[2] = { r->r12, lam - r->r11 };
  const cplx u1[2] = { lam - r->r22, conj(r->r12) };
  const double n0 = cabs(u0[0]) + cabs(u0[1]), n1 = cabs(u1[0]) + cabs(u1[1]);
  const cplx *u = n0 >= n1 ? u0 : u1;
  const double nn = sqrt(creal(u[0] * conj(u[0])) + creal(u[1] * conj(u[1])));
  if (!(nn > 0)) {
    v[0] = 1.0;
    v[1] = 0.0;
  } else {
    v[0] = u[0] / nn;
    v[1] = u[1] / nn;
  }
  return lam;
}

/* The adaptive weight of one channel (w: y = wᴴx; with the noise's
 * correlation — corr — MVDR, without it MRC), whatever the mode applies:
 * the estimates ("what phasing would give") come from it in modes A, B and
 * Fixed too. No station to steer on: the channel's reference antenna (its
 * canceller with corr). Sets h->steered, the station's signature v and its
 * eigenvalue. */
static void adaptive(const SkimCombiner *c, Ch *h, const Cov *rn, gboolean corr, cplx w[2],
                     cplx v[2], double *lam_out) {
  (void)c;
  h->steered = FALSE;
  *lam_out = 0;
  Cov r = *rn;
  if (!corr) { r.r12 = 0; }
  LOAD(r);
  v[0] = h->ref ? 0.0 : 1.0;
  v[1] = h->ref ? 1.0 : 0.0;
  if (h->rs_ok) {
    Cov sig = { h->rs.r11 - rn->r11, h->rs.r22 - rn->r22, h->rs.r12 - rn->r12 };
    cplx u[2];
    const double lam = principal(&sig, u);
    if (lam > MIN_SIG_REL * 0.5 * (rn->r11 + rn->r22)) {
      v[0] = u[0];
      v[1] = u[1];
      h->steered = TRUE;
      *lam_out = lam;
    }
  }
  if (!solve(&r, v, w)) {
    w[0] = h->ref ? 0.0 : 1.0;
    w[1] = h->ref ? 1.0 : 0.0;
  }
}

/* The weight the mode applies (before turning and scaling). */
static void applied(const SkimCombiner *c, const cplx ad[2], cplx w[2]) {
  switch (c->cfg.mode) {
  case SKIM_PHASE_A:
    w[0] = 1.0;
    w[1] = 0.0;
    return;
  case SKIM_PHASE_B:
    w[0] = 0.0;
    w[1] = 1.0;
    return;
  case SKIM_PHASE_FIXED: {
    const double g = pow(10.0, c->cfg.fixed_gain_db / 20.0);
    const double ph = c->cfg.fixed_phase_deg * G_PI / 180.0;
    w[0] = 1.0;
    w[1] = conj(g * cexp(I * ph));   /* y = a + g·e^{jφ}·b */
    return;
  }
  case SKIM_PHASE_MVDR:
  case SKIM_PHASE_MRC:
  case SKIM_PHASE_AUTO:
    break;
  }
  w[0] = ad[0];
  w[1] = ad[1];
}

/* The floor a weight takes off the reference antenna's (ref: 0 A, 1 B),
 * that antenna's signals kept at their gain, on the noise covariance r; NAN
 * where the weight barely uses it. */
static double drop_of(const Cov *r, const cplx w[2], int ref) {
  const double pa2 = creal(w[0] * conj(w[0])), pb2 = creal(w[1] * conj(w[1]));
  const double q = quad(r, w);
  const double pr2 = ref ? pb2 : pa2, rr = ref ? r->r22 : r->r11;
  return (pr2 >= MIN_A_SHARE * (pa2 + pb2) && q > 0 && rr > 0)
             ? 10.0 * log10(rr * pr2 / q) : NAN;
}

/* w turned (A's component real, positive) and scaled to A's noise on rn;
 * the coefficients c = conj(w) out. */
static void turn_scale(const Cov *rn, cplx w[2], cplx out[2]) {
  const double wa2 = creal(w[0] * conj(w[0])), wb2 = creal(w[1] * conj(w[1]));
  if (wa2 > 1e-12 * (wa2 + wb2)) {
    const cplx rot = conj(w[0]) / sqrt(wa2);
    w[0] = creal(w[0] * rot);
    w[1] *= rot;
  } else if (wb2 > 0) {
    const cplx rot = conj(w[1]) / sqrt(wb2);
    w[1] = creal(w[1] * rot);
    w[0] = 0;
  }
  const double q = quad(rn, w);
  const double s = q > 0 && rn->r11 > 0 ? sqrt(rn->r11 / q) : 1.0;
  out[0] = conj(w[0] * s);
  out[1] = conj(w[1] * s);
}

/* An adaptive weight's phase (an eigenvector's is free): turned to the
 * weight in use — wᴴ_old·w real and positive, so the ramp between them
 * never passes through less than both — then towards the anchor (the
 * reference antenna's component real and positive) by at most TURN_MAX.
 * With nothing in use to hold on to (the old weight was the other antenna
 * alone) the anchor outright. */
static void turn_to(const Ch *h, cplx w[2]) {
  const cplx o0 = conj(h->c1[0]), o1 = conj(h->c1[1]);     /* the weight in use */
  const cplx ip = conj(o0) * w[0] + conj(o1) * w[1];
  const double wa2 = creal(w[0] * conj(w[0])), wb2 = creal(w[1] * conj(w[1]));
  const double n2 = (creal(o0 * conj(o0)) + creal(o1 * conj(o1))) * (wa2 + wb2);
  const gboolean keep = n2 > 0 && creal(ip * conj(ip)) > 1e-6 * n2;
  if (keep) {
    const cplx rot = conj(ip) / cabs(ip);
    w[0] *= rot;
    w[1] *= rot;
  }
  const int an = h->ref ? (wb2 > 0 ? 1 : 0) : (wa2 > 0 ? 0 : 1);
  const double mag = cabs(w[an]);
  if (!(mag > 0))
    return;
  const double err = carg(w[an]);
  if (!keep || fabs(err) <= TURN_MAX) {
    const cplx rot = conj(w[an]) / mag;
    w[1 - an] *= rot;
    w[an] = mag;
  } else {
    const cplx rot = cexp(-I * (err > 0 ? TURN_MAX : -TURN_MAX));
    w[0] *= rot;
    w[1] *= rot;
  }
}

/* A channel's weight with no station in it — the digital modes' in every
 * mode, the band-level one in MVDR, A, B and Fixed (MRC and AUTO give the
 * waterfall the channel's own): the reference antenna, its own signals at
 * their gain (B as the reference: at the gain B scaled to A's floor has),
 * and with corr the group's interference canceller towards it — smooth
 * across the band, the interference leaves the floor and the stations stay
 * (what a waterfall shows plainly); A; B scaled to A's floor; Fixed: the
 * manual weight, A's signals at their gain. */
static void band_weight(const SkimCombiner *c, const Cov *rn, gboolean corr, gboolean ref_b,
                        cplx out[2]) {
  cplx w[2] = { 1.0, 0.0 };
  switch (c->cfg.mode) {
  case SKIM_PHASE_A:                       /* no preference, no null: A    */
    out[0] = 1.0;
    out[1] = 0.0;
    return;
  case SKIM_PHASE_B:
    w[0] = 0.0;
    w[1] = 1.0;
    break;
  case SKIM_PHASE_FIXED: {
    const double g = pow(10.0, c->cfg.fixed_gain_db / 20.0);
    w[1] = conj(g * cexp(I * c->cfg.fixed_phase_deg * G_PI / 180.0));
    break;
  }
  case SKIM_PHASE_MVDR:
  case SKIM_PHASE_MRC:
  case SKIM_PHASE_AUTO: {
    Cov r = *rn;
    if (!corr) { r.r12 = 0; }
    LOAD(r);
    const cplx e[2] = { ref_b ? 0.0 : 1.0, ref_b ? 1.0 : 0.0 };
    if (!solve(&r, e, w)) {
      w[0] = e[0];
      w[1] = e[1];
    }
    if (ref_b && cabs(w[1]) > 1e-9 * (cabs(w[0]) + cabs(w[1])) && rn->r11 > 0 && rn->r22 > 0) {
      const double s = sqrt(rn->r11 / rn->r22);
      out[0] = s * conj(w[0] / w[1]);
      out[1] = s;
      return;
    }
    break;
  }
  }
  const double wa = cabs(w[0]);
  if (c->cfg.mode != SKIM_PHASE_B && wa > 1e-9 * (wa + cabs(w[1]))) {
    out[0] = 1.0;
    out[1] = conj(w[1] / w[0]);
    return;
  }
  turn_scale(rn, w, out);
}

static int cmp_dbl(const void *x, const void *y) {
  const double a = *(const double *)x, b = *(const double *)y;
  return a < b ? -1 : a > b;
}

/* (mark − space) / space of one stream; 0 where there is none. */
static double ms_snr(double pm, double ps) {
  return ps > 0 && pm > ps ? (pm - ps) / ps : 0.0;
}

void skim_combiner_update(SkimCombiner *c) {
  /* 1. every channel's tick covariance */
  double tick_s = 0;
  for (guint k = 0; k < c->nchan; k++) {
    Ch *h = &c->ch[k];
    if (h->n > 0) {
      h->inst.r11 = h->sa / h->n;
      h->inst.r22 = h->sb / h->n;
      h->inst.r12 = h->sab / h->n;
      tick_s = MAX(tick_s, h->n / c->rate);
    }
  }
  if (tick_s <= 0)
    return;
  const double alpha = 1.0 - exp(-tick_s / c->cfg.tc_s);
  const SkimPhaseMode mode = c->cfg.mode;
  const gboolean adapt = SKIM_PHASE_ADAPTIVE(mode);

  /* 2. R_n per group: the quietest channels' covariances, averaged. The
   * quietest by both antennas, each against its own noise (the group's so
   * far): by the plain sum the antenna with the higher floor alone chose */
  for (guint g = 0; g < c->ngroup; g++) {
    guint m = 0;
    const Cov *gr = &c->grp[g];
    const gboolean white = c->grp_ok && gr->r11 > 0 && gr->r22 > 0;
    for (guint p = g * c->cfg.group; p < MIN((g + 1) * c->cfg.group, c->nchan); p++) {
      const guint k = chan_at(c, p);
      const Ch *h = &c->ch[k];
      if (h->n == 0)
        continue;
      c->qs[m].p = white ? h->inst.r11 / gr->r11 + h->inst.r22 / gr->r22
                         : h->inst.r11 + h->inst.r22;
      c->qs[m].ch = k;
      m++;
    }
    if (m == 0)
      continue;
    qsort(c->qs, m, sizeof(Quiet), cmp_quiet);
    const guint q = MAX(1u, (guint)ceil(c->cfg.quiet_frac * m));
    Cov x = { 0 };
    for (guint s = 0; s < q; s++) {
      const Cov *r = &c->ch[c->qs[s].ch].inst;
      x.r11 += r->r11 / q;
      x.r22 += r->r22 / q;
      x.r12 += r->r12 / q;
    }
    c->grp_inst[g] = x;
    if (!c->grp_ok) { c->grp[g] = x; } else { cov_ema(&c->grp[g], &x, alpha); }
    const Cov *r = &c->grp[g];
    c->coh[g] = r->r11 > 0 && r->r22 > 0
                    ? creal(r->r12 * conj(r->r12)) / (r->r11 * r->r22) : NAN;
    c->coh_inst[g] = x.r11 > 0 && x.r22 > 0
                         ? creal(x.r12 * conj(x.r12)) / (x.r11 * x.r22) : NAN;
    /* AUTO: one source only once the coherence has stayed, until it is gone */
    if (c->coh[g] >= COH_ON) { c->coh_hi_s[g] += tick_s; } else { c->coh_hi_s[g] = 0; }
    if (!c->corr_on[g]) {
      if (c->coh_hi_s[g] >= COH_ON_S) { c->corr_on[g] = TRUE; }
    } else if (!(c->coh[g] >= COH_MIN)) {
      c->corr_on[g] = FALSE;
    }
  }
  c->grp_ok = TRUE;

  /* 3. every channel: R_s, the weight, its ramp */
  const double gate = pow(10.0, c->cfg.gate_db / 10.0);
  const double a_meas = 1.0 - exp(-tick_s / MEAS_TC_S);
  guint nba = 0;
  for (guint k = 0; k < c->nchan; k++) {
    Ch *h = &c->ch[k];
    const guint pos = pos_of(c, k);
    const guint g = pos / c->cfg.group;
    Cov rn = rn_at(c, c->grp, pos);
    /* coherent on average AND in the last second: an interferer that
     * comes and goes (rp-f08908, 80 m: every ~40 s) is nulled while it
     * is there, not for a second after it went (that only adds B's noise) */
    const gboolean coh_ok = c->coh[g] >= COH_MIN && c->coh_inst[g] >= COH_MIN;
    if (!coh_ok) { rn.r12 = 0; }
    const gboolean corr = coh_ok && (mode == SKIM_PHASE_AUTO ? c->corr_on[g] : mode != SKIM_PHASE_MRC);
    const Cov rn_inst = rn_at(c, c->grp_inst, pos);
    const double min_gated = MIN_GATED_S * c->rate;
    /* a station stands out of its own group's quiet channels in the same
     * tick: a broadband noise that rises (live 2026-11-26, 160 and 80 m: a
     * common interferer came up) lifts the samples over the gate of the
     * averaged floor in every channel at once — that is no station. On
     * either antenna against its own noise, or on both together. */
    const double ta = rn_inst.r11 > 0 ? h->inst.r11 / rn_inst.r11 : 0.0;
    const double tb = rn_inst.r22 > 0 ? h->inst.r22 / rn_inst.r22 : 0.0;
    const gboolean stands_out = h->n > 0 && (ta > STAND_OUT || tb > STAND_OUT ||
                                             ta + tb > SUM_REL * STAND_OUT);
    if (h->gn >= min_gated && stands_out) {
      Cov x = { h->ga / h->gn, h->gb / h->gn, h->gab / h->gn };
      if (!h->rs_ok) { h->rs = x; } else { cov_ema(&h->rs, &x, alpha); }
      h->rs_ok = TRUE;
      h->rs_idle_s = 0;
    } else if (h->rs_ok && (h->rs_idle_s += tick_s) > c->cfg.hold_s) {
      h->rs_ok = FALSE;
    }
    h->ia = rn.r11 > 0 ? 1.0 / rn.r11 : 0.0;
    h->ib = rn.r22 > 0 ? 1.0 / rn.r22 : 0.0;
    h->thr = h->ia > 0 || h->ib > 0 ? gate : 0.0;

    /* the decoder's marks and spaces of this tick: layer 2's covariances
     * and the measured powers of A, B and the output */
    const double min_n = MIN_GATED_S * c->rate;
    if (h->mn >= min_n && h->sn >= min_n) {
      if (c->cfg.layer2) {
        const double a2 = 1.0 - exp(-tick_s / c->cfg.tc2_s);
        const Cov xm = { h->ma / h->mn, h->mb / h->mn, h->mab / h->mn };
        const Cov xs = { h->sa2 / h->sn, h->sb2 / h->sn, h->sab2 / h->sn };
        if (h->l2_s <= 0) {
          h->rm2 = xm;
          h->rs2 = xs;
        } else {
          cov_ema(&h->rm2, &xm, a2);
          cov_ema(&h->rs2, &xs, a2);
        }
        h->l2_s += h->mn / c->rate;
        h->l2_idle_s = 0;
      }
      const double pm[3] = { h->ma / h->mn, h->mb / h->mn, h->my / h->mn };
      const gboolean q = h->qn * 4 >= h->sn;
      const double ps[3] = { q ? h->qa / h->qn : h->sa2 / h->sn, q ? h->qb / h->qn : h->sb2 / h->sn,
                             q ? h->qy / h->qn : h->sy2 / h->sn };
      for (int s = 0; s < 3; s++) {
        if (h->meas_s <= 0) {
          h->pm[s] = pm[s];
          h->ps[s] = ps[s];
        } else {
          h->pm[s] += a_meas * (pm[s] - h->pm[s]);
          h->ps[s] += a_meas * (ps[s] - h->ps[s]);
        }
      }
      h->meas_s += h->mn / c->rate;
      h->meas_idle_s = 0;
    } else {
      if (h->l2_s > 0 && (h->l2_idle_s += tick_s) > c->cfg.hold_s) {
        h->l2_s = 0;                             /* the decoder let go of it */
      }
      if (h->meas_s > 0 && (h->meas_idle_s += tick_s) > c->cfg.hold_s) { h->meas_s = 0; }
    }
    h->ma = h->mb = h->my = h->sa2 = h->sb2 = h->sy2 = 0;
    h->qa = h->qb = h->qy = 0;
    h->qn = 0;
    h->mab = h->sab2 = 0;
    h->mn = h->sn = 0;
    h->l2_ok = c->cfg.layer2 && h->l2_s >= 3.0;
    h->meas = FALSE;
    h->meas_gain_db = h->meas_gain_a_db = h->meas_ab_db = NAN;
    h->meas_snr[0] = h->meas_snr[1] = h->meas_snr[2] = NAN;
    if (h->meas_s >= MEAS_MIN_S) {
      const double sn[3] = { ms_snr(h->pm[0], h->ps[0]), ms_snr(h->pm[1], h->ps[1]),
                             ms_snr(h->pm[2], h->ps[2]) };
      const double best = MAX(sn[0], sn[1]);
      if (MAX(best, sn[2]) >= MEAS_MIN_SNR) {
        h->meas = TRUE;
        for (int s = 0; s < 3; s++) { h->meas_snr[s] = 10.0 * log10(MAX(sn[s], MEAS_EPS)); }
        h->meas_gain_db = h->meas_snr[2] - 10.0 * log10(MAX(best, MEAS_EPS));
        h->meas_gain_a_db = h->meas_snr[2] - h->meas_snr[0];
        h->meas_ab_db = h->meas_snr[1] - h->meas_snr[0];
      }
    }

    /* the reference antenna: the group's, while the channel holds nobody */
    if (!h->rs_ok && !(h->l2_s > 0) && !(h->meas_s > 0)) { h->ref = c->ref_b[g]; }

    cplx ad[2], v[2], w[2];
    double lam;
    adaptive(c, h, &rn, corr, ad, v, &lam);
    h->corr = corr;
    /* layer 2: the decoder's marks and spaces steer the channel */
    h->layer2 = FALSE;
    if (h->l2_ok && adapt) {
      Cov sig = { h->rm2.r11 - h->rs2.r11, h->rm2.r22 - h->rs2.r22, h->rm2.r12 - h->rs2.r12 };
      cplx v2[2];
      const double lam2 = principal(&sig, v2);
      Cov r2 = h->rs2;
      /* its own spaces' correlation (another station on the frequency:
       * one source if ever there was one) — MVDR always, AUTO where it is
       * COH_ON coherent, MRC never */
      const double c2 = r2.r11 > 0 && r2.r22 > 0
                            ? creal(r2.r12 * conj(r2.r12)) / (r2.r11 * r2.r22) : 0.0;
      const gboolean corr2 = mode == SKIM_PHASE_MVDR || (mode == SKIM_PHASE_AUTO && c2 >= COH_ON);
      if (!corr2) { r2.r12 = 0; }
      LOAD(r2);
      cplx w2[2];
      if (lam2 > 0.02 * 0.5 * (h->rs2.r11 + h->rs2.r22) && solve(&r2, v2, w2)) {
        /* on the same estimates, only where it is better than layer 1 */
        const double s2 = sinr_of(&h->rs2, lam2, v2, w2), s1 = sinr_of(&h->rs2, lam2, v2, ad);
        if (s2 > 1.122 * s1) {
          ad[0] = w2[0];
          ad[1] = w2[1];
          v[0] = v2[0];
          v[1] = v2[1];
          lam = lam2;
          h->layer2 = TRUE;
          h->steered = TRUE;
          h->corr = corr2;
        }
      }
    }
    /* never below the better antenna, by the estimates (Dan, 2026-12-05):
     * a weight that leaves the noise's correlation out (r12 = 0 — no null,
     * no cancelling of the station) can give less than one antenna alone
     * where the noise on A and B is alike; on the same estimates (λ, v,
     * R_n), that antenna alone then */
    if (adapt && !h->corr && h->steered && rn.r11 > 0 && rn.r22 > 0) {
      const double sa = lam * creal(v[0] * conj(v[0])) / rn.r11;
      const double sb = lam * creal(v[1] * conj(v[1])) / rn.r22;
      const cplx wv = conj(ad[0]) * v[0] + conj(ad[1]) * v[1];
      const double q = quad(&rn, ad);
      const double sy = q > 0 ? lam * creal(wv * conj(wv)) / q : 0;
      if (sy < MAX(sa, sb)) {
        ad[0] = sa >= sb ? 1.0 : 0.0;
        ad[1] = sa >= sb ? 0.0 : 1.0;
      }
    }
    /* … and by what was measured: the output's SNR on the decoder's own
     * marks and spaces GUARD_DB under the better antenna's for GUARD_BAD_S
     * (a stale signature, a correlation that was not one source) — that
     * antenna alone for GUARD_HOLD_S, then the weight is tried again */
    gboolean guarded = FALSE;
    if (adapt && !manual_on(c, h)) {
      if (h->guard_s > 0) {
        h->guard_s -= tick_s;
        if (!(h->meas_s > 0)) { h->guard_s = 0; }     /* the station is gone */
        if (h->guard_s <= 0) {
          h->guard_s = 0;
          h->bad_s = -2.0 * MEAS_TC_S;                /* the average first */
        } else {
          if (fabs(h->meas_ab_db) > REF_HYST_DB) { h->guard_ant = h->meas_ab_db > 0; }
          guarded = TRUE;
        }
      } else if (h->meas && h->meas_gain_db < -GUARD_DB) {
        if ((h->bad_s += tick_s) >= GUARD_BAD_S) {
          h->guard_s = GUARD_HOLD_S;
          h->guard_ant = h->meas_ab_db > 0;
          h->bad_s = 0;
          guarded = TRUE;
        }
      } else if (h->bad_s > 0) {
        h->bad_s = 0;
      } else if (h->bad_s < 0) {
        h->bad_s = MIN(0.0, h->bad_s + tick_s);
      }
    } else {
      h->guard_s = h->bad_s = 0;
    }
    if (guarded) {
      ad[0] = h->guard_ant ? 0.0 : 1.0;
      ad[1] = h->guard_ant ? 1.0 : 0.0;
    }
    applied(c, ad, w);
    if (manual_on(c, h)) { manual_w(h, w); }
    /* what the adaptive weight gives, whatever the mode applies */
    h->drop_est_db = drop_of(&rn_inst, ad, h->ref);
    h->gain_est_db = NAN;
    h->align = NAN;
    h->sig_deg = NAN;
    h->sig_a = h->sig_b = h->nse_a = h->nse_b = h->gain_app_db = NAN;
    if (h->steered) {
      /* the station's phase on B against A (its signature's, so the
       * eigenvector's own arbitrary phase cancels) */
      if (cabs(v[0]) > 1e-12 && cabs(v[1]) > 1e-12) { h->sig_deg = carg(v[1] / v[0]) * 180.0 / M_PI; }
      /* the station alone: λ·v·vᴴ; the SINR of A, B and the weight */
      const double na = rn.r11, nb = rn.r22;
      const double sa = lam * creal(v[0] * conj(v[0])) / na;
      const double sb = lam * creal(v[1] * conj(v[1])) / nb;
      const cplx wv = conj(ad[0]) * v[0] + conj(ad[1]) * v[1];
      const double qy = quad(&rn, ad);
      const double sy = qy > 0 ? lam * creal(wv * conj(wv)) / qy : 0;
      const double best = MAX(sa, sb);
      if (best > 0 && sy > 0) { h->gain_est_db = 10.0 * log10(sy / best); }
      /* the phasor: the station on each antenna, their noise, and what the
       * weight applied (the mode's, or the hand-set one) gives */
      h->sig_a = lam * creal(v[0] * conj(v[0]));
      h->sig_b = lam * creal(v[1] * conj(v[1]));
      h->nse_a = na;
      h->nse_b = nb;
      const cplx wv2 = conj(w[0]) * v[0] + conj(w[1]) * v[1];
      const double q2 = quad(&rn, w);
      const double s2 = q2 > 0 ? lam * creal(wv2 * conj(wv2)) / q2 : 0;
      if (best > 0 && s2 > 0) { h->gain_app_db = 10.0 * log10(s2 / best); }
      /* the station's signature against the noise's own direction */
      cplx un[2];
      principal(&rn, un);
      const cplx d = conj(un[0]) * v[0] + conj(un[1]) * v[1];
      h->align = creal(d * conj(d));
      /* what teaches the band's reference antenna: its power on B against A */
      if (h->sig_a > 0 && h->sig_b > 0) { c->scratch[nba++] = 10.0 * log10(h->sig_b / h->sig_a); }
    }
    /* the weight's phase */
    if (adapt && !manual_on(c, h)) {
      turn_to(h, w);                           /* to the one in use, then the anchor */
    } else {
      /* A's component real and positive */
      const double wa2 = creal(w[0] * conj(w[0])), wb2 = creal(w[1] * conj(w[1]));
      if (wa2 > 1e-12 * (wa2 + wb2)) {
        const cplx rot = conj(w[0]) / sqrt(wa2);
        w[0] *= rot;
        w[1] *= rot;
        w[0] = creal(w[0]);
      } else if (wb2 > 0) {
        const cplx rot = conj(w[1]) / sqrt(wb2);
        w[1] = creal(w[1] * rot);
        w[0] = 0;
      }
    }
    /* the output's noise = A's noise */
    const double q = quad(&rn, w);
    const double s = q > 0 && rn.r11 > 0 ? sqrt(rn.r11 / q) : 1.0;
    if (mode != SKIM_PHASE_A) {
      w[0] *= s;
      w[1] *= s;
    }
    if (!c->hold) {
      /* the group's own correlation here, a station's layer 2 aside */
      const gboolean gcorr = corr && adapt;
      if (manual_on(c, h)) {                   /* heard as it is decoded */
        cplx mw[2];
        manual_w(h, mw);
        h->bw[0] = h->bd[0] = 1.0;
        h->bw[1] = h->bd[1] = conj(mw[1]);
      } else {
        /* the digital modes: no station's; the reference antenna the
         * channel's, or the one its window was measured to hear better */
        band_weight(c, &rn, gcorr, h->dref ? h->dref == 2 : h->ref != 0, h->bd);
        if (mode == SKIM_PHASE_MRC || mode == SKIM_PHASE_AUTO) {
          /* the waterfall and its sound hear the channel as its decoder
           * does: the station's weight where one is held, else the
           * reference antenna */
          h->bw[0] = conj(w[0]);
          h->bw[1] = conj(w[1]);
        } else {
          h->bw[0] = h->bd[0];
          h->bw[1] = h->bd[1];
        }
      }
    }
    if (!c->hold) {
      /* the ramp starts where the output is now */
      cplx now0 = h->c1[0], now1 = h->c1[1];
      if (h->ramp_pos < h->ramp_len) {
        const double t = (double)h->ramp_pos / h->ramp_len;
        now0 = h->c0[0] + t * (h->c1[0] - h->c0[0]);
        now1 = h->c0[1] + t * (h->c1[1] - h->c0[1]);
      }
      h->c0[0] = now0;
      h->c0[1] = now1;
      if (mode == SKIM_PHASE_A) {
        h->c1[0] = 1.0;
        h->c1[1] = 0.0;
      } else {
        h->c1[0] = conj(w[0]);
        h->c1[1] = conj(w[1]);
      }
      h->ramp_pos = 0;
      h->ramp_len = h->n > 0 ? h->n : (guint)(c->rate * tick_s);
      if (h->c0[0] == h->c1[0] && h->c0[1] == h->c1[1]) { h->ramp_len = 0; }
    }
    /* the numbers of the weight the output is heading for (held or new) */
    const cplx wa[2] = { conj(h->c1[0]), conj(h->c1[1]) };
    const double pa2 = creal(wa[0] * conj(wa[0])), pb2 = creal(wa[1] * conj(wa[1]));
    h->drop_db = drop_of(&rn_inst, wa, h->ref);
    const double na = pa2 * rn.r11, nb = pb2 * rn.r22;
    h->share_b = na + nb > 0 ? nb / (na + nb) : 0.0;
    h->sa = h->sb = h->ga = h->gb = 0;
    h->sab = h->gab = 0;
    h->n = h->gn = 0;
  }

  /* 4. the band's reference antenna: the median of its held stations'
   * power on B against A, slowly; a group takes B where that and its noise
   * on A against B say B hears the band's stations better by REF_HYST_DB,
   * A where A does, and keeps what it has in between */
  if (nba >= REF_MIN_N) {
    qsort(c->scratch, nba, sizeof(double), cmp_dbl);
    const double med = nba & 1 ? c->scratch[nba / 2]
                               : 0.5 * (c->scratch[nba / 2 - 1] + c->scratch[nba / 2]);
    if (isnan(c->ba_db)) {
      c->ba_db = med;
    } else {
      c->ba_db += (1.0 - exp(-tick_s / REF_TC_S)) * (med - c->ba_db);
    }
    c->ba_s += tick_s;
  }
  const double a_ref = 1.0 - exp(-tick_s / REF_TC_S);
  for (guint g = 0; g < c->ngroup; g++) {
    /* the group's own stations, where it holds enough of them */
    guint m = 0;
    for (guint p = g * c->cfg.group; p < MIN((g + 1) * c->cfg.group, c->nchan); p++) {
      const Ch *h = &c->ch[chan_at(c, p)];
      if (h->steered && h->sig_a > 0 && h->sig_b > 0) {
        c->qs[m].p = 10.0 * log10(h->sig_b / h->sig_a);
        c->qs[m].ch = p;
        m++;
      }
    }
    if (m >= REF_MIN_N) {
      qsort(c->qs, m, sizeof(Quiet), cmp_quiet);
      const double med = m & 1 ? c->qs[m / 2].p : 0.5 * (c->qs[m / 2 - 1].p + c->qs[m / 2].p);
      if (!(c->ba_g_s[g] > 0)) { c->ba_g[g] = med; } else { c->ba_g[g] += a_ref * (med - c->ba_g[g]); }
      c->ba_g_s[g] += tick_s;
      c->ba_g_idle_s[g] = 0;
    } else if (c->ba_g_s[g] > 0 && (c->ba_g_idle_s[g] += tick_s) > REF_IDLE_S) {
      c->ba_g_s[g] = 0;
    }
    const Cov *r = &c->grp[g];
    if (!(r->r11 > 0 && r->r22 > 0))
      continue;
    double ba;
    if (c->ba_g_s[g] >= REF_MIN_S) {
      ba = c->ba_g[g];
    } else if (c->ba_s >= REF_MIN_S) {
      ba = c->ba_db;
    } else {
      continue;
    }
    const double d = ba + 10.0 * log10(r->r11 / r->r22);
    if (d > REF_HYST_DB) { c->ref_b[g] = 1; } else if (d < -REF_HYST_DB) { c->ref_b[g] = 0; }
  }
  c->updates++;
}

gboolean skim_combiner_chan_info(const SkimCombiner *c, guint chan,
                                 SkimCombinerChanInfo *out) {
  if (!c || chan >= c->nchan)
    return FALSE;
  const Ch *h = &c->ch[chan];
  out->ca[0] = (float)creal(h->c1[0]);
  out->ca[1] = (float)cimag(h->c1[0]);
  out->cb[0] = (float)creal(h->c1[1]);
  out->cb[1] = (float)cimag(h->c1[1]);
  out->steered = h->steered;
  out->drop_db = c->updates ? h->drop_db : NAN;
  out->share_b = h->share_b;
  out->drop_est_db = c->updates ? h->drop_est_db : NAN;
  out->gain_est_db = h->gain_est_db;
  out->align = h->align;
  out->sig_phase_deg = h->sig_deg;
  out->layer2 = h->layer2;
  out->sig_a = h->sig_a;
  out->sig_b = h->sig_b;
  out->noise_a = h->nse_a;
  out->noise_b = h->nse_b;
  out->gain_db = h->gain_app_db;
  out->manual = h->manual;
  out->manual_gain_db = h->man_g_db;
  out->manual_phase_deg = h->man_ph_deg;
  out->ref_b = h->ref != 0;
  out->corr = h->corr;
  out->meas = h->meas;
  for (int s = 0; s < 3; s++) { out->meas_snr_db[s] = h->meas_snr[s]; }
  out->meas_gain_db = h->meas_gain_db;
  out->meas_gain_a_db = h->meas_gain_a_db;
  out->meas_ab_db = h->meas_ab_db;
  out->guard = h->guard_s > 0;
  /* what that weight is: a hand-set one; one antenna alone (the other's
   * coefficient is zero — the mode, the guard, the better antenna by the
   * estimates, nobody held and no null); else both antennas, with the
   * noise's correlation (a null: MVDR) or without (MRC) */
  const double pa = creal(h->c1[0] * conj(h->c1[0])), pb = creal(h->c1[1] * conj(h->c1[1]));
  out->how = c->cfg.mode == SKIM_PHASE_FIXED || manual_on(c, h) ? SKIM_PHASE_HOW_FIXED
             : pb <= 1e-9 * pa ? SKIM_PHASE_HOW_A
             : pa <= 1e-9 * pb ? SKIM_PHASE_HOW_B
             : h->corr ? SKIM_PHASE_HOW_MVDR : SKIM_PHASE_HOW_MRC;
  return TRUE;
}

gboolean skim_combiner_band_coef(const SkimCombiner *c, guint chan, float ca[2], float cb[2]) {
  if (!c || chan >= c->nchan)
    return FALSE;
  const Ch *h = &c->ch[chan];
  ca[0] = (float)creal(h->bw[0]);
  ca[1] = (float)cimag(h->bw[0]);
  cb[0] = (float)creal(h->bw[1]);
  cb[1] = (float)cimag(h->bw[1]);
  return TRUE;
}

gboolean skim_combiner_digi_coef(const SkimCombiner *c, guint chan, float ca[2], float cb[2]) {
  if (!c || chan >= c->nchan)
    return FALSE;
  const Ch *h = &c->ch[chan];
  ca[0] = (float)creal(h->bd[0]);
  ca[1] = (float)cimag(h->bd[0]);
  cb[0] = (float)creal(h->bd[1]);
  cb[1] = (float)cimag(h->bd[1]);
  return TRUE;
}

guint skim_combiner_groups(const SkimCombiner *c) { return c->ngroup; }

guint skim_combiner_group_of(const SkimCombiner *c, guint chan) {
  return chan < c->nchan ? pos_of(c, chan) / c->cfg.group : 0;
}

double skim_combiner_coherence(const SkimCombiner *c, guint group) {
  return group < c->ngroup ? c->coh[group] : NAN;
}

gboolean skim_combiner_group_ref_b(const SkimCombiner *c, guint group) {
  return group < c->ngroup && c->ref_b[group] != 0;
}

double skim_combiner_ref_ba_db(const SkimCombiner *c) {
  return c->ba_s >= REF_MIN_S ? c->ba_db : NAN;
}

gboolean skim_combiner_null_weight(const SkimCombiner *c, double *gain_db, double *phase_deg,
                                   double *coh) {
  if (!c || !c->grp_ok)
    return FALSE;
  cplx num = 0;
  double den = 0, cw = 0, cs = 0;
  for (guint g = 0; g < c->ngroup; g++) {
    const Cov *r = &c->grp[g];
    if (!(r->r11 > 0 && r->r22 > 0) || isnan(c->coh[g]))
      continue;
    num += c->coh[g] * (-r->r12 / r->r22);
    den += c->coh[g];
    cs += c->coh[g] * c->coh[g];
    cw += c->coh[g];
  }
  if (!(den > 0) || !(cabs(num) > 0))
    return FALSE;
  const cplx cb = num / den;
  *gain_db = 20.0 * log10(cabs(cb));
  *phase_deg = carg(cb) * 180.0 / G_PI;
  *coh = cw > 0 ? cs / cw : 0.0;
  return TRUE;
}

gboolean skim_combiner_group_corr(const SkimCombiner *c, guint group) {
  return group < c->ngroup && c->cfg.mode == SKIM_PHASE_AUTO && c->corr_on[group];
}

gboolean skim_combiner_group_info(const SkimCombiner *c, guint group, SkimCombinerGroupInfo *out) {
  memset(out, 0, sizeof(*out));
  out->coherence = out->ba_db = out->noise_ab_db = NAN;
  if (!c || group >= c->ngroup)
    return FALSE;
  out->coherence = c->coh[group];
  out->ref_b = c->ref_b[group] != 0;
  out->corr = c->cfg.mode == SKIM_PHASE_MVDR || (c->cfg.mode == SKIM_PHASE_AUTO && c->corr_on[group]);
  if (c->ba_g_s[group] >= REF_MIN_S) { out->ba_db = c->ba_g[group]; }
  const Cov *r = &c->grp[group];
  if (c->grp_ok && r->r11 > 0 && r->r22 > 0) { out->noise_ab_db = 10.0 * log10(r->r11 / r->r22); }
  return TRUE;
}
