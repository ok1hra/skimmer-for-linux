/* decode_rtty_deep.c — see decode_rtty_deep.h.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "decode_rtty_deep.h"

#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "drtty_front.h"
#include "drtty_kernel.h"
#include "drtty_merge.h"
#include "nn_pool.h"
#include "rtty_pairscan.h"

#define RATE        SKIM_DRTTY_IQ_RATE          /* 800 S/s                       */
#define RING_S      16.0                        /* IQ kept: a window + lag       */
#define WIN_FRAMES  1601                        /* 12 s: e04's window            */
#define WIN_IQ      (SKIM_DRTTY_IQ_WIN + SKIM_DRTTY_IQ_HOP * (WIN_FRAMES - 1)) /* 9624 */
#define GRID        (2 * SKIM_DRTTY_IQ_HOP)     /* 12 IQ samples = one output frame */
#define LEAD_S      1.0                         /* IQ before the acquisition     */
#define EDGE        1600                        /* the merger's edge guard (model samples) */
#define TOL         (0.45 * 7.5 / 45.45 * SKIM_DRTTY_RATE)
#define BREAK       "\xC2\xB7 "                 /* "· " an over's end, as RTTY's */
#define CENTRE_LIM  (0.5 * SKIM_RTTY_DEEP_CHAN_HZ + 20.0)
#define QUIET_S     10.0                        /* no new pair after a window read nothing, */
#define QUIET_MAX_S 60.0                        /* … doubling while that repeats, to this    */
#define REV_Q       20.0                        /* reversed tried on a pair this strong (13 dB) */
#define POL_HZ      20.0                        /* a pair back within this keeps its polarity … */
#define POL_S       600.0                       /* … this long */
#define EMPTY_END   2                           /* windows of nothing in a row end a pair */

static double  g_hop_s = 8.0;
static GMutex  g_stats_lock;
static SkimRttyDeepStats g_stats;

/* tunables (SKIM_DRTTY_*: the switches table) */
typedef struct {
  gboolean sync, debug;
  double   acq, rel, rel_s;
  double   first_s;                 /* the first window this long after the acquisition */
} Tune;
static Tune  g_tune;
static gsize g_tune_once;

static double env_d(const char *name, double def, double lo, double hi) {
  const char *v = g_getenv(name);
  if (!v || !*v) { return def; }
  const double x = g_ascii_strtod(v, NULL);
  return x >= lo && x <= hi ? x : def;
}

static void tune_init(void) {
  if (!g_once_init_enter(&g_tune_once)) { return; }
  const char *s = g_getenv("SKIM_DRTTY_SYNC");
  g_tune.sync = s && *s && strcmp(s, "0") != 0;
  const char *dbg = g_getenv("SKIM_DRTTY_DEBUG");
  g_tune.debug = dbg && *dbg && strcmp(dbg, "0") != 0;
  g_tune.acq = env_d("SKIM_DRTTY_ACQ", 5.0, 1.5, 100.0);    /* weaker tone 7 dB over the median */
  g_tune.rel = env_d("SKIM_DRTTY_REL", 2.5, 1.0, 100.0);
  g_tune.rel_s = env_d("SKIM_DRTTY_REL_S", 3.0, 0.2, 30.0); /* the hangover */
  /* 4 s: waiting for the hop (one window for a short over) cost more on
   * JARTS 40 m — fewer windows, longer ones (1:47 against 1:38 CPU for 2 min) */
  g_tune.first_s = env_d("SKIM_DRTTY_FIRST", 4.0, 2.0, 12.0);
  const double h = env_d("SKIM_DRTTY_HOP", 0.0, 4.0, 10.5);
  if (h > 0) { g_hop_s = h; }
  g_once_init_leave(&g_tune_once, 1);
}

void skim_decode_rtty_deep_set_hop(double s) {
  if (s >= 4.0 && s <= 10.5) { g_hop_s = s; }
}

double skim_decode_rtty_deep_hop(void) {
  tune_init();
  return g_hop_s;
}

gboolean skim_decode_rtty_deep_available(const char **why) {
  const char *e = NULL;
  const gboolean ok = skim_drtty_net_shared(&e) != NULL;
  if (why) { *why = ok ? NULL : e; }
  return ok;
}

void skim_decode_rtty_deep_stats(SkimRttyDeepStats *out) {
  g_mutex_lock(&g_stats_lock);
  *out = g_stats;
  g_mutex_unlock(&g_stats_lock);
}

/* ---- a window's run: on a worker, or inline ---------------------------------- */

/* A channel's mailbox, shared with its queued window (the channel can go
 * while the window runs). */
typedef struct {
  gint     ref, dying;
  GMutex   lock;
  gboolean ready;
  float   *logp;
  guint    T1;
} Box;

typedef struct {
  Box     *box;
  float   *tile;                   /* [T][13], normalised */
  guint    T;
} Job;

static Box *box_new(void) {
  Box *b = g_new0(Box, 1);
  b->ref = 1;
  g_mutex_init(&b->lock);
  return b;
}

static void box_unref(Box *b) {
  if (!b || !g_atomic_int_dec_and_test(&b->ref)) { return; }
  g_mutex_clear(&b->lock);
  g_free(b->logp);
  g_free(b);
}

static gint64 thread_cpu_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return (gint64)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void job_run(gpointer data) {
  Job *j = data;
  if (!g_atomic_int_get(&j->box->dying)) {
    const SkimDrttyNet *net = skim_drtty_net_shared(NULL);
    const guint T1 = skim_drtty_output_frames(j->T);
    float *lp = g_new(float, (gsize)T1 * SKIM_DRTTY_CLASSES);
    const gint64 c0 = thread_cpu_ns();
    skim_drtty_net_run(net, j->tile, j->T, lp, SKIM_DCW4_ISA_AUTO);
    const gint64 dc = thread_cpu_ns() - c0;
    g_mutex_lock(&j->box->lock);
    g_free(j->box->logp);
    j->box->logp = lp;
    j->box->T1 = T1;
    j->box->ready = TRUE;
    g_mutex_unlock(&j->box->lock);
    g_mutex_lock(&g_stats_lock);
    g_stats.windows++;
    g_stats.cpu_ns += (guint64)dc;
    g_mutex_unlock(&g_stats_lock);
  }
  box_unref(j->box);
  g_free(j->tile);
  g_free(j);
}

/* ---- a channel ------------------------------------------------------------------ */

typedef struct {
  gboolean          ok;              /* the rate is 800 S/s                 */
  SkimRttyPairScan *ps;
  float complex    *ring;
  guint             ring_n;
  gint64            total;           /* IQ samples seen                     */

  gboolean active, releasing;        /* a pair's episode; its pair let go   */
  gint64   anchor;                   /* the episode's first IQ sample       */
  gint64   last_end;                 /* the last window's end (IQ sample)   */
  gint64   rel_at;                   /* where the pair was let go           */
  int      polarity;                 /* −1 not chosen, 0 normal, 1 reversed */
  int      last_pol;                 /* the last pair's: polarity, centre, until */
  double   last_pol_hz;
  gint64   last_pol_until;
  gint64   quiet_until;              /* no new pair before this IQ sample   */
  double   quiet_s;                  /* the next rest (doubles, text resets) */
  gboolean tried_rev;                /* this pair: reversed tried already,  */
  gboolean rev_trial;                /* … its first window in flight now,   */
  guint    norm_hi;                  /* … against normal's sure tokens      */
  guint    empty;                    /* windows of nothing in a row         */
  SkimDrttyMerge *merge;
  SkimDrttyIta2   ita2;
  guint32  wins;

  Box     *box;
  gboolean inflight, in_final;
  gint64   in_s;                     /* the window in flight: first IQ sample */
  guint    in_T;

  GString *outq;                     /* text not yet handed out             */
  gboolean emitted, last_was_sp, counted;
  double   conf_sum;
  guint    conf_n;
  double   freq_hz;
} Deep;

static gpointer deep_new(double rate) {
  tune_init();
  Deep *d = g_new0(Deep, 1);
  d->ok = fabs(rate - RATE) < 0.5;
  if (!d->ok) {
    g_warning("rtty-deep: a channel of %.1f S/s — the engine needs %.0f (a %.0f Hz bank)", rate,
              RATE, SKIM_RTTY_DEEP_CHAN_HZ);
  }
  const SkimRttyPairScanCfg cfg = { RATE, 128, 32, g_tune.acq, g_tune.rel, g_tune.rel_s, CENTRE_LIM };
  d->ps = skim_rtty_pairscan_new(&cfg);
  d->ring_n = (guint)(RING_S * RATE);
  d->ring = g_new0(float complex, d->ring_n);
  d->polarity = -1;
  d->last_pol = -1;
  d->quiet_s = QUIET_S;
  d->outq = g_string_new(NULL);
  d->box = box_new();
  return d;
}

static void deep_free(gpointer state) {
  Deep *d = state;
  if (!d) { return; }
  g_atomic_int_set(&d->box->dying, 1);
  box_unref(d->box);
  if (d->counted) {
    g_mutex_lock(&g_stats_lock);
    g_stats.pairs--;
    g_mutex_unlock(&g_stats_lock);
  }
  skim_rtty_pairscan_free(d->ps);
  skim_drtty_merge_free(d->merge);
  g_string_free(d->outq, TRUE);
  g_free(d->ring);
  g_free(d);
}

static void count_pair(Deep *d, gboolean on) {
  if (d->counted == on) { return; }
  d->counted = on;
  g_mutex_lock(&g_stats_lock);
  if (on) { g_stats.pairs++; } else { g_stats.pairs--; }
  g_mutex_unlock(&g_stats_lock);
}

/* IQ [s, s + n) out of the ring (s within the last ring_n samples) */
static void ring_copy(const Deep *d, gint64 s, guint n, float complex *out) {
  for (guint i = 0; i < n; i++) { out[i] = d->ring[(guint)((s + i) % d->ring_n)]; }
}

/* the tile of one polarity, normalised */
static float *make_tile(const float complex *iq, guint n, double centre, gboolean reversed,
                        guint *T) {
  float *tile = g_new(float, (gsize)WIN_FRAMES * SKIM_DRTTY_BINS);
  *T = skim_drtty_tile_from_iq(iq, n, centre, reversed, WIN_FRAMES, tile);
  skim_drtty_normalize(tile, *T);
  return tile;
}

/* A window ending at `end` (IQ sample), started on the episode's grid. */
static void submit(Deep *d, gint64 end, gboolean final) {
  gint64 s = MAX(d->anchor, end - WIN_IQ);
  s = d->anchor + (s - d->anchor) / GRID * GRID;
  const guint n = (guint)MIN((gint64)WIN_IQ, end - s);
  if (n < (guint)(SKIM_DRTTY_IQ_WIN + SKIM_DRTTY_IQ_HOP)) { return; }
  float complex *iq = g_new(float complex, n);
  ring_copy(d, s, n, iq);
  const double centre = skim_rtty_pairscan_centre(d->ps);
  Job *j = g_new0(Job, 1);
  /* a pair of no polarity yet is read normal (nearly every station);
   * reversed only when that read nothing on a strong pair (collect) */
  j->tile = make_tile(iq, n, centre, d->polarity == 1, &j->T);
  g_free(iq);
  g_atomic_int_inc(&d->box->ref);
  j->box = d->box;
  d->inflight = TRUE;
  d->in_final = final;
  d->in_s = s;
  d->in_T = j->T;
  d->last_end = s + SKIM_DRTTY_IQ_WIN + SKIM_DRTTY_IQ_HOP * (j->T - 1);
  if (g_tune.sync) {
    job_run(j);
  } else {
    skim_nn_pool_push(job_run, j);
  }
}

/* the tokens of a window above a score */
static guint above(const GArray *tok, float p) {
  guint n = 0;
  for (guint i = 0; i < tok->len; i++) { n += g_array_index(tok, SkimDrttyToken, i).score > p; }
  return n;
}

/* the pair's windows again from its start, in another polarity */
static void restart_as(Deep *d, int polarity) {
  d->polarity = polarity;
  g_clear_pointer(&d->merge, skim_drtty_merge_free);
  d->last_end = d->anchor;
  d->wins = 0;
  d->empty = 0;
}

static void put_char(Deep *d, char c, float score) {
  if (c == '\n' || c == '\r') { c = ' '; }
  if (c == '\a' || c == '\0') { return; }
  if (c == ' ') {
    if (d->last_was_sp) { return; }
    d->last_was_sp = TRUE;
  } else {
    d->last_was_sp = FALSE;
  }
  g_string_append_c(d->outq, c);
  d->emitted = TRUE;
  d->conf_sum += score;
  d->conf_n++;
}

static void take_tokens(Deep *d, GArray *done) {
  for (guint i = 0; i < done->len; i++) {
    const SkimDrttyToken *t = &g_array_index(done, SkimDrttyToken, i);
    put_char(d, skim_drtty_ita2_step(&d->ita2, t->code), t->score);
  }
}

#define DBG(d, fmt, ...) do { if (g_tune.debug) { \
    fprintf(stderr, "drtty %.0f Hz +%.0f t=%.1f: " fmt "\n", (d)->freq_hz, \
            skim_rtty_pairscan_centre((d)->ps), (d)->total / RATE, __VA_ARGS__); } } while (0)

static void episode_end(Deep *d) {
  DBG(d, "end after %u windows, %s", d->wins, d->emitted ? "text" : "no text");
  if (d->merge) {
    GArray *done = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
    skim_drtty_merge_finish(d->merge, -1, done);
    take_tokens(d, done);
    g_array_free(done, TRUE);
  }
  g_clear_pointer(&d->merge, skim_drtty_merge_free);
  if (d->emitted) {
    g_string_append(d->outq, BREAK);
    d->last_was_sp = TRUE;
  }
  if (d->polarity >= 0) {             /* the station may come back: keep its polarity */
    d->last_pol = d->polarity;
    d->last_pol_hz = skim_rtty_pairscan_centre(d->ps);
    d->last_pol_until = d->total + (gint64)(POL_S * RATE);
  }
  d->emitted = FALSE;
  d->active = d->releasing = FALSE;
  d->polarity = -1;
  d->empty = 0;
  count_pair(d, FALSE);
}

/* the window in flight came back */
static void collect(Deep *d) {
  g_mutex_lock(&d->box->lock);
  if (!d->box->ready) {
    g_mutex_unlock(&d->box->lock);
    return;
  }
  float *lp = d->box->logp;
  const guint T1 = d->box->T1;
  d->box->logp = NULL;
  d->box->ready = FALSE;
  g_mutex_unlock(&d->box->lock);
  d->inflight = FALSE;
  if (!d->merge) {
    d->merge = skim_drtty_merge_new(EDGE, TOL);
    d->ita2 = (SkimDrttyIta2){ FALSE, TRUE };
  }
  GArray *tok = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  GArray *done = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  const gint64 start = 4 * d->in_s + 2 * SKIM_DRTTY_HOP;   /* frame 0's centre, model samples */
  skim_drtty_tokens(lp, T1, start, d->wins++, tok);
  const guint ntok = tok->len, conf = above(tok, 0.5f), hi = above(tok, 0.9f);
  DBG(d, "window %u polarity %d: %u tokens, %u over 0.5, %u over 0.9", d->wins - 1, d->polarity,
      ntok, conf, hi);
  skim_drtty_merge_push(d->merge, start, (gint64)(d->in_T - 1) * SKIM_DRTTY_HOP,
                        (const SkimDrttyToken *)tok->data, tok->len, done);
  take_tokens(d, done);
  g_array_free(tok, TRUE);
  g_array_free(done, TRUE);
  g_free(lp);
  d->empty = conf ? 0 : d->empty + 1;
  /* The polarity: a pair is read normal first (nearly every station). In
   * the wrong polarity the network still finds tokens, but unsure ones —
   * the right one reads nearly all over 0.9 (synthetic: 19 of 19 against 8
   * of 16). A strong pair read so (or not at all) is tried reversed, and
   * the polarity with more sure tokens is the pair's. */
  if (d->rev_trial) {
    d->rev_trial = FALSE;
    if (hi <= d->norm_hi) {
      DBG(d, "reversed no better (%u against %u): normal", hi, d->norm_hi);
      restart_as(d, 0);
      return;
    }
    DBG(d, "reversed (%u sure tokens against %u)", hi, d->norm_hi);
  } else if (d->polarity < 0) {
    if ((conf == 0 || hi < 0.8 * ntok) && !d->tried_rev && !d->in_final &&
        skim_rtty_pairscan_q(d->ps) >= REV_Q) {
      DBG(d, "%s", "unsure normal on a strong pair: trying reversed");
      d->tried_rev = d->rev_trial = TRUE;
      d->norm_hi = hi;
      restart_as(d, 1);
      return;
    }
    if (conf) {
      d->polarity = 0;
      d->quiet_s = QUIET_S;
    }
  }
  if (d->in_final) {
    episode_end(d);
  } else if (!conf && !d->emitted) {
    /* the network is the squelch: a pair it reads nothing in is not RTTY
     * (or not readable) — let it go, and the channel rest a while */
    DBG(d, "%s", "nothing read: let go");
    d->polarity = -1;               /* not a station's polarity */
    episode_end(d);
    d->quiet_until = d->total + (gint64)(d->quiet_s * RATE);
    d->quiet_s = MIN(2.0 * d->quiet_s, QUIET_MAX_S);
  } else if (d->empty >= EMPTY_END) {
    episode_end(d);                 /* the station stopped: no windows of silence */
  }
}

static void schedule(Deep *d) {
  if (d->inflight || !d->active) { return; }
  if (d->releasing) {
    if (d->rel_at > d->last_end) {
      submit(d, d->rel_at, TRUE);
    } else {
      episode_end(d);
    }
    return;
  }
  const gint64 hop = MAX((gint64)GRID, (gint64)llround(g_hop_s * RATE / GRID) * GRID);
  if (d->last_end == d->anchor) {   /* the episode's first window */
    if (d->total - d->anchor >= (gint64)(g_tune.first_s * RATE)) { submit(d, d->total, FALSE); }
  } else if (d->total - d->last_end >= hop) {
    submit(d, d->total, FALSE);
  }
}

static gboolean deep_process(gpointer state, const float *iq, guint n, SkimDecode *out) {
  Deep *d = state;
  out->text[0] = '\0';
  out->pane_own = FALSE;
  if (!d->ok) { return FALSE; }
  if (d->inflight) { collect(d); }
  /* the pair finder, sample-exact enough: its events land at a sample */
  guint at = 0;
  const guint ev = skim_rtty_pairscan_push(d->ps, iq, n, &at);
  for (guint i = 0; i < n; i++) {
    d->ring[(guint)((d->total + i) % d->ring_n)] = iq[2 * i] + I * iq[2 * i + 1];
  }
  const gint64 ev_at = d->total + at;
  d->total += n;
  if ((ev & SKIM_RTTY_PS_RELEASED) && d->active) {
    d->releasing = TRUE;
    d->rel_at = ev_at;
  }
  if (skim_rtty_pairscan_acquired(d->ps) && (d->active || d->total >= d->quiet_until)) {
    if (!d->active) {
      d->active = TRUE;
      d->anchor = MAX((gint64)0, MAX(ev_at - (gint64)(LEAD_S * RATE), d->total - (gint64)d->ring_n));
      d->last_end = d->anchor;
      d->wins = 0;
      d->empty = 0;
      d->tried_rev = d->rev_trial = FALSE;
      d->polarity = d->last_pol >= 0 && d->total < d->last_pol_until &&
                    fabs(skim_rtty_pairscan_centre(d->ps) - d->last_pol_hz) <= POL_HZ
                        ? d->last_pol : -1;
      count_pair(d, TRUE);
      DBG(d, "acquired, q %.1f", skim_rtty_pairscan_q(d->ps));
    }
    d->releasing = FALSE;          /* back before the last window: one episode */
  }
  schedule(d);
  /* inline: the window ran in submit; take it (and a final one after it) now */
  for (int k = 0; k < 3 && d->inflight && g_tune.sync; k++) {
    collect(d);
    schedule(d);
  }
  if (d->outq->len == 0) { return FALSE; }
  const gsize k = MIN(d->outq->len, (gsize)SKIM_DECODE_TEXT_MAX - 1);
  /* do not split a UTF-8 sequence (the break mark) */
  gsize cut = k;
  while (cut > 0 && cut < d->outq->len && ((guchar)d->outq->str[cut] & 0xC0) == 0x80) { cut--; }
  memcpy(out->text, d->outq->str, cut);
  out->text[cut] = '\0';
  g_string_erase(d->outq, 0, (gssize)cut);
  out->confidence = d->conf_n ? CLAMP(d->conf_sum / d->conf_n, 0.0, 1.0) : 0.0;
  d->conf_sum = 0;
  d->conf_n = 0;
  out->freq_offset_hz = skim_rtty_pairscan_centre(d->ps);
  out->speed = 45.45;
  out->snr_db = 10.0 * log10(MAX(skim_rtty_pairscan_q(d->ps), 1.0));
  return cut > 0;
}

static double deep_level(gpointer state) {
  const Deep *d = state;
  return sqrt(MAX(skim_rtty_pairscan_level(d->ps), 0.0));
}

static double deep_tone_offset_hz(gpointer state) {
  const Deep *d = state;
  return skim_rtty_pairscan_acquired(d->ps) ? skim_rtty_pairscan_centre(d->ps) : 0.0;
}

static void deep_set_freq(gpointer state, double freq_hz) { ((Deep *)state)->freq_hz = freq_hz; }

/* TX hold resume: the IQ around the gap is not one signal — a window across
 * it would read a seam; the pair's episode starts again after it (the
 * acquisition layer survives, as the classic engine's). */
static void deep_resync(gpointer state) {
  Deep *d = state;
  if (!d || !d->active) { return; }
  if (d->inflight) {
    /* its result is for the IQ before the gap: let it land, then forget it */
    g_atomic_int_set(&d->box->dying, 1);
    box_unref(d->box);
    d->box = box_new();
    d->inflight = FALSE;
  }
  g_clear_pointer(&d->merge, skim_drtty_merge_free);
  d->anchor = d->last_end = d->total;
  d->wins = 0;
}

static gboolean deep_held_pair(gpointer state, double *centre_hz) {
  const Deep *d = state;
  if (!skim_rtty_pairscan_acquired(d->ps) || !d->emitted) { return FALSE; }
  *centre_hz = skim_rtty_pairscan_centre(d->ps);
  return TRUE;
}

const SkimDecodeBackend *skim_decode_rtty_deep(void) {
  static const SkimDecodeBackend backend = {
    .name           = "rtty-deep",
    .channel_new    = deep_new,
    .channel_free   = deep_free,
    .process        = deep_process,
    .level          = deep_level,
    .tone_offset_hz = deep_tone_offset_hz,
    .set_freq       = deep_set_freq,
    .resync         = deep_resync,
    .held_pair      = deep_held_pair,
  };
  return &backend;
}
