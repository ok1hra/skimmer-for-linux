/* decode_cw_v4.c — see decode_cw_v4.h.
 *
 * The channel's front end, gate, SNR and stitcher glue follow SDRIAK's
 * DeepCW v2 channel (decode_deepcw2.cpp, bubnikv/sdriak 850a08d), whose
 * front end is the DeepCW v1 backend's (decode_deepcw.c here, OK1BR) and
 * whose SNR is OK1BR 4db0483 (gh#27). What is CW v4's own: words held
 * until they close, the call reader on them, the over break, the event
 * queue, the worker pool and its load counters.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#include "decode_cw_v4.h"
#include "callev.h"
#include "callsign.h"
#include "dcw4_callread.h"
#include "dcw4_kernel.h"
#include "dcw4_stitch.h"
#include "nn_pool.h"
#include "snr_meter.h"

#include <gio/gio.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define KEEP     11          /* channel bins −5..+5 */
#define HALF     5
#define BIN_HZ   12.5
#define STRIDE   2           /* input frames per output frame */
#define NC       SKIM_DCW4_CLASSES
#define BREAK_MARK "\xC2\xB7 "          /* "· " the over break (v1, v3)  */
#define CALL_MARGIN_F 4                 /* output frames around a word    */
/* a word's dit from its text: the channel's last words of the same speed
 * are pooled (word_dit_text) */
#define DIT_POOL_N 6
#define DIT_POOL_S 20.0
typedef struct { double span, units; gint64 end; } DitWord;   /* input frames, dits, output frame */
#define JOIN_GAP_S    1.0               /* a torn call's pieces at most   */

/* ---- switches --------------------------------------------------------------- */

typedef struct {
  double gate_db;
  gboolean sync, draft, callread;
  int    debug, workers;
  double drop_p, break_s, call_sep;
  SkimDcw4StitchConfig stitch;
} Tune;

static Tune  g_tune;
static gsize g_tune_once;
static guint g_workers_cfg;            /* skim_decode_cw_v4_set_workers */

static double env_d(const char *name, double dflt) {
  const char *v = g_getenv(name);
  return v && *v ? g_ascii_strtod(v, NULL) : dflt;
}

static void tune_init(void) {
  if (!g_once_init_enter(&g_tune_once)) { return; }
  Tune *t = &g_tune;
  skim_dcw4_stitch_config_default(&t->stitch);
  t->gate_db = env_d("SKIM_DCW4_GATE_DB", 6.0);
  t->sync = env_d("SKIM_DCW4_SYNC", 0) != 0;
  t->draft = env_d("SKIM_DCW4_DRAFT", 1) != 0;
  t->callread = env_d("SKIM_DCW4_CALLREAD", 1) != 0;
  t->debug = (int)env_d("SKIM_DCW4_DEBUG", 0);
  t->workers = (int)env_d("SKIM_DCW4_WORKERS", 0);
  t->drop_p = CLAMP(env_d("SKIM_DCW4_DROP_P", 0.0), 0.0, 1.0);
  t->break_s = MAX(env_d("SKIM_DCW4_BREAK", 3.0), 0.5);
  t->call_sep = env_d("SKIM_DCW4_CALL_SEP", 2.0);
  t->stitch.step_s = CLAMP(env_d("SKIM_DCW4_STEP", t->stitch.step_s), 0.25, 8.0);
  t->stitch.left_context_s = CLAMP(env_d("SKIM_DCW4_LEFT", t->stitch.left_context_s), 0.0, 8.0);
  t->stitch.freeze_guard_s = CLAMP(env_d("SKIM_DCW4_GUARD", t->stitch.freeze_guard_s), 0.5, 6.0);
  g_once_init_leave(&g_tune_once, 1);
}

/* ---- SKIM_DCW4_WTAP: every word as an event, for the evidence extractor ------- */

/* One JSON line a word that reaches the extractor: its frames, each
 * character's posterior and span, the word's own level, offset and speed
 * (measured on its keyed frames only, not the 6 s window's), and the
 * stitched log-posterior rows over the word ± CALL_MARGIN_F, quantized
 * (q = round(−4·logp), 0..254, 255 = row gone). Written when the word
 * leaves the decoder, with d0/d1 = how long ago (s) it started/ended;
 * the pipeline maps the id to its stream time and slot (pipeline.c,
 * "<WTAP>.map"). Off by default: the text out is the same either way. */
static FILE  *g_wtap;
static GMutex g_wtap_lock;
static gsize  g_wtap_once;
static guint64 g_wtap_id;
static char  *g_wtap_path;             /* skim_decode_cw_v4_set_wtap's       */

void skim_decode_cw_v4_set_wtap(const char *path) {
  g_free(g_wtap_path);
  g_wtap_path = g_strdup(path);
}

static gboolean wtap_on(void) {
  if (g_once_init_enter(&g_wtap_once)) {
    const char *path = g_getenv("SKIM_DCW4_WTAP");
    const gboolean set = !(path && *path) && g_wtap_path;
    if (set) { path = g_wtap_path; }
    if (path && *path) {
      g_wtap = fopen(path, set ? "a" : "w");
      if (!g_wtap) { g_warning("cw-v4: SKIM_DCW4_WTAP %s: cannot write", path); }
      else if (set) { setvbuf(g_wtap, NULL, _IOLBF, 0); }   /* a restart execs: nothing waits in a buffer */
    }
    g_once_init_leave(&g_wtap_once, 1);
  }
  return g_wtap != NULL;
}

/* The evidence extractor (callev.h) reads the same record: a pipeline that
 * runs it asks for words (skim_decode_cw_v4_words), and each word that
 * leaves the decoder waits here under its id (SkimDecode.word_id) until the
 * pipeline takes it — parsed from the dump's very line, so a live run, the
 * dump's replay (ionospotter-callev-replay) and the prototype read one word the
 * same. One a band's slot never takes (a decode the pipeline drops) goes
 * after WORDS_TTL_S. */
#define WORDS_TTL_S 60
static gint        g_words_on;
static GHashTable *g_words;            /* id → Parked                       */

typedef struct {
  SkimCallevWord *w;
  gint64          at;                  /* monotonic µs                      */
} Parked;

static void parked_free(gpointer p) {
  Parked *k = p;
  skim_callev_word_free(k->w);
  g_free(k);
}

void skim_decode_cw_v4_words(gboolean on) {
  g_mutex_lock(&g_wtap_lock);
  if (on) {
    g_words_on++;
    if (!g_words) { g_words = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, parked_free); }
  } else if (g_words_on > 0) {
    g_words_on--;
  }
  g_mutex_unlock(&g_wtap_lock);
}

SkimCallevWord *skim_decode_cw_v4_take_word(guint64 id) {
  SkimCallevWord *w = NULL;
  g_mutex_lock(&g_wtap_lock);
  if (g_words && id) {
    gint64 k = (gint64)id;
    Parked *pk = g_hash_table_lookup(g_words, &k);
    if (pk) {
      w = pk->w;
      pk->w = NULL;
      g_hash_table_remove(g_words, &k);
    }
  }
  g_mutex_unlock(&g_wtap_lock);
  return w;
}

static gboolean words_on(void) { return g_atomic_int_get(&g_words_on) > 0; }

/* ---- the worker pool ---------------------------------------------------------- */

/* A channel's mailbox: shared with its queued window, so the channel can
 * go while the window runs. */
typedef struct {
  gint     ref;
  gint     dying;
  GMutex   lock;
  gboolean ready;
  float   *logp;
  guint    To;
  gint64   s;
} Box;

typedef struct {
  Box    *box;
  float  *tile;
  guint   T;
  gint64  s;
  gint64  queued_us;
} Job;

static GMutex       g_stats_lock;
static SkimCwV4Stats g_stats;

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
  const double wait_ms = (g_get_monotonic_time() - j->queued_us) / 1000.0;
  if (!g_atomic_int_get(&j->box->dying)) {
    const SkimDcw4Net *net = skim_dcw4_net_shared(NULL);
    const guint To = skim_dcw4_output_frames(j->T);
    float *logp = g_new(float, (gsize)To * NC);
    const gint64 c0 = thread_cpu_ns();
    skim_dcw4_net_run(net, j->tile, j->T, logp, SKIM_DCW4_ISA_AUTO);
    const gint64 dc = thread_cpu_ns() - c0;
    g_mutex_lock(&j->box->lock);
    g_free(j->box->logp);
    j->box->logp = logp;
    j->box->To = To;
    j->box->s = j->s;
    j->box->ready = TRUE;
    g_mutex_unlock(&j->box->lock);
    g_mutex_lock(&g_stats_lock);
    g_stats.windows++;
    g_stats.cpu_ns += (guint64)dc;
    g_stats.wait_max_ms = MAX(g_stats.wait_max_ms, wait_ms);
    g_mutex_unlock(&g_stats_lock);
  }
  box_unref(j->box);
  g_free(j->tile);
  g_free(j);
}


static guint workers_wanted(void) {
  tune_init();
  if (g_tune.workers > 0) { return (guint)MIN(g_tune.workers, 256); }
  if (g_workers_cfg > 0) { return MIN(g_workers_cfg, 256u); }
  return MAX(g_get_num_processors() / 2, 1u);
}

/* [decode] v4_workers sizes the shared pool, the DeepRTTY engine's too */
void skim_decode_cw_v4_set_workers(guint n) {
  g_workers_cfg = n;
  skim_nn_pool_set_workers(workers_wanted());
}

/* The shared pool (nn_pool.c) takes CW v4's knobs: [decode] v4_workers,
 * SKIM_DCW4_WORKERS. */
guint skim_decode_cw_v4_workers(void) {
  skim_nn_pool_set_workers(workers_wanted());
  return skim_nn_pool_workers();
}

static void pool_ensure(void) { skim_nn_pool_set_workers(workers_wanted()); }

void skim_decode_cw_v4_stats(SkimCwV4Stats *out, gboolean reset_max) {
  g_mutex_lock(&g_stats_lock);
  *out = g_stats;
  if (reset_max) { g_stats.wait_max_ms = 0; }
  g_mutex_unlock(&g_stats_lock);
  out->queued = skim_nn_pool_unprocessed();
  out->workers = skim_decode_cw_v4_workers();
}

typedef struct {
  const SkimDcw4Net *net;
  const float       *tile;
  guint              T;
  gint64             until;
  guint              windows;
} BenchJob;

static gpointer bench_worker(gpointer p) {
  BenchJob *j = p;
  float *logp = g_new(float, (gsize)skim_dcw4_output_frames(j->T) * NC);
  skim_dcw4_net_run(j->net, j->tile, j->T, logp, SKIM_DCW4_ISA_AUTO);   /* warm */
  while (g_get_monotonic_time() < j->until) {
    skim_dcw4_net_run(j->net, j->tile, j->T, logp, SKIM_DCW4_ISA_AUTO);
    j->windows++;
  }
  g_free(logp);
  return NULL;
}

double skim_decode_cw_v4_step_s(void) {
  tune_init();
  return g_tune.stitch.step_s;
}

double skim_decode_cw_v4_bench(guint threads, double secs) {
  const SkimDcw4Net *net = skim_dcw4_net_shared(NULL);
  if (!net || threads == 0) { return 0.0; }
  tune_init();
  const SkimDcw4StitchConfig *sc = &g_tune.stitch;
  const guint T = (guint)llround((sc->left_context_s + sc->freeze_guard_s + sc->step_s) * 62.5);
  float *tile = g_new(float, (gsize)T * 3);
  guint64 r = 88172645463325252ull;
  for (guint t = 0; t < T; t++) {                /* dits and dahs over noise */
    const gboolean on = (t / 3) % 4 != 3 && (t / 12) % 3 != 2;
    for (guint b = 0; b < 3; b++) {
      r ^= r << 13; r ^= r >> 7; r ^= r << 17;
      tile[t * 3 + b] = (float)((double)(r >> 11) / 9007199254740992.0 +
                                (on && b == 1 ? 4.0 : on ? 2.0 : 0.0));
    }
  }
  skim_dcw4_normalize(tile, (gsize)T * 3);
  BenchJob *jobs = g_new0(BenchJob, threads);
  GThread **th = g_new(GThread *, threads);
  const gint64 t0 = g_get_monotonic_time();
  for (guint i = 0; i < threads; i++) {
    jobs[i] = (BenchJob){ net, tile, T, t0 + (gint64)(secs * 1e6), 0 };
    th[i] = g_thread_new("cw-v4-bench", bench_worker, &jobs[i]);
  }
  guint64 w = 0;
  for (guint i = 0; i < threads; i++) {
    g_thread_join(th[i]);
    w += jobs[i].windows;
  }
  const double wall = (g_get_monotonic_time() - t0) * 1e-6;
  g_free(jobs);
  g_free(th);
  g_free(tile);
  return wall > 0 ? (double)w / wall : 0.0;
}

gboolean skim_decode_cw_v4_available(GError **error) {
  const char *err = NULL;
  if (skim_dcw4_net_shared(&err)) { return TRUE; }
  g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", err ? err : "the network did not load");
  return FALSE;
}

char *skim_decode_cw_v4_runtime_info(void) {
  const SkimDcw4Net *net = skim_dcw4_net_shared(NULL);
  tune_init();
  return g_strdup_printf("%s, %u worker%s%s", net ? skim_dcw4_isa_name(skim_dcw4_net_isa(net)) : "none",
                         skim_decode_cw_v4_workers(), skim_decode_cw_v4_workers() == 1 ? "" : "s",
                         g_tune.sync ? ", inline" : "");
}

/* ---- per channel ---------------------------------------------------------------- */

/* An event for the extractor: one closed word (with its FIX), or the over
 * break. */
typedef struct {
  char  *text;
  double conf;
  double off_hz, snr_db;     /* measured on the window that committed it */
  /* SKIM_DCW4_WTAP: the word's record (without id and age), its id and
   * the channel samples where it started and ended */
  char   *rec;
  guint64 id;
  guint64 s0, s1;
} Unit;

typedef struct {
  gboolean dead;
  double   rate;
  guint    N, hop;
  float   *win, *tw_re, *tw_im, *sring;
  guint    spos, sfill, since;
  float   *ring;
  guint    ring_frames;
  guint64  frames_abs;
  float   *tile;
  double   wsum2;                       /* Σ w² of the DFT window          */
  guint    tick_frames, tick_phase, min_pending_f, hangover_f;
  gboolean was_open;
  guint64  last_open;
  double   lvl_ema, off_ema, env_lo, noise_pw;
  double   off_win;                     /* the last keyed window's offset  */
  double   snr_db, wpm, ratio_db, duty;
  gboolean gate;
  int      line_bin;
  double   freq_hz;
  SkimDcw4Stitch *st;
  double   ofps;                        /* output frames a second          */
  gint64   wb_frames, break_frames;

  GQueue   units;                       /* Unit *                          */
  GString *aux;                         /* pane-only words                 */
  /* the word being read */
  GString *word;
  gint64   word_first, word_last;
  double   word_psum;
  float    word_pmin;
  /* SKIM_DCW4_WTAP: each character's posterior and span, the last word's
   * end frame (the gap before the next) */
  float    word_cp[32];
  gint64   word_cs[32], word_ce[32];
  DitWord  dw[DIT_POOL_N];             /* the last words' dits (word_dit_text) */
  guint    dw_n, dw_at;
  gint64   last_word_end;
  /* the word before it, for a torn call */
  char     prev[16];
  gint64   prev_first, prev_last;
  double   last_conf;
  gboolean text_since_break;

  GString *draft, *pane_last;
  gsize    pane_last_fin;
  gboolean pane_open, pane_dirty;
  GQueue   ops;                         /* SkimPaneOp *                    */

  gboolean inflight;
  Box     *box;
  gboolean flush_want, flush_inflight, resync_due;
  /* layer 2 of two-antenna phasing (decode.h mark_prob): each input
   * sample's mark probability, from the line bin between the floor and
   * the peak while the window is keyed (-1 otherwise); a frame describes
   * its window's middle, so they come mp_delay frames late */
  float    pring[256];
  guint64  abs_in;
  float   *mp;
  guint    mp_n, mp_cap, mp_delay;
} V4;

static guint g_reg;

static float *ring_row(V4 *c, guint64 f) { return c->ring + (gsize)(f % c->ring_frames) * KEEP; }

static gpointer v4_channel_new(double rate) {
  tune_init();
  V4 *c = g_new0(V4, 1);
  g_queue_init(&c->units);
  g_queue_init(&c->ops);
  c->aux = g_string_new(NULL);
  c->word = g_string_new(NULL);
  c->draft = g_string_new(NULL);
  c->pane_last = g_string_new(NULL);
  c->box = box_new();
  c->noise_pw = NAN;
  c->last_word_end = -1;
  c->rate = rate;
  for (guint k = 0; k < G_N_ELEMENTS(c->pring); k++) { c->pring[k] = -1.0f; }
  const double nf = rate / BIN_HZ;
  const guint N = (guint)llround(nf);
  if (fabs(nf - N) > 1e-6 || N < 8 || !skim_dcw4_net_shared(NULL)) {
    static gboolean warned;
    if (!warned) {
      warned = TRUE;
      g_warning("cw-v4: %s — channel decodes nothing",
                N < 8 || fabs(nf - N) > 1e-6 ? "channel rate is no multiple of 12.5 Hz"
                                             : "the network did not load");
    }
    c->dead = TRUE;
    return c;
  }
  c->N = N;
  c->hop = MAX((guint)llround(rate * 0.016), 1u);           /* 16 ms: 4 at 250 Hz */
  c->win = g_new(float, N);
  c->tw_re = g_new(float, (gsize)KEEP * N);
  c->tw_im = g_new(float, (gsize)KEEP * N);
  for (guint n = 0; n < N; n++) {
    c->win[n] = 0.5f - 0.5f * cosf(2.0f * (float)G_PI * (float)n / (float)N);
    c->wsum2 += (double)c->win[n] * c->win[n];
    for (int k = -HALF; k <= HALF; k++) {
      const double a = 2.0 * G_PI * (double)k * (double)n / (double)N;
      c->tw_re[(k + HALF) * N + n] = (float)cos(a);
      c->tw_im[(k + HALF) * N + n] = (float)-sin(a);
    }
  }
  c->sring = g_new0(float, 2 * N);
  const double fps = rate / c->hop;                         /* input frames/s */
  const SkimDcw4StitchConfig *sc = &g_tune.stitch;
  c->ring_frames = MAX((guint)llround((sc->max_segment_s + 2.0) * fps), 64u);
  c->ring = g_new0(float, (gsize)c->ring_frames * KEEP);
  c->tile = g_new0(float, (gsize)c->ring_frames * SKIM_DCW4_BINS);
  c->tick_frames = MAX((guint)llround(sc->step_s * fps), 1u);
  c->tick_phase = (g_atomic_int_add(&g_reg, 1) * 7u) % c->tick_frames;
  c->min_pending_f = (guint)llround(sc->min_pending_s * fps);
  /* after the gate closes the windows keep coming until the freeze guard
   * has passed the over's end, so its tail commits */
  c->hangover_f = (guint)llround((sc->freeze_guard_s + sc->right_ramp_s + 2.0 * sc->step_s) * fps);
  c->ofps = fps / STRIDE;
  c->st = skim_dcw4_stitch_new(sc, c->ofps);
  c->wb_frames = (gint64)ceil(sc->word_boundary_s * c->ofps);
  c->break_frames = (gint64)ceil(g_tune.break_s * c->ofps);
  if (!g_tune.sync) { pool_ensure(); }
  return c;
}

static void unit_free(gpointer p) {
  Unit *u = p;
  g_free(u->text);
  g_free(u->rec);
  g_free(u);
}

static void op_free(gpointer p) {
  SkimPaneOp *op = p;
  g_free(op->text);
  g_free(op->fresh);
  g_free(op);
}

static void v4_channel_free(gpointer state) {
  V4 *c = state;
  if (!c) { return; }
  g_free(c->mp);
  g_atomic_int_set(&c->box->dying, 1);
  box_unref(c->box);
  g_queue_clear_full(&c->units, unit_free);
  g_queue_clear_full(&c->ops, op_free);
  g_string_free(c->aux, TRUE);
  g_string_free(c->word, TRUE);
  g_string_free(c->draft, TRUE);
  g_string_free(c->pane_last, TRUE);
  skim_dcw4_stitch_free(c->st);
  g_free(c->win); g_free(c->tw_re); g_free(c->tw_im); g_free(c->sring);
  g_free(c->ring); g_free(c->tile);
  g_free(c);
}

/* ---- the front end (decode_deepcw.c, OK1BR; SDRIAK's v2 channel) ------------- */

static void tick(V4 *c);

static void frame(V4 *c) {
  float *row = ring_row(c, c->frames_abs);
  float mags[KEEP];
  for (int b = 0; b < KEEP; b++) {
    const float *tr = c->tw_re + (gsize)b * c->N;
    const float *ti = c->tw_im + (gsize)b * c->N;
    float re = 0, im = 0;
    guint idx = c->spos;
    for (guint n = 0; n < c->N; n++) {
      const float w = c->win[n];
      const float x = c->sring[2 * idx] * w, y = c->sring[2 * idx + 1] * w;
      re += x * tr[n] - y * ti[n];
      im += x * ti[n] + y * tr[n];
      idx = (idx + 1 == c->N) ? 0 : idx + 1;
    }
    mags[b] = sqrtf(re * re + im * im);
    row[b] = mags[b];
  }
  int p = 0;
  for (int b = 1; b < KEEP; b++) { if (mags[b] > mags[p]) { p = b; } }
  float sum = 0;
  guint nfl = 0;
  for (int b = HALF - 3; b <= HALF + 3; b++) {
    if (b - p >= 2 || p - b >= 2) {
      sum += mags[b];
      nfl++;
    }
  }
  const float fl = nfl ? sum / nfl : mags[p];
  const double decay = exp(-(double)c->hop / (2.0 * c->rate));
  c->lvl_ema = MAX((double)mags[p], c->lvl_ema * decay);
  if (c->env_lo <= 0.0) { c->env_lo = fl; } else { c->env_lo += 0.01 * (fl - c->env_lo); }
  if (mags[p] > 4.0f * fl && mags[p] > 0.5 * c->lvl_ema && p > 0 && p < KEEP - 1) {
    const double l = log((double)MAX(mags[p - 1], 1e-9f));
    const double m = log((double)MAX(mags[p], 1e-9f));
    const double r = log((double)MAX(mags[p + 1], 1e-9f));
    const double den = l - 2.0 * m + r;
    const double delta = den != 0.0 ? CLAMP(0.5 * (l - r) / den, -0.5, 0.5) : 0.0;
    const double off = ((double)p - HALF + delta) * BIN_HZ;
    c->off_ema += 0.05 * (off - c->off_ema);
  }
  /* layer 2: this frame's mark probability, for the samples around its
   * window's middle — the line bin between twice the floor and the peak,
   * while the line is keyed (its gate, or the hangover after it) */
  {
    const gboolean open = c->gate ||
                          (c->was_open && c->frames_abs - c->last_open < c->hangover_f);
    float pf = -1.0f;
    if (open) {
      const double lo = 2.0 * fl, hi = MAX(c->lvl_ema, 2.0 * lo);
      pf = (float)CLAMP(((double)mags[c->line_bin] - lo) / MAX(hi - lo, 1e-12), 0.0, 1.0);
    }
    const guint64 mid = c->abs_in - c->N / 2;
    for (guint k = 0; k < c->hop; k++) {
      const guint64 sidx = mid - c->hop / 2 + k;
      c->pring[sidx % G_N_ELEMENTS(c->pring)] = pf;
    }
  }
  c->frames_abs++;
  if ((c->frames_abs + c->tick_phase) % c->tick_frames == 0) { tick(c); }
}

/* The gate (line over the floor, keyed duty) and SNR in 500 Hz over input
 * frames [w0, w1); the line bin for the tile. */
static void window_stats(V4 *c, guint64 w0, guint64 w1) {
  const guint T = (guint)(w1 - w0);
  double prof[KEEP] = { 0 };
  for (guint64 f = w0; f < w1; f++) {
    const float *r = ring_row(c, f);
    for (int b = 0; b < KEEP; b++) { prof[b] += r[b]; }
  }
  int p = 0;
  for (int b = 1; b < KEEP; b++) { if (prof[b] > prof[p]) { p = b; } }
  double floor_sum = 0;
  guint floor_n = 0;
  for (int b = 0; b < KEEP; b++) {
    if (b - p >= 3 || p - b >= 3) {
      floor_sum += prof[b];
      floor_n++;
    }
  }
  const double line = prof[p] / T;
  const double floorv = floor_n ? floor_sum / floor_n / T : 1e-12;
  c->ratio_db = 20.0 * log10(MAX(line, 1e-12) / MAX(floorv, 1e-12));
  double mx = 0;
  for (guint64 f = w0; f < w1; f++) { mx = MAX(mx, (double)ring_row(c, f)[p]); }
  const double thr = 0.5 * (mx + floorv);
  guint on = 0;
  for (guint64 f = w0; f < w1; f++) { on += ring_row(c, f)[p] > thr; }
  c->duty = (double)on / T;
  /* the speed from the keying (decode_deepcw.c, OK1BR): the dit is the
   * first well-populated length of the line's on-runs, 1-frame glitches
   * out, refined over its ±1 neighbours — a short over (CQ and a call)
   * never commits the 6 characters over 2 s the PARIS count needs */
  if (c->ratio_db >= g_tune.gate_db && on >= 6) {
    guint hist[16] = { 0 };
    guint run = 0;
    for (guint64 f = w0; f <= w1; f++) {
      const gboolean k = f < w1 && ring_row(c, f)[p] > thr;
      if (k) { run++; continue; }
      if (run >= 2 && run < 16) { hist[run]++; }
      run = 0;
    }
    guint mode = 0;
    for (guint L = 2; L < 9; L++) { if (hist[L] > hist[mode]) { mode = L; } }
    guint dit = 0;
    for (guint L = 2; L < 9; L++) {
      if (hist[L] >= 3 && hist[L] * 5 >= hist[mode] * 2) { dit = L; break; }
    }
    if (dit) {
      double s = 0;
      guint n = 0;
      for (guint L = dit - 1; L <= dit + 1 && L < 16; L++) { s += (double)L * hist[L]; n += hist[L]; }
      const double wpm = 1.2 / ((s / n) * c->hop / c->rate);
      if (wpm >= 5.0 && wpm <= 60.0) { c->wpm = wpm; }
    }
  }
  /* the tone's offset over this window's keyed frames: the line bin and
   * its neighbours, parabolic on log magnitudes (the frame EMA follows
   * the noise within a second of the over's end; the words go out 2–5 s
   * after it, and their frequency is this) */
  if (p > 0 && p < KEEP - 1 && on >= 3) {
    double a[3] = { 0, 0, 0 };
    for (guint64 f = w0; f < w1; f++) {
      const float *r = ring_row(c, f);
      if (r[p] <= thr) { continue; }
      for (int k = 0; k < 3; k++) { a[k] += r[p - 1 + k]; }
    }
    const double l = log(MAX(a[0], 1e-12)), m = log(MAX(a[1], 1e-12)), r = log(MAX(a[2], 1e-12));
    const double den = l - 2.0 * m + r;
    const double delta = den != 0.0 ? CLAMP(0.5 * (l - r) / den, -0.5, 0.5) : 0.0;
    if (c->ratio_db >= g_tune.gate_db) { c->off_win = ((double)p - HALF + delta) * BIN_HZ; }
  }
  c->gate = c->ratio_db >= g_tune.gate_db && c->duty >= 0.03 && c->duty <= 0.97;
  c->line_bin = CLAMP(p, 1, KEEP - 2);
  /* OK1BR 4db0483 (gh#27): SNR in 500 Hz. The noise a bin holds: the band
   * floor's density (set_floor: a channel sample's noise power over the
   * channel's ENBW, snr_meter.h) through the DFT window (Σ w² · rate per
   * unit density); else the channel's own quiet bins (Rayleigh: E|X|² =
   * 4/π (E|X|)²). */
  double nb;
  if (isfinite(c->noise_pw) && c->noise_pw > 0) {
    const double enbw = SKIM_SNR_CW_ENBW * c->rate / 2.0;
    nb = c->noise_pw / enbw * c->rate * c->wsum2;
  } else {
    const double flm = MAX(c->env_lo, 1e-12);
    nb = (4.0 / G_PI) * flm * flm;
  }
  const int b0 = p > 0 ? p - 1 : p;
  const int b1 = p + 1 < KEEP ? p + 1 : p;
  double p3 = 0.0;
  guint non = 0;
  for (guint64 f = w0; f < w1; f++) {
    const float *r = ring_row(c, f);
    if (r[p] <= 0.7 * mx) { continue; }
    for (int b = b0; b <= b1; b++) { p3 += (double)r[b] * r[b]; }
    non++;
  }
  if (non && c->gate) {                 /* a hangover window holds no line */
    const guint nbins = (guint)(b1 - b0 + 1);
    const double sig = (p3 / non - nbins * nb) / (nbins == 3 ? 1.5 : 1.25);
    c->snr_db = 10.0 * log10(MAX(sig, 1e-3 * nb) / nb) + 10.0 * log10(1.5 * BIN_HZ / 500.0);
  }
}

/* ---- the pane draft ------------------------------------------------------------- */

static void queue_op(V4 *c, SkimPaneOpKind kind, const char *text, guint final_len) {
  SkimPaneOp *op = g_new0(SkimPaneOp, 1);
  op->kind = kind;
  op->final_len = final_len;
  op->text = g_strdup(text);
  g_queue_push_tail(&c->ops, op);
}

/* The pane shows the events not taken yet (FIX stripped) as final, then
 * the word being read and the stitcher's pending reading in gray. */
static void pane_compose(V4 *c) {
  if (!g_tune.draft || !c->pane_dirty) { return; }
  c->pane_dirty = FALSE;
  GString *reg = g_string_new(NULL);
  for (GList *l = c->units.head; l; l = l->next) {
    char *t = g_strdup(((Unit *)l->data)->text);
    skim_callsign_strip_fix(t);
    g_string_append(reg, t);
    g_free(t);
  }
  const gsize fin = reg->len;
  g_string_append(reg, c->word->str);
  g_string_append(reg, c->draft->str);
  if (reg->len == 0) {
    if (c->pane_open) {
      queue_op(c, SKIM_PANE_OP_CLOSE, "", 0);
      c->pane_open = FALSE;
      g_string_truncate(c->pane_last, 0);
      c->pane_last_fin = 0;
    }
    g_string_free(reg, TRUE);
    return;
  }
  if (c->pane_open && fin == c->pane_last_fin && strcmp(reg->str, c->pane_last->str) == 0) {
    g_string_free(reg, TRUE);
    return;
  }
  queue_op(c, c->pane_open ? SKIM_PANE_OP_SET : SKIM_PANE_OP_OPEN, reg->str, (guint)fin);
  c->pane_open = TRUE;
  g_string_assign(c->pane_last, reg->str);
  c->pane_last_fin = fin;
  g_string_free(reg, TRUE);
}

static gboolean v4_take_pane_op(gpointer state, SkimPaneOp *op) {
  V4 *c = state;
  SkimPaneOp *o = g_queue_pop_head(&c->ops);
  if (!o) { return FALSE; }
  *op = *o;
  g_free(o);
  return TRUE;
}

static char *v4_take_aux_text(gpointer state) {
  V4 *c = state;
  if (c->aux->len == 0) { return NULL; }
  char *t = g_strdup(c->aux->str);
  g_string_truncate(c->aux, 0);
  return t;
}

/* ---- words, calls, overs -------------------------------------------------------- */

static Unit *push_unit(V4 *c, char *text, double conf) {
  Unit *u = g_new0(Unit, 1);
  u->text = text;
  u->conf = conf;
  u->off_hz = c->off_win;
  u->snr_db = c->snr_db;
  g_queue_push_tail(&c->units, u);
  c->pane_dirty = TRUE;
  return u;
}

/* The channel sample at an output frame's middle: input frame k is the
 * DFT window ending hop·k samples after the first full one. */
static guint64 frame_sample(const V4 *c, gint64 f) {
  const gint64 s = (gint64)c->N / 2 + (gint64)c->hop * (2 * MAX(f, 0) + 1);
  return (guint64)MAX(s, 0);
}

/* A character's length in dits: its elements (a dah is 3) and the dits
 * between them; 0 = not one of the network's characters. */
static guint morse_units(char ch) {
  static const char *const M[] = {      /* in SKIM_DCW4_ALPHABET's order */
    "--..--", ".-.-.-", "-..-.", "-----", ".----", "..---", "...--", "....-", ".....", "-....",
    "--...", "---..", "----.", "..--..", ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....",
    "..", ".---", "-.-", ".-..", "--", "-.", "---", ".--.", "--.-", ".-.", "...", "-", "..-",
    "...-", ".--", "-..-", "-.--", "--..",
  };
  G_STATIC_ASSERT(G_N_ELEMENTS(M) == sizeof(SKIM_DCW4_ALPHABET) - 1);
  const char *at = ch ? strchr(SKIM_DCW4_ALPHABET, ch) : NULL;
  if (!at) { return 0; }
  guint u = 0;
  for (const char *e = M[at - SKIM_DCW4_ALPHABET]; *e; e++) { u += (*e == '-' ? 3 : 1) + (e[1] ? 1 : 0); }
  return u;
}

/* The word's dit from its own text, in input frames (NAN: none). The
 * network's character spikes mark each character's END (CTC), so from the
 * first character's spike to the last one's the station sent what the text
 * says: every further character and the three dits before it. Nothing here
 * reads the keying's level — the runs of the line over half its peak, the
 * dit before 2026-12-05, fall apart on a fading or weak station (a 17-dB
 * call keyed 26 % of its time where its text says 56 %), and the spots
 * read 46 to 75 WPM for stations sending 30 to 37 (Dan: "wpm often shows
 * nonsense"; one call's ten readings 35–75, now 37–37).
 *
 * A spike sits a frame or two off its character's end, more for some
 * characters than others: over a call that is 2 %, over "CQ" 10 %. So the
 * channel's last words of the same speed (within 20 %, DIT_POOL_S) are
 * pooled — their frames over their dits — and a word of one character,
 * which has no span of its own, takes theirs. A wide-spaced fist reads
 * slower than its dits: the words a minute it does send. */
static double word_dit_text(V4 *c, guint n) {
  double span = 0, units = 0;
  if (n >= 2) {
    for (guint i = 1; i < n; i++) {
      const guint m = morse_units(c->word->str[i]);
      if (!m) {
        units = 0;
        break;
      }
      units += 3 + m;
    }
    span = (0.5 * (double)(c->word_cs[n - 1] + c->word_ce[n - 1]) -
            0.5 * (double)(c->word_cs[0] + c->word_ce[0])) * STRIDE;
  }
  const double frame_s = (double)c->hop / c->rate;
  gboolean own = units > 0 && span > 0;
  if (own) {
    const double wpm = 1.2 / (span / units * frame_s);
    own = wpm >= 5.0 && wpm <= 60.0;
  }
  const gint64 now = c->word_last, keep = (gint64)llround(DIT_POOL_S * c->ofps);
  double ref = own ? span / units : NAN;
  for (guint k = 0; !own && k < c->dw_n; k++) {          /* none of its own: the newest one's */
    const DitWord *e = &c->dw[(c->dw_at + DIT_POOL_N - 1 - k) % DIT_POOL_N];
    if (now < e->end || now - e->end > keep) { break; }   /* too old, or of before a restart */
    ref = e->span / e->units;
    break;
  }
  if (!isfinite(ref)) { return NAN; }
  double ss = own ? span : 0, su = own ? units : 0;
  for (guint k = 0; k < c->dw_n; k++) {
    const DitWord *e = &c->dw[k];
    if (now - e->end > keep || now < e->end || fabs(e->span / e->units / ref - 1.0) > 0.2) { continue; }
    ss += e->span;
    su += e->units;
  }
  if (own) {
    c->dw[c->dw_at] = (DitWord){ span, units, now };
    c->dw_at = (c->dw_at + 1) % DIT_POOL_N;
    c->dw_n = MIN(c->dw_n + 1, (guint)DIT_POOL_N);
  }
  return su > 0 ? ss / su : NAN;
}

/* SKIM_DCW4_WTAP: the closed word's record (decode_cw_v4.c top). */
static void wtap_word(V4 *c, Unit *u, const char *fix) {
  const gint64 first = c->word_first, last = c->word_last;
  GString *r = g_string_new(NULL);
  char b1[G_ASCII_DTOSTR_BUF_SIZE];
  g_string_append_printf(r, "\"w\":\"%s\",\"fix\":\"%s\",\"fhz\":%s", c->word->str, fix,
                         g_ascii_formatd(b1, sizeof b1, "%.1f", c->freq_hz));
  g_string_append_printf(r, ",\"ff\":%" G_GINT64_FORMAT ",\"fl\":%" G_GINT64_FORMAT
                         ",\"gap\":%" G_GINT64_FORMAT, first, last,
                         c->last_word_end >= 0 ? first - c->last_word_end : -1);
  /* the characters: posterior, first and last frame */
  g_string_append(r, ",\"cp\":[");
  const guint n = MIN((guint)c->word->len, 32u);
  for (guint i = 0; i < n; i++) {
    g_string_append_printf(r, "%s%.3f", i ? "," : "", c->word_cp[i]);
  }
  g_string_append(r, "],\"cs\":[");
  for (guint i = 0; i < n; i++) {
    g_string_append_printf(r, "%s%" G_GINT64_FORMAT ",%" G_GINT64_FORMAT, i ? "," : "",
                           c->word_cs[i] - first, c->word_ce[i] - first);
  }
  g_string_append_c(r, ']');
  /* the word's own line: its input frames while still in the ring. A
   * CTC character fires at its end, so character i was keyed after the
   * spike before it; the first one as long before its spike as the
   * second took after it */
  guint64 ce[32] = { 0 };
  for (guint i = 0; i < n; i++) { ce[i] = (guint64)(MAX(c->word_ce[i], 0) + 1) * STRIDE; }
  const guint64 lead = n > 1 && ce[1] > ce[0] ? ce[1] - ce[0] : 12;
  const guint64 w1 = (guint64)(last + 1) * STRIDE;
  const guint64 w0 = ce[0] > lead ? ce[0] - lead : 0;
  const double dit_text = word_dit_text(c, n);
  if (!(w1 > w0 && w1 <= c->frames_abs && c->frames_abs - w0 < c->ring_frames)) {
    if (isfinite(dit_text)) {              /* the line is gone from the ring: the text's still */
      g_string_append_printf(r, ",\"dit\":%s",
                             g_ascii_formatd(b1, sizeof b1, "%.2f", dit_text * c->hop / c->rate * 1e3));
    }
  } else {
    double prof[KEEP] = { 0 };
    for (guint64 f = w0; f < w1; f++) {
      const float *row = ring_row(c, f);
      for (int b = 0; b < KEEP; b++) { prof[b] += row[b]; }
    }
    int p = 0;
    for (int b = 1; b < KEEP; b++) { if (prof[b] > prof[p]) { p = b; } }
    double fs = 0;
    guint fn = 0;
    for (int b = 0; b < KEEP; b++) {
      if (b - p >= 3 || p - b >= 3) { fs += prof[b]; fn++; }
    }
    const double T = (double)(w1 - w0);
    const double floorv = fn ? fs / fn / T : 1e-12;
    double mx = 0;
    for (guint64 f = w0; f < w1; f++) { mx = MAX(mx, (double)ring_row(c, f)[p]); }
    const double thr = 0.5 * (mx + floorv);
    double a[3] = { 0, 0, 0 }, on_sum = 0;
    guint on = 0, runs[64], nr = 0, run = 0;
    for (guint64 f = w0; f <= w1; f++) {
      const gboolean k = f < w1 && ring_row(c, f)[p] > thr;
      if (k) {
        const float *row = ring_row(c, f);
        on_sum += row[p];
        on++;
        run++;
        if (p > 0 && p < KEEP - 1) { for (int j = 0; j < 3; j++) { a[j] += row[p - 1 + j]; } }
        continue;
      }
      if (run && nr < G_N_ELEMENTS(runs)) { runs[nr++] = run; }
      run = 0;
    }
    double off = NAN;
    if (on && p > 0 && p < KEEP - 1) {
      const double l = log(MAX(a[0], 1e-12)), m = log(MAX(a[1], 1e-12)), rr = log(MAX(a[2], 1e-12));
      const double den = l - 2.0 * m + rr;
      const double delta = den != 0.0 ? CLAMP(0.5 * (l - rr) / den, -0.5, 0.5) : 0.0;
      off = ((double)p - HALF + delta) * BIN_HZ;
    } else if (on) {
      off = ((double)p - HALF) * BIN_HZ;   /* the peak on the edge bin */
    }
    /* each character's own level and offset (a glued word may hold two
     * voices: "TESTF4LXP" = the runner's TEST, the caller's call) */
    GString *cl = g_string_new(NULL), *co = g_string_new(NULL);
    for (guint i = 0; i < n; i++) {
      const guint64 c0 = i ? ce[i - 1] : w0;
      const guint64 c1 = MIN(ce[i], w1);
      /* its own peak bin over the 11 (a caller off the runner's bin) */
      double cprof[KEEP] = { 0 };
      for (guint64 f = MAX(c0, w0); f < c1; f++) {
        const float *row = ring_row(c, f);
        for (int b = 0; b < KEEP; b++) { cprof[b] += row[b]; }
      }
      int pp = 0;
      for (int b = 1; b < KEEP; b++) { if (cprof[b] > cprof[pp]) { pp = b; } }
      const int ppc = CLAMP(pp, 1, KEEP - 2);
      double s3[3] = { 0, 0, 0 }, sm = 0, cmx = 0;
      guint k = 0;
      for (guint64 f = MAX(c0, w0); f < c1; f++) { cmx = MAX(cmx, (double)ring_row(c, f)[pp]); }
      const double cthr = 0.5 * (cmx + floorv);  /* its own: a weaker voice */
      for (guint64 f = MAX(c0, w0); f < c1; f++) {
        const float *row = ring_row(c, f);
        if (row[pp] <= cthr || cmx < 2.0 * floorv) { continue; }
        sm += row[pp];
        for (int j = 0; j < 3; j++) { s3[j] += row[ppc - 1 + j]; }
        k++;
      }
      if (!k) {
        g_string_append_printf(cl, "%snull", i ? "," : "");
        g_string_append_printf(co, "%snull", i ? "," : "");
        continue;
      }
      const double l = log(MAX(s3[0], 1e-12)), m = log(MAX(s3[1], 1e-12)), rr = log(MAX(s3[2], 1e-12));
      const double den = l - 2.0 * m + rr;
      const double delta = den != 0.0 ? CLAMP(0.5 * (l - rr) / den, -0.5, 0.5) : 0.0;
      g_string_append_printf(cl, "%s%.1f", i ? "," : "", 20.0 * log10(MAX(sm / k, 1e-12)));
      g_string_append_printf(co, "%s%.1f", i ? "," : "", ((double)ppc - HALF + delta) * BIN_HZ);
    }
    g_string_append_printf(r, ",\"cl\":[%s],\"co\":[%s]", cl->str, co->str);
    g_string_free(cl, TRUE);
    g_string_free(co, TRUE);
    /* the dit: the word's text over its length (word_dit_text); a single
     * character has only its runs — the mean of those no longer than
     * 1.5 × the shortest third's median (input frames of 16 ms), where
     * that is a speed a station sends */
    double dit = dit_text;
    if (n < 2 && nr >= 2) {
      guint s[64];
      memcpy(s, runs, nr * sizeof *s);
      for (guint i = 1; i < nr; i++) {
        const guint v = s[i];
        guint j = i;
        for (; j > 0 && s[j - 1] > v; j--) { s[j] = s[j - 1]; }
        s[j] = v;
      }
      const double ref = s[(nr - 1) / 3 / 2];
      double sum = 0;
      guint k = 0;
      for (guint i = 0; i < nr; i++) { if (s[i] <= 1.5 * ref + 0.5) { sum += s[i]; k++; } }
      dit = k ? sum / k : NAN;
      const double wpm = isfinite(dit) && dit > 0 ? 1.2 / (dit * c->hop / c->rate) : 0.0;
      if (wpm < 5.0 || wpm > 60.0) { dit = NAN; }
    }
    const double lvl = on ? 20.0 * log10(MAX(on_sum / on, 1e-12)) : NAN;
    const double flo = 20.0 * log10(MAX(floorv, 1e-12));
    char b2[G_ASCII_DTOSTR_BUF_SIZE], b3[G_ASCII_DTOSTR_BUF_SIZE], b4[G_ASCII_DTOSTR_BUF_SIZE];
    g_string_append_printf(r, ",\"lvl\":%s,\"flo\":%s,\"off\":%s,\"dit\":%s,\"on\":%u,\"nr\":%u",
                           isfinite(lvl) ? g_ascii_formatd(b1, sizeof b1, "%.2f", lvl) : "null",
                           g_ascii_formatd(b2, sizeof b2, "%.2f", flo),
                           isfinite(off) ? g_ascii_formatd(b3, sizeof b3, "%.2f", off) : "null",
                           isfinite(dit) ? g_ascii_formatd(b4, sizeof b4, "%.2f", dit * c->hop / c->rate * 1e3)
                                         : "null",
                           on, nr);
  }
  /* the window's readings, for comparison */
  {
    char b2[G_ASCII_DTOSTR_BUF_SIZE], b3[G_ASCII_DTOSTR_BUF_SIZE], b4[G_ASCII_DTOSTR_BUF_SIZE];
    g_string_append_printf(r, ",\"wsnr\":%s,\"woff\":%s,\"wwpm\":%s",
                           g_ascii_formatd(b2, sizeof b2, "%.2f", c->snr_db),
                           g_ascii_formatd(b3, sizeof b3, "%.2f", c->off_win),
                           g_ascii_formatd(b4, sizeof b4, "%.1f", c->wpm));
  }
  /* the rows */
  const gint64 r0 = first - CALL_MARGIN_F, r1 = last + CALL_MARGIN_F;
  const guint nrows = (guint)(r1 - r0 + 1);
  if (nrows <= 4096) {
    guchar *q = g_new(guchar, (gsize)nrows * NC);
    for (guint i = 0; i < nrows; i++) {
      const float *row = skim_dcw4_stitch_row(c->st, r0 + i);
      for (int k = 0; k < NC; k++) {
        q[(gsize)i * NC + k] = row ? (guchar)CLAMP(lrintf(-4.0f * row[k]), 0, 254) : 255;
      }
    }
    gchar *b64 = g_base64_encode(q, (gsize)nrows * NC);
    g_string_append_printf(r, ",\"r0\":%d,\"rows\":\"%s\"", (int)(r0 - first), b64);
    g_free(b64);
    g_free(q);
  }
  u->rec = g_string_free(r, FALSE);    /* the id comes at pop, under the */
  u->s0 = frame_sample(c, first);      /* dump's lock (engine threads)   */
  u->s1 = frame_sample(c, last);
}

static gboolean has_digit_letter(const char *w) {
  gboolean d = FALSE, a = FALSE;
  for (; *w; w++) {
    d = d || g_ascii_isdigit(*w);
    a = a || g_ascii_isalpha(*w);
  }
  return d && a;
}

/* The call reader on [first, last] ± a margin of committed rows. */
static gboolean read_call(V4 *c, const char *raw, gint64 first, gint64 last,
                          SkimDcw4CallreadResult *res) {
  const gint64 f0 = first - CALL_MARGIN_F;
  const gint64 f1 = MIN(last + CALL_MARGIN_F, skim_dcw4_stitch_committed_end(c->st) - 1);
  if (f1 < f0 || f1 - f0 + 1 > 4096) { return FALSE; }
  const guint n = (guint)(f1 - f0 + 1);
  const float **rows = g_new(const float *, n);
  for (guint i = 0; i < n; i++) {
    rows[i] = skim_dcw4_stitch_row(c->st, f0 + i);
    /* a frame of the word itself gone: no reading (a missing frame would
     * read as a certain blank, and a shorter call would win) */
    if (!rows[i] && f0 + (gint64)i >= first && f0 + (gint64)i <= last) {
      g_free(rows);
      return FALSE;
    }
  }
  SkimDcw4CallreadConfig cfg;
  skim_dcw4_callread_config_default(&cfg);
  cfg.sep = g_tune.call_sep;
  const gboolean won = skim_dcw4_callread(&cfg, rows, n, raw, res);
  if (g_tune.debug > 2 && won) {
    guint nul = 0;
    GString *am = g_string_new(NULL);
    for (guint i = 0; i < n; i++) {
      if (!rows[i]) { nul++; g_string_append_c(am, '#'); continue; }
      int b = 0;
      for (int k = 1; k < NC; k++) { if (rows[i][k] > rows[i][b]) { b = k; } }
      g_string_append_c(am, b == SKIM_DCW4_BLANK ? '-' : b == SKIM_DCW4_SPACE ? '_' : SKIM_DCW4_ALPHABET[b]);
    }
    fprintf(stderr, "cw-v4: read %s frames %" G_GINT64_FORMAT "..%" G_GINT64_FORMAT
            " committed_end %" G_GINT64_FORMAT " null %u raw %.1f call %s %.1f |%s|\n", raw, f0, f1,
            skim_dcw4_stitch_committed_end(c->st), nul, res->raw_score, res->call, res->call_score, am->str);
    g_string_free(am, TRUE);
  }
  g_free(rows);
  return won;
}

/* The word is complete: read it for a call, then out — whole, with its
 * FIX, or to the pane only when its weakest character is too weak. */
static void close_word(V4 *c) {
  if (c->word->len == 0) { return; }
  const guint n = (guint)c->word->len;
  const double conf = c->word_psum / n;
  char fix[16] = "";
  SkimDcw4CallreadResult res;
  if (g_tune.callread && n < 16) {
    if (has_digit_letter(c->word->str) &&
        read_call(c, c->word->str, c->word_first, c->word_last, &res)) {
      g_strlcpy(fix, res.call, sizeof fix);
    } else if (c->prev[0] && c->word_first - c->prev_last <= (gint64)(JOIN_GAP_S * c->ofps) &&
               strlen(c->prev) + n < 16 && !skim_callsign_is_valid(c->prev) &&
               !skim_callsign_is_valid(c->word->str)) {
      /* a call torn in two (the narrow model's spurious gap before a digit
       * at ≤ 12 WPM): neither piece a call, close together. The gap is the
       * only difference between the torn and the joined reading, and the
       * model may not even hold it (the stitcher's 2.01 s blank rule
       * makes gaps too) — so the joined word is read without it: in
       * MASTER.SCP it stands, else a near call may win as for one word. */
      char joined[32];
      g_snprintf(joined, sizeof joined, "%s%s", c->prev, c->word->str);
      if (has_digit_letter(joined)) {
        if (skim_callsign_dict_has(joined)) {
          g_strlcpy(fix, joined, sizeof fix);
          res.margin = 0;
          res.candidates = 1;
        } else if (read_call(c, joined, c->prev_first, c->word_last, &res)) {
          g_strlcpy(fix, res.call, sizeof fix);
        }
      }
    }
  }
  if (g_tune.debug && fix[0]) {
    fprintf(stderr, "cw-v4: %.2f kHz %s → %s (margin %.1f, %u candidates)\n", c->freq_hz / 1e3,
            c->word->str, fix, res.margin, res.candidates);
  }
  if (!fix[0] && g_tune.drop_p > 0 && c->word_pmin < g_tune.drop_p) {
    g_string_append(c->aux, c->word->str);
    g_string_append_c(c->aux, ' ');
  } else {
    Unit *u = push_unit(c, fix[0] ? g_strdup_printf("%s\x01%s\x02 ", c->word->str, fix)
                                  : g_strdup_printf("%s ", c->word->str), conf);
    if (wtap_on() || words_on()) { wtap_word(c, u, fix); }
    c->last_conf = conf;
    c->text_since_break = TRUE;
  }
  c->last_word_end = c->word_last;
  g_strlcpy(c->prev, n < sizeof c->prev ? c->word->str : "", sizeof c->prev);
  c->prev_first = c->word_first;
  c->prev_last = c->word_last;
  g_string_truncate(c->word, 0);
  c->pane_dirty = TRUE;
}

static void over_break(V4 *c) {
  skim_dcw4_stitch_forget(c->st);      /* the over is done: its rows too */
  if (!c->text_since_break) { return; }
  push_unit(c, g_strdup(BREAK_MARK), c->last_conf);
  c->text_since_break = FALSE;
  c->prev[0] = '\0';
}

/* ---- the stitcher glue (SDRIAK) ------------------------------------------------- */

static void flush_done(V4 *c);
static void submit(V4 *c, guint T, gint64 s, gboolean final);

static void apply(V4 *c, const float *logp, guint To, gint64 s, gboolean final) {
  if (To) {
    skim_dcw4_stitch_add_window(c->st, s, logp, To, final);
  } else if (final) {
    skim_dcw4_stitch_add_window(c->st, s, NULL, 0, TRUE);
  }
  SkimDcw4Take t;
  skim_dcw4_stitch_take(c->st, final, &t);
  if (t.n_spans) {
    if (t.starts_word) { close_word(c); }
    gint64 first = -1, last = -1;
    guint letters = 0;
    for (guint i = 0; i < t.n_spans; i++) {
      const SkimDcw4Span *sp = &t.spans[i];
      if (sp->cls == SKIM_DCW4_SPACE) {
        close_word(c);
        continue;
      }
      if (c->word->len == 0) {
        c->word_first = sp->start;
        c->word_psum = 0;
        c->word_pmin = 1.0f;
      }
      if (c->word->len < G_N_ELEMENTS(c->word_cp)) {
        c->word_cp[c->word->len] = sp->p;
        c->word_cs[c->word->len] = sp->start;
        c->word_ce[c->word->len] = sp->end;
      }
      g_string_append_c(c->word, SKIM_DCW4_ALPHABET[sp->cls]);
      c->word_last = sp->end;
      c->word_psum += sp->p;
      c->word_pmin = MIN(c->word_pmin, sp->p);
      if (first < 0) { first = sp->start; }
      last = sp->end;
      letters++;
    }
    /* PARIS: 12 × characters / s over the committed stretch */
    const double secs = (double)(last - first + 1) / c->ofps;
    if (letters >= 6 && secs >= 2.0) {
      const double wpm = 12.0 * letters / secs;
      if (wpm >= 5.0 && wpm <= 60.0) { c->wpm = wpm; }
    }
    c->pane_dirty = TRUE;
  }
  const gint64 blank = skim_dcw4_stitch_blank_frames(c->st);
  if (t.ends_word || final || blank >= c->wb_frames) { close_word(c); }
  if (c->word->len == 0 && (blank >= c->break_frames || final)) { over_break(c); }
  g_string_truncate(c->draft, 0);
  if (g_tune.draft && !final && t.pending[0]) {
    if (t.pending_starts_word && c->word->len) { g_string_append_c(c->draft, ' '); }
    g_string_append(c->draft, t.pending);
  }
  c->pane_dirty = TRUE;
  if (g_tune.debug > 1) {
    fprintf(stderr, "cw-v4: %.2f kHz s=%" G_GINT64_FORMAT " To=%u%s ratio %.1f dB word |%s| "
            "pending |%s| committed %" G_GINT64_FORMAT "\n", c->freq_hz / 1e3, s, To,
            final ? " FINAL" : "", c->ratio_db, c->word->str, t.pending,
            skim_dcw4_stitch_committed_end(c->st));
  }
  if (final) { flush_done(c); }
}

static void window(V4 *c, gboolean final) {
  const guint64 E = c->frames_abs - c->frames_abs % STRIDE;
  const gint64 end_out = (gint64)(E / STRIDE);
  gint64 s = skim_dcw4_stitch_window_start(c->st, end_out);
  const gint64 ring_lo = E > c->ring_frames ? (gint64)((E - c->ring_frames + 1) / STRIDE) : 0;
  s = MAX(s, ring_lo);
  if (s >= end_out) {
    if (final) { flush_done(c); }
    return;
  }
  const guint64 w0 = (guint64)s * STRIDE;
  window_stats(c, w0, E);
  if (!final) {
    if (c->gate) {
      c->was_open = TRUE;
      c->last_open = E;
    }
    const gboolean hang = c->was_open && E - c->last_open < c->hangover_f;
    if (!c->gate && !hang) {
      /* the over ended: its last word goes now (a reading left pending
       * past the frozen point would hold the blank count — and the word —
       * until the next over), the break after it, no draft lingers */
      close_word(c);
      over_break(c);
      if (c->draft->len) {
        g_string_truncate(c->draft, 0);
        c->pane_dirty = TRUE;
      }
      return;
    }
  }
  const guint T = (guint)(E - w0);
  for (guint t = 0; t < T; t++) {
    const float *r = ring_row(c, w0 + t);
    for (int k = 0; k < 3; k++) { c->tile[(gsize)t * 3 + k] = r[c->line_bin - 1 + k]; }
  }
  skim_dcw4_normalize(c->tile, (gsize)T * 3);
  submit(c, T, s, final);
}

static void tick(V4 *c) {
  if (c->frames_abs < c->min_pending_f) { return; }
  if (c->inflight) {
    /* the last window is still queued or running: a skipped tick is the
     * load signal (only for a line that is keyed or in its hangover) */
    if (c->gate || (c->was_open && c->frames_abs - c->last_open < c->hangover_f)) {
      g_mutex_lock(&g_stats_lock);
      g_stats.ticks++;
      g_stats.skipped++;
      g_mutex_unlock(&g_stats_lock);
    }
    return;
  }
  window(c, FALSE);
}

static void submit(V4 *c, guint T, gint64 s, gboolean final) {
  g_mutex_lock(&g_stats_lock);
  if (!final) { g_stats.ticks++; }
  g_mutex_unlock(&g_stats_lock);
  if (g_tune.sync) {
    const SkimDcw4Net *net = skim_dcw4_net_shared(NULL);
    const guint To = skim_dcw4_output_frames(T);
    float *logp = g_new(float, (gsize)To * NC);
    const gint64 c0 = thread_cpu_ns();
    skim_dcw4_net_run(net, c->tile, T, logp, SKIM_DCW4_ISA_AUTO);
    g_mutex_lock(&g_stats_lock);
    g_stats.windows++;
    g_stats.cpu_ns += (guint64)(thread_cpu_ns() - c0);
    g_mutex_unlock(&g_stats_lock);
    apply(c, logp, To, s, final);
    g_free(logp);
    return;
  }
  Job *j = g_new(Job, 1);
  g_atomic_int_inc(&c->box->ref);
  j->box = c->box;
  j->tile = g_memdup2(c->tile, (gsize)T * SKIM_DCW4_BINS * sizeof(float));
  j->T = T;
  j->s = s;
  j->queued_us = g_get_monotonic_time();
  c->flush_inflight = final;
  c->inflight = TRUE;
  skim_nn_pool_push(job_run, j);
}

/* ---- TX hold ---------------------------------------------------------------------- */

static void restart(V4 *c) {
  skim_dcw4_stitch_restart(c->st, (gint64)((c->frames_abs + STRIDE - 1) / STRIDE));
  c->prev[0] = '\0';
  if (c->draft->len) {
    g_string_truncate(c->draft, 0);
    c->pane_dirty = TRUE;
  }
}

static void flush_done(V4 *c) {
  c->flush_inflight = FALSE;
  close_word(c);
  if (c->draft->len) {
    g_string_truncate(c->draft, 0);
    c->pane_dirty = TRUE;
  }
  if (c->resync_due) {
    c->resync_due = FALSE;
    restart(c);
  }
}

static void flush_try(V4 *c) {
  if (!c->flush_want || c->inflight) { return; }
  c->flush_want = FALSE;
  if (skim_dcw4_stitch_covered_end(c->st) <= skim_dcw4_stitch_committed_end(c->st)) {
    flush_done(c);
    return;
  }
  window(c, TRUE);
}

/* TX hold: the stitcher's final window (decode_morse.py Decoder.finalize:
 * no right ramp, everything committed), the last word closed. */
static void v4_hold_begin(gpointer state) {
  V4 *c = state;
  if (c->dead) { return; }
  c->flush_want = TRUE;
  flush_try(c);
}

static void v4_resync(gpointer state) {
  V4 *c = state;
  if (c->dead) { return; }
  c->sfill = c->spos = c->since = 0;
  if (c->flush_want) {
    flush_try(c);
    c->flush_want = FALSE;
  }
  if (c->inflight && c->flush_inflight) {
    c->resync_due = TRUE;
  } else {
    restart(c);
  }
  pane_compose(c);
}

/* ---- process ---------------------------------------------------------------------- */

static gboolean v4_process(gpointer state, const float *iq, guint nframes, SkimDecode *out) {
  V4 *c = state;
  memset(out, 0, sizeof *out);
  if (c->dead) { return FALSE; }
  if (c->inflight) {
    float *logp = NULL;
    guint To = 0;
    gint64 s = 0;
    g_mutex_lock(&c->box->lock);
    const gboolean got = c->box->ready;
    if (got) {
      logp = c->box->logp;
      c->box->logp = NULL;
      To = c->box->To;
      s = c->box->s;
      c->box->ready = FALSE;
    }
    g_mutex_unlock(&c->box->lock);
    if (got) {
      c->inflight = FALSE;
      apply(c, logp, To, s, c->flush_inflight);
      g_free(logp);
    }
  }
  flush_try(c);
  const guint64 blk0 = c->abs_in;
  for (guint i = 0; iq && i < nframes; i++) {
    c->pring[c->abs_in % G_N_ELEMENTS(c->pring)] = -1.0f;   /* fresh slot */
    c->abs_in++;
    const guint w = (c->spos + c->sfill) % c->N;
    c->sring[2 * w] = iq[2 * i];
    c->sring[2 * w + 1] = iq[2 * i + 1];
    if (c->sfill < c->N) {
      c->sfill++;
    } else {
      c->spos = (c->spos + 1) % c->N;
    }
    if (c->sfill == c->N && ++c->since >= c->hop) {
      c->since = 0;
      frame(c);
    }
  }
  /* layer 2: the block's samples, mp_delay frames back */
  if (c->mp_cap < nframes) {
    g_free(c->mp);
    c->mp = g_new(float, MAX(nframes, 1u));
    c->mp_cap = nframes;
  }
  c->mp_delay = c->N / 2 + c->hop;
  for (guint i = 0; i < nframes; i++) {
    c->mp[i] = blk0 + i >= c->mp_delay
                   ? c->pring[(blk0 + i - c->mp_delay) % G_N_ELEMENTS(c->pring)] : -1.0f;
  }
  c->mp_n = nframes;
  Unit *u = g_queue_pop_head(&c->units);
  if (!u) {
    pane_compose(c);
    return FALSE;
  }
  g_strlcpy(out->text, u->text, SKIM_DECODE_TEXT_MAX);
  out->confidence = CLAMP(u->conf, 0.0, 1.0);
  out->freq_offset_hz = u->off_hz;
  out->speed = c->wpm;
  out->snr_db = u->snr_db;
  out->pane_own = FALSE;
  out->word_id = 0;
  if (u->rec && (g_wtap || g_words)) {
    char b0[G_ASCII_DTOSTR_BUF_SIZE], b1[G_ASCII_DTOSTR_BUF_SIZE];
    char *line = g_strdup_printf("{\"d0\":%s,\"d1\":%s,%s}",
        g_ascii_formatd(b0, sizeof b0, "%.3f", ((double)c->abs_in - (double)u->s0) / c->rate),
        g_ascii_formatd(b1, sizeof b1, "%.3f", ((double)c->abs_in - (double)u->s1) / c->rate),
        u->rec);
    SkimCallevWord *w = words_on() ? skim_callev_word_parse(line) : NULL;
    const gint64 now = w ? g_get_monotonic_time() : 0;
    g_mutex_lock(&g_wtap_lock);
    out->word_id = ++g_wtap_id;
    if (g_wtap) { fprintf(g_wtap, "{\"id\":%" G_GUINT64_FORMAT ",%s\n", out->word_id, line + 1); }
    if (w && g_words) {
      GHashTableIter it;
      gpointer v;
      g_hash_table_iter_init(&it, g_words);    /* the ones nobody took */
      while (g_hash_table_iter_next(&it, NULL, &v)) {
        if (now - ((Parked *)v)->at > WORDS_TTL_S * G_USEC_PER_SEC) { g_hash_table_iter_remove(&it); }
      }
      gint64 *k = g_new(gint64, 1);
      *k = (gint64)out->word_id;
      Parked *pk = g_new(Parked, 1);
      pk->w = w;
      pk->at = now;
      g_hash_table_insert(g_words, k, pk);
      w = NULL;
    }
    g_mutex_unlock(&g_wtap_lock);
    skim_callev_word_free(w);
    g_free(line);
  }
  unit_free(u);
  c->pane_dirty = TRUE;
  pane_compose(c);
  return TRUE;
}

static double v4_level(gpointer state) { return ((V4 *)state)->lvl_ema; }
/* the keyed windows' offset once there is one (the frame EMA before) */
static double v4_tone_offset_hz(gpointer state) {
  const V4 *c = state;
  return c->off_win != 0.0 ? c->off_win : c->off_ema;
}
static void v4_set_freq(gpointer state, double freq_hz) { ((V4 *)state)->freq_hz = freq_hz; }
static void v4_set_floor(gpointer state, double noise_pw) { ((V4 *)state)->noise_pw = noise_pw; }

static guint v4_mark_prob(gpointer state, const float **p, guint *delay) {
  V4 *c = state;
  *p = c->mp;
  *delay = c->mp_delay;
  return c->mp && !c->dead ? c->mp_n : 0;
}

const SkimDecodeBackend *skim_decode_cw_v4(void) {
  static const SkimDecodeBackend backend = {
    .name           = "cw-v4",
    .channel_new    = v4_channel_new,
    .channel_free   = v4_channel_free,
    .process        = v4_process,
    .level          = v4_level,
    .tone_offset_hz = v4_tone_offset_hz,
    .set_freq       = v4_set_freq,
    .set_floor      = v4_set_floor,
    .take_aux_text  = v4_take_aux_text,
    .take_pane_op   = v4_take_pane_op,
    .resync         = v4_resync,
    .hold_begin     = v4_hold_begin,
    .mark_prob      = v4_mark_prob,
  };
  return &backend;
}
