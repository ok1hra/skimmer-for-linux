/* pipeline.h — the headless engine assembled end to end.
 *
 * TCI client → polyphase channelizer → per-channel CW decoders → callsign
 * extractors → station tracker → spot feeder. Runs on its own engine thread
 * (the TCI client's LWS thread only queues IQ blocks). GLib-only — the GTK
 * app sits on top via callbacks and must marshal them to its main loop
 * itself (they fire on the engine thread).
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#ifndef SKIMMER_PIPELINE_H
#define SKIMMER_PIPELINE_H

#include "callev.h"
#include <glib.h>
#include "combiner.h"
#include "decode.h"
#include "phase_meter.h"
#include "feed_gate.h"
#include "rbn_feed.h"
#include "rtty_pairs.h"
#include "station.h"

G_BEGIN_DECLS

/* Decoded mode: one pipeline decodes ONE mode segment at a time (the CW
 * Skimmer model — the IQ stream covers a mode subband). The mode picks the
 * decode backend, the bank geometry (CW: 125 Hz channels; RTTY: 250 Hz
 * spacing with a wide ±225 Hz passband so both FSK tones of a station
 * anywhere between channel centres stay in one channel) and the mode string
 * on stations and spots. */
typedef enum {
  SKIM_PIPELINE_MODE_CW = 0,
  SKIM_PIPELINE_MODE_RTTY,
} SkimPipelineMode;

/* CW decode ENGINE (CW mode only; RTTY has one backend). The classical
 * v2 Viterbi is the default; v1 is the historical fallback; DeepCW is the
 * neural Conformer/CTC backend (decode_deepcw.c) that needs ONNX Runtime
 * and a model file at run time — when either is missing the pipeline
 * falls back to v2 and says so. Env override for replays and probes:
 * SKIM_CW_ENGINE=v1|v2|v3|deepcw (SKIM_CW_V1=1 still means v1).
 * v3 (decode_cw_v3.c, 2026-11) is v2's lattice behind a carrier-matched
 * front end, calibrated LLRs and an audio-confirmed callsign reader — the
 * default on the v3 branch (docs/CW-V3.md). V2 stays 0: a zeroed config
 * still means v2, which keeps the v0.7 golden reference reachable.
 * v4 ("v4.1 DeepCW", decode_cw_v4.c) is e04's DeepCW v2 narrow network on
 * the CPU with its weights built in — nothing to fetch or load, so it
 * falls back to v3 only when the network cannot load (docs/DEEPCW-V4.md).
 * The DEEPCW engine is shown as "DeepCW v1". */
typedef enum {
  SKIM_CW_ENGINE_V2 = 0,
  SKIM_CW_ENGINE_V1,
  SKIM_CW_ENGINE_DEEPCW,
  SKIM_CW_ENGINE_V3,
  SKIM_CW_ENGINE_V4,
} SkimCwEngine;

/* The RTTY engine: the classic demodulator (decode_rtty.c, the default) or
 * DeepRTTY, e04's network (decode_rtty_deep.c, docs/DEEPRTTY.md), which
 * takes its own bank of 400 Hz spacing (800 S/s channels). CLASSIC stays 0,
 * so a zeroed config keeps the classic engine. */
typedef enum {
  SKIM_RTTY_ENGINE_CLASSIC = 0,
  SKIM_RTTY_ENGINE_DEEP,
} SkimRttyEngine;

/* Where the IQ comes from. TCI: a radio's TCI server (it owns the tuning;
 * spots go back to its panadapter, a station click tunes it). HPSDR: an
 * HPSDR Protocol 1 receiver the skimmer drives itself (Red Pitaya — see
 * hpsdr_p1.h): the pipeline sets the DDC centre; no panadapter, no VFO,
 * no TX state — spots reach the telnet/RBN sinks only. */
typedef enum {
  SKIM_PIPELINE_SOURCE_TCI = 0,
  SKIM_PIPELINE_SOURCE_HPSDR,
  /* Live, but the OWNER feeds the IQ with skim_pipeline_push() — one
   * multi-receiver radio link serving several pipelines (ionospotter:
   * one Red Pitaya, one pipeline per band). No radio state, no panadapter;
   * spots reach the telnet/RBN sinks. cfg.host is only a label. */
  SKIM_PIPELINE_SOURCE_EXTERNAL,
} SkimPipelineSource;

typedef struct {
  SkimPipelineSource source;  /* default TCI                                 */
  const char *host;           /* TCI server (default 127.0.0.1) / HPSDR radio */
  guint16     port;           /* default 40001 (TCI) / 1024 (HPSDR)          */
  guint       iq_rate;        /* TCI 48/96/192/384 kHz, 0 = keep device rate;
                               * HPSDR 48/96/192 kHz, 0 = 192               */
  double      center_hz;      /* HPSDR: DDC centre (TRUE, after correction)  */
  double      clock_ppm;      /* HPSDR: sampling-clock error, ppm            */
  gboolean    take_over;      /* HPSDR: start even when the radio is busy    */
  SkimPipelineMode mode;      /* decoded mode (default CW)                   */
  SkimCwEngine cw_engine;     /* CW engine (default v2; see SkimCwEngine)    */
  SkimRttyEngine rtty_engine; /* RTTY engine (default classic)               */
  double      chan_bw_hz;     /* channel spacing (default 125 Hz CW,
                               * 250 Hz RTTY)                                */
  const char *dict_path;      /* optional MASTER.SCP; NULL = none            */
  const char *decode_log_path; /* append raw decodes here; NULL = no log     */

  /* M6 — RBN telnet feed (borrowed; the app owns it so aggregator sessions
   * survive TCI reconnects). NULL = no RBN. The feed is ALWAYS CQ-only and
   * gated at rbn_min_score (0 = default 0.90): stricter than the 0.70 that
   * puts a label on the local panadapter — the network wants certainty.
   * The score alone is not enough: ONE copy keyed after "CQ DE" scores 0.90,
   * and so does a garble of it. A call reaches the feed only once it was
   * read rbn_min_hearings times (0 = default 2; 1 = no such gate) or the
   * dictionary knows it, and only after it stayed in the station table for
   * rbn_settle_s (0 = default 8 s; < 0 = send at once): a torn call ("IZ3N"
   * one token before "YG") is folded away by the table within that time,
   * but a telnet line cannot be taken back (skimmer-compare vs RBN,
   * 2026-10-01: 36 % of the feed's calls were never confirmed, VE3NEA's
   * CW Skimmer Server 2 %). With rbn_fresh_s > 0 the call must also have
   * been READ within that many seconds (0 = default: no such gate yet,
   * until it is measured; < 0 = off): a candidate outlives its station, and
   * noise on the quiet channel reports it again an hour later (2026-10-03:
   * 98 % of the feed's unconfirmed "heard on the band today" spots were sent
   * with the call not decoded in the 90 s before; a hand check of ten:
   * all ten busted). */
  SkimRbnFeed *rbn;
  double       rbn_min_score;
  guint        rbn_min_hearings;
  double       rbn_settle_s;
  double       rbn_fresh_s;
  /* rbn_fold_s > 0: a call starting a new run of lines is held off the wire
   * when a call ALIKE to it (an edit or two, or its head or tail) went out
   * within that many seconds and 300 Hz, and is better attested — the
   * dictionary knows it and not this one, or it was heard more (feed_fold.h;
   * skimmer-compare 2026-10-10: half the misread busts were a glued or cut
   * twin of a call the feed had already spotted there). 0 = default: off
   * until measured live; < 0 = off. */
  double       rbn_fold_s;
  /* A call the dictionary does NOT know is held this long instead of
   * rbn_settle_s (0 = default 30 s; < 0 = rbn_settle_s). The release re-runs
   * the gate, so the near-call conflict sees the right call if it is read
   * meanwhile (CQ WW 2012: busts -1 point, recall -0.2). */
  double       rbn_settle_nodict_s;
  /* Measurement only (ionospotter-replay against a reference skimmer that spots
   * S&P answers too): the feed gate drops its CQ requirement, everything
   * else stays. Never set it for a feed that reaches the network. */
  gboolean     rbn_any_caller;

  /* Feed-gate learning logs (gatelog.h), appended for the pipeline's whole
   * life; NULL = off. tap: every decode the extractors eat, replayable by
   * ionospotter-tap-replay; gatelog: the gate's view as JSON lines. */
  const char  *tap_path;
  const char  *gatelog_path;
  /* [datalog] (headless): the word map of this pipeline (a v4 / DeepRTTY
   * word's stream µs, wall µs, slot, Hz, id — SKIM_DCW4_WTAP's "<path>.map",
   * which several bands would share) and the evidence extractor's decisions
   * (SKIM_CALLEV_TRACE's JSON lines), each appended and flushed a line at a
   * time. NULL = off (the environment's way stays). */
  const char  *wmap_path;
  const char  *ev_trace_path;

  /* The learned feed gate (feed_gate.h), SHADOW mode: p is computed for
   * every line the RBN feed sends and only reported — gatelog "spot" rows,
   * skim_pipeline_feed_gate_stats(). The hand gate still decides. NULL =
   * none; a bad ini warns and runs without. band names the pipeline's band
   * for the model's band feature ("40m"; NULL = none). */
  const char  *feed_gate_path;
  const char  *band;
  /* The same gate already loaded (shared by every band's pipeline; the
   * pipeline takes its own reference). Wins over feed_gate_path. */
  SkimFeedGate *feed_gate;
  /* The gate DECIDES: a line it scores below its threshold does not go on
   * the wire (gatelog event "gate_drop"). FALSE = shadow. */
  gboolean     feed_gate_on;

  /* RTTY beside CW on one band (rtty_pairs.h; borrowed, the pipeline takes
   * a reference). An RTTY pipeline publishes the pairs it copies into it;
   * a CW pipeline given it drops the decodes whose carrier lies on one —
   * no pane text, no extractor, no candidates (the decode log keeps them).
   * NULL = neither: the CW pipeline is byte-for-byte what it was. */
  SkimRttyPairs *rtty_pairs;

  /* The operator's callsign filter (ionospotter [filter]): a call it
   * turns down is dropped where the extractor names it — before the station
   * table, so it makes no station, no spot, no feed line and no count, as if
   * it had not been read. Engine thread; must be thread-safe if shared.
   * NULL = no filter: the pipeline is byte-for-byte what it was. */
  gboolean   (*call_pass)(const char *call, gpointer user);
  gpointer     call_pass_user;

  /* Two antennas (docs/PHASING.md): the band comes from both inputs, fed
   * with skim_pipeline_push2()/feed2(), and every channel is combined
   * (combiner.h) before its decoder; phase_meter.h measures what that
   * gives. phase = the combiner's settings (NULL = its defaults; copied).
   * FALSE: the pipeline is byte for byte what it was. */
  gboolean     phased;
  const SkimCombinerConfig *phase;

  /* CW v4 only: the evidence extractor (callev.h) decides the spots instead
   * of the text extractor — v4's words with their timing, voice and
   * posteriors; the feed, the TCI sinks and the station table get its
   * decisions, the RBN gate and its hold are not used. ev_preset: how long a
   * call waits for its proof. SKIM_EXTRACT=current|fast|balanced|strict
   * overrides both. FALSE (and any other engine): byte for byte as before. */
  gboolean     ev;
  SkimCallevPreset ev_preset;
  /* The DeepRTTY engine the same way (rtty_ev: its words to the evidence
   * extractor in RTTY's mode, skim_callev_new_rtty); SKIM_EXTRACT_RTTY
   * overrides. FALSE (the classic engine always): the text extractor. */
  gboolean     rtty_ev;
  SkimCallevPreset rtty_ev_preset;

  /* Threads a block's channels are spread over (the engine thread and
   * threads - 1 helpers): the channelizers of A and B side by side, then
   * every channel's combiner and decoder in chunks, the decodes gathered in
   * channel order — the output is byte for byte the single thread's. 0 =
   * auto (skim_pipeline_auto_threads), 1 = the engine thread alone. DeepCW
   * v1 and the tone splitter always run on one. SKIM_ENGINE_THREADS
   * overrides. */
  guint        threads;
} SkimPipelineConfig;

typedef struct _SkimPipeline SkimPipeline;

/* Station/text callbacks fire on the ENGINE thread; state/vfo callbacks may
 * also fire on the network thread (connection loss, radio retune) or the
 * caller's thread (start/stop). Marshal accordingly. */
typedef void (*SkimPipelineStationCb)(const SkimStation *st, gpointer user);
/* A station left the tracker (TTL, or its frequency was taken over). */
typedef void (*SkimPipelineStationGoneCb)(const SkimStation *st, gpointer user);
typedef void (*SkimPipelineTextCb)(double freq_hz, const char *text, gpointer user);
/* Phase B hybrid pane op (OPEN/SET/CLOSE — APPENDs ride the text cb): the
 * live over region at freq_hz becomes `text`; its first final_len bytes are
 * reader-final, the rest live draft. OPEN takes back `erase` bytes of
 * already-delivered draft first. Display only — never the extractor. */
typedef void (*SkimPipelineOverCb)(double freq_hz, SkimPaneOpKind kind,
                                   guint erase, const char *text,
                                   guint final_len, gpointer user);
typedef void (*SkimPipelineStateCb)(gboolean connected, const char *detail, gpointer user);
/* The radio's tuned frequency (vfo:0,0) changed. */
typedef void (*SkimPipelineVfoCb)(double vfo_hz, gpointer user);
SkimPipeline *skim_pipeline_new(const SkimPipelineConfig *cfg);
void          skim_pipeline_free(SkimPipeline *p);

void skim_pipeline_set_station_cb(SkimPipeline *p, SkimPipelineStationCb cb, gpointer user);
void skim_pipeline_set_station_gone_cb(SkimPipeline *p, SkimPipelineStationGoneCb cb, gpointer user);
void skim_pipeline_set_text_cb(SkimPipeline *p, SkimPipelineTextCb cb, gpointer user);
void skim_pipeline_set_over_cb(SkimPipeline *p, SkimPipelineOverCb cb, gpointer user);
void skim_pipeline_set_state_cb(SkimPipeline *p, SkimPipelineStateCb cb, gpointer user);
void skim_pipeline_set_vfo_cb(SkimPipeline *p, SkimPipelineVfoCb cb, gpointer user);
/* Every line the RBN feed actually puts out (after gate, settle and the
 * feed's dedup), with the station record it came from — st->cq tells a
 * CQ spot from an S&P one under rbn_any_caller. Engine/feeding thread. */
typedef void (*SkimPipelineFeedCb)(const SkimStation *st, gpointer user);
/* Offline replays of a recording: UTC (µs) of stream time 0, so the
 * gatelog/tap wall clock reads real time instead of stream time. */
void skim_pipeline_set_wall_origin(SkimPipeline *p, gint64 utc_us);
/* The hold of a call the dictionary does not know (s; see
 * rbn_settle_nodict_s), 0 when the feed is off. */
double skim_pipeline_rbn_settle_nodict(const SkimPipeline *p);
void skim_pipeline_set_feed_cb(SkimPipeline *p, SkimPipelineFeedCb cb, gpointer user);
/* A station heard NOT calling (2026-12-02, Dan: for the web page and the
 * archive only — never a feed): the text path's records with cq FALSE that
 * would pass the RBN gate but for the CQ (the score, read twice or
 * MASTER.SCP, no near conflict), and the evidence extractor's callers
 * (callev.h, turned on by setting this). The operator's filter applies.
 * Set before skim_pipeline_start. Engine thread; st->cq is FALSE. */
void skim_pipeline_set_heard_cb(SkimPipeline *p, SkimPipelineFeedCb cb, gpointer user);
/* What phasing did for a phased band's station (the spot tap's numbers);
 * FALSE when st is NULL or not phased. */
gboolean skim_pipeline_station_phase(const SkimStation *st, SkimRbnPhase *out);

/* Connect + start decoding. Blocks for the TCI handshake / the first HPSDR
 * packet. An HPSDR radio streaming to another client fails with
 * SKIM_HPSDR_ERROR_BUSY (hpsdr_p1.h) unless cfg.take_over. */
gboolean skim_pipeline_start(SkimPipeline *p, GError **error);
void     skim_pipeline_stop(SkimPipeline *p);

/* Offline mode (the .cf32 replayer / M3 A/B gate): no TCI, no engine thread —
 * the caller feeds IQ synchronously and callbacks fire on the caller's
 * thread. The decode log is stamped with STREAM time (deterministic across
 * runs). host/port/iq_rate in the config are ignored. */
/* The decode engine actually in use ("cw-v2", "cw-v1", "deepcw", "rtty") —
 * resolved at skim_pipeline_new from the config, the env override and the
 * DeepCW availability check (About, replay header, logs). */
const char *skim_pipeline_cw_engine_name(const SkimPipeline *p);

gboolean skim_pipeline_start_offline(SkimPipeline *p, GError **error);

/* Tap replay (ionospotter-tap-replay): drive an OFFLINE pipeline from a decode
 * tap (gatelog.h) instead of IQ — the decodes go through the same
 * extractor → station table → spot/RBN path as live, on the tap's clock.
 * begin sizes the extractors (nchan × nslot as the tap header says); text,
 * reset and tick (the tap's T, R and C lines) take its t_us (engine clock)
 * and wall_us (UTC), and each first runs the station prune and the feed's
 * settle hold up to t_us. nslot must match the build (FALSE otherwise). */
gboolean skim_pipeline_tap_begin(SkimPipeline *p, guint nchan, guint nslot);
void     skim_pipeline_tap_text(SkimPipeline *p, gint64 t_us, gint64 wall_us,
                                guint ix, double hz, const SkimDecode *d,
                                gboolean contested);
void     skim_pipeline_tap_reset(SkimPipeline *p, gint64 t_us, gint64 wall_us,
                                 gint ix);
void     skim_pipeline_tap_tick(SkimPipeline *p, gint64 t_us, gint64 wall_us);

/* SOURCE_EXTERNAL: queue one IQ block for the engine thread — any thread,
 * never blocks (a full queue drops the block and counts it, like the TCI
 * ingest). A no-op before start / after stop. */
void     skim_pipeline_push(SkimPipeline *p, const float *iq, guint nframes,
                            double rate, double center_hz);
void     skim_pipeline_feed(SkimPipeline *p, const float *iq, guint nframes,
                            double rate, double center_hz);

/* A phased band's block: antenna A's and antenna B's IQ, the same instants
 * (aligned by the source). b = NULL: B is missing for this block (taken by
 * another client, lost, realigning) — the band decodes A alone, B's
 * channelizer is fed silence to stay aligned, and the combiner starts
 * learning afresh once B is back. On a pipeline that is not phased, b is
 * ignored. */
void     skim_pipeline_push2(SkimPipeline *p, const float *a, const float *b,
                             guint nframes, double rate, double center_hz);
void     skim_pipeline_feed2(SkimPipeline *p, const float *a, const float *b,
                             guint nframes, double rate, double center_hz);

/* Any thread: the combiner's mode and Fixed weight, live (the phasing
 * panel); taken at the next update (about a second). */
void     skim_pipeline_phase_set(SkimPipeline *p, SkimPhaseMode mode,
                                 double fixed_gain_db, double fixed_phase_deg);

/* Any thread: what phasing gives, as of the last update (once a second).
 * The rows are one byte a channel (skim_phase_q8: 0.25 dB a step,
 * SKIM_PHASE_NONE = none), in frequency order from the lowest channel
 * (centre_hz + first_hz + i·spacing_hz):
 *   gain  the gain over the better antenna where a station is: measured
 *         on the decoder's marks and spaces where a CW station is held
 *         (skim_pipeline_phase_meas_row says which), else the combiner's
 *         estimate of the weight applied;
 *   drop  the floor drop (the interference taken out) where none is;
 *   dmax  the deepest null the channel's group allows (its coherence).
 * In modes A and B gain and drop are the adaptive weight's estimates —
 * what phasing WOULD give (est = TRUE). */
typedef struct {
  gboolean         phased;     /* FALSE: the band is not phased            */
  gboolean         b_missing;  /* the last block had no B: decoding A      */
  gboolean         est;        /* gain/drop are estimates (see above)      */
  SkimPhaseMode    mode;
  double           fixed_gain_db, fixed_phase_deg;
  double           centre_hz, first_hz, spacing_hz;
  guint            nchan;
  guint64          updates;
  SkimPhaseSummary sum;
  double           enbw_hz;    /* a channel's noise bandwidth (the measured
                                * SNRs of combiner.h are in it)             */
  /* the one weight that takes the most out of the band's noise now
   * (combiner.h skim_combiner_null_weight; null_coh < 0: none yet) */
  double           null_gain_db, null_phase_deg, null_coh;
} SkimPipelinePhase;

/* Fills out (and, when rows are given, up to max bytes of each row; NULL =
 * not wanted). FALSE when the band is not phased or nothing was measured
 * yet. */
gboolean skim_pipeline_phase_snapshot(SkimPipeline *p, SkimPipelinePhase *out,
                                      gint8 *gain, gint8 *drop, gint8 *dmax,
                                      guint max);

/* Any thread: the band-level coefficients of the last update, one {re, im}
 * pair of ca and of cb a channel in frequency order (band_combine.h; A
 * alone while B is missing): the count copied (0 = none yet); the first
 * channel's offset and the spacing out. */
guint    skim_pipeline_phase_band_coef(SkimPipeline *p, float *ca, float *cb, guint max,
                                       double *first_hz, double *spacing_hz);
/* … and those for the digital modes' decoders (combiner.h
 * skim_combiner_digi_coef: never a station's weight). */
guint    skim_pipeline_phase_digi_coef(SkimPipeline *p, float *ca, float *cb, guint max,
                                       double *first_hz, double *spacing_hz);

/* Any thread: the snapshot's fourth row — the gain MEASURED on the
 * decoders' marks and spaces where a CW station is held (combiner.h
 * meas_gain_db), SKIM_PHASE_NONE elsewhere; the gain row carries it too,
 * with the combiner's estimate where nothing was measured. The count
 * copied. */
guint    skim_pipeline_phase_meas_row(SkimPipeline *p, gint8 *meas, guint max);

/* Any thread: one channel's own hand-set weight (combiner.h
 * skim_combiner_set_manual), by frequency: the channel nearest hz takes
 * y = a + g·e^{jφ}·b over the mode's weight; on FALSE frees it; hz < 0 with
 * on FALSE frees every channel. Kept by frequency and applied at every
 * update, so a reset (B back, a retune) keeps it. At most
 * SKIM_PIPELINE_MANUAL_MAX channels (the oldest goes). */
#define SKIM_PIPELINE_MANUAL_MAX 16
void     skim_pipeline_phase_manual(SkimPipeline *p, double hz, gboolean on, double gain_db,
                                    double phase_deg);
/* Any thread: how many channels hold a hand-set weight. */
guint    skim_pipeline_phase_manual_count(SkimPipeline *p);

/* Any thread: the channel nearest hz as of the last update — its centre
 * out, the combiner's numbers (combiner.h). FALSE: not phased, nothing yet. */
gboolean skim_pipeline_phase_chan(SkimPipeline *p, double hz, double *chan_hz,
                                  SkimCombinerChanInfo *out);

/* Any thread: what the data log keeps of a phased band ([datalog] phase),
 * as of the last update. The noise groups from the lowest: each its edges
 * (RF, Hz) and the combiner's numbers; the count (0: not phased, nothing
 * yet). */
typedef struct {
  double                lo_hz, hi_hz;
  SkimCombinerGroupInfo g;
} SkimPipelinePhaseGroup;
guint    skim_pipeline_phase_groups(SkimPipeline *p, SkimPipelinePhaseGroup *out, guint max);
/* … and the channels that hold something — a station the weight follows
 * (steered), a measurement, a guard, a hand-set weight — from the lowest:
 * each its centre (RF, Hz) and the combiner's numbers; the count. */
guint    skim_pipeline_phase_held(SkimPipeline *p, double *hz, SkimCombinerChanInfo *out,
                                  guint max);

/* Any thread: a digital window measured by itself (headless/win_snr.h) —
 * over lo_hz … hi_hz (RF) its stations' SNR on antenna B less on A in one
 * cycle, dB (NAN: a cycle without a measure — it only keeps the window
 * alive). Averaged over the cycles (a quarter of each new one: a cycle
 * alone reads 3 to 17 dB where the truth is 5); after 3 of them, past
 * +2 dB the window's channels take B as the digital modes' reference
 * antenna, past −2 dB A, in between what they had (first: their group's) —
 * skim_combiner_set_digi_ref. A window not told for 5 min is forgotten.
 * At most SKIM_PIPELINE_WIN_MAX windows. */
#define SKIM_PIPELINE_WIN_MAX 8
void     skim_pipeline_phase_ref_hint(SkimPipeline *p, double lo_hz, double hi_hz, double ba_db);
/* … and what they stand at: the mean (NAN: none yet), the cycles measured,
 * the antenna decided (−1: none yet, the group's; 0 A; 1 B). The count. */
typedef struct {
  double lo_hz, hi_hz, ba_db;
  guint  n;
  gint   ref;
} SkimPipelinePhaseWin;
guint    skim_pipeline_phase_wins(SkimPipeline *p, SkimPipelinePhaseWin *out, guint max);

/* TX hold: TRUE while the operator's own radio
 * transmits. Live it is driven automatically from the TCI trx/tune
 * broadcasts (sdr-for-linux ≥ cc470af reports the real keyed state); the
 * offline harness/gates drive it by hand. While held the pipeline swallows
 * IQ blocks — every decoder/extractor/squelch time constant freezes instead
 * of adapting to the self-deafened band — and resumes with a bit-level
 * resync ~300 ms after release, so the answering station decodes from its
 * first characters. A ~30 s cap unfreezes a stuck hold. Thread-safe. */
void skim_pipeline_set_tx_hold(SkimPipeline *p, gboolean tx);

/* The radio's tuned frequency (0 until the first vfo broadcast lands). */
double skim_pipeline_vfo_hz(const SkimPipeline *p);

/* Tune the radio to freq_hz — only ever on an explicit user action (a no-op
 * while disconnected). The vfo broadcast confirms the retune. */
void   skim_pipeline_tune(SkimPipeline *p, double freq_hz);

/* Announce a user's click on a decoded callsign (clicked_on_spot over TCI) —
 * the server relays it to its other clients so a logger prefills. Explicit
 * user action only; a no-op while disconnected. */
void   skim_pipeline_spot_clicked(SkimPipeline *p, const char *call,
                                  double freq_hz);

/* Spot policy: when TRUE, only stations heard CALLING (CQ/TEST/QRZ context)
 * reach the spot sinks — S&P answers stay off the panadapter/RBN. The
 * station list still tracks everything. Runtime-switchable, thread-safe. */
void   skim_pipeline_set_spot_cq_only(SkimPipeline *p, gboolean cq_only);

/* Snap outgoing spot frequencies (panadapter AND telnet feed) to a grid;
 * 0/1 = exact. Applies live. */
void   skim_pipeline_set_spot_round_hz(SkimPipeline *p, guint hz);

/* The RBN feed policy in force, defaults resolved: score threshold, hearings
 * needed (1 = no such gate), settle time in s (0 = sends at once), freshness
 * in s (0 = no such gate). All 0 when the pipeline has no RBN feed. */
void skim_pipeline_rbn_policy(const SkimPipeline *p, double *min_score,
                              guint *min_hearings, double *settle_s,
                              double *fresh_s);

/* The twin fold (cfg.rbn_fold_s): its window in s (0 = off) and how many
 * times it held a call off the wire so far (a held call is judged again
 * each time it settles, so one twin may count more than once). */
void skim_pipeline_rbn_fold(const SkimPipeline *p, double *fold_s,
                            guint64 *folded);

/* The learned feed gate (cfg.feed_gate / feed_gate_path): its id (NULL =
 * none loaded), threshold, the RBN lines it scored and how many of them
 * scored below the threshold — the ones it held back (cfg.feed_gate_on) or
 * would have held back (shadow). */
const char *skim_pipeline_feed_gate_stats(const SkimPipeline *p,
                                          double *threshold, guint64 *spots,
                                          guint64 *below);

/* Counters for the status line / gates. */
guint64 skim_pipeline_frames(const SkimPipeline *p);
/* CPU time the pipeline's engine thread and its helpers (cfg.threads) have
 * used (ns, since their start; live mode only — 0 offline). The shared
 * inference pools (CW v4, DeepRTTY, DeepCW) are not in it. */
guint64 skim_pipeline_cpu_ns(const SkimPipeline *p);
/* The threads a block's channels run on now (1 = the engine thread alone;
 * 0 before the first block). */
guint   skim_pipeline_threads(const SkimPipeline *p);
/* cfg.threads = 0: by the bank's size — one thread a 1536 channels (a
 * 192 kHz CW band), A and B counted twice when phased — at most a quarter
 * of the CPUs. */
guint   skim_pipeline_auto_threads(guint nchan, gboolean phased);
guint64 skim_pipeline_spots(const SkimPipeline *p);
guint64 skim_pipeline_rbn_spots(const SkimPipeline *p);
guint   skim_pipeline_stations(const SkimPipeline *p);
guint64 skim_pipeline_dropped_blocks(const SkimPipeline *p);
/* Every IQ block the source handed over, the dropped ones too: what the
 * dropped are a part of (the Losses table's "/ of how many"). */
guint64 skim_pipeline_offered_blocks(const SkimPipeline *p);
/* CW decodes dropped for lying on an RTTY pair (cfg.rtty_pairs). */
guint64 skim_pipeline_rtty_suppressed(const SkimPipeline *p);
/* Decoder channels in the bank (0 until the first block sized it). */
guint   skim_pipeline_channels(const SkimPipeline *p);
/* HPSDR source: frames zero-filled for lost UDP packets (0 for TCI). */
guint64 skim_pipeline_lost_frames(const SkimPipeline *p);

G_END_DECLS

#endif /* SKIMMER_PIPELINE_H */
