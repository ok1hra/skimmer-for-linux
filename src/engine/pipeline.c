/* pipeline.c — the engine assembled (M5).
 *
 * Threading: the TCI client's LWS thread copies each IQ block into a
 * GAsyncQueue (bounded — overload drops whole blocks and counts them,
 * never stalls the socket). The engine thread drains the queue, feeds the
 * channelizer, walks every channel through its CW decoder and callsign
 * extractor, folds hits into the station table (ghost dedup) and offers
 * validated stations to the spot feeder. Station/text/state callbacks fire
 * on the engine thread — the UI marshals.
 *
 * The channelizer (and the per-channel decoder/extractor arrays) are built
 * lazily from the FIRST block's sample rate, and rebuilt if the device rate
 * ever changes mid-run (iq_samplerate is radio state — another client can
 * switch it under us).
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#include "pipeline.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "callsign.h"
#include "channelizer.h"
#include "decode_cw.h"
#include "decode_deepcw.h"
#include "decode_cw_v4.h"
#include "decode_rtty.h"
#include "decode_rtty_deep.h"
#include "feed_fold.h"
#include "oracle.h"
#include "feed_gate.h"
#include "gatelog.h"
#include "hpsdr_p1.h"
#include "snr_meter.h"
#include "spot_out.h"
#include "tci_client.h"
#include "tone_split.h"

#define QUEUE_MAX      64                     /* blocks in flight, at least  */
#define QUEUE_S        3.0                    /* … or this much IQ: 64 blocks
                                               * of 2048 frames were 0.34 s at
                                               * 384 kHz, so a short stall of
                                               * the engine thread dropped IQ
                                               * on fast bands while it ran at
                                               * 40 % (hra3, 2026-12-04: 10 m
                                               * 116 k blocks, 160 m none)   */
#define DRAIN_FRAMES   64                     /* per-channel read chunk      */
#define HOLD_GRACE_S   0.3                    /* post-TX settle (T/R + att)  */
/* a digital window measured by itself (skim_pipeline_phase_ref_hint) */
#define WIN_REF_EMA     0.25                  /* of each new cycle           */
#define WIN_REF_MIN_N   3                     /* cycles before it decides    */
#define WIN_REF_HYST_DB 2.0                   /* past it: that antenna       */
#define WIN_REF_IDLE_S  300                   /* not told that long: forgotten */
#define HOLD_CAP_S     30.0                   /* a stuck trx must not freeze
                                                 the skimmer forever         */
#define PRUNE_EVERY_US (2 * G_USEC_PER_SEC)
/* RBN policy: the network keeps its own history, so re-announce sparsely
 * (the panadapter's 180 s is about keeping labels alive — not needed here)
 * and only re-spot a move that is a real QSY, not estimate convergence. */
/* 0.90 since v0.6.0: busts 7.2 -> 5.5 % on 50 h of live taps for -0.5
 * points of recall (0.85 before; 0.95: 3.8 % but -2.8 points). */
#define RBN_MIN_SCORE_DEFAULT 0.90
#define RBN_RESPOT_S          600
#define RBN_QSY_HZ            100.0
#define RBN_MAX_PER_S         5
/* RBN feed policy beyond the score — see SkimPipelineConfig.rbn_min_hearings
 * and .rbn_settle_s. Two hearings is what a CQ cycle gives a real station
 * ("CQ DE X X K"); 8 s covers the rest of the over that tears a call. */
#define RBN_MIN_HEARINGS_DEFAULT 2
#define RBN_SETTLE_S_DEFAULT     8.0
/* 60 s since v0.6.0 (30 before): 50 h of live taps, recall / bust 67.7 / 4.9
 * at 30 s, 67.3 / 4.3 at 60, 67.0 / 3.8 at 90, 63.4 / 2.3 at 120 — past ~90 s
 * the release finds the station no longer fresh. */
#define RBN_SETTLE_NODICT_S_DEFAULT 60.0  /* see rbn_settle_nodict_s     */
/* A call older than this since its last READ copy is a stale candidate, not
 * a station (cfg.rbn_fresh_s; < 0 = no such gate). 120 s since v0.6.0: the
 * live skimmer ran it from 2026-10-02 on and every measurement of v0.6.0's
 * changes was taken with it (ionospotter-tap-replay --fresh-s). */
#define RBN_FRESH_S_DEFAULT      120.0
/* The twin fold (cfg.rbn_fold_s, feed_fold.h; < 0 = off): 600 s since
 * v0.6.0, for the same reason. A call's own run of lines goes on while it was sent within the
 * window plus one re-spot period — the feed repeats a station only every
 * RBN_RESPOT_S, so a gap that long is still the same run. */
#define RBN_FOLD_S_DEFAULT       600.0
#define RBN_FOLD_HZ              300.0
/* A station silent this long leaves the table (and its panadapter label is
 * SPOT_DELETEd). 120 s rides out one side of a QSO; the old 600 s kept a
 * contest band map full of stations long gone (Richard, 2026-07-15). */
#define STATION_TTL_US (120u * G_USEC_PER_SEC)
/* The RBN feed's dedup memo outlives the station table (SKIM_RBN_MEMO=1/0):
 * the 120 s TTL above is about panadapter labels. Forgetting the memo with
 * the record re-spotted a station that merely paused for two minutes on the
 * frequency it was spotted on minutes before — live 2026-11-17, 260 of 828
 * spots in 3 h against CW Skimmer Server's 68 of 1991, median gap between
 * spots of a call 5 min against its 10. With the memo kept, a comeback
 * re-spots only after RBN_RESPOT_S or a move of RBN_QSY_HZ. */
#define RBN_MEMO_KEEP_DEFAULT TRUE
/* Per-signal frequency lock. The per-decode tone estimate breathes (noise
 * pulls a band-edge estimate toward the channel centre, arbitration swaps
 * between overlapped channels) and every consumer downstream — decode log,
 * traffic-monitor windows, tracker, spots — saw the wobble (live-caught
 * 2026-07-15: "decodes keep sliding by an IQ offset"). A dispatched channel
 * LOCKS its frequency: estimates within the window only nudge it (slow
 * convergence onto the true carrier), and a neighbouring channel that takes
 * over arbitration ADOPTS the existing lock — one signal, one frequency. */
#define FLOCK_TTL_US   (30 * G_USEC_PER_SEC)  /* quiet this long → unlock    */
#define FLOCK_WIN_HZ   40.0                    /* same signal within this     */
#define FLOCK_ADOPT_HZ 60.0                    /* neighbour lock, same tone   */

typedef struct {
  double hz;                                   /* 0 = unlocked                */
  gint64 at;                                   /* last decode using the lock  */
} FreqLock;

/* Tone slots (SKIM_TONE_SPLIT=1, default OFF until the live session confirms
 * it). Every per-channel array (dec/ext/lvl/flock/sgen) is slot-major, sized
 * nchan × SKIM_TONE_SPLIT_MAX. Slot 0 is the channel itself — with the
 * splitter unarmed the walk touches only slot 0 and the path is the old one
 * exactly. Higher slots come and go with the channel's splitter topology;
 * their decoders spawn lazily and reset whenever the slot generation moves. */
/* Per-channel decode lanes: SKIM_TONE_SPLIT_MAX narrow-slot lanes plus one
 * PERSISTENT wide lane (WIDE_LANE) that owns the passthrough stream. The
 * wide lane's decoder/extractor/flock survive every splitter topology
 * change — an engage merely stops feeding it and a collapse resumes it, so
 * a wrong split costs the split's duration, not minutes of re-acquisition
 * (fixture-caught 2026-07-19: every reset in a pileup left the fresh
 * decoder mute and the station got takeover-evicted or TTL-pruned). */
#define NSLOT (SKIM_TONE_SPLIT_MAX + 1)
#define WIDE_LANE SKIM_TONE_SPLIT_MAX
#define SL(c, s) ((c) * NSLOT + (s))

typedef struct {
  float  *iq;
  float  *iq_b;            /* a phased band's antenna B; NULL = missing     */
  guint   nframes;
  double  rate;
  double  center_hz;
} IqBlock;

/* One slot's decode collected in pass 1 of a block (dispatch happens in
 * pass 2, once every channel's level is known for ghost arbitration). */
typedef struct {
  guint      chan;
  guint      slot;
  double     eff_off;   /* slot mix + decode offset = in-channel offset      */
  gboolean   contested; /* slot band held >1 carrier when this decoded       */
  SkimDecode d;
  char      *aux;       /* display-only text (take_aux_text) — shown, logged,
                         * NEVER fed to the extractor (hallucination guard)  */
  GArray    *ops;       /* SkimPaneOp queue drained this call (may be NULL);
                         * display-only exactly like aux                     */
} Hit;

static GArray *hit_take_ops(const SkimDecodeBackend *cw, gpointer dec) {
  if (!cw->take_pane_op)
    return NULL;
  GArray *ops = NULL;
  SkimPaneOp op;
  while (cw->take_pane_op(dec, &op)) {
    if (!ops) { ops = g_array_new(FALSE, FALSE, sizeof(SkimPaneOp)); }
    g_array_append_val(ops, op);
  }
  return ops;
}

/* A hit that carries only display text (aux / pane ops, no decode) gets a
 * zeroed decode — except the tone offset, which routes it: a DeepCW draft
 * precedes the first final text by ~tail_s, and before that text pins the
 * frequency lock the channel CENTRE would route it. With the tone > 25 Hz
 * off centre the draft then opens its region in another pane slot than the
 * text lands in, and that region is never closed — stale gray text. The
 * lock itself still updates only on decoded-text hits. */
static void hit_placeholder(const SkimDecodeBackend *cw, gpointer dec,
                            SkimDecode *d) {
  memset(d, 0, sizeof(*d));
  if (cw->tone_offset_hz) { d->freq_offset_hz = cw->tone_offset_hz(dec); }
}

static void hit_free_ops(GArray *ops) {
  if (!ops)
    return;
  for (guint i = 0; i < ops->len; i++) {
    SkimPaneOp *op = &g_array_index(ops, SkimPaneOp, i);
    g_free(op->text);
    g_free(op->fresh);
  }
  g_array_free(ops, TRUE);
}

struct _SkimPipeline {
  SkimPipelineConfig cfg;
  SkimCwEngine       cw_engine;        /* resolved once (config + env)     */
  SkimRttyEngine     rtty_engine;      /* resolved once (config + env)     */
  char              *host;
  FILE              *evtrace;          /* cfg.ev_trace_path: ev_spot's lines   */
  FILE              *wmap;             /* SKIM_DCW4_WTAP: "<path>.map", a
                                        * line per v4 word the extractor eats:
                                        * stream µs, wall µs, slot, Hz, id     */
  SkimCallev        *ev;               /* the evidence extractor (cfg.ev), or
                                        * NULL: the text extractor decides    */
  GPtrArray         *ev_batch;         /* SkimCallevWord*: this block's words  */
  double             ev_te;            /* … the wall s they reached it        */

  SkimTciClient    *tci;
  SkimHpsdrClient  *hpsdr;                     /* source HPSDR (tci is NULL) */
  SkimChannelizer  *bank;
  double            bank_rate;
  double            center_hz;                 /* last block's dds centre    */
  gpointer         *dec;                       /* per-slot decoder state     */
  SkimCallsignExtractor **ext;
  SkimToneSplit   **split;                     /* per-channel; NULL = unarmed */
  guint            *sgen;                      /* slot generations last seen */
  gboolean          use_split;
  double            focus_fc;                  /* single-carrier cutoff; 0=off */
  guint             nchan;
  FILE            **chdump;                    /* SKIM_DUMP_CHAN, per channel */

  SkimStationTable *stations;
  SkimSpotOut      *spots;
  SkimSpotOut      *rbn_spots;                 /* RBN policy → cfg.rbn feed  */
  gboolean          rbn_memo_keep;             /* RBN_MEMO_KEEP_DEFAULT      */
  double            rbn_min;
  guint             rbn_hearings;              /* feed gate: copies read     */
  gint64            rbn_settle_us;             /* feed hold-back; 0 = none   */
  gint64            rbn_fresh_us;              /* last read ≤ this; 0 = any  */
  SkimFeedFold     *rbn_fold;                  /* twin fold; NULL = off      */
  gint64            rbn_fold_us;
  gint              rbn_folded;                /* atomic: calls held back    */
  gint64            rbn_settle_nd_us;          /* the same, no dictionary hit */
  GHashTable       *near;                      /* call → NearRec (gate memo) */
  double            near_hz;                   /* SKIM_GATE_NEAR; 0 = off    */
  double            near_dict;                 /* SKIM_GATE_NEAR_DICT        */
  gint64            near_ttl_us;
  GHashTable       *rbn_pending;               /* call → gint64* due time;
                                                * 0 = settled, send freely  */

  GArray           *hits;                      /* Hit — one block's decodes  */
  double           *lvl;                       /* per-channel level snapshot */
  FreqLock         *flock;                     /* per-channel frequency lock */
  SkimSnrMeter     *snr;                       /* shadow SNR (snr_meter.h); a
                                                * phased band's is the phase
                                                * meter's Y (borrowed)       */
  gint64            snr_due_us;                /* next band-floor refresh    */
  guint64           ghosts;                    /* decodes suppressed         */

  /* Two antennas (docs/PHASING.md); all NULL/FALSE unless cfg.phased. */
  SkimCombinerConfig phase_cfg;
  SkimChannelizer  *bank_b;                    /* antenna B's channels       */
  SkimCombiner     *comb;
  SkimPhaseMeter   *pmeter;
  gint64            phase_due_us;              /* next update (stream time)  */
  gboolean          b_missing;                 /* this block came without B  */
  gboolean          b_was_missing;             /* … and the one before       */
  GMutex            phase_lock;                /* pending + the snapshot     */
  gboolean          phase_pending;
  SkimPhaseMode     pend_mode;
  double            pend_gain, pend_phase;
  SkimPipelinePhase phase_snap;
  gint8            *phase_rows;                /* 3 × nchan: gain, drop, dmax */
  float            *phase_bc;                  /* 4 × nchan: band ca, cb     */
  guint             phase_rows_n;
  SkimCombinerChanInfo *phase_ci;              /* nchan, frequency order     */
  SkimPipelinePhaseGroup *phase_grp;           /* the noise groups (the data log) */
  guint             phase_grp_n;
  /* hand-set channel weights by frequency (phase_lock; applied each update) */
  struct { double hz, g, ph; } man[SKIM_PIPELINE_MANUAL_MAX];
  guint             nman;
  /* digital windows measured by themselves (skim_pipeline_phase_ref_hint;
   * phase_lock; applied each update) */
  struct { SkimPipelinePhaseWin w; gint64 last_us; } win[SKIM_PIPELINE_WIN_MAX];
  guint             nwin;

  GAsyncQueue      *queue;                     /* IqBlock*                   */
  gint              q_frames;                  /* frames in it (atomic)      */
  GThread          *thread;
  volatile gint     run;
  gint64            last_prune;
  gboolean          offline;                   /* fed by skim_pipeline_feed  */
  gint64            stream_us;                 /* stream time (offline clock) */
  volatile gint     cq_only;                   /* spot only CALLING stations */

  /* TX hold (TX hold): own TX deafens the band — swallow blocks so
   * decode state freezes instead of releasing every channel. */
  volatile gint     tx_now;                    /* TCI trx/tune, or the setter */
  gboolean          holding;                   /* feed side: swallowing       */
  gboolean          hold_capped;               /* cap hit — decoding resumed  */
  guint64           hold_frames;               /* swallowed this episode      */
  guint64           grace_frames;              /* post-TX settle left         */
  guint             hold_pump;                 /* swallowed blocks (pump cadence) */

  char             *dlog_path;                 /* decode log (engine thread) */
  FILE             *dlog;
  SkimGateLog      *glog;                      /* feed-gate learning logs    */
  SkimFeedGate      *fgate;                     /* learned gate (a reference) */
  SkimRttyPairs     *pairs;                     /* cfg.rtty_pairs (a reference) */
  double            *pair_hz;                   /* RTTY: this block's held pairs */
  guint64            rtty_supp;                 /* CW: decodes dropped on a pair */
  SkimFeedGateTrack *fgtrack;                   /* its features               */
  char              *band;
  gint              fg_spots, fg_below;        /* atomic: status thread reads */
  gint64            wall_off_us;               /* tap replay: UTC − stream   */
  gint64            tap_clock_us;              /* last clock line in the tap */

  SkimPipelineStationCb station_cb;
  gpointer              station_user;
  SkimPipelineFeedCb    feed_cb;
  gpointer              feed_user;
  SkimPipelineFeedCb    heard_cb;              /* stations heard not calling */
  gpointer              heard_user;
  SkimPipelineStationGoneCb gone_cb;
  gpointer                  gone_user;
  SkimPipelineTextCb    text_cb;
  gpointer              text_user;
  SkimPipelineOverCb    over_cb;
  gpointer              over_user;
  SkimPipelineStateCb   state_cb;
  gpointer              state_user;
  SkimPipelineVfoCb     vfo_cb;
  gpointer              vfo_user;


  /* cfg.threads: the helpers that share a block's channels (pf_*) */
  guint            nthreads;                   /* 1 + helpers in use         */
  struct _PfWorker *pw;
  guint            npw;
  GMutex           pf_lock;
  GCond            pf_wake, pf_done;
  guint            pf_gen;                     /* a new round (under lock)   */
  gboolean         pf_quit;
  void           (*pf_fn)(SkimPipeline *p, guint task);
  guint            pf_ntask;
  gint             pf_next;                    /* the next task (atomic)     */
  gint             pf_left;                    /* tasks not done (atomic)    */
  guint            pf_acked;                   /* helpers done with the round */
  GArray         **chits;                      /* Hit — a chunk's decodes    */
  guint            nchunk;
  const IqBlock   *pf_block;                   /* the round's block          */

  volatile guint64 frames;
  volatile guint64 cpu_ns;      /* the engine thread's CPU time (live mode)    */
  volatile guint64 pf_cpu_ns;   /* the helpers' CPU time, all of it            */
  volatile guint64 dropped;
  volatile guint64 offered;                    /* every block that came, dropped or not */
  guint64          spots_total;                /* survives stop()            */
};

/* ---- construction ------------------------------------------------------------ */

/* Engine "now": monotonic live, STREAM time offline. Every TTL and dedup
 * window in the engine must tick with the recording in a replay, not with
 * how fast the box chews it — a reader-armed run at 5x vs a bare run at
 * 44x lost a third of the station table to wall-clock flock expiry alone
 * (live-caught 2026-07-18, contest block A/B). */
static gint64 pipe_now_us(const SkimPipeline *p) {
  return p->offline ? p->stream_us : g_get_monotonic_time();
}

static gint64 pipe_clock_cb(gpointer user) {
  return pipe_now_us(user);
}

/* UTC for the learning logs: what compare's recordings are stamped with.
 * A tap replay carries the recorded wall clock along with its stream time. */
static gint64 pipe_wall_us(const SkimPipeline *p) {
  return p->offline ? p->stream_us + p->wall_off_us : g_get_real_time();
}

/* Decode-log timestamp: STREAM time offline (deterministic replays), wall
 * clock live. */
static void pipe_log_stamp(const SkimPipeline *p, const IqBlock *b,
                           char *buf, gsize n) {
  if (p->offline) {
    guint sec = (guint)((double)p->frames / MAX(b->rate, 1.0));
    g_snprintf(buf, n, "%02u:%02u:%02u", sec / 3600, (sec / 60) % 60,
               sec % 60);
  } else {
    GDateTime *now = g_date_time_new_now_local();
    char *ts = g_date_time_format(now, "%H:%M:%S");
    g_strlcpy(buf, ts, n);
    g_free(ts);
    g_date_time_unref(now);
  }
}

/* CW decoder pick: v3 (decode_cw_v3.c, the weak-signal rebuild) is the
 * DEFAULT on this branch; the soft-decision Viterbi v2 was the default since
 * 2026-08-04 (Richard's call after the 2026-08-01 contest session ran it
 * live all day). v1 stays in the tree as the classical fallback; DeepCW
 * (2026-09-12) is the neural engine behind the app's "CW engine" switch.
 * The config carries the choice; SKIM_CW_ENGINE=v1|v2|deepcw overrides it
 * for replays and probes, and the old SKIM_CW_V1=1 / SKIM_CW_V2 spellings
 * keep meaning what they said. One process = one backend (per-channel
 * states are not mixable), so the pick is made ONCE at pipeline_new. */
static SkimCwEngine cw_engine_pick(const SkimPipelineConfig *cfg) {
  SkimCwEngine e = cfg->cw_engine;
  const char *env = g_getenv("SKIM_CW_ENGINE");
  if (env && env[0]) {
    if (g_ascii_strcasecmp(env, "v1") == 0)          { e = SKIM_CW_ENGINE_V1; }
    else if (g_ascii_strcasecmp(env, "v2") == 0)     { e = SKIM_CW_ENGINE_V2; }
    else if (g_ascii_strcasecmp(env, "v3") == 0 || g_ascii_strcasecmp(env, "v3.1") == 0) {
      e = SKIM_CW_ENGINE_V3;
    }
    else if (g_ascii_strcasecmp(env, "deepcw") == 0) { e = SKIM_CW_ENGINE_DEEPCW; }
    else if (g_ascii_strcasecmp(env, "v4") == 0)     { e = SKIM_CW_ENGINE_V4; }
    else { g_warning("SKIM_CW_ENGINE=%s: unknown (v1|v2|v3|v4|deepcw) — ignored", env); }
  } else if (g_getenv("SKIM_CW_V1")) {
    e = SKIM_CW_ENGINE_V1;
  }
  if (e == SKIM_CW_ENGINE_DEEPCW) {
    GError *err = NULL;
    if (!skim_decode_deepcw_available(&err)) {
      g_warning("DeepCW engine not available (%s) — falling back to the "
                "classical v3 decoder", err ? err->message : "?");
      g_clear_error(&err);
      e = SKIM_CW_ENGINE_V3;
    }
  }
  if (e == SKIM_CW_ENGINE_V4) {
    GError *err = NULL;
    if (!skim_decode_cw_v4_available(&err)) {
      g_warning("CW v4 not available (%s) — falling back to the classical v3 decoder",
                err ? err->message : "?");
      g_clear_error(&err);
      e = SKIM_CW_ENGINE_V3;
    }
  }
  return e;
}

/* The RTTY engine: the config's, SKIM_RTTY_ENGINE=classic|deep over it
 * (replays, probes); DeepRTTY falls back to the classic engine only if its
 * built-in network cannot load. Once, at pipeline_new. */
static SkimRttyEngine rtty_engine_pick(const SkimPipelineConfig *cfg) {
  SkimRttyEngine e = cfg->rtty_engine;
  const char *env = g_getenv("SKIM_RTTY_ENGINE");
  if (env && env[0]) {
    if (g_ascii_strcasecmp(env, "classic") == 0)   { e = SKIM_RTTY_ENGINE_CLASSIC; }
    else if (g_ascii_strcasecmp(env, "deep") == 0) { e = SKIM_RTTY_ENGINE_DEEP; }
    else { g_warning("SKIM_RTTY_ENGINE=%s: unknown (classic|deep) — ignored", env); }
  }
  const char *why = NULL;
  if (e == SKIM_RTTY_ENGINE_DEEP && !skim_decode_rtty_deep_available(&why)) {
    g_warning("DeepRTTY not available (%s) — falling back to the classic RTTY engine",
              why ? why : "?");
    e = SKIM_RTTY_ENGINE_CLASSIC;
  }
  return e;
}

static const SkimDecodeBackend *cw_backend(const SkimPipeline *p) {
  switch (p->cw_engine) {
    case SKIM_CW_ENGINE_V1:     return skim_decode_cw();
    case SKIM_CW_ENGINE_DEEPCW: return skim_decode_deepcw();
    case SKIM_CW_ENGINE_V3:     return skim_decode_cw_v3();
    case SKIM_CW_ENGINE_V4:     return skim_decode_cw_v4();
    default:                    return skim_decode_cw_v2();
  }
}

/* The pipeline's backend follows its configured mode. One process = one
 * backend per pipeline (per-channel states are not mixable). */
static const SkimDecodeBackend *pipe_backend(const SkimPipeline *p) {
  if (p->cfg.mode == SKIM_PIPELINE_MODE_RTTY) {
    return p->rtty_engine == SKIM_RTTY_ENGINE_DEEP ? skim_decode_rtty_deep() : skim_decode_rtty();
  }
  return cw_backend(p);
}

const char *skim_pipeline_cw_engine_name(const SkimPipeline *p) {
  if (p->cfg.mode == SKIM_PIPELINE_MODE_RTTY) {
    return p->rtty_engine == SKIM_RTTY_ENGINE_DEEP ? "rtty-deep" : "rtty";
  }
  switch (p->cw_engine) {
    case SKIM_CW_ENGINE_V1:     return "cw-v1";
    case SKIM_CW_ENGINE_DEEPCW: return "deepcw";
    case SKIM_CW_ENGINE_V3:     return "cw-v3.1";   /* v3 + the precision rules */
    case SKIM_CW_ENGINE_V4:     /* v4.1 = v4 + the evidence extractor (2026-12-04, Dan) */
                                return p->ev ? "cw-v4.1" : "cw-v4";
    default:                    return "cw-v2";
  }
}

static const char *pipe_mode_str(const SkimPipeline *p) {
  return p->cfg.mode == SKIM_PIPELINE_MODE_RTTY ? "RTTY" : "CW";
}

static void station_gone_fwd(const SkimStation *st, gpointer user);

/* What phasing did for a station of a phased band, as the spot's tap takes
 * it (G over the better antenna as the record took it, over A, B − A, B's
 * phase, A's share); FALSE for an unphased one. */
gboolean skim_pipeline_station_phase(const SkimStation *st, SkimRbnPhase *out) {
  if (!st || !st->phased) { return FALSE; }
  const double meter = st->snr2_b_db - st->snr2_a_db;
  const gboolean held = st->held && isfinite(st->ab_held_db);
  *out = (SkimRbnPhase){ st->phase_gain_db, st->phase_a_db, held ? st->ab_held_db : meter,
                         st->phase_deg, st->share_a, held, meter, st->phase_meter_db,
                         held && st->phase_meas, st->phase_how };
  return TRUE;
}

/* RBN spot_out sink → the telnet feed (user = the borrowed SkimRbnFeed). */
static void rbn_sink_fwd(const char *call, const char *mode, double freq_hz,
                         double snr_db, double speed, gpointer user) {
  SkimPipeline *p = user;
  /* the learned gate scores the line the hand gate let through; in shadow
   * it only reports, with feed_gate_on it holds back a line below its
   * threshold — before the fold counts it as sent */
  double x[SKIM_FEED_GATE_NFEAT];
  double lr = 1.0;
  if (p->fgate) {
    skim_feed_gate_track_features(p->fgtrack, pipe_now_us(p), pipe_wall_us(p),
                                  call, freq_hz, p->band, x);
    lr = skim_feed_gate_p(p->fgate, x);
    g_atomic_int_inc(&p->fg_spots);
    if (lr < skim_feed_gate_threshold(p->fgate)) {
      g_atomic_int_inc(&p->fg_below);
      if (p->cfg.feed_gate_on) {
        skim_gatelog_event(p->glog, pipe_now_us(p), pipe_wall_us(p), "gate_drop", call,
                           freq_hz, snr_db, speed);
        return;
      }
    }
  }
  /* SKIM_FEED_TRACE=1: every line that goes on the wire, after the policy,
   * spot_out's dedup and the learned gate — what an A/B of two feed
   * policies compares. The time is the pipeline clock: stream seconds
   * offline (a replay lines its feed up with a live log of the same
   * recording), monotonic live. */
  if (g_getenv("SKIM_FEED_TRACE")) {
    g_printerr("feed: %-10s %10.1f kHz %3.0f dB %3.0f wpm t=%.1f\n", call,
               freq_hz / 1000.0, snr_db, speed, pipe_now_us(p) / 1e6);
  }
  /* SKIM_SNR_TRACE=1: the shadow SNR (snr_meter.h) beside the one the
   * line carries — what a comparison with CW Skimmer Server calibrates. */
  if (g_getenv("SKIM_SNR_TRACE")) {
    const SkimStation *st = skim_station_table_lookup(p->stations, call);
    const double s2500 = st ? st->snr2_db : NAN;
    g_printerr("snr: %-10s %10.1f kHz %3.0f dB snr2500 %5.1f esn0dot %5.1f "
               "%3.0f wpm t=%.1f\n", call, freq_hz / 1000.0, snr_db, s2500,
               skim_snr_esn0_dot(s2500, speed), speed, pipe_now_us(p) / 1e6);
  }
  if (p->rbn_fold) {
    const SkimStation *st = skim_station_table_lookup(p->stations, call);
    skim_feed_fold_sent(p->rbn_fold, call, freq_hz, pipe_now_us(p),
                        st ? st->hearings : 0, skim_callsign_dict_has(call));
  }
  if (p->fgate) {
    skim_gatelog_spot(p->glog, pipe_now_us(p), pipe_wall_us(p), call, freq_hz,
                      snr_db, speed, lr, x, SKIM_FEED_GATE_NFEAT);
  } else {
    skim_gatelog_event(p->glog, pipe_now_us(p), pipe_wall_us(p), "spot", call,
                       freq_hz, snr_db, speed);
  }
  /* a phased band: what phasing did for this station (the tap's, not the line's) */
  const SkimStation *pst = p->pmeter ? skim_station_table_lookup(p->stations, call) : NULL;
  SkimRbnPhase ph;
  if (skim_pipeline_station_phase(pst, &ph)) {
    skim_rbn_feed_spot_phased(p->cfg.rbn, call, mode, freq_hz, snr_db, speed, &ph);
  } else {
    skim_rbn_feed_spot(p->cfg.rbn, call, mode, freq_hz, snr_db, speed);
  }
}

/* A phased band: what each antenna and the combination give channel c's
 * station (engine thread) — the spot's Φ dB on the page; nothing unphased. */
static void phase_fill(SkimPipeline *p, SkimStation *st, guint c) {
  if (!p->pmeter) { return; }
  st->phased = TRUE;
  st->snr2_a_db = skim_phase_meter_snr(p->pmeter, SKIM_PH_A, c);
  st->snr2_b_db = p->b_missing ? NAN : skim_phase_meter_snr(p->pmeter, SKIM_PH_B, c);
  const double sy = skim_phase_meter_snr(p->pmeter, SKIM_PH_Y, c);
  const double best = isnan(st->snr2_b_db) || st->snr2_a_db >= st->snr2_b_db
                          ? st->snr2_a_db : st->snr2_b_db;
  /* the three meters' view (each its own floor, peak and history — on a
   * station that comes and goes they part by dB either way): the tip only */
  st->phase_meter_db = isnan(sy) || isnan(best) ? NAN : sy - best;
  st->phase_gain_db = st->phase_a_db = NAN;
  SkimCombinerChanInfo ci;
  const gboolean info = p->comb && !p->b_missing && skim_combiner_chan_info(p->comb, c, &ci);
  st->phase_deg = info ? ci.sig_phase_deg : NAN;
  /* what its channel's weight is — Auto's own choice there (the DX cluster's
   * A↔B); antenna B's stream missing: A alone */
  st->phase_how = (guint8)(info ? ci.how : p->b_missing ? SKIM_PHASE_HOW_A : SKIM_PHASE_HOW_NONE);
  /* each antenna's part of the station in the output (Dan, 2026-12-04: "z
   * jaké antény šel signál z kolika procent"): |ca|²·P_A against |cb|²·P_B —
   * the station's power on each (the combiner's, while it steers there),
   * else its SNR on each as the meters read it (the noise taken alike) */
  st->share_a = p->b_missing ? 1.0 : NAN;
  /* the combiner's own B − A, where it holds the station: the one its
   * weight (and so share_a) follows — the meters' (snr2_*) are a longer,
   * other view, and on a weak or fading station they differ by dB
   * (Dan, 2026-12-05: "74|26 a proužek žlutý doprava") */
  st->held = info && ci.steered && isfinite(ci.sig_a) && isfinite(ci.sig_b) && ci.sig_a > 0 &&
             ci.sig_b > 0 && ci.noise_a > 0 && ci.noise_b > 0;
  st->ab_held_db = st->held ? 10.0 * log10((ci.sig_b / ci.noise_b) / (ci.sig_a / ci.noise_a)) : NAN;
  /* what phasing gave it (Dan, 2026-12-05: "−7.9", "+21.6 at 32|68 %"): the
   * combiner's estimate of the weight applied — the station's λ·v·vᴴ and the
   * noise R_n alike for A, B and the output, so two antennas give what they
   * can (MRC about +3 dB at most, MVDR more only with a null on something) */
  if (st->held && isfinite(ci.gain_db)) {
    const double sa = ci.sig_a / ci.noise_a, sb = ci.sig_b / ci.noise_b;
    st->phase_gain_db = ci.gain_db;
    st->phase_a_db = ci.gain_db + 10.0 * log10(MAX(sa, sb) / sa);
  }
  /* measured, where its decoder holds it keyed (Dan, 2026-12-05: a number
   * that can say "it lost"): the output's, A's and B's SNR on the same
   * marks and spaces — over the estimate, which is the weight's own model */
  st->phase_meas = info && ci.meas;
  if (st->phase_meas) {
    st->held = TRUE;
    st->ab_held_db = ci.meas_ab_db;
    st->phase_gain_db = ci.meas_gain_db;
    st->phase_a_db = ci.meas_gain_a_db;
  }
  if (info) {
    double pa = ci.sig_a, pb = ci.sig_b;
    if (!(isfinite(pa) && isfinite(pb))) {
      pa = isfinite(st->snr2_a_db) ? pow(10.0, st->snr2_a_db / 10.0) : NAN;
      pb = isfinite(st->snr2_b_db) ? pow(10.0, st->snr2_b_db / 10.0) : NAN;
    }
    const double ya = (ci.ca[0] * ci.ca[0] + ci.ca[1] * ci.ca[1]) * pa;
    const double yb = (ci.cb[0] * ci.cb[0] + ci.cb[1] * ci.cb[1]) * pb;
    if (isfinite(ya) && isfinite(yb) && ya + yb > 0) { st->share_a = ya / (ya + yb); }
  }
}

/* The channel whose centre lies nearest hz (the last block's centre). */
static guint chan_of_hz(const SkimPipeline *p, double hz) {
  guint best = 0;
  double bd = INFINITY;
  for (guint c = 0; c < p->nchan; c++) {
    const double d = fabs(p->center_hz + skim_channelizer_offset_hz(p->bank, c) - hz);
    if (d < bd) { bd = d; best = c; }
  }
  return best;
}

static void ev_spot(const SkimCallevSpot *s, gpointer user);

SkimPipeline *skim_pipeline_new(const SkimPipelineConfig *cfg) {
  SkimPipeline *p = g_new0(SkimPipeline, 1);
  p->cfg = *cfg;
  p->cw_engine = cw_engine_pick(cfg);
  p->rtty_engine = cfg->mode == SKIM_PIPELINE_MODE_RTTY ? rtty_engine_pick(cfg)
                                                       : SKIM_RTTY_ENGINE_CLASSIC;
  p->pairs = skim_rtty_pairs_ref(cfg->rtty_pairs);
  p->host = g_strdup(cfg->host ? cfg->host
                    : cfg->source == SKIM_PIPELINE_SOURCE_HPSDR ? "192.168.1.21"
                                                                : "127.0.0.1");
  p->cfg.host = p->host;
  p->dlog_path = g_strdup(cfg->decode_log_path);
  if (p->cfg.chan_bw_hz <= 0) {
    p->cfg.chan_bw_hz =
        p->cfg.mode == SKIM_PIPELINE_MODE_RTTY ? 250.0 : 125.0;
  }
  /* DeepRTTY reads 800 S/s channels: its bank is 400 Hz apart, whatever
   * the caller asked for the classic engine */
  if (p->rtty_engine == SKIM_RTTY_ENGINE_DEEP) { p->cfg.chan_bw_hz = SKIM_RTTY_DEEP_CHAN_HZ; }
  /* SKIM_TONE_FOCUS arms the splitter too (focus lives inside it): a lone
   * carrier gets a narrow slot on its own tone (~4 dB of envelope SNR on a
   * 125 Hz channel). Numeric values ≥ 5 pick the cutoff; "1" = 25 Hz.
   * CW machinery only: to the splitter an FSK pair IS two carriers — in
   * RTTY mode it would tear every station into two half-signal slots, so
   * the mode ignores both env vars. */
  if (p->cfg.mode == SKIM_PIPELINE_MODE_CW) {
    const char *fenv = g_getenv("SKIM_TONE_FOCUS");
    if (fenv) {
      const double v = g_ascii_strtod(fenv, NULL);
      p->focus_fc = (v >= 5.0) ? v : 25.0;
    }
    p->use_split = g_getenv("SKIM_TONE_SPLIT") != NULL || fenv != NULL;
  }
  g_mutex_init(&p->phase_lock);
  g_mutex_init(&p->pf_lock);
  g_cond_init(&p->pf_wake);
  g_cond_init(&p->pf_done);
  if (cfg->phased) {
    if (cfg->phase) { p->phase_cfg = *cfg->phase; }
    else { skim_combiner_config_default(&p->phase_cfg); }
  }
  p->cfg.phase = NULL;                         /* copied: never dangles     */
  p->stations = skim_station_table_new();
  skim_station_table_set_gone_cb(p->stations, station_gone_fwd, p);
  p->queue    = g_async_queue_new();
  p->hits     = g_array_new(FALSE, FALSE, sizeof(Hit));
  /* Logbook dup lookup — pipeline-lifetime like the RBN memo: the verdict
   * cache rides out reconnects. Harmless when no logbook listens. */
  if (p->cfg.rbn) {
    /* Lives for the pipeline's whole life (not per-connection like the TCI
     * sink): the dedup memo rides out reconnects, no re-spot burst. */
    p->rbn_spots = skim_spot_out_new(NULL);
    const char *mk = g_getenv("SKIM_RBN_MEMO");
    p->rbn_memo_keep = mk && mk[0] ? atoi(mk) != 0 : RBN_MEMO_KEEP_DEFAULT;
    skim_spot_out_set_clock(p->rbn_spots, pipe_clock_cb, p);
    skim_spot_out_set_policy(p->rbn_spots, RBN_RESPOT_S, RBN_QSY_HZ,
                             RBN_MAX_PER_S);
    skim_spot_out_set_sink(p->rbn_spots, rbn_sink_fwd, p);
    p->rbn_min = p->cfg.rbn_min_score > 0 ? p->cfg.rbn_min_score
                                          : RBN_MIN_SCORE_DEFAULT;
    p->rbn_hearings = p->cfg.rbn_min_hearings > 0 ? p->cfg.rbn_min_hearings
                                                  : RBN_MIN_HEARINGS_DEFAULT;
    const double settle = p->cfg.rbn_settle_s == 0 ? RBN_SETTLE_S_DEFAULT
                                                   : p->cfg.rbn_settle_s;
    p->rbn_settle_us = settle > 0 ? (gint64)(settle * G_USEC_PER_SEC) : 0;
    /* SKIM_GATE_SETTLE_NODICT overrides the config (experiments) */
    const char *ndenv = g_getenv("SKIM_GATE_SETTLE_NODICT");
    const double nd = ndenv && ndenv[0] ? g_ascii_strtod(ndenv, NULL)
                    : p->cfg.rbn_settle_nodict_s == 0 ? RBN_SETTLE_NODICT_S_DEFAULT
                                                      : p->cfg.rbn_settle_nodict_s;
    p->rbn_settle_nd_us = nd > 0 && p->rbn_settle_us > 0
                              ? MAX((gint64)(nd * G_USEC_PER_SEC), p->rbn_settle_us)
                              : p->rbn_settle_us;
    const double fresh = p->cfg.rbn_fresh_s == 0 ? RBN_FRESH_S_DEFAULT
                                                 : p->cfg.rbn_fresh_s;
    p->rbn_fresh_us = fresh > 0 ? (gint64)(fresh * G_USEC_PER_SEC) : 0;
    const double fold = p->cfg.rbn_fold_s == 0 ? RBN_FOLD_S_DEFAULT
                                               : p->cfg.rbn_fold_s;
    if (fold > 0) {
      p->rbn_fold_us = (gint64)(fold * G_USEC_PER_SEC);
      p->rbn_fold = skim_feed_fold_new(p->rbn_fold_us,
                                       p->rbn_fold_us + RBN_RESPOT_S * G_USEC_PER_SEC,
                                       RBN_FOLD_HZ);
    }
    p->rbn_pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                           g_free);
    /* defaults measured on CQ WW 2012 (docs/CQWW2012.md); "0" = off */
    const char *nenv = g_getenv("SKIM_GATE_NEAR");
    p->near_hz = nenv && nenv[0] ? g_ascii_strtod(nenv, NULL) : 300.0;
    const char *denv = g_getenv("SKIM_GATE_NEAR_DICT");
    p->near_dict = denv && denv[0] ? g_ascii_strtod(denv, NULL) : 2.0;
    const char *tenv = g_getenv("SKIM_GATE_NEAR_TTL");
    p->near_ttl_us = (gint64)((tenv && tenv[0] ? g_ascii_strtod(tenv, NULL)
                                               : 3600.0) * G_USEC_PER_SEC);
    p->near = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  }
  {
    const gboolean rdeep = p->cfg.mode == SKIM_PIPELINE_MODE_RTTY &&
                           p->rtty_engine == SKIM_RTTY_ENGINE_DEEP;
    const char *wt = g_getenv(rdeep ? "SKIM_DRTTY_WTAP" : "SKIM_DCW4_WTAP");
    const gboolean words = (p->cw_engine == SKIM_CW_ENGINE_V4 && p->cfg.mode == SKIM_PIPELINE_MODE_CW) || rdeep;
    if (wt && *wt && words) {
      char *mp = g_strdup_printf("%s.map", wt);
      p->wmap = fopen(mp, "w");
      g_free(mp);
    } else if (cfg->wmap_path && words) {
      p->wmap = fopen(cfg->wmap_path, "a");
      if (p->wmap) { setvbuf(p->wmap, NULL, _IOLBF, 0); }
    }
    if (cfg->ev_trace_path) {
      p->evtrace = fopen(cfg->ev_trace_path, "a");
      if (p->evtrace) { setvbuf(p->evtrace, NULL, _IOLBF, 0); }
    }
  }
  {
    gboolean on = p->cfg.ev;
    SkimCallevPreset pre = p->cfg.ev_preset;
    const char *e = g_getenv("SKIM_EXTRACT");
    if (e && *e) {
      if (g_ascii_strcasecmp(e, "current") == 0) { on = FALSE; }
      else if (skim_callev_preset_parse(e, &pre)) { on = TRUE; }
    }
    if (on && p->cw_engine == SKIM_CW_ENGINE_V4 && p->cfg.mode == SKIM_PIPELINE_MODE_CW) {
      p->ev = skim_callev_new(pre, ev_spot, p);
      if (p->heard_cb) { skim_callev_set_callers(p->ev, TRUE); }
      p->ev_batch = g_ptr_array_new_with_free_func((GDestroyNotify)skim_callev_word_free);
      skim_decode_cw_v4_words(TRUE);
    }
  }
  if (p->cfg.mode == SKIM_PIPELINE_MODE_RTTY && p->rtty_engine == SKIM_RTTY_ENGINE_DEEP) {
    gboolean on = p->cfg.rtty_ev;
    SkimCallevPreset pre = p->cfg.rtty_ev_preset;
    const char *e = g_getenv("SKIM_EXTRACT_RTTY");
    if (e && *e) {
      if (g_ascii_strcasecmp(e, "current") == 0) { on = FALSE; }
      else if (skim_callev_preset_parse(e, &pre)) { on = TRUE; }
    }
    if (on) {
      p->ev = skim_callev_new_rtty(pre, ev_spot, p);
      p->ev_batch = g_ptr_array_new_with_free_func((GDestroyNotify)skim_callev_word_free);
      skim_decode_rtty_deep_words(TRUE);
    }
  }
  if (p->cfg.tap_path || p->cfg.gatelog_path) {
    p->glog = skim_gatelog_open(p->cfg.tap_path, p->cfg.gatelog_path,
                                skim_pipeline_cw_engine_name(p), NSLOT);
  }
  p->band = g_strdup(cfg->band);
  p->cfg.band = p->band;
  if (p->cfg.feed_gate && p->cfg.rbn) {
    p->fgate = skim_feed_gate_ref(p->cfg.feed_gate);
    p->fgtrack = skim_feed_gate_track_new(skim_feed_gate_win_s(p->fgate),
                                          skim_feed_gate_near_khz(p->fgate));
  } else if (p->cfg.feed_gate_path && p->cfg.rbn) {
    GError *err = NULL;
    p->fgate = skim_feed_gate_load(p->cfg.feed_gate_path, &err);
    if (p->fgate) {
      p->fgtrack = skim_feed_gate_track_new(skim_feed_gate_win_s(p->fgate),
                                            skim_feed_gate_near_khz(p->fgate));
    } else {
      g_warning("pipeline: feed gate not loaded, running without: %s",
                err ? err->message : "?");
      g_clear_error(&err);
    }
  }
  p->cfg.feed_gate_path = NULL;                /* borrowed: not kept         */
  p->cfg.feed_gate = NULL;                     /* p->fgate holds the reference */
  if (p->cfg.dict_path) {
    GError *err = NULL;
    if (!skim_callsign_dict_load(p->cfg.dict_path, &err)) {
      g_warning("pipeline: dictionary %s not loaded: %s", p->cfg.dict_path,
                err ? err->message : "?");
      g_clear_error(&err);
    }
  }
  return p;
}

/* ---- the helpers (cfg.threads) ---------------------------------------------------
 *
 * One engine thread a band and mode was the ceiling of a wide band: 10 m at
 * 384 kHz, phased, 3072 channels, ran its thread at 45 % on average and past
 * 100 % for minutes when the band opened (hra3, 2026-12-05 06:56Z: 21 k
 * blocks dropped on 10 m, 3 k on 15 m, the machine three quarters idle). A
 * block's work splits by channel: each channel's combiner, meters and
 * decoder are its own, and the channelizer's ring is read a channel at a
 * time. So a round runs tasks on the engine thread and its helpers — A's and
 * B's channelizer, then the channels in chunks, each chunk's decodes in its
 * own array; the arrays are joined in chunk order, which is the single
 * thread's order, so the output does not move by a byte (gate
 * engine-threads). What the backends share between channels is theirs to
 * guard, as it already was between bands. */

#define PF_CHUNK 32                            /* channels a task            */

typedef struct _PfWorker {
  SkimPipeline *p;
  GThread      *th;
  guint64       cpu_ns;                        /* added to p->pf_cpu_ns so far */
  guint         gen0;                          /* pf_gen when it was made     */
} PfWorker;

static void pf_run_tasks(SkimPipeline *p) {
  const guint n = p->pf_ntask;
  gint t;
  while ((t = g_atomic_int_add(&p->pf_next, 1)) < (gint)n) {
    p->pf_fn(p, (guint)t);
    if (g_atomic_int_dec_and_test(&p->pf_left)) {
      g_mutex_lock(&p->pf_lock);
      g_cond_signal(&p->pf_done);
      g_mutex_unlock(&p->pf_lock);
    }
  }
}

/* Every helper takes part in every round and says so (pf_acked): the next
 * round cannot start while one is still in this one — a helper that woke
 * late would else read this round's task count against the next round's
 * counter, run a task the next round does not have and leave its count
 * wrong (2026-12-05: a replay on 3 threads, 3 replays at once, hung). */
static gpointer pf_thread(gpointer data) {
  PfWorker *w = data;
  SkimPipeline *p = w->p;
  g_mutex_lock(&p->pf_lock);
  guint seen = w->gen0;                        /* a round begun before the
                                                * thread ran is still ours   */
  for (;;) {
    while (p->pf_gen == seen && !p->pf_quit) { g_cond_wait(&p->pf_wake, &p->pf_lock); }
    if (p->pf_quit)
      break;
    seen = p->pf_gen;
    g_mutex_unlock(&p->pf_lock);
    pf_run_tasks(p);
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0) {
      const guint64 ns = (guint64)ts.tv_sec * 1000000000u + (guint64)ts.tv_nsec;
      __atomic_add_fetch(&p->pf_cpu_ns, ns - w->cpu_ns, __ATOMIC_RELAXED);
      w->cpu_ns = ns;
    }
    g_mutex_lock(&p->pf_lock);
    if (++p->pf_acked == p->npw) { g_cond_signal(&p->pf_done); }
  }
  g_mutex_unlock(&p->pf_lock);
  return NULL;
}

/* fn(p, 0 … ntask-1) on the engine thread and the helpers; back when all ran
 * and every helper has been through the round (none can take a task of the
 * next). */
static void pf_for(SkimPipeline *p, guint ntask, void (*fn)(SkimPipeline *, guint)) {
  if (p->npw == 0 || ntask <= 1) {
    for (guint t = 0; t < ntask; t++) { fn(p, t); }
    return;
  }
  g_mutex_lock(&p->pf_lock);
  p->pf_fn = fn;
  p->pf_ntask = ntask;
  g_atomic_int_set(&p->pf_next, 0);
  g_atomic_int_set(&p->pf_left, (gint)ntask);
  p->pf_acked = 0;
  p->pf_gen++;
  g_cond_broadcast(&p->pf_wake);
  g_mutex_unlock(&p->pf_lock);
  pf_run_tasks(p);
  g_mutex_lock(&p->pf_lock);
  while (g_atomic_int_get(&p->pf_left) > 0 || p->pf_acked < p->npw) {
    g_cond_wait(&p->pf_done, &p->pf_lock);
  }
  g_mutex_unlock(&p->pf_lock);
}

static void pf_stop(SkimPipeline *p) {
  if (p->npw) {
    g_mutex_lock(&p->pf_lock);
    p->pf_quit = TRUE;
    g_cond_broadcast(&p->pf_wake);
    g_mutex_unlock(&p->pf_lock);
    for (guint i = 0; i < p->npw; i++) { g_thread_join(p->pw[i].th); }
    p->pf_quit = FALSE;
  }
  g_clear_pointer(&p->pw, g_free);
  p->npw = 0;
  for (guint i = 0; i < p->nchunk; i++) { g_array_free(p->chits[i], TRUE); }
  g_clear_pointer(&p->chits, g_free);
  p->nchunk = 0;
  p->nthreads = 0;
}

guint skim_pipeline_auto_threads(guint nchan, gboolean phased) {
  const guint work = nchan * (phased ? 2u : 1u);
  const guint cap = MAX(g_get_num_processors() / 4, 1u);
  return CLAMP((work + 1535) / 1536, 1u, cap);
}

static guint pf_wanted(const SkimPipeline *p) {
  if (p->split || (p->cfg.mode == SKIM_PIPELINE_MODE_CW &&
                   p->cw_engine == SKIM_CW_ENGINE_DEEPCW))
    return 1;                                  /* shared state across channels */
  guint n = p->cfg.threads;
  const char *e = g_getenv("SKIM_ENGINE_THREADS");
  if (e && e[0]) { n = (guint)g_ascii_strtoull(e, NULL, 10); }
  if (n == 0) { n = skim_pipeline_auto_threads(p->nchan, p->bank_b != NULL || p->cfg.phased); }
  return CLAMP(n, 1u, 64u);
}

/* After a bank is built: the helpers it wants (a new rate may want others). */
static void pf_setup(SkimPipeline *p) {
  const guint want = pf_wanted(p);
  const guint nchunk = (p->nchan + PF_CHUNK - 1) / PF_CHUNK;
  if (want == p->nthreads && nchunk == p->nchunk)
    return;
  pf_stop(p);
  p->nthreads = want;
  if (want <= 1)
    return;
  p->nchunk = nchunk;
  p->chits = g_new(GArray *, nchunk);
  for (guint i = 0; i < nchunk; i++) { p->chits[i] = g_array_new(FALSE, FALSE, sizeof(Hit)); }
  p->npw = want - 1;
  p->pw = g_new0(PfWorker, p->npw);
  for (guint i = 0; i < p->npw; i++) {
    p->pw[i].p = p;
    p->pw[i].gen0 = p->pf_gen;                 /* the engine thread: no round now */
    p->pw[i].th = g_thread_new("skim-engine-h", pf_thread, &p->pw[i]);
  }
}

static void bank_teardown(SkimPipeline *p) {
  const SkimDecodeBackend *cw = pipe_backend(p);
  for (guint i = 0; i < p->nchan * NSLOT; i++) {
    if (p->dec && p->dec[i]) { cw->channel_free(p->dec[i]); }
    if (p->ext && p->ext[i]) { skim_callsign_extractor_free(p->ext[i]); }
  }
  if (p->split) {
    for (guint c = 0; c < p->nchan; c++) { skim_tone_split_free(p->split[c]); }
  }
  g_free(p->dec);
  g_free(p->ext);
  g_free(p->split);
  g_free(p->sgen);
  g_free(p->lvl);
  g_free(p->flock);
  if (p->pmeter) { p->snr = NULL; }           /* the phase meter's own     */
  g_clear_pointer(&p->snr, skim_snr_meter_free);
  g_clear_pointer(&p->pmeter, skim_phase_meter_free);
  g_clear_pointer(&p->comb, skim_combiner_free);
  g_clear_pointer(&p->bank_b, skim_channelizer_free);
  p->dec = NULL;
  p->ext = NULL;
  p->split = NULL;
  p->sgen = NULL;
  p->lvl = NULL;
  p->flock = NULL;
  p->nchan = 0;
  g_clear_pointer(&p->bank, skim_channelizer_free);
}

void skim_pipeline_free(SkimPipeline *p) {
  if (!p)
    return;
  skim_pipeline_stop(p);
  pf_stop(p);
  bank_teardown(p);
  skim_station_table_free(p->stations);
  g_clear_pointer(&p->spots, skim_spot_out_free);
  g_clear_pointer(&p->rbn_spots, skim_spot_out_free);
  g_clear_pointer(&p->rbn_pending, g_hash_table_destroy);
  g_clear_pointer(&p->rbn_fold, skim_feed_fold_free);
  g_clear_pointer(&p->near, g_hash_table_destroy);
  if (p->chdump) {
    for (guint c = 0; c < p->nchan; c++) {
      if (p->chdump[c]) { fclose(p->chdump[c]); }
    }
    g_clear_pointer(&p->chdump, g_free);
  }
  g_clear_pointer(&p->glog, skim_gatelog_close);
  g_clear_pointer(&p->wmap, fclose);
  g_clear_pointer(&p->evtrace, fclose);
  if (p->ev) {
    g_clear_pointer(&p->ev, skim_callev_free);
    g_clear_pointer(&p->ev_batch, g_ptr_array_unref);
    if (p->cfg.mode == SKIM_PIPELINE_MODE_RTTY) { skim_decode_rtty_deep_words(FALSE); }
    else { skim_decode_cw_v4_words(FALSE); }
  }
  g_clear_pointer(&p->fgate, skim_feed_gate_free);
  g_clear_pointer(&p->pairs, skim_rtty_pairs_unref);
  g_clear_pointer(&p->pair_hz, g_free);
  g_clear_pointer(&p->fgtrack, skim_feed_gate_track_free);
  g_free(p->band);
  IqBlock *b;
  while ((b = g_async_queue_try_pop(p->queue)) != NULL) {
    g_free(b->iq);
    g_free(b->iq_b);
    g_free(b);
  }
  g_async_queue_unref(p->queue);
  g_free(p->phase_rows);
  g_free(p->phase_bc);
  g_free(p->phase_ci);
  g_free(p->phase_grp);
  g_mutex_clear(&p->phase_lock);
  g_mutex_clear(&p->pf_lock);
  g_cond_clear(&p->pf_wake);
  g_cond_clear(&p->pf_done);
  g_array_free(p->hits, TRUE);
  g_free(p->host);
  g_free(p->dlog_path);
  g_free(p);
}

void skim_pipeline_set_station_cb(SkimPipeline *p, SkimPipelineStationCb cb, gpointer user) {
  p->station_cb = cb;
  p->station_user = user;
}
void skim_pipeline_set_wall_origin(SkimPipeline *p, gint64 utc_us) {
  p->wall_off_us = utc_us;
}
void skim_pipeline_set_feed_cb(SkimPipeline *p, SkimPipelineFeedCb cb,
                               gpointer user) {
  p->feed_cb = cb;
  p->feed_user = user;
}
void skim_pipeline_set_station_gone_cb(SkimPipeline *p,
                                       SkimPipelineStationGoneCb cb,
                                       gpointer user) {
  p->gone_cb = cb;
  p->gone_user = user;
}

/* Station-table removal (engine thread) → panadapter label + owner. Dead
 * spots used to hang on the radio for the server's whole 10-minute TTL. */
static void station_gone_fwd(const SkimStation *st, gpointer user) {
  SkimPipeline *p = user;
  if (p->spots) { skim_spot_out_delete(p->spots, st->call); }
  /* No delete on the cluster wire — just forget the memo, so a comeback
   * after the TTL re-spots to the RBN at once. */
  if (p->rbn_spots && !p->rbn_memo_keep) {
    skim_spot_out_delete(p->rbn_spots, st->call);
  }
  /* A call still held back dies with its record — that is the point of the
   * hold: a torn "IZ3N" evicted by "IZ3NYG" never reaches the wire. */
  if (p->rbn_pending && g_hash_table_remove(p->rbn_pending, st->call) &&
      g_getenv("SKIM_ST_DEBUG")) {
    g_printerr("rbn: FORGET %s (left the station table)\n", st->call);
  }
  skim_gatelog_event(p->glog, pipe_now_us(p), pipe_wall_us(p), "gone",
                     st->call, st->freq_hz, st->snr_db, st->speed);
  if (p->gone_cb) { p->gone_cb(st, p->gone_user); }
}

/* The tap's clock line, once a second of engine time (gatelog.h). */
static void tap_clock(SkimPipeline *p) {
  if (!p->glog)
    return;
  const gint64 now = pipe_now_us(p);
  if (now - p->tap_clock_us >= G_USEC_PER_SEC || now < p->tap_clock_us) {
    p->tap_clock_us = now;
    skim_gatelog_tap_clock(p->glog, now, pipe_wall_us(p));
  }
}

/* ---- RBN feed policy ------------------------------------------------------------ */

/* The amateur allocations, the widest any ITU region has (Hz). A receiver
 * hears past the band edge — 6992–7000 kHz with 7040 kHz ± 48 — and a
 * "station" there is no amateur to spot (skimmer-compare 2026-10-08: CW
 * Skimmer Server never spots outside its segments, the feed did). */
static const struct { double lo, hi; } HAM_BANDS[] = {
  {   135700,   137800 }, {   472000,   479000 }, {  1800000,  2000000 },
  {  3500000,  4000000 }, {  5351500,  5366500 }, {  7000000,  7300000 },
  { 10100000, 10150000 }, { 14000000, 14350000 }, { 18068000, 18168000 },
  { 21000000, 21450000 }, { 24890000, 24990000 }, { 28000000, 29700000 },
  { 50000000, 54000000 },
};

static gboolean in_ham_band(double hz) {
  for (guint i = 0; i < G_N_ELEMENTS(HAM_BANDS); i++) {
    if (hz >= HAM_BANDS[i].lo && hz <= HAM_BANDS[i].hi) { return TRUE; }
  }
  return FALSE;
}

/* --- near-call conflict (SKIM_GATE_NEAR=<Hz>) ---------------------------------
 * A misread keyed twice the same way passes the hearings rule, and on CQ WW
 * 2012 nine of ten such busts had the RIGHT call read on the same frequency
 * by this very pipeline, mostly minutes earlier (TR2C beside IR2C, N56X
 * beside S56X). A call the dictionary does not know waits while a similar
 * call (≤ 2 edits) within the radius, heard within the TTL
 * (SKIM_GATE_NEAR_TTL, default 3600 s: a misread often comes back half an
 * hour after the right call was read), is either known to the dictionary
 * or read more often. The memo outlives the station
 * table's 2-minute prune: the runner a caller's misread copies may have
 * gone quiet for a while. */
typedef struct { double hz; gint64 at; guint hearings; gboolean dict; } NearRec;

static guint near_edit(const char *a, const char *b) {
  const gsize la = strlen(a), lb = strlen(b);
  if (la > 15 || lb > 15)
    return 99;
  guint prev[16], cur[16];
  for (gsize j = 0; j <= lb; j++) { prev[j] = (guint)j; }
  for (gsize i = 1; i <= la; i++) {
    cur[0] = (guint)i;
    for (gsize j = 1; j <= lb; j++) {
      const guint sub = prev[j - 1] + (a[i - 1] != b[j - 1]);
      cur[j] = MIN(MIN(prev[j] + 1, cur[j - 1] + 1), sub);
    }
    memcpy(prev, cur, (lb + 1) * sizeof(guint));
  }
  return prev[lb];
}

static void near_note(SkimPipeline *p, const SkimStation *st) {
  if (p->near_hz <= 0)
    return;
  NearRec *r = g_hash_table_lookup(p->near, st->call);
  if (!r) {
    r = g_new0(NearRec, 1);
    g_hash_table_insert(p->near, g_strdup(st->call), r);
    r->dict = skim_callsign_dict_has(st->call);
  }
  r->hz = st->freq_hz;
  r->at = pipe_now_us(p);
  r->hearings = MAX(r->hearings, st->hearings);
}

/* The head rule: a call and its own longer reading on the same frequency
 * (SM5D and SM5DAJ, G3M and G3MCK, EA5B and EA5BF) are one station whose
 * tail was lost, not two look-alikes — and the dictionary's word must not
 * decide which one goes out: MASTER.SCP is full of short heads and often
 * lacks the full call. Without it the near-call rule kept the full call
 * (read 298 times) off the wire because SCP knows SM5D, and the head, read
 * once, went out (rec 2, 2026-10-16: 7 of 30 busts). With it the head
 * yields to a longer reading read at least twice and at least as often,
 * and a head never blocks its longer reading unless it was read far more
 * often. A tail that is a word glued on (K, E, R, DX, KN, TU, 5NN, the
 * call's own head again) is no tail. On for the CW v3 decoder since v3.1
 * (v0.8.1), off for v2 and RTTY, which keep their v0.8.0 output;
 * SKIM_GATE_HEAD=1 / =0 forces it on or off for every pipeline. */
static gboolean head_on(const SkimPipeline *p) {
  static gint env = -2;                        /* -1 unset, 0 off, 1 on    */
  if (G_UNLIKELY(env == -2)) {
    const char *e = g_getenv("SKIM_GATE_HEAD");
    env = !e || !e[0] ? -1 : strcmp(e, "0") != 0;
  }
  if (env >= 0) { return env; }
  return p->cfg.mode == SKIM_PIPELINE_MODE_CW && p->cw_engine == SKIM_CW_ENGINE_V3;
}

static gboolean is_head(const char *head, const char *call) {
  const gsize lh = strlen(head), lc = strlen(call);
  if (lh < 3 || lc <= lh || lc > lh + 3 || strncmp(head, call, lh) != 0)
    return FALSE;
  const char *t = call + lh;
  static const char *const glue[] = { "K", "E", "R", "EE", "DX", "KN", "TU", "NN", "5NN" };
  for (guint i = 0; i < G_N_ELEMENTS(glue); i++) {
    if (!strcmp(t, glue[i]))
      return FALSE;
  }
  return strncmp(head, t, strlen(t)) != 0;
}

static gboolean near_conflict(const SkimPipeline *p, const SkimStation *st) {
  if (p->near_hz <= 0)
    return FALSE;
  /* A dictionary call yields only to a much better-read look-alike
   * (SKIM_GATE_NEAR_DICT = how many times better; 0 = never): the short
   * contest calls the dictionary is full of (E2M, M5E, T6A) are exactly
   * what a misread of a neighbour lands on. */
  const gboolean dict = skim_callsign_dict_has(st->call);
  const gboolean head = head_on(p);
  if (dict && p->near_dict <= 0 && !head)
    return FALSE;
  const gint64 now = pipe_now_us(p);
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init(&it, p->near);
  while (g_hash_table_iter_next(&it, &k, &v)) {
    const NearRec *r = v;
    if (now - r->at > p->near_ttl_us) {
      g_hash_table_iter_remove(&it);
      continue;
    }
    if (fabs(r->hz - st->freq_hz) > p->near_hz || strcmp(k, st->call) == 0)
      continue;
    if (head && is_head(st->call, k)) {        /* st lost the tail of k */
      if (r->hearings >= MAX(2u, st->hearings)) {
        if (G_UNLIKELY(g_getenv("SKIM_GATE_NEAR_DEBUG"))) {
          g_printerr("near: %s (%u) is the head of %s (%u) df %.0f\n", st->call,
                     st->hearings, (char *)k, r->hearings, r->hz - st->freq_hz);
        }
        return TRUE;
      }
      continue;
    }
    if (head && is_head(k, st->call)) {        /* k is st without its tail */
      if (r->hearings >= 3 && r->hearings >= 2 * MAX(st->hearings, 1u))
        return TRUE;
      continue;
    }
    if (dict && p->near_dict <= 0)
      continue;
    /* a dictionary call read ONCE (it passed on the dictionary's word
     * alone) yields like an unknown one: to any look-alike that the
     * dictionary knows or that was read at least twice */
    const gboolean rival =
        dict && st->hearings >= 2
            ? r->hearings >= 3 &&
                  r->hearings >= p->near_dict * st->hearings
            : r->dict || r->hearings > MAX(st->hearings, 1u);
    if (rival && near_edit(k, st->call) <= 2) {
      if (G_UNLIKELY(g_getenv("SKIM_GATE_NEAR_DEBUG"))) {
        g_printerr("near: %s (%u) blocked by %s (%u%s) df %.0f ed %u\n",
                   st->call, st->hearings, (char *)k, r->hearings,
                   r->dict ? " scp" : "", r->hz - st->freq_hz,
                   near_edit(k, st->call));
      }
      return TRUE;
    }
  }
  return FALSE;
}

/* May this record go to the network? Inside an amateur band, calling,
 * confident, and either read twice or known to the dictionary — and, with
 * the freshness gate on, read lately, not a stale candidate that noise on a
 * quiet channel brought back. */
static gboolean rbn_gate(const SkimPipeline *p, const SkimStation *st) {
  if (!in_ham_band(st->freq_hz))
    return FALSE;
  if (p->rbn_fresh_us > 0 && pipe_now_us(p) - st->heard_us > p->rbn_fresh_us)
    return FALSE;
  /* SKIM_GATE_DICT_MIN=<score> (default 0.80): a call MASTER.SCP knows
   * needs only this score — one copy in a calling context ("CQ TEST K3XX",
   * dictionary 0.15 + CQ 0.10) is enough, a bare copy (0.70) is not; the
   * near-call conflict below keeps a look-alike of a nearby call off the
   * wire. CQ WW 2012 test hours: units only R heard 116 -> 102 (40 m),
   * 114 -> 99 (80 m), busts within R's. */
  static double dict_min = -1;
  if (G_UNLIKELY(dict_min < 0)) {
    const char *e = g_getenv("SKIM_GATE_DICT_MIN");
    dict_min = e && e[0] ? g_ascii_strtod(e, NULL) : 0.80;  /* "0" = off */
  }
  const gboolean dict = skim_callsign_dict_has(st->call);
  const double need = dict_min > 0 && dict ? MIN(dict_min, p->rbn_min) : p->rbn_min;
  return (st->cq || p->cfg.rbn_any_caller) && st->score >= need &&
         (st->hearings >= p->rbn_hearings || dict) &&
         !near_conflict(p, st);
}

/* FALSE = the twin fold held it off the wire (a busted twin of a call sent
 * lately on this frequency); the caller forgets the hold, so it is judged
 * again when it qualifies next. */
static gboolean rbn_send(SkimPipeline *p, const SkimStation *st) {
  if (p->rbn_fold) {
    const char *by = skim_feed_fold_check(p->rbn_fold, st->call, st->freq_hz,
                                          pipe_now_us(p), st->hearings,
                                          skim_callsign_dict_has(st->call));
    if (by) {
      g_atomic_int_inc(&p->rbn_folded);
      skim_gatelog_event(p->glog, pipe_now_us(p), pipe_wall_us(p), "fold",
                         st->call, st->freq_hz, st->snr_db, st->speed);
      if (g_getenv("SKIM_ST_DEBUG")) {
        g_printerr("rbn: FOLD %s @ %.0f Hz (heard %u) — twin of %s\n", st->call,
                   st->freq_hz, st->hearings, by);
      }
      return FALSE;
    }
  }
  skim_gatelog_event(p->glog, pipe_now_us(p), pipe_wall_us(p), "send",
                     st->call, st->freq_hz, st->snr_db, st->speed);
  if (skim_spot_out_emit(p->rbn_spots, st->call, st->mode, st->freq_hz,
                         st->snr_db, st->speed) && p->feed_cb) {
    p->feed_cb(st, p->feed_user);
  }
  return TRUE;
}

/* A record that passed the gate: the first time it is HELD for the settle
 * time; once settled it goes straight to spot_out, whose own dedup and QSY
 * rules decide what is a new line. */
static void rbn_offer(SkimPipeline *p, const SkimStation *st) {
  if (p->rbn_settle_us <= 0) {
    rbn_send(p, st);
    return;
  }
  /* SKIM_FEED_CONFIRM=N: a held call goes out as soon as it was read N
   * more times — a station still calling confirms itself within seconds,
   * a one-off misread never does — and at the latest when its hold ends.
   * Live 2026-10-16/17: most busts were episodes of a single spot; a
   * longer hold alone (120 s) brought the busts to CW Skimmer's level but
   * lost the stations that call briefly. due[1] = hearings when held. */
  static gint confirm = -1;
  if (G_UNLIKELY(confirm < 0)) {
    const char *e = g_getenv("SKIM_FEED_CONFIRM");
    confirm = e && e[0] ? MAX(atoi(e), 0) : 0;
  }
  gint64 *due = g_hash_table_lookup(p->rbn_pending, st->call);
  if (due && due[0] != 0 && confirm > 0 &&
      st->hearings >= (guint)due[1] + (guint)confirm && rbn_gate(p, st)) {
    if (g_getenv("SKIM_ST_DEBUG")) {
      g_printerr("rbn: CONFIRMED %s (%u reads) t=%.0f s\n", st->call,
                 st->hearings, pipe_now_us(p) / 1e6);
    }
    if (rbn_send(p, st)) {
      due[0] = 0;
    } else {
      g_hash_table_remove(p->rbn_pending, st->call);
    }
    return;
  }
  if (!due) {
    due = g_new(gint64, 2);
    due[1] = st->hearings;
    /* A call the dictionary does not know waits longer (rbn_settle_nodict_s)
     * — the release re-runs the gate, and the near-call conflict needs the
     * right call to have been read by then. */
    *due = pipe_now_us(p) + (skim_callsign_dict_has(st->call)
                                 ? p->rbn_settle_us
                                 : p->rbn_settle_nd_us);
    g_hash_table_insert(p->rbn_pending, g_strdup(st->call), due);
    skim_gatelog_event(p->glog, pipe_now_us(p), pipe_wall_us(p), "hold",
                       st->call, st->freq_hz, st->snr_db, st->speed);
    if (g_getenv("SKIM_ST_DEBUG")) {
      g_printerr("rbn: HOLD %s @ %.0f Hz (heard %u, score %.2f) t=%.0f s\n",
                 st->call, st->freq_hz, st->hearings, st->score,
                 pipe_now_us(p) / 1e6);
    }
  } else if (*due == 0 && !rbn_send(p, st)) {
    g_hash_table_remove(p->rbn_pending, st->call);
  }
}

/* Release the held calls whose time is up — from the table's CURRENT record
 * (frequency, SNR and speed have converged meanwhile), and only while it
 * still passes the gate. Engine thread (live) or the feeding thread
 * (offline); now_us on the pipeline clock. */
static void rbn_settle_tick(SkimPipeline *p, gint64 now_us) {
  if (!p->rbn_pending || p->rbn_settle_us <= 0)
    return;
  GHashTableIter it;
  gpointer key, val;
  g_hash_table_iter_init(&it, p->rbn_pending);
  while (g_hash_table_iter_next(&it, &key, &val)) {
    gint64 *due = val;
    if (*due == 0 || now_us < *due)
      continue;
    const SkimStation *st = skim_station_table_lookup(p->stations, key);
    const gboolean ok = st && rbn_gate(p, st);
    if (g_getenv("SKIM_ST_DEBUG")) {
      g_printerr("rbn: %s %s t=%.0f s\n", ok ? "SEND" : "DROP", (char *)key,
                 now_us / 1e6);
    }
    if (ok && rbn_send(p, st)) {
      *due = 0;
    } else if (ok) {
      g_hash_table_iter_remove(&it);           /* folded: judged again later */
    } else {
      skim_gatelog_event(p->glog, now_us, pipe_wall_us(p), "drop", key,
                         st ? st->freq_hz : 0, st ? st->snr_db : 0,
                         st ? st->speed : 0);
      g_hash_table_iter_remove(&it);           /* may qualify again later    */
    }
  }
}
void skim_pipeline_set_text_cb(SkimPipeline *p, SkimPipelineTextCb cb, gpointer user) {
  p->text_cb = cb;
  p->text_user = user;
}
void skim_pipeline_set_over_cb(SkimPipeline *p, SkimPipelineOverCb cb, gpointer user) {
  p->over_cb = cb;
  p->over_user = user;
}
void skim_pipeline_set_state_cb(SkimPipeline *p, SkimPipelineStateCb cb, gpointer user) {
  p->state_cb = cb;
  p->state_user = user;
}
void skim_pipeline_set_vfo_cb(SkimPipeline *p, SkimPipelineVfoCb cb, gpointer user) {
  p->vfo_cb = cb;
  p->vfo_user = user;
}

/* ---- network-thread side: retune + connection loss ---------------------------- */

static void vfo_fwd_cb(double vfo_hz, gpointer user) {
  SkimPipeline *p = user;
  if (p->vfo_cb) { p->vfo_cb(vfo_hz, p->vfo_user); }
}

static void closed_cb(gpointer user) {
  SkimPipeline *p = user;
  g_atomic_int_set(&p->tx_now, 0);   /* a drop mid-TX must not stick the hold */
  /* The owner reacts (stops the pipeline from ITS thread — never from here:
   * stop() joins threads and would deadlock inside the LWS callback). */
  if (p->state_cb) { p->state_cb(FALSE, "connection lost", p->state_user); }
}

/* trx/tune broadcast → the TX hold (LWS thread; an atomic flag the engine
 * thread reads per block). */
static void tx_fwd_cb(gboolean tx, gpointer user) {
  SkimPipeline *p = user;
  g_atomic_int_set(&p->tx_now, tx ? 1 : 0);
}

/* ---- LWS-thread side: queue the block ---------------------------------------- */

static void iq2_cb(const float *iq, const float *iq_b, guint nframes, double rate,
                   double center, gpointer user) {
  SkimPipeline *p = user;
  p->offered++;
  const gint qlen = g_async_queue_length(p->queue);
  if (qlen >= QUEUE_MAX &&
      (double)g_atomic_int_get(&p->q_frames) >= QUEUE_S * MAX(rate, 1.0)) {
    p->dropped++;                              /* overload: drop, don't stall */
    return;
  }
  IqBlock *b = g_new(IqBlock, 1);
  b->iq = g_memdup2(iq, (gsize)nframes * 2 * sizeof(float));
  b->iq_b = iq_b && p->cfg.phased
                ? g_memdup2(iq_b, (gsize)nframes * 2 * sizeof(float)) : NULL;
  b->nframes   = nframes;
  b->rate      = rate;
  b->center_hz = center;
  g_atomic_int_add(&p->q_frames, (gint)nframes);
  g_async_queue_push(p->queue, b);
}

static void iq_cb(const float *iq, guint nframes, double rate, double center,
                  gpointer user) {
  iq2_cb(iq, NULL, nframes, rate, center, user);
}

/* ---- two antennas (docs/PHASING.md) -------------------------------------------- */

/* B's channelizer (A's geometry), the combiner and the phase meter. A CW
 * band's shadow SNR meter becomes the phase meter's Y: the decoders' floor
 * and the spots' snr2 then read the combination, as the decoders hear it. */
static void phase_build(SkimPipeline *p, double rate, double out_rate) {
  p->bank_b = p->cfg.mode == SKIM_PIPELINE_MODE_RTTY
                  ? skim_channelizer_new_ex(rate, p->cfg.chan_bw_hz,
                                            0.9 * p->cfg.chan_bw_hz, 16)
                  : skim_channelizer_new(rate, p->cfg.chan_bw_hz);
  p->comb = skim_combiner_new(p->nchan, out_rate, &p->phase_cfg);
  p->pmeter = skim_phase_meter_new(p->nchan, out_rate,
                                   SKIM_SNR_CW_ENBW * p->cfg.chan_bw_hz);
  if (!p->bank_b || !p->comb || !p->pmeter) {
    g_warning("pipeline: no phasing for %.0f Hz / %.0f Hz", rate, p->cfg.chan_bw_hz);
    g_clear_pointer(&p->pmeter, skim_phase_meter_free);
    g_clear_pointer(&p->comb, skim_combiner_free);
    g_clear_pointer(&p->bank_b, skim_channelizer_free);
    return;
  }
  if (p->snr) {
    skim_snr_meter_free(p->snr);
    p->snr = skim_phase_meter_snr_meter(p->pmeter, SKIM_PH_Y);
  }
  p->phase_due_us = p->stream_us + G_USEC_PER_SEC;
  g_mutex_lock(&p->phase_lock);
  g_free(p->phase_rows);
  p->phase_rows_n = p->nchan;
  p->phase_rows = g_new(gint8, 4 * p->nchan);
  memset(p->phase_rows, SKIM_PHASE_NONE, 4 * p->nchan);
  g_free(p->phase_bc);
  p->phase_bc = g_new0(float, 8 * p->nchan);   /* the band's, then the digital modes' */
  for (guint i = 0; i < p->nchan; i++) { p->phase_bc[4 * (p->nchan + i)] = 1.0f; }
  g_free(p->phase_ci);
  p->phase_ci = g_new0(SkimCombinerChanInfo, p->nchan);
  g_free(p->phase_grp);
  p->phase_grp_n = skim_combiner_groups(p->comb);
  p->phase_grp = g_new0(SkimPipelinePhaseGroup, MAX(p->phase_grp_n, 1u));
  for (guint i = 0; i < p->nchan; i++) { p->phase_bc[4 * i] = 1.0f; }
  memset(&p->phase_snap, 0, sizeof(p->phase_snap));
  g_mutex_unlock(&p->phase_lock);
}

/* A centre change (or B back after a gap): learn afresh. */
static void phase_restart(SkimPipeline *p) {
  if (!p->pmeter)
    return;
  const double out_rate = skim_channelizer_out_rate(p->bank);
  const gboolean cw_snr = p->snr != NULL;
  p->snr = NULL;
  skim_phase_meter_free(p->pmeter);
  p->pmeter = skim_phase_meter_new(p->nchan, out_rate,
                                   SKIM_SNR_CW_ENBW * p->cfg.chan_bw_hz);
  if (cw_snr) { p->snr = skim_phase_meter_snr_meter(p->pmeter, SKIM_PH_Y); }
  skim_combiner_reset(p->comb);
}

/* Once a second (stream time): the live settings, the weights, the
 * meters, the snapshot the other threads read. */
static void phase_update(SkimPipeline *p, double center_hz) {
  g_mutex_lock(&p->phase_lock);
  if (p->phase_pending) {
    p->phase_pending = FALSE;
    skim_combiner_set_mode(p->comb, p->pend_mode);
    skim_combiner_set_fixed(p->comb, p->pend_gain, p->pend_phase);
    p->phase_cfg.mode = p->pend_mode;
    p->phase_cfg.fixed_gain_db = p->pend_gain;
    p->phase_cfg.fixed_phase_deg = p->pend_phase;
  }
  /* the hand-set channels, by frequency (a retune moves them with it) */
  skim_combiner_clear_manual(p->comb);
  for (guint m = 0; m < p->nman; m++) {
    guint best = 0;
    double bd = INFINITY;
    for (guint c = 0; c < p->nchan; c++) {
      const double d = fabs(center_hz + skim_channelizer_offset_hz(p->bank, c) - p->man[m].hz);
      if (d < bd) { bd = d; best = c; }
    }
    if (bd <= p->cfg.chan_bw_hz) {
      skim_combiner_set_manual(p->comb, best, TRUE, p->man[m].g, p->man[m].ph);
    }
  }
  /* the digital windows that decided: their channels' reference antenna */
  skim_combiner_clear_digi_ref(p->comb);
  const gint64 mono = g_get_monotonic_time();
  guint keep = 0;
  for (guint m = 0; m < p->nwin; m++) {
    if (mono - p->win[m].last_us > WIN_REF_IDLE_S * G_USEC_PER_SEC) { continue; }
    p->win[keep++] = p->win[m];
  }
  p->nwin = keep;
  for (guint m = 0; m < p->nwin; m++) {
    if (p->win[m].w.ref < 0) { continue; }
    for (guint c = 0; c < p->nchan; c++) {
      const double f = center_hz + skim_channelizer_offset_hz(p->bank, c);
      if (f >= p->win[m].w.lo_hz && f <= p->win[m].w.hi_hz) {
        skim_combiner_set_digi_ref(p->comb, c, p->win[m].w.ref);
      }
    }
  }
  g_mutex_unlock(&p->phase_lock);
  if (p->b_missing) {
    if (p->snr) { skim_snr_meter_refresh(p->snr); }  /* the floor A gives */
  } else {
    skim_combiner_update(p->comb);
    skim_phase_meter_refresh(p->pmeter, p->comb);
  }
  const SkimPhaseMode mode = skim_combiner_mode(p->comb);
  /* A or B alone: the line shows what the adaptive weight would give; in
   * Fixed it shows what the hand-set weight does (that is how it is tuned) */
  const gboolean est = mode == SKIM_PHASE_A || mode == SKIM_PHASE_B;
  g_mutex_lock(&p->phase_lock);
  SkimPipelinePhase *o = &p->phase_snap;
  o->phased = TRUE;
  o->b_missing = p->b_missing;
  o->est = est;
  o->mode = mode;
  o->fixed_gain_db = p->phase_cfg.fixed_gain_db;
  o->fixed_phase_deg = p->phase_cfg.fixed_phase_deg;
  o->centre_hz = center_hz;
  o->nchan = p->nchan;
  o->spacing_hz = p->cfg.chan_bw_hz;
  o->first_hz = skim_channelizer_offset_hz(p->bank, (p->nchan / 2 + 1) % p->nchan);
  o->updates = skim_combiner_updates(p->comb);
  skim_phase_meter_summary(p->pmeter, &o->sum);
  o->enbw_hz = SKIM_SNR_CW_ENBW * p->cfg.chan_bw_hz;
  o->null_coh = -1.0;
  if (!p->b_missing && !skim_combiner_null_weight(p->comb, &o->null_gain_db, &o->null_phase_deg,
                                                   &o->null_coh)) {
    o->null_coh = -1.0;
  }
  for (guint i = 0; i < p->nchan; i++) {
    const guint k = (i + p->nchan / 2 + 1) % p->nchan;  /* low to high */
    if (!skim_combiner_chan_info(p->comb, k, &p->phase_ci[i])) {
      memset(&p->phase_ci[i], 0, sizeof(p->phase_ci[i]));
    }
    /* measured where a CW station is held; else what the combiner's own
     * estimate says of the weight applied (the three meters' difference
     * left this row 2026-12-05: each its own floor and peak, ±10 dB on a
     * station that comes and goes) */
    const double mg = p->b_missing ? NAN : skim_phase_meter_meas(p->pmeter, k);
    const double g = p->b_missing ? NAN
                     : est ? skim_phase_meter_gain_est(p->pmeter, k)
                     : !isnan(mg) ? mg
                     : p->phase_ci[i].steered ? p->phase_ci[i].gain_db : NAN;
    const double d = p->b_missing ? NAN
                     : est ? skim_phase_meter_drop_est(p->pmeter, k)
                           : skim_phase_meter_drop(p->pmeter, k);
    const double y = skim_combiner_coherence(p->comb, skim_combiner_group_of(p->comb, k));
    float ca[2], cb[2];
    skim_combiner_band_coef(p->comb, k, ca, cb);
    if (p->b_missing) {                         /* A alone meanwhile        */
      ca[0] = 1.0f;
      ca[1] = cb[0] = cb[1] = 0.0f;
    }
    memcpy(p->phase_bc + 4 * i, ca, sizeof(ca));
    memcpy(p->phase_bc + 4 * i + 2, cb, sizeof(cb));
    skim_combiner_digi_coef(p->comb, k, ca, cb);
    if (p->b_missing) {
      ca[0] = 1.0f;
      ca[1] = cb[0] = cb[1] = 0.0f;
    }
    memcpy(p->phase_bc + 4 * (p->nchan + i), ca, sizeof(ca));
    memcpy(p->phase_bc + 4 * (p->nchan + i) + 2, cb, sizeof(cb));
    p->phase_rows[3 * p->nchan + i] = skim_phase_q8(mg);
    p->phase_rows[i] = skim_phase_q8(g);
    p->phase_rows[p->nchan + i] = skim_phase_q8(d);
    p->phase_rows[2 * p->nchan + i] =
        skim_phase_q8(isnan(y) ? NAN : -10.0 * log10(MAX(1e-6, 1.0 - y)));
  }
  /* the noise groups, for the data log: each its channels' span (the
   * channel at the band's very edge, which wraps, is left out of it) */
  for (guint g = 0; g < p->phase_grp_n; g++) {
    p->phase_grp[g].lo_hz = p->phase_grp[g].hi_hz = NAN;
    skim_combiner_group_info(p->comb, g, &p->phase_grp[g].g);
  }
  for (guint i = 0; i + 1 < p->nchan; i++) {
    const guint g = skim_combiner_group_of(p->comb, (i + p->nchan / 2 + 1) % p->nchan);
    if (g >= p->phase_grp_n) { continue; }
    const double f = center_hz + o->first_hz + i * o->spacing_hz;
    SkimPipelinePhaseGroup *x = &p->phase_grp[g];
    if (isnan(x->lo_hz) || f - o->spacing_hz / 2 < x->lo_hz) { x->lo_hz = f - o->spacing_hz / 2; }
    if (isnan(x->hi_hz) || f + o->spacing_hz / 2 > x->hi_hz) { x->hi_hz = f + o->spacing_hz / 2; }
  }
  g_mutex_unlock(&p->phase_lock);
}

/* One block of channel c: buf holds A's samples and gets the combination
 * (A alone while B is missing); the meters see A, B and the output; a and
 * bb keep A's and B's samples for layer 2 (TRUE: both there). */
static gboolean phase_channel(SkimPipeline *p, guint c, float *buf, guint n, float *a,
                              float *bb) {
  const guint m = skim_channelizer_read(p->bank_b, c, bb, n);
  if (p->b_missing || m != n) {
    skim_snr_meter_push(p->snr, c, buf, n);   /* Y = A */
    return FALSE;
  }
  memcpy(a, buf, (gsize)n * 2 * sizeof(float));
  skim_combiner_process(p->comb, c, a, bb, buf, n);
  skim_phase_meter_push(p->pmeter, c, a, bb, buf, n);
  return TRUE;
}

/* ---- engine thread ------------------------------------------------------------ */

static void bank_build(SkimPipeline *p, double rate) {
  bank_teardown(p);
  /* RTTY: wide passband (0.9·spacing — 225 Hz at the default 250, holding
   * both ±85 Hz tones of a worst-case straddler) + K=16 for the alias
   * skirt; measured in ionospotter-chan-test. CW keeps the classic geometry. */
  p->bank = p->cfg.mode == SKIM_PIPELINE_MODE_RTTY
                ? skim_channelizer_new_ex(rate, p->cfg.chan_bw_hz,
                                          0.9 * p->cfg.chan_bw_hz, 16)
                : skim_channelizer_new(rate, p->cfg.chan_bw_hz);
  if (!p->bank) {
    g_warning("pipeline: no channelizer for %.0f Hz / %.0f Hz", rate,
              p->cfg.chan_bw_hz);
    return;
  }
  p->bank_rate = rate;
  p->nchan = skim_channelizer_count(p->bank);
  g_clear_pointer(&p->pair_hz, g_free);       /* sized for the old bank   */
  p->dec = g_new0(gpointer, p->nchan * NSLOT);
  p->ext = g_new0(SkimCallsignExtractor *, p->nchan * NSLOT);
  p->sgen = g_new0(guint, p->nchan * NSLOT);
  p->lvl = g_new0(double, p->nchan * NSLOT);
  p->flock = g_new0(FreqLock, p->nchan * NSLOT);
  /* SKIM_DUMP_CHAN="c,c,…" + SKIM_DUMP_DIR: the channelizer's raw output
   * of those channels as cf32 (DIR/ch<c>.cf32, from stream time 0) — a
   * decoder benchmark can then run the CW backend alone on real channels. */
  {
    const char *dc = g_getenv("SKIM_DUMP_CHAN"), *dd = g_getenv("SKIM_DUMP_DIR");
    if (dc && dc[0] && dd && dd[0] && !p->chdump) {
      p->chdump = g_new0(FILE *, p->nchan);
      gchar **v = g_strsplit(dc, ",", -1);
      for (gchar **q = v; *q; q++) {
        const guint c = (guint)g_ascii_strtoull(*q, NULL, 10);
        if (c < p->nchan && !p->chdump[c]) {
          char *fn = g_strdup_printf("%s/ch%u.cf32", dd, c);
          p->chdump[c] = fopen(fn, "wb");
          g_free(fn);
        }
      }
      g_strfreev(v);
    }
  }
  if (p->use_split) { p->split = g_new0(SkimToneSplit *, p->nchan); }
  p->center_hz = 0;                            /* fresh states — no flush    */
  const SkimDecodeBackend *cw = pipe_backend(p);
  const double out_rate = skim_channelizer_out_rate(p->bank);
  /* CW only: SNR_2500 means key-down power, which FSK has no spaces for */
  p->snr = p->cfg.mode == SKIM_PIPELINE_MODE_CW
               ? skim_snr_meter_new(p->nchan, out_rate,
                                    SKIM_SNR_CW_ENBW * p->cfg.chan_bw_hz)
               : NULL;
  if (p->cfg.phased) { phase_build(p, rate, out_rate); }
  for (guint c = 0; c < p->nchan; c++) {
    p->dec[SL(c, WIDE_LANE)] = cw->channel_new(out_rate);
    p->ext[SL(c, WIDE_LANE)] = skim_callsign_extractor_new();
    if (p->split) {
      p->split[c] = skim_tone_split_new(out_rate);
      if (p->focus_fc > 0) {
        skim_tone_split_set_focus(p->split[c], p->focus_fc);
      }
    }
  }
  pf_setup(p);
  if (p->state_cb) {
    char detail[128];
    g_snprintf(detail, sizeof(detail), "%u channels × %.0f Hz @ %.0f kHz IQ",
               p->nchan, p->cfg.chan_bw_hz, rate / 1000.0);
    p->state_cb(TRUE, detail, p->state_user);
  }
}

/* Ghost arbitration: a decode from channel c is suppressed when a channel
 * within ±2 spacings holds a clearly stronger signal — the splatter of a
 * strong station decodes several channels away and pollutes the extractors
 * with clipped garbage (31 % of all fragments on the 2026-07-15 contest
 * sample). A +6 dB neighbour kills unconditionally; a +3 dB DIRECT
 * neighbour kills only when the tone sits off-centre in our channel (true
 * in-channel stations stay near their own centre, leakage sits at the
 * passband edge) — that margin protects a genuinely weaker station one
 * channel away from a big gun. */
static gboolean ghost_suppressed(SkimPipeline *p, const double *lvl, guint c,
                                 guint slot, double eff_off) {
  const SkimDecodeBackend *cw = pipe_backend(p);
  /* Measurement only (oracle.h): R heard a station in this channel. */
  if (G_UNLIKELY(skim_oracle_modes() & SKIM_ORACLE_GHOST)) {
    SkimOracleHit oh;
    if (skim_oracle_at(p->center_hz + skim_channelizer_offset_hz(p->bank, c),
                       0.5 * p->cfg.chan_bw_hz,
                       skim_oracle_time(p->stream_us / 1e6), &oh))
      return FALSE;
  }
  const gint M = (gint)p->nchan;
  const gint k = (c <= p->nchan / 2) ? (gint)c : (gint)c - M;
  const double mine = lvl[SL(c, slot)];
  for (gint s = -2; s <= 2; s++) {
    if (s == 0)
      continue;
    const gint kn = k + s;
    const guint cn = (guint)((kn % M + M) % M);
    /* The neighbour's strongest slot: "does that channel hold a clearly
     * stronger signal" is a per-channel question either way. */
    double nb_lvl = 0.0;
    for (guint j = 0; j < NSLOT; j++) { nb_lvl = MAX(nb_lvl, lvl[SL(cn, j)]); }
    const double ratio = nb_lvl / MAX(mine, 1e-12);
    if (ratio >= 2.0) { return TRUE; }                     /* +6 dB          */
    if (ABS(s) == 1 && ratio >= 1.41 &&                     /* +3 dB          */
        fabs(eff_off) > 0.24 * p->cfg.chan_bw_hz) {
      return TRUE;
    }
    /* Same-tone tie-break: a signal midway between two overlapping channels
     * decodes in BOTH at near-equal level (the ±3 dB rule cannot pick a
     * winner) and every character comes out twice (live-caught 2026-07-15,
     * IT9IQN doubling in the tuned pane). When a DIRECT neighbour tracks
     * the same physical tone in ANY of its slots, the channel whose centre
     * is closer keeps it; a dead tie falls to the lower channel. */
    if (ABS(s) == 1 && ratio > 0.71 && cw->tone_offset_hz) {
      const double my_hz = skim_channelizer_offset_hz(p->bank, c) + eff_off;
      const SkimToneSplit *tsn = p->split ? p->split[cn] : NULL;
      const gboolean nsplit = tsn && skim_tone_split_is_split(tsn);
      const guint nns = nsplit ? skim_tone_split_slots(tsn) : 1;
      for (guint j = 0; j < nns; j++) {
        const guint lane = nsplit ? j : WIDE_LANE;
        if (!p->dec[SL(cn, lane)])
          continue;
        const double nb_off =
            (nsplit ? skim_tone_split_slot_hz(tsn, j) : 0.0) +
            cw->tone_offset_hz(p->dec[SL(cn, lane)]);
        const double nb_hz = skim_channelizer_offset_hz(p->bank, cn) + nb_off;
        if (fabs(my_hz - nb_hz) < 60.0) {
          const double my_dist = fabs(eff_off);
          const double nb_dist = fabs(nb_off);
          if (my_dist > nb_dist + 5.0) { return TRUE; }
          if (fabs(my_dist - nb_dist) <= 5.0 && kn < k) { return TRUE; }
        }
      }
    }
  }
  return FALSE;
}

/* A slot whose generation moved is a NEW stream: fresh decoder, cleared
 * candidates, no frequency pin. Slot decoders spawn lazily here. */
static void slot_sync(SkimPipeline *p, guint c, guint s,
                      const SkimDecodeBackend *cw) {
  const guint g = skim_tone_split_slot_gen(p->split[c], s);
  const guint i = SL(c, s);
  if (p->sgen[i] == g && p->dec[i])
    return;
  if (g_getenv("SKIM_TS_DEBUG")) {      /* absolute view the splitter lacks  */
    g_printerr("pipeline: ch %u @ %.0f Hz slot %u gen %u->%u mix %+.1f Hz"
               " ts %p\n",
               c, p->center_hz + skim_channelizer_offset_hz(p->bank, c), s,
               p->sgen[i], g, skim_tone_split_slot_hz(p->split[c], s),
               (void *)p->split[c]);
  }
  if (p->dec[i]) { cw->channel_free(p->dec[i]); }
  p->dec[i] = cw->channel_new(skim_channelizer_out_rate(p->bank));
  if (p->ext[i]) {
    skim_callsign_extractor_reset(p->ext[i]);
    skim_gatelog_tap_reset(p->glog, pipe_now_us(p), pipe_wall_us(p), (gint)i);
  } else {
    p->ext[i] = skim_callsign_extractor_new();
  }
  memset(&p->flock[i], 0, sizeof(FreqLock));
  p->sgen[i] = g;
}

/* Resume after a TX hold: bit-level resync on every live channel state —
 * acquisition survives the gap, mid-character framer state does not
 * (decode.h resync; optional per backend). */
static void hold_resume(SkimPipeline *p) {
  const SkimDecodeBackend *be = pipe_backend(p);
  if (!be->resync || !p->dec || !p->bank)
    return;
  for (guint i = 0; i < p->nchan * NSLOT; i++) {
    if (p->dec[i]) { be->resync(p->dec[i]); }
  }
}

/* The hold BEGINS: backends that commit behind the live edge read their
 * tail to its end now (decode.h hold_begin; optional per backend). */
static void hold_begin(SkimPipeline *p) {
  const SkimDecodeBackend *be = pipe_backend(p);
  if (!be->hold_begin || !p->dec || !p->bank)
    return;
  for (guint i = 0; i < p->nchan * NSLOT; i++) {
    if (p->dec[i]) { be->hold_begin(p->dec[i]); }
  }
}

/* The extractor's view after one decode, for the learning log: its leading
 * candidate (threshold aside), the station record the decode updated (NULL:
 * none) and the hand gate's verdict on it. */
static void gatelog_cand(SkimPipeline *p, guint ix, double sig_hz,
                         const SkimDecode *d, gboolean contested,
                         const SkimStation *st) {
  if (!p->glog && !p->fgtrack)
    return;
  SkimCallsignCand cand;
  if (!skim_callsign_extractor_top(p->ext[ix], &cand))
    return;
  skim_feed_gate_track_row(p->fgtrack, pipe_now_us(p), sig_hz, d->speed,
                           d->snr_db, d->confidence, &cand, st);
  if (!p->glog)
    return;
  skim_gatelog_cand(p->glog, pipe_now_us(p), pipe_wall_us(p), ix, sig_hz,
                    d->speed, d->snr_db, d->confidence, contested, &cand, st,
                    st && p->rbn_spots && rbn_gate(p, st));
}

/* The evidence extractor's decision (engine thread, inside skim_callev_feed
 * or _tick): the operator's filter, then the station table, the TCI sinks
 * and the feed — no RBN gate, no hold, no fold: the extractor has weighed
 * the call and its role already (callev.h). */
static void ev_spot(const SkimCallevSpot *s, gpointer user) {
  SkimPipeline *p = user;
  const gboolean trace = g_getenv("SKIM_CALLEV_TRACE") != NULL;
  if (trace || p->evtrace) {   /* ionospotter-callev-replay's line, to compare */
    char t[G_ASCII_DTOSTR_BUF_SIZE], hz[G_ASCII_DTOSTR_BUF_SIZE], snr[G_ASCII_DTOSTR_BUF_SIZE];
    char *line = g_strdup_printf("{\"ev\":\"spot\",\"w\":%s,\"hz\":%s,\"call\":\"%s\",\"snr\":%s,\"wpm\":%.0f%s%s%s}\n",
               g_ascii_formatd(t, sizeof t, "%.3f", s->t), g_ascii_formatd(hz, sizeof hz, "%.1f", s->hz),
               s->call, g_ascii_formatd(snr, sizeof snr, "%.1f", s->snr_db), s->wpm,
               s->corr[0] ? ",\"corr\":\"" : "", s->corr, s->corr[0] ? "\"" : "");
    if (trace) { g_printerr("%s", line); }
    if (p->evtrace) { fputs(line, p->evtrace); }
    g_free(line);
  }
  if (p->cfg.call_pass && !p->cfg.call_pass(s->call, p->cfg.call_pass_user)) { return; }
  SkimStation st;
  memset(&st, 0, sizeof(st));
  g_strlcpy(st.call, s->call, sizeof(st.call));
  if (s->caller) {                       /* a caller: the page and the archive only */
    if (!p->heard_cb) { return; }
    g_strlcpy(st.mode, pipe_mode_str(p), sizeof(st.mode));
    st.freq_hz = s->hz;
    st.speed = s->wpm;
    st.snr_db = s->snr_db;
    st.snr2_db = st.snr2_a_db = st.snr2_b_db = st.phase_gain_db = st.phase_deg = st.share_a = NAN;
    st.phase_a_db = st.phase_meter_db = NAN;
    if (p->pmeter && p->nchan) { phase_fill(p, &st, chan_of_hz(p, s->hz)); }   /* Φ dB, A|B % */
    st.score = 1.0;
    st.cq = FALSE;
    st.last_heard = st.first_heard = st.heard_us = pipe_now_us(p);
    p->heard_cb(&st, p->heard_user);
    return;
  }
  g_strlcpy(st.mode, pipe_mode_str(p), sizeof(st.mode));
  st.freq_hz = s->hz;
  st.speed = p->cfg.mode == SKIM_PIPELINE_MODE_RTTY ? 45.45 : s->wpm;   /* RTTY: its baud */
  st.snr_db = s->snr_db;
  st.snr2_db = NAN;
  st.snr2_a_db = st.snr2_b_db = st.phase_gain_db = st.phase_deg = st.share_a = NAN;
  st.phase_a_db = st.phase_meter_db = NAN;
  if (p->pmeter && p->nchan) { phase_fill(p, &st, chan_of_hz(p, s->hz)); }   /* Φ dB */
  st.score = 1.0;
  st.hearings = 1;
  st.cq = TRUE;
  st.last_heard = pipe_now_us(p);
  st.first_heard = st.last_heard;
  st.heard_us = st.last_heard;
  const SkimStation *merged = skim_station_table_report(p->stations, &st);
  if (p->station_cb) { p->station_cb(merged, p->station_user); }
  if (p->spots) {
    skim_spot_out_emit(p->spots, st.call, st.mode, st.freq_hz, st.snr_db, st.speed);
  }
  if (p->rbn_spots) {
    skim_gatelog_event(p->glog, pipe_now_us(p), pipe_wall_us(p), "send", st.call, st.freq_hz,
                       st.snr_db, st.speed);
    if (skim_spot_out_emit(p->rbn_spots, st.call, st.mode, st.freq_hz, st.snr_db, st.speed) &&
        p->feed_cb) {
      p->feed_cb(&st, p->feed_user);
    }
  }
}

/* Pass 2's tail for one decode that survived arbitration: extractor slot ix
 * eats the text, its best call updates the station table, the spot sinks
 * and the RBN gate see the merged record. The decode tap records exactly
 * this input — ionospotter-tap-replay comes in here too. */
static void take_text(SkimPipeline *p, guint ix, double sig_hz,
                      const SkimDecode *d, gboolean contested) {
  skim_gatelog_tap_text(p->glog, pipe_now_us(p), pipe_wall_us(p), ix, sig_hz,
                        d->speed, d->snr_db, d->confidence, contested,
                        d->text);
  if (p->wmap && d->word_id) {
    char hz[G_ASCII_DTOSTR_BUF_SIZE];
    fprintf(p->wmap, "%" G_GINT64_FORMAT " %" G_GINT64_FORMAT " %u %s %" G_GUINT64_FORMAT "\n",
            pipe_now_us(p), pipe_wall_us(p), ix, g_ascii_formatd(hz, sizeof hz, "%.1f", sig_hz),
            d->word_id);
  }
  if (p->ev) {
    /* the evidence extractor decides: the word (contested or not — its
     * voices sort a beat out) waits for the block's end, nothing of the
     * text extractor's path runs */
    SkimCallevWord *w = !d->word_id ? NULL
                        : p->cfg.mode == SKIM_PIPELINE_MODE_RTTY ? skim_decode_rtty_deep_take_word(d->word_id)
                                                                 : skim_decode_cw_v4_take_word(d->word_id);
    if (w) {
      char hz[G_ASCII_DTOSTR_BUF_SIZE];
      w->te = p->ev_te;
      w->t0 = w->te - w->d0;
      w->t1 = w->te - w->d1;
      w->slot = ix;
      w->hz = g_ascii_strtod(g_ascii_formatd(hz, sizeof hz, "%.1f", sig_hz), NULL);  /* as the map */
      g_ptr_array_add(p->ev_batch, w);
    }
    return;
  }
  /* Two carriers beating inside one slot garble the text — it still
   * shows (log, monitor panes), but it must not breed callsign
   * candidates: beat mutations validate often enough to reach the
   * spot path (live-caught 2026-07-15, the 14036 slot). */
  /* Contested (beat / unverifiable second line): the garbled text must
   * not BREED candidates — but the candidate this channel already
   * proved keeps reporting, so the station rides out the episode
   * instead of takeover-eviction or TTL-prune (fixture 2026-07-19:
   * pending episodes on runner channels blocked 100+ feeds and the
   * frozen extractor was the only thing that still knew the call). */
  if (contested) {
    if (g_getenv("SKIM_TS_DEBUG")) {
      g_printerr("pipeline: ch %u slot %u @ %.0f Hz contested-drop |%s|\n",
                 ix / NSLOT, ix % NSLOT, sig_hz, d->text);
    }
  } else {
    skim_callsign_extractor_set_now(p->ext[ix], pipe_now_us(p));
    skim_callsign_extractor_feed(p->ext[ix], d->text);
  }
  char call[24];
  gboolean cq = FALSE;
  double score = skim_callsign_extractor_best_ex(p->ext[ix],
                                                 call, sizeof(call), &cq);
  if (g_getenv("SKIM_ST_DEBUG")) {
    g_printerr("cand: ch %u slot %u @ %.0f Hz score %.2f %s |%s| t=%.0f\n",
               ix / NSLOT, ix % NSLOT, sig_hz, score, score > 0 ? call : "-",
               d->text, pipe_now_us(p) / 1e6);
  }
  if (score <= 0) {
    gatelog_cand(p, ix, sig_hz, d, contested, NULL);
    return;
  }
  /* the operator's filter: a call it turns down goes no further */
  if (p->cfg.call_pass && !p->cfg.call_pass(call, p->cfg.call_pass_user)) {
    gatelog_cand(p, ix, sig_hz, d, contested, NULL);
    return;
  }

  SkimStation st;
  memset(&st, 0, sizeof(st));
  g_strlcpy(st.call, call, sizeof(st.call));
  g_strlcpy(st.mode, pipe_mode_str(p), sizeof(st.mode));
  st.freq_hz    = sig_hz;
  st.speed      = d->speed;
  st.snr_db     = d->snr_db;
  st.snr2_db    = p->snr ? skim_snr_meter_db(p->snr, ix / NSLOT) : NAN;
  phase_fill(p, &st, ix / NSLOT);
  st.score      = score;
  st.hearings   = skim_callsign_extractor_hearings(p->ext[ix], call);
  st.heard_us   = skim_callsign_extractor_last_heard(p->ext[ix], call);
  st.cq         = cq;
  st.addressed  = skim_callsign_extractor_addressed(p->ext[ix], call);
  st.last_heard = pipe_now_us(p);
  st.first_heard = st.last_heard;
  if (g_getenv("SKIM_ST_DEBUG")) {
    g_printerr("report: ch %u slot %u %s @ %.0f Hz score %.2f t=%.0f s\n",
               ix / NSLOT, ix % NSLOT, st.call, st.freq_hz, score,
               st.last_heard / 1e6);
  }
  const SkimStation *merged = skim_station_table_report(p->stations, &st);
  near_note(p, merged);
  if (p->station_cb) { p->station_cb(merged, p->station_user); }
  /* The merged record's frequency is the ghost-deduped one. CQ-only
   * policy: only a station heard CALLING may reach the spot sinks —
   * an S&P answer does not own the frequency (RBN etiquette). */
  if (p->spots &&
      (!g_atomic_int_get(&p->cq_only) || merged->cq)) {
    skim_spot_out_emit(p->spots, merged->call, merged->mode,
                       merged->freq_hz, merged->snr_db, merged->speed);
  }
  /* RBN etiquette is stricter than the panadapter: only a CALLING
   * station (regardless of the local CQ-only switch), once the best
   * score seen clears the RBN threshold AND the call was read twice
   * (or the dictionary knows it) — and only after it settled. */
  gatelog_cand(p, ix, sig_hz, d, contested, merged);
  if (p->rbn_spots && rbn_gate(p, merged)) { rbn_offer(p, merged); }
  /* heard, not calling: the RBN gate's own tests but the CQ, for the page */
  if (p->heard_cb && !merged->cq) {
    SkimStation h = *merged;
    h.cq = TRUE;                         /* the gate's other tests, as if calling */
    const gboolean any = p->cfg.rbn_any_caller;
    if (!any && rbn_gate(p, &h)) {
      h.cq = FALSE;
      p->heard_cb(&h, p->heard_user);
    }
  }
}

static void dispatch_hits_inner(SkimPipeline *p, const IqBlock *b,
                                const SkimDecodeBackend *cw);

/* Pass 2 of a block: arbitrate the collected hits (p->hits) and dispatch the
 * survivors — decode log, pane, extractor, station table, spot sinks. */
static void dispatch_hits(SkimPipeline *p, const IqBlock *b,
                          const SkimDecodeBackend *cw) {
  if (p->ev) { p->ev_te = (double)pipe_wall_us(p) / 1e6; }
  dispatch_hits_inner(p, b, cw);
  if (p->ev && p->ev_batch->len) {
    /* the block's words, all at once: the extractor orders them */
    gsize n = 0;
    SkimCallevWord **ws = (SkimCallevWord **)g_ptr_array_steal(p->ev_batch, &n);
    skim_callev_feed(p->ev, ws, (guint)n);
    g_free(ws);
  }
}

static void dispatch_hits_inner(SkimPipeline *p, const IqBlock *b,
                                const SkimDecodeBackend *cw) {
  SkimDecode d;
  for (guint i = 0; i < p->hits->len; i++) {
    const Hit *h = &g_array_index(p->hits, Hit, i);
    const guint c = h->chan;
    d = h->d;
    if (cw->level && ghost_suppressed(p, p->lvl, c, h->slot, h->eff_off)) {
      p->ghosts++;
      g_free(h->aux);
      hit_free_ops(h->ops);
      continue;
    }
    {
      const double chan_hz =
          b->center_hz + skim_channelizer_offset_hz(p->bank, c);
      const double raw_hz = chan_hz + h->eff_off;

      /* Frequency lock (see FLOCK_* above): pin the signal, follow the
       * carrier only slowly, adopt a neighbour's lock on a channel swap.
       * Adoption takes the CLOSEST live lock — a split channel's slots sit
       * ≥20 Hz apart, so its window tightens or the default 60 Hz would
       * steal the OTHER carrier's pin. */
      FreqLock *L = &p->flock[SL(c, h->slot)];
      const gint64 tnow = pipe_now_us(p);
      if (L->hz > 0 && tnow - L->at > FLOCK_TTL_US) { L->hz = 0; }
      /* Aux-only hits (reader text, no decode) carry NO tone measurement —
       * their eff_off is a zeroed placeholder, and letting them into the
       * lock dragged a pin toward the channel centre one word at a time
       * once the reader streamed (EA7JQA drifted 20 Hz in one replay). */
      if (d.text[0]) {
        if (L->hz > 0 && fabs(raw_hz - L->hz) <= FLOCK_WIN_HZ) {
          L->hz += 0.1 * (raw_hz - L->hz);
        } else {
          L->hz = raw_hz;
          const double win = (p->split && p->split[c] &&
                              skim_tone_split_slots(p->split[c]) > 1)
                                 ? 15.0 : FLOCK_ADOPT_HZ;
          const gint M = (gint)p->nchan;
          const gint k = (c <= p->nchan / 2) ? (gint)c : (gint)c - M;
          double best = win;
          for (gint s = -2; s <= 2; s++) {
            if (s == 0)
              continue;
            const guint cn = (guint)(((k + s) % M + M) % M);
            for (guint j = 0; j < NSLOT; j++) {
              const FreqLock *N = &p->flock[SL(cn, j)];
              if (N->hz > 0 && tnow - N->at <= FLOCK_TTL_US &&
                  fabs(N->hz - raw_hz) <= best) {
                best  = fabs(N->hz - raw_hz);
                L->hz = N->hz;                 /* same tone, keep its pin    */
              }
            }
          }
        }
        L->at = tnow;
      }
      const double sig_hz = L->hz > 0 ? L->hz : raw_hz;
      /* What is SHOWN is the text as heard: a decoder's correction for the
       * extractor (callsign.h, SKIM_CALLSIGN_FIX_OPEN) stays out of the
       * pane and the decode log. */
      char shown[SKIM_DECODE_TEXT_MAX];
      g_strlcpy(shown, d.text, sizeof(shown));
      skim_callsign_strip_fix(shown);
      if (G_UNLIKELY(g_getenv("SKIM_FLOCK_DEBUG")) && d.text[0]) {
        /* per-hit frequency bookkeeping: channel, slot, the backend's
         * in-channel offset, the raw absolute Hz, the lock it landed on,
         * the arbitration level, the text — for lock/ghost analyses */
        g_printerr("flock: ch %u slot %u off %+7.1f raw %.1f lock %.1f lvl %.4g "
                   "conf %.2f |%s|\n", c, h->slot, h->eff_off, raw_hz, sig_hz,
                   p->lvl[SL(c, h->slot)], d.confidence, d.text);
      }
      if (p->dlog) {
        char tbuf[24];
        pipe_log_stamp(p, b, tbuf, sizeof(tbuf));
        char khz[G_ASCII_DTOSTR_BUF_SIZE];   /* C locale — parseable dot     */
        g_ascii_formatd(khz, sizeof(khz), "%.2f", sig_hz / 1000.0);
        /* SKIM_DLOG_LANE=1 names the decoder (channel.slot) — one signal
         * is often read by two lanes pinned to the same frequency, and
         * text rebuilt per frequency then interleaves them. */
        static gint lane = -1;
        if (G_UNLIKELY(lane < 0)) { lane = g_getenv("SKIM_DLOG_LANE") != NULL; }
        if (d.text[0] && lane) {
          fprintf(p->dlog, "%s %9s %2.0f%s %3.0fdB L%u.%u |%s|\n",
                  tbuf, khz, d.speed,
                  p->cfg.mode == SKIM_PIPELINE_MODE_RTTY ? "bd " : "wpm",
                  d.snr_db, c, h->slot, shown);
        } else if (d.text[0]) {
          fprintf(p->dlog, "%s %9s %2.0f%s %3.0fdB |%s|\n",
                  tbuf, khz, d.speed,
                  p->cfg.mode == SKIM_PIPELINE_MODE_RTTY ? "bd " : "wpm",
                  d.snr_db, shown);
        }
        if (h->aux) {
          fprintf(p->dlog, "%s %9s   aux        |%s|\n", tbuf, khz, h->aux);
        }
        fflush(p->dlog);
      }
      /* pane_own: the backend composed this call's pane view itself (phase
       * B hybrid) — the ops below carry it; appending d.text too would
       * double every draft char. Extractor/station/spot paths read d.text
       * as ever. Only meaningful for backends with the ops hook — v1 never
       * writes the field (stack garbage otherwise, gate-caught). */
      /* On a copied RTTY pair (rtty_pairs.h): an FSK tone read as CW. The
       * decode log has it; the pane, the extractor and the station table
       * do not. */
      if (p->pairs && p->cfg.mode == SKIM_PIPELINE_MODE_CW && d.text[0] &&
          skim_rtty_pairs_covers(p->pairs, pipe_now_us(p), sig_hz)) {
        p->rtty_supp++;
        g_free(h->aux);
        hit_free_ops(h->ops);
        continue;
      }
      const gboolean pane_own = cw->take_pane_op && d.pane_own;
      if (p->text_cb && shown[0] && !pane_own) {
        p->text_cb(sig_hz, shown, p->text_user);
      }
      if (h->aux) {
        /* Display-only: pane + log, NEVER the extractor (a lexically primed
         * re-read hallucinates plausible calls from babble — the phantom
         * EI55ISI station, live-caught 2026-07-16). Own line in the pane. */
        if (p->text_cb) {
          char *line = g_strdup_printf("\n%s\n", h->aux);
          p->text_cb(sig_hz, line, p->text_user);
          g_free(line);
        }
        g_free(h->aux);
      }
      if (h->ops) {
        /* Pane ops (phase B): the hybrid over view. Same display-only rule
         * as aux. APPENDs ride the plain text path; OPEN/SET/CLOSE go to
         * the over callback; the log gets each op's INCREMENT (fresh), so
         * a full-state SET never re-logs the whole over. */
        for (guint k = 0; k < h->ops->len; k++) {
          const SkimPaneOp *op = &g_array_index(h->ops, SkimPaneOp, k);
          if (p->dlog && op->fresh && op->fresh[0]) {
            char tbuf2[24];
            char khz2[G_ASCII_DTOSTR_BUF_SIZE];
            pipe_log_stamp(p, b, tbuf2, sizeof(tbuf2));
            g_ascii_formatd(khz2, sizeof(khz2), "%.2f", sig_hz / 1000.0);
            fprintf(p->dlog, "%s %9s   aux        |%s|\n", tbuf2, khz2,
                    op->fresh);
            fflush(p->dlog);
          }
          if (op->kind == SKIM_PANE_OP_APPEND) {
            if (p->text_cb && op->text && op->text[0]) {
              p->text_cb(sig_hz, op->text, p->text_user);
            }
          } else if (p->over_cb) {
            p->over_cb(sig_hz, op->kind, op->erase,
                       op->text ? op->text : "", op->final_len, p->over_user);
          }
        }
        hit_free_ops(h->ops);
      }
      if (!d.text[0])
        continue;

      take_text(p, SL(c, h->slot), sig_hz, &d, h->contested);
    }
  }
}

/* While the hold swallows the band, a backend that flushed at its start
 * (decode.h hold_begin) still has text to hand over — and its inference may
 * come back from a worker only now. process() with ZERO frames drains it
 * through the normal dispatch; every 4th block (~43 ms) is plenty. */
#define HOLD_PUMP_EVERY 4
static void hold_pump(SkimPipeline *p, const IqBlock *b) {
  const SkimDecodeBackend *cw = pipe_backend(p);
  if (!cw->hold_begin || !p->dec || !p->bank || !p->hits)
    return;
  if (p->hold_pump++ % HOLD_PUMP_EVERY)
    return;
  SkimDecode d;
  g_array_set_size(p->hits, 0);
  for (guint c = 0; c < p->nchan; c++) {
    SkimToneSplit *sp = p->split ? p->split[c] : NULL;
    const gboolean insplit = sp && skim_tone_split_is_split(sp);
    const guint ns = sp ? skim_tone_split_slots(sp) : 1;
    for (guint s = 0; s < ns; s++) {
      const guint lane = insplit ? s : WIDE_LANE;
      gpointer dec = p->dec[SL(c, lane)];
      if (!dec)
        continue;
      const gboolean got = cw->process(dec, NULL, 0, &d);
      GArray *ops = hit_take_ops(cw, dec);
      if (!got && !ops)
        continue;
      if (!got) { hit_placeholder(cw, dec, &d); }
      Hit h = { .chan = c, .slot = lane,
                .eff_off = (sp ? skim_tone_split_slot_hz(sp, s) : 0.0) +
                           d.freq_offset_hz,
                .contested = sp ? skim_tone_split_slot_contested(sp, s) : FALSE,
                .d = d, .aux = NULL, .ops = ops };
      g_array_append_val(p->hits, h);
    }
  }
  if (p->hits->len) { dispatch_hits(p, b, cw); }
}

/* RTTY: the pairs the bank copies after this block, to the band's board. */
static void pairs_publish(SkimPipeline *p, const IqBlock *b, const SkimDecodeBackend *be) {
  if (!p->pair_hz) { p->pair_hz = g_new(double, p->nchan); }
  guint n = 0;
  for (guint c = 0; c < p->nchan; c++) {
    double off;
    gpointer dec = p->dec[SL(c, WIDE_LANE)];
    if (dec && be->held_pair(dec, &off)) {
      p->pair_hz[n++] = b->center_hz + skim_channelizer_offset_hz(p->bank, c) + off;
    }
  }
  skim_rtty_pairs_publish(p->pairs, pipe_now_us(p), p->pair_hz, n);
}

/* Pass 1 of a block for channel c: drain it (through the combiner when
 * phased, the splitter when armed), feed its decoders, collect its decodes
 * in hits. Touches channel c's state only (the helpers run chunks of
 * channels side by side; pf_wanted keeps the splitter on one thread). */
static void chan_pass(SkimPipeline *p, const SkimDecodeBackend *cw, const IqBlock *b,
                      guint c, GArray *hits) {
  float buf[DRAIN_FRAMES * 2];
  SkimDecode d;
  SkimToneSplit *sp = p->split ? p->split[c] : NULL;
  if (cw->set_floor && p->snr && !sp) {
    cw->set_floor(p->dec[SL(c, WIDE_LANE)], skim_snr_meter_noise(p->snr, c));
  }
  const double chan_hz = cw->set_freq
      ? b->center_hz + skim_channelizer_offset_hz(p->bank, c) : 0.0;
  if (cw->set_freq && !sp) {
    cw->set_freq(p->dec[SL(c, WIDE_LANE)], chan_hz);
  }
  guint n;
  while ((n = skim_channelizer_read(p->bank, c, buf, DRAIN_FRAMES)) > 0) {
    float la[DRAIN_FRAMES * 2], lb[DRAIN_FRAMES * 2];
    gboolean have_ab = FALSE;
    if (p->comb) {
      have_ab = phase_channel(p, c, buf, n, la, lb);   /* buf: A → the combination */
    } else {
      skim_snr_meter_push(p->snr, c, buf, n);
    }
    if (G_UNLIKELY(p->chdump) && p->chdump[c]) {
      fwrite(buf, 2 * sizeof(float), n, p->chdump[c]);
    }
    if (!sp) {
      const gboolean got = cw->process(p->dec[SL(c, WIDE_LANE)], buf, n, &d);
      if (have_ab && cw->mark_prob) {        /* layer 2: its marks steer it */
        const float *mp = NULL;
        guint delay = 0;
        if (cw->mark_prob(p->dec[SL(c, WIDE_LANE)], &mp, &delay) == n) {
          skim_combiner_mark(p->comb, c, la, lb, buf, mp, n, delay);
        }
      }
      char *aux = cw->take_aux_text
                      ? cw->take_aux_text(p->dec[SL(c, WIDE_LANE)]) : NULL;
      GArray *ops = hit_take_ops(cw, p->dec[SL(c, WIDE_LANE)]);
      if (!got && !aux && !ops)
        continue;
      if (!got) { hit_placeholder(cw, p->dec[SL(c, WIDE_LANE)], &d); }
      Hit h = { .chan = c, .slot = WIDE_LANE, .eff_off = d.freq_offset_hz,
                .contested = FALSE, .d = d, .aux = aux, .ops = ops };
      g_array_append_val(hits, h);
      continue;
    }
    skim_tone_split_push(sp, buf, n);
    /* Narrow slots (split/focus) run lanes 0..ns-1 with generation
     * resets; the wide passthrough runs the PERSISTENT wide lane — an
     * engage parks it mid-state, a collapse resumes it (v2 reads the
     * gap as a pause and reopens; the extractor keeps its candidates). */
    const gboolean insplit = skim_tone_split_is_split(sp);
    const guint ns = skim_tone_split_slots(sp);
    for (guint s = 0; s < ns; s++) {
      const guint lane = insplit ? s : WIDE_LANE;
      if (insplit) { slot_sync(p, c, s, cw); }
      if (cw->set_freq) {
        cw->set_freq(p->dec[SL(c, lane)],
                     chan_hz + skim_tone_split_slot_hz(sp, s));
      }
      float sbuf[DRAIN_FRAMES * 2];
      guint m;
      while ((m = skim_tone_split_read(sp, s, sbuf, DRAIN_FRAMES)) > 0) {
        const gboolean got = cw->process(p->dec[SL(c, lane)], sbuf, m, &d);
        if (got && d.speed > 0) {          /* focus cutoff rides the WPM   */
          skim_tone_split_slot_hint_wpm(sp, s, d.speed);
        }
        /* Solid = elem_err under ~0.1 — a beat-garbled channel still
         * emits CONFIDENT mutations around 0.6-0.7 (that is why beat
         * text validates), so the bar sits where clean copy lives. */
        if (!insplit && got && d.text[0] && d.confidence >= 0.85) {
          skim_tone_split_hint_wide_solid(sp);
        }
        char *aux = cw->take_aux_text
                        ? cw->take_aux_text(p->dec[SL(c, lane)]) : NULL;
        GArray *ops = hit_take_ops(cw, p->dec[SL(c, lane)]);
        if (!got && !aux && !ops)
          continue;
        if (!got) { hit_placeholder(cw, p->dec[SL(c, lane)], &d); }
        Hit h = { .chan = c, .slot = lane,
                  .eff_off = skim_tone_split_slot_hz(sp, s) +
                             d.freq_offset_hz,
                  .contested = skim_tone_split_slot_contested(sp, s),
                  .d = d, .aux = aux, .ops = ops };
        g_array_append_val(hits, h);
      }
    }
  }
  const gboolean c_split = sp && skim_tone_split_is_split(sp);
  for (guint s = 0; s < NSLOT; s++) {
    const gboolean live = c_split ? (s < skim_tone_split_slots(sp))
                                  : (s == WIDE_LANE);
    p->lvl[SL(c, s)] = (live && p->dec[SL(c, s)] && cw->level)
                           ? cw->level(p->dec[SL(c, s)]) : 0.0;
  }
}

static void bank_push_task(SkimPipeline *p, guint t) {
  const IqBlock *b = p->pf_block;
  if (t == 0) {
    skim_channelizer_push(p->bank, b->iq, b->nframes);
  } else if (p->b_missing) {
    float *z = g_new0(float, 2 * (gsize)b->nframes);
    skim_channelizer_push(p->bank_b, z, b->nframes);
    g_free(z);
  } else {
    skim_channelizer_push(p->bank_b, b->iq_b, b->nframes);
  }
}

static void chan_chunk_task(SkimPipeline *p, guint t) {
  const SkimDecodeBackend *cw = pipe_backend(p);
  const guint c1 = MIN((t + 1) * PF_CHUNK, p->nchan);
  for (guint c = t * PF_CHUNK; c < c1; c++) { chan_pass(p, cw, p->pf_block, c, p->chits[t]); }
}

static void process_block(SkimPipeline *p, IqBlock *b) {
  /* TX hold (TX hold): while the operator's own TX deafens the RX
   * (T/R relay + 31 dB TX attenuators), the band the decoders would see is
   * self-inflicted silence — evaluating it releases every channel and the
   * ANSWERING station is re-acquired seconds late (Richard, live
   * 2026-08-15). Swallow the blocks instead: unfed decoders freeze all
   * their time constants for free. Stream time keeps ticking (TTLs). */
  const gboolean tx = g_atomic_int_get(&p->tx_now) != 0;
  if (tx || p->holding) {
    if (tx) {
      if (!p->holding) {
        p->holding     = TRUE;
        p->hold_capped = FALSE;
        p->hold_frames = 0;
        p->hold_pump   = 0;
        g_message("pipeline: TX hold — decode frozen (own transmission)");
        hold_begin(p);
      }
      p->grace_frames = (guint64)(HOLD_GRACE_S * b->rate);
      p->hold_frames += b->nframes;
      if (p->hold_frames <= (guint64)(HOLD_CAP_S * b->rate)) {
        p->frames += b->nframes;
        p->stream_us = (gint64)((double)p->frames * G_USEC_PER_SEC /
                                MAX(b->rate, 1.0));
        hold_pump(p, b);
        return;
      }
      if (!p->hold_capped) {
        p->hold_capped = TRUE;
        g_message("pipeline: TX hold cap (%.0f s) exceeded — decoding "
                  "resumes on the live band", HOLD_CAP_S);
      }
      /* fall through: decode normally under a stuck/very long TX */
    } else if (p->hold_capped) {
      p->holding = FALSE;            /* already live-decoding since the cap */
      p->grace_frames = 0;
    } else if (p->grace_frames >= b->nframes) {
      p->grace_frames -= b->nframes; /* post-TX settle: swallow the T/R glitch */
      p->frames += b->nframes;
      p->stream_us = (gint64)((double)p->frames * G_USEC_PER_SEC /
                              MAX(b->rate, 1.0));
      hold_pump(p, b);
      return;
    } else {
      p->grace_frames = 0;
      p->holding = FALSE;
      hold_resume(p);
      g_message("pipeline: TX hold released — decode resumed");
    }
  }

  if (!p->bank || p->bank_rate != b->rate) { bank_build(p, b->rate); }
  if (!p->bank)
    return;

  /* A dds/centre change (band switch, panadapter re-centre) invalidates
   * every channel's ABSOLUTE meaning: the decoders' trackers describe
   * signals that are no longer there, the extractors still hold the OLD
   * band's callsign candidates — they age by TRAFFIC, not time, so the
   * first decodes on the new band re-announced 20 m calls and the QSY
   * logic teleported their spots onto 40 m (live-caught 2026-07-15).
   * Flush all per-channel state; the station table keeps the old band's
   * records (really heard — they age out via their own TTL). */
  if (b->center_hz != p->center_hz) {
    if (p->center_hz != 0) {
      const SkimDecodeBackend *cwf = pipe_backend(p);
      const double out_rate = skim_channelizer_out_rate(p->bank);
      if (p->pmeter) {
        phase_restart(p);
      } else if (p->snr) {
        skim_snr_meter_free(p->snr);
        p->snr = skim_snr_meter_new(p->nchan, out_rate,
                                    SKIM_SNR_CW_ENBW * p->cfg.chan_bw_hz);
      }
      skim_gatelog_tap_reset(p->glog, pipe_now_us(p), pipe_wall_us(p), -1);
      for (guint c = 0; c < p->nchan; c++) {
        for (guint s = 0; s < NSLOT; s++) {
          const guint i = SL(c, s);
          if (p->dec[i]) { cwf->channel_free(p->dec[i]); }
          /* The PERSISTENT passthrough lane must survive the flush with a
           * fresh decoder — every drain calls set_freq on it before the
           * splitter can engage. Narrow lanes are born in slot_sync().
           * (Pre-reground this was slot 0; leaving it there left WIDE_LANE
           * NULL and the first block after a centre change segfaulted —
           * live-caught 2026-08-01, 45 min into a contest.) */
          p->dec[i] = (s == WIDE_LANE) ? cwf->channel_new(out_rate) : NULL;
          if (p->ext[i]) { skim_callsign_extractor_reset(p->ext[i]); }
          p->sgen[i] = 0;
        }
        if (p->split) {                /* fresh detection: old carriers gone */
          skim_tone_split_free(p->split[c]);
          p->split[c] = skim_tone_split_new(out_rate);
          if (p->focus_fc > 0) {
            skim_tone_split_set_focus(p->split[c], p->focus_fc);
          }
        }
      }
      memset(p->flock, 0, p->nchan * NSLOT * sizeof(FreqLock));
    }
    p->center_hz = b->center_hz;
  }

  if (p->bank_b) {
    /* B missing: silence keeps B's channels aligned with A's */
    p->b_missing = b->iq_b == NULL;
    if (!p->b_missing && p->b_was_missing) { phase_restart(p); }
    p->b_was_missing = p->b_missing;
  }
  p->pf_block = b;
  pf_for(p, p->bank_b ? 2 : 1, bank_push_task);   /* A and B side by side */
  p->frames += b->nframes;
  p->stream_us = (gint64)((double)p->frames * G_USEC_PER_SEC /
                          MAX(b->rate, 1.0));

  const SkimDecodeBackend *cw = pipe_backend(p);

  /* Pass 1: drain every channel, collect its decodes (dispatch waits until
   * all levels for this block are known — arbitration needs the neighbours).
   * An armed splitter sits between the channel and the decoders: samples go
   * through it and come back out per slot (verbatim while passthrough). */
  /* The band floor for the backends (decode.h set_floor), refreshed once a
   * second: the percentile over the neighbours is too dear per block. */
  if (p->comb) {
    if (p->stream_us >= p->phase_due_us) {
      phase_update(p, b->center_hz);
      p->phase_due_us += G_USEC_PER_SEC;
    }
  } else if (p->snr && cw->set_floor && p->stream_us >= p->snr_due_us) {
    skim_snr_meter_refresh(p->snr);
    p->snr_due_us = p->stream_us + G_USEC_PER_SEC;
  }
  g_array_set_size(p->hits, 0);
  if (p->nchunk) {                             /* the helpers: by chunks     */
    pf_for(p, p->nchunk, chan_chunk_task);
    for (guint i = 0; i < p->nchunk; i++) {    /* in channel order           */
      GArray *h = p->chits[i];
      if (h->len) { g_array_append_vals(p->hits, h->data, h->len); }
      g_array_set_size(h, 0);
    }
  } else {
    for (guint c = 0; c < p->nchan; c++) { chan_pass(p, cw, b, c, p->hits); }
  }
  dispatch_hits(p, b, cw);
  if (p->pairs && cw->held_pair) { pairs_publish(p, b, cw); }
}

static gpointer engine_thread(gpointer data) {
  SkimPipeline *p = data;
  while (g_atomic_int_get(&p->run)) {
    IqBlock *b = g_async_queue_timeout_pop(p->queue, 100 * 1000);
    if (b) {
      g_atomic_int_add(&p->q_frames, -(gint)b->nframes);
      process_block(p, b);
      g_free(b->iq);
      g_free(b->iq_b);
      g_free(b);
    }
    const gint64 now = g_get_monotonic_time();
    if (now - p->last_prune > PRUNE_EVERY_US) {
      p->last_prune = now;
      skim_station_table_prune(p->stations, now, STATION_TTL_US);
      if (p->rbn_spots && p->rbn_memo_keep) { skim_spot_out_prune(p->rbn_spots); }
    }
    rbn_settle_tick(p, now);
    if (p->ev) { skim_callev_tick(p->ev, (double)g_get_real_time() / 1e6); }
    tap_clock(p);
    struct timespec ts;                          /* skim_pipeline_cpu_ns()   */
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0) {
      __atomic_store_n(&p->cpu_ns, (guint64)ts.tv_sec * 1000000000u + (guint64)ts.tv_nsec,
                       __ATOMIC_RELAXED);
    }
  }
  return NULL;
}

/* ---- start/stop ----------------------------------------------------------------- */

gboolean skim_pipeline_start(SkimPipeline *p, GError **error) {
  if (p->thread) {
    g_set_error(error, g_quark_from_static_string("skim-pipeline"), 1,
                "pipeline already running");
    return FALSE;
  }
  g_atomic_int_set(&p->tx_now, 0);   /* fresh session — no hold carried over */
  p->holding = FALSE;
  p->hold_capped = FALSE;
  p->grace_frames = 0;
  const char *device;
  double centre;
  if (p->cfg.source == SKIM_PIPELINE_SOURCE_EXTERNAL) {
    device = p->cfg.host;                      /* a label, e.g. "RP … RX3"   */
    centre = p->cfg.center_hz;
  } else if (p->cfg.source == SKIM_PIPELINE_SOURCE_HPSDR) {
    p->hpsdr = skim_hpsdr_client_new(p->cfg.host, p->cfg.port);
    skim_hpsdr_client_set_iq_cb(p->hpsdr, iq_cb, p);
    skim_hpsdr_client_set_closed_cb(p->hpsdr, closed_cb, p);
    if (!skim_hpsdr_client_start(p->hpsdr, p->cfg.iq_rate, p->cfg.center_hz,
                                 p->cfg.clock_ppm, p->cfg.take_over, error)) {
      g_clear_pointer(&p->hpsdr, skim_hpsdr_client_free);
      return FALSE;
    }
    device = skim_hpsdr_client_device(p->hpsdr);
    centre = skim_hpsdr_client_center_hz(p->hpsdr);
  } else {
    p->tci = skim_tci_client_new(p->cfg.host, p->cfg.port);
    skim_tci_client_set_iq_cb(p->tci, iq_cb, p);
    skim_tci_client_set_vfo_cb(p->tci, vfo_fwd_cb, p);
    skim_tci_client_set_tx_cb(p->tci, tx_fwd_cb, p);
    skim_tci_client_set_closed_cb(p->tci, closed_cb, p);
    if (!skim_tci_client_start(p->tci, p->cfg.iq_rate, error)) {
      g_clear_pointer(&p->tci, skim_tci_client_free);
      return FALSE;
    }
    device = skim_tci_client_device(p->tci);
    centre = skim_tci_client_center_hz(p->tci);
  }
  p->spots = skim_spot_out_new(p->tci);        /* NULL: telnet/RBN sinks only */
  skim_spot_out_set_clock(p->spots, pipe_clock_cb, p);
  if (p->dlog_path) {
    p->dlog = fopen(p->dlog_path, "a");
    if (p->dlog) {
      GDateTime *now = g_date_time_new_now_local();
      char *ts = g_date_time_format(now, "%Y-%m-%d %H:%M:%S");
      fprintf(p->dlog, "--- session %s — %s, dds %.0f Hz ---\n", ts,
              device, centre);
      fflush(p->dlog);
      g_free(ts);
      g_date_time_unref(now);
    } else {
      g_warning("pipeline: decode log %s not writable", p->dlog_path);
    }
  }
  g_atomic_int_set(&p->run, 1);
  p->last_prune = g_get_monotonic_time();
  p->thread = g_thread_new("skim-engine", engine_thread, p);
  if (p->state_cb) {
    char detail[160];
    g_snprintf(detail, sizeof(detail), "%s — dds %.0f Hz", device, centre);
    p->state_cb(TRUE, detail, p->state_user);
  }
  return TRUE;
}

gboolean skim_pipeline_start_offline(SkimPipeline *p, GError **error) {
  if (p->thread || p->offline) {
    g_set_error(error, g_quark_from_static_string("skim-pipeline"), 1,
                "pipeline already running");
    return FALSE;
  }
  p->offline = TRUE;
  p->stream_us  = 0;
  p->last_prune = 0;
  g_atomic_int_set(&p->tx_now, 0);
  p->holding = FALSE;
  p->hold_capped = FALSE;
  p->grace_frames = 0;
  if (p->dlog_path) {
    p->dlog = fopen(p->dlog_path, "a");
    if (p->dlog) {
      fprintf(p->dlog, "--- offline replay session ---\n");
    } else {
      g_warning("pipeline: decode log %s not writable", p->dlog_path);
    }
  }
  return TRUE;
}

void skim_pipeline_push(SkimPipeline *p, const float *iq, guint nframes,
                        double rate, double center_hz) {
  if (!g_atomic_int_get(&p->run)) { return; }
  iq_cb(iq, nframes, rate, center_hz, p);
}

void skim_pipeline_push2(SkimPipeline *p, const float *a, const float *b,
                         guint nframes, double rate, double center_hz) {
  if (!g_atomic_int_get(&p->run)) { return; }
  iq2_cb(a, b, nframes, rate, center_hz, p);
}

void skim_pipeline_feed(SkimPipeline *p, const float *iq, guint nframes,
                        double rate, double center_hz) {
  skim_pipeline_feed2(p, iq, NULL, nframes, rate, center_hz);
}

void skim_pipeline_phase_set(SkimPipeline *p, SkimPhaseMode mode,
                             double fixed_gain_db, double fixed_phase_deg) {
  g_mutex_lock(&p->phase_lock);
  p->phase_pending = TRUE;
  p->pend_mode = mode;
  p->pend_gain = fixed_gain_db;
  p->pend_phase = fixed_phase_deg;
  g_mutex_unlock(&p->phase_lock);
}

void skim_pipeline_phase_manual(SkimPipeline *p, double hz, gboolean on, double gain_db,
                                double phase_deg) {
  if (!p->cfg.phased)
    return;
  g_mutex_lock(&p->phase_lock);
  const double near = p->cfg.chan_bw_hz / 2;
  guint w = 0;                                  /* this channel's out first */
  for (guint m = 0; m < p->nman; m++) {
    if (hz >= 0 && fabs(p->man[m].hz - hz) >= near) { p->man[w++] = p->man[m]; }
  }
  p->nman = w;
  if (on && hz >= 0) {
    if (p->nman == SKIM_PIPELINE_MANUAL_MAX) {  /* the oldest goes */
      memmove(p->man, p->man + 1, (p->nman - 1) * sizeof(p->man[0]));
      p->nman--;
    }
    p->man[p->nman].hz = hz;
    p->man[p->nman].g = gain_db;
    p->man[p->nman].ph = phase_deg;
    p->nman++;
  }
  g_mutex_unlock(&p->phase_lock);
}

guint skim_pipeline_phase_manual_count(SkimPipeline *p) {
  g_mutex_lock(&p->phase_lock);
  const guint n = p->nman;
  g_mutex_unlock(&p->phase_lock);
  return n;
}

gboolean skim_pipeline_phase_chan(SkimPipeline *p, double hz, double *chan_hz,
                                  SkimCombinerChanInfo *out) {
  memset(out, 0, sizeof(*out));
  if (!p->cfg.phased)
    return FALSE;
  g_mutex_lock(&p->phase_lock);
  const SkimPipelinePhase *o = &p->phase_snap;
  gboolean ok = o->phased && p->phase_ci && o->spacing_hz > 0 && o->nchan == p->phase_rows_n;
  if (ok) {
    const double x = (hz - o->centre_hz - o->first_hz) / o->spacing_hz;
    const long i = lround(x);
    ok = i >= 0 && i < (long)o->nchan;
    if (ok) {
      *out = p->phase_ci[i];
      *chan_hz = o->centre_hz + o->first_hz + i * o->spacing_hz;
    }
  }
  g_mutex_unlock(&p->phase_lock);
  return ok;
}

void skim_pipeline_phase_ref_hint(SkimPipeline *p, double lo_hz, double hi_hz, double ba_db) {
  if (!p->cfg.phased || !(hi_hz > lo_hz))
    return;
  g_mutex_lock(&p->phase_lock);
  guint m = 0;
  while (m < p->nwin && (p->win[m].w.lo_hz != lo_hz || p->win[m].w.hi_hz != hi_hz)) { m++; }
  if (m == p->nwin) {
    if (p->nwin == SKIM_PIPELINE_WIN_MAX) {
      g_mutex_unlock(&p->phase_lock);
      return;
    }
    p->nwin++;
    p->win[m].w.lo_hz = lo_hz;
    p->win[m].w.hi_hz = hi_hz;
    p->win[m].w.ba_db = NAN;
    p->win[m].w.n = 0;
    p->win[m].w.ref = -1;
  }
  SkimPipelinePhaseWin *w = &p->win[m].w;
  p->win[m].last_us = g_get_monotonic_time();
  if (isfinite(ba_db)) {
    w->ba_db = w->n ? w->ba_db + WIN_REF_EMA * (ba_db - w->ba_db) : ba_db;
    w->n++;
    if (w->n >= WIN_REF_MIN_N) {
      if (w->ba_db > WIN_REF_HYST_DB) { w->ref = 1; } else if (w->ba_db < -WIN_REF_HYST_DB) { w->ref = 0; }
    }
  }
  g_mutex_unlock(&p->phase_lock);
}

guint skim_pipeline_phase_wins(SkimPipeline *p, SkimPipelinePhaseWin *out, guint max) {
  if (!p->cfg.phased)
    return 0;
  g_mutex_lock(&p->phase_lock);
  const guint n = MIN(max, p->nwin);
  for (guint m = 0; m < n; m++) { out[m] = p->win[m].w; }
  g_mutex_unlock(&p->phase_lock);
  return n;
}

guint skim_pipeline_phase_groups(SkimPipeline *p, SkimPipelinePhaseGroup *out, guint max) {
  if (!p->cfg.phased)
    return 0;
  g_mutex_lock(&p->phase_lock);
  guint n = 0;
  if (p->phase_snap.phased && p->phase_snap.updates && p->phase_grp && !p->phase_snap.b_missing) {
    n = MIN(max, p->phase_grp_n);
    memcpy(out, p->phase_grp, n * sizeof(*out));
  }
  g_mutex_unlock(&p->phase_lock);
  return n;
}

guint skim_pipeline_phase_held(SkimPipeline *p, double *hz, SkimCombinerChanInfo *out,
                               guint max) {
  if (!p->cfg.phased)
    return 0;
  g_mutex_lock(&p->phase_lock);
  const SkimPipelinePhase *o = &p->phase_snap;
  guint n = 0;
  if (o->phased && o->updates && p->phase_ci && !o->b_missing && o->nchan == p->phase_rows_n) {
    for (guint i = 0; i < o->nchan && n < max; i++) {
      const SkimCombinerChanInfo *ci = &p->phase_ci[i];
      if (!ci->steered && !ci->meas && !ci->guard && !ci->manual && !ci->layer2) { continue; }
      hz[n] = o->centre_hz + o->first_hz + i * o->spacing_hz;
      out[n++] = *ci;
    }
  }
  g_mutex_unlock(&p->phase_lock);
  return n;
}

gboolean skim_pipeline_phase_snapshot(SkimPipeline *p, SkimPipelinePhase *out,
                                      gint8 *gain, gint8 *drop, gint8 *dmax,
                                      guint max) {
  memset(out, 0, sizeof(*out));
  if (!p->cfg.phased)
    return FALSE;
  g_mutex_lock(&p->phase_lock);
  *out = p->phase_snap;
  const gboolean ok = out->phased && p->phase_rows;
  if (ok) {
    const guint n = MIN(max, p->phase_rows_n);
    if (gain) { memcpy(gain, p->phase_rows, n); }
    if (drop) { memcpy(drop, p->phase_rows + p->phase_rows_n, n); }
    if (dmax) { memcpy(dmax, p->phase_rows + 2 * p->phase_rows_n, n); }
  }
  g_mutex_unlock(&p->phase_lock);
  return ok;
}

static guint phase_coef(SkimPipeline *p, gboolean digi, float *ca, float *cb, guint max,
                        double *first_hz, double *spacing_hz);

guint skim_pipeline_phase_band_coef(SkimPipeline *p, float *ca, float *cb, guint max,
                                    double *first_hz, double *spacing_hz) {
  return phase_coef(p, FALSE, ca, cb, max, first_hz, spacing_hz);
}

guint skim_pipeline_phase_digi_coef(SkimPipeline *p, float *ca, float *cb, guint max,
                                    double *first_hz, double *spacing_hz) {
  return phase_coef(p, TRUE, ca, cb, max, first_hz, spacing_hz);
}

static guint phase_coef(SkimPipeline *p, gboolean digi, float *ca, float *cb, guint max,
                        double *first_hz, double *spacing_hz) {
  if (!p->cfg.phased)
    return 0;
  g_mutex_lock(&p->phase_lock);
  guint n = 0;
  if (p->phase_snap.phased && p->phase_bc) {
    n = MIN(max, p->phase_rows_n);
    const float *src = p->phase_bc + (digi ? 4 * p->phase_rows_n : 0);
    for (guint i = 0; i < n; i++) {
      memcpy(ca + 2 * i, src + 4 * i, 2 * sizeof(float));
      memcpy(cb + 2 * i, src + 4 * i + 2, 2 * sizeof(float));
    }
    *first_hz = p->phase_snap.first_hz;
    *spacing_hz = p->phase_snap.spacing_hz;
  }
  g_mutex_unlock(&p->phase_lock);
  return n;
}

guint skim_pipeline_phase_meas_row(SkimPipeline *p, gint8 *meas, guint max) {
  if (!p->cfg.phased)
    return 0;
  g_mutex_lock(&p->phase_lock);
  guint n = 0;
  if (p->phase_snap.phased && p->phase_rows) {
    n = MIN(max, p->phase_rows_n);
    memcpy(meas, p->phase_rows + 3 * p->phase_rows_n, n);
  }
  g_mutex_unlock(&p->phase_lock);
  return n;
}

void skim_pipeline_feed2(SkimPipeline *p, const float *iq, const float *iq_b,
                         guint nframes, double rate, double center_hz) {
  g_return_if_fail(p->offline);
  IqBlock b = {
    .iq = (float *)iq,                 /* process_block never writes into it */
    .iq_b = p->cfg.phased ? (float *)iq_b : NULL,
    .nframes   = nframes,
    .rate      = rate,
    .center_hz = center_hz,
  };
  process_block(p, &b);
  /* Prune on the STREAM clock — live has the engine thread for this; a
   * replay that never pruned kept every station forever, which is a
   * different (also wrong) table than live would show. */
  if (p->stream_us - p->last_prune > PRUNE_EVERY_US) {
    p->last_prune = p->stream_us;
    skim_station_table_prune(p->stations, p->stream_us, STATION_TTL_US);
    if (p->rbn_spots && p->rbn_memo_keep) { skim_spot_out_prune(p->rbn_spots); }
  }
  rbn_settle_tick(p, p->stream_us);
  if (p->ev) { skim_callev_tick(p->ev, (double)pipe_wall_us(p) / 1e6); }
  tap_clock(p);
}

/* ---- tap replay (ionospotter-tap-replay) ------------------------------------------- */

gboolean skim_pipeline_tap_begin(SkimPipeline *p, guint nchan, guint nslot) {
  g_return_val_if_fail(p->offline, FALSE);
  if (nslot != NSLOT || nchan == 0 || p->ext)
    return FALSE;
  p->nchan = nchan;                    /* extractors only: no bank, no decoders */
  p->ext = g_new0(SkimCallsignExtractor *, nchan * NSLOT);
  p->stream_us = 0;
  return TRUE;
}

/* Live, the engine thread runs the prune and the settle hold at least every
 * 100 ms; step the stream clock that finely through the gaps between tap
 * lines, so held calls are released (or dropped) when they were live. A
 * clock that goes BACK (a tap appended to across a reboot) just jumps. */
static void tap_advance(SkimPipeline *p, gint64 t_us, gint64 wall_us) {
  p->wall_off_us = wall_us - t_us;
  if (p->stream_us == 0 || t_us < p->stream_us) {
    p->stream_us  = t_us;
    p->last_prune = t_us;
    return;
  }
  while (p->stream_us < t_us) {
    p->stream_us = MIN(t_us, p->stream_us + G_USEC_PER_SEC / 10);
    if (p->stream_us - p->last_prune > PRUNE_EVERY_US) {
      p->last_prune = p->stream_us;
      skim_station_table_prune(p->stations, p->stream_us, STATION_TTL_US);
    }
    rbn_settle_tick(p, p->stream_us);
  }
}

void skim_pipeline_tap_tick(SkimPipeline *p, gint64 t_us, gint64 wall_us) {
  g_return_if_fail(p->offline);
  tap_advance(p, t_us, wall_us);
  skim_gatelog_tap_clock(p->glog, t_us, wall_us);   /* the replay's tap echoes */
}

void skim_pipeline_tap_text(SkimPipeline *p, gint64 t_us, gint64 wall_us,
                            guint ix, double hz, const SkimDecode *d,
                            gboolean contested) {
  g_return_if_fail(p->offline && p->ext && ix < p->nchan * NSLOT);
  tap_advance(p, t_us, wall_us);
  if (!p->ext[ix]) { p->ext[ix] = skim_callsign_extractor_new(); }
  take_text(p, ix, hz, d, contested);
}

void skim_pipeline_tap_reset(SkimPipeline *p, gint64 t_us, gint64 wall_us,
                             gint ix) {
  g_return_if_fail(p->offline && p->ext);
  tap_advance(p, t_us, wall_us);
  skim_gatelog_tap_reset(p->glog, t_us, wall_us, ix);
  for (guint i = 0; i < p->nchan * NSLOT; i++) {
    if (p->ext[i] && (ix < 0 || (guint)ix == i)) {
      skim_callsign_extractor_reset(p->ext[i]);
    }
  }
}

void skim_pipeline_stop(SkimPipeline *p) {
  if (p->offline) {
    p->offline = FALSE;
    if (p->dlog) {
      fclose(p->dlog);
      p->dlog = NULL;
    }
    return;
  }
  if (!p->thread)
    return;
  g_atomic_int_set(&p->run, 0);
  g_thread_join(p->thread);
  p->thread = NULL;
  if (p->spots) { p->spots_total = skim_spot_out_count(p->spots); }
  g_clear_pointer(&p->tci, skim_tci_client_free);
  g_clear_pointer(&p->hpsdr, skim_hpsdr_client_free);
  g_clear_pointer(&p->spots, skim_spot_out_free);
  if (p->dlog) {                    /* engine thread is joined — safe here   */
    fclose(p->dlog);
    p->dlog = NULL;
  }
  if (p->state_cb) { p->state_cb(FALSE, "disconnected", p->state_user); }
}

/* ---- counters -------------------------------------------------------------------- */

void skim_pipeline_set_tx_hold(SkimPipeline *p, gboolean tx) {
  g_atomic_int_set(&p->tx_now, tx ? 1 : 0);
}

double skim_pipeline_vfo_hz(const SkimPipeline *p) {
  return p->tci ? skim_tci_client_vfo_hz(p->tci) : 0;
}

void skim_pipeline_tune(SkimPipeline *p, double freq_hz) {
  if (p->tci) { skim_tci_client_tune(p->tci, freq_hz); }
}

void skim_pipeline_spot_clicked(SkimPipeline *p, const char *call,
                                double freq_hz) {
  if (p->tci) { skim_tci_client_spot_clicked(p->tci, call, freq_hz); }
}

void skim_pipeline_set_heard_cb(SkimPipeline *p, SkimPipelineFeedCb cb, gpointer user) {
  p->heard_cb = cb;
  p->heard_user = user;
  if (p->ev) { skim_callev_set_callers(p->ev, cb != NULL); }
}

void skim_pipeline_set_spot_cq_only(SkimPipeline *p, gboolean cq_only) {
  g_atomic_int_set(&p->cq_only, cq_only ? 1 : 0);
}

void skim_pipeline_set_spot_round_hz(SkimPipeline *p, guint hz) {
  if (p->spots) { skim_spot_out_set_round_hz(p->spots, hz); }
  if (p->rbn_spots) { skim_spot_out_set_round_hz(p->rbn_spots, hz); }
}

guint64 skim_pipeline_frames(const SkimPipeline *p) { return p->frames; }
guint64 skim_pipeline_cpu_ns(const SkimPipeline *p) {
  return __atomic_load_n(&p->cpu_ns, __ATOMIC_RELAXED) +
         __atomic_load_n(&p->pf_cpu_ns, __ATOMIC_RELAXED);   /* + the helpers' */
}
guint skim_pipeline_threads(const SkimPipeline *p) { return p->nthreads; }
guint64 skim_pipeline_spots(const SkimPipeline *p) {
  return p->spots ? skim_spot_out_count(p->spots) : p->spots_total;
}
double skim_pipeline_rbn_settle_nodict(const SkimPipeline *p) {
  return p->rbn_spots ? p->rbn_settle_nd_us / 1e6 : 0;
}
void skim_pipeline_rbn_policy(const SkimPipeline *p, double *min_score,
                              guint *min_hearings, double *settle_s,
                              double *fresh_s) {
  const gboolean on = p->rbn_spots != NULL;
  if (fresh_s)      { *fresh_s      = on ? p->rbn_fresh_us / 1e6 : 0; }
  if (min_score)    { *min_score    = on ? p->rbn_min : 0; }
  if (min_hearings) { *min_hearings = on ? p->rbn_hearings : 0; }
  if (settle_s)     { *settle_s     = on ? p->rbn_settle_us / 1e6 : 0; }
}
void skim_pipeline_rbn_fold(const SkimPipeline *p, double *fold_s,
                            guint64 *folded) {
  if (fold_s) { *fold_s = p->rbn_fold ? p->rbn_fold_us / 1e6 : 0; }
  if (folded) { *folded = (guint)g_atomic_int_get(&p->rbn_folded); }
}
const char *skim_pipeline_feed_gate_stats(const SkimPipeline *p,
                                          double *threshold, guint64 *spots,
                                          guint64 *below) {
  if (threshold) { *threshold = p->fgate ? skim_feed_gate_threshold(p->fgate) : 0; }
  if (spots)     { *spots = (guint)g_atomic_int_get(&p->fg_spots); }
  if (below)     { *below = (guint)g_atomic_int_get(&p->fg_below); }
  return p->fgate ? skim_feed_gate_id(p->fgate) : NULL;
}
guint64 skim_pipeline_rbn_spots(const SkimPipeline *p) {
  return p->rbn_spots ? skim_spot_out_count(p->rbn_spots) : 0;
}
guint skim_pipeline_stations(const SkimPipeline *p) {
  return skim_station_table_size(p->stations);
}
guint64 skim_pipeline_dropped_blocks(const SkimPipeline *p) { return p->dropped; }
guint64 skim_pipeline_offered_blocks(const SkimPipeline *p) { return p->offered; }

guint64 skim_pipeline_rtty_suppressed(const SkimPipeline *p) { return p->rtty_supp; }

guint skim_pipeline_channels(const SkimPipeline *p) { return p->nchan; }

guint64 skim_pipeline_lost_frames(const SkimPipeline *p) {
  return p->hpsdr ? skim_hpsdr_client_lost_frames(p->hpsdr) : 0;
}
