/* station.h — per-frequency station tracker.
 *
 * Aggregates decode events into stations: a callsign heard at a frequency,
 * with mode, speed, SNR and first/last-heard times. Merges GHOSTS — the same
 * call decoded on neighbouring channels (splatter of a strong signal) folds
 * into the strongest report. Feeds the UI list, the spot feeder and the RBN
 * feed. Mode-agnostic. Engine-thread only.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#ifndef SKIMMER_STATION_H
#define SKIMMER_STATION_H

#include <glib.h>

G_BEGIN_DECLS

/* Traffic within this many Hz belongs to one frequency slot (UI text
 * routing, tuned-pane matching). */
#define SKIM_STATION_MERGE_HZ 300.0

/* Reports of one call within this many Hz are the SAME station (one
 * transmitter): a strong signal ghost-decodes several channels away, so the
 * same-call fold must reach far beyond one channel. The strongest (most
 * readable) report positions the station on its peak. */
#define SKIM_STATION_SAMECALL_HZ 2500.0

/* One call = ONE record per band: a transmitter is only ever in one place.
 * A report beyond SAMECALL_HZ is a QSY and MOVES the record — but only at
 * this score or better (repeated / dictionary-backed), so a one-off garble
 * of somebody else's signal cannot teleport a station's marker.
 * (Live-caught 2026-07-15: EA2BTN S&P listed at 14044 AND 14050.) */
#define SKIM_STATION_QSY_SCORE 0.85

/* Inside SAMECALL_HZ the stronger report positions the station as an EMA —
 * for the ±10-20 Hz scatter of one carrier. Beyond this many Hz
 * (skim_station_table_set_snap_hz; 0 = off, every report pulls the EMA):
 *   - a stronger report of the station CALLING (cq, not addressed) moves
 *     the record there at once, instead of 30 % of the way;
 *   - any other report (an S&P answer, the call sent by a runner in its
 *     exchange "RV6HV 5NN") changes neither the position nor the SNR — it
 *     is somebody else's frequency.
 * Without it a record that starts on a far ghost, or a station that QSYs
 * within SAMECALL_HZ, crawls across in 30 % steps and the feed re-spots
 * every step of 100 Hz or more (docs/LIVE-AIR.md, 2026-11-18). */
#define SKIM_STATION_SNAP_HZ_DEFAULT 100.0

/* A transmitter is in one place at a time. Beyond SAMECALL_HZ a confident
 * report relocates the record only once its current place has gone this
 * long without a fresh read (pos_us; skim_station_table_set_hold_s, 0 =
 * off: every confident far report relocates). In a contest a station runs
 * on one frequency and answers others elsewhere — and a runner sending its
 * call there ("PA3AAV GE GERT" after "CQ CWT SP3FSM") can even look like a
 * CQ: without the hold the record and the feed ping-pong between the two
 * every second (live 2026-11-18, CWT). A real QSY waits out the hold. */
#define SKIM_STATION_HOLD_S_DEFAULT 30.0

typedef struct {
  char    call[16];
  char    mode[8];      /* "CW", "RTTY", "PSK31" ... */
  double  freq_hz;
  double  speed;        /* WPM or baud */
  double  snr_db;
  double  snr2_db;      /* shadow: snr_meter.h (NAN = none), rides with snr_db */
  double  score;        /* best callsign plausibility seen */
  gboolean cq;          /* heard CALLING (CQ/TEST/QRZ context) — owns the
                         * frequency; S&P answers report cq=FALSE */
  gint64  first_heard;  /* g_get_monotonic_time() */
  gint64  last_heard;
  guint   reports;      /* decode events folded into this record */
  guint   hearings;     /* most copies of the call one extractor counted —
                         * keyed-and-read, not reported (callsign.h) */
  gint64  heard_us;     /* when the call was last actually READ — a report
                         * may come from a candidate long gone quiet */
  gboolean addressed;   /* a report followed the call outside a clean CQ
                         * window (callsign.h): a caller, not calling — it
                         * clears cq for the record's life, whatever a ghost
                         * channel without the report keeps saying */
  gint64  pos_us;       /* when a fresh read last confirmed freq_hz
                         * (SKIM_ST_REPOS, station.c) */
  /* A phased band (docs/PHASING.md) — the fields below mean nothing
   * unless phased is TRUE: SNR_2500 on antenna A and on antenna B alone,
   * and the gain of the combination (snr2_db) over the better of them;
   * NAN where a meter has no reading yet. They ride with snr2_db. */
  gboolean phased;
  double  snr2_a_db, snr2_b_db, phase_gain_db;
  double  phase_deg;          /* its phase on B against A (combiner.h)     */
  double  share_a;            /* A's part of its signal in the output, 0..1 (NAN) */
  /* the combiner held the station in its channel (steered): ab_held_db is
   * its SNR on B − on A by the combiner's own estimate, the one its weight
   * and share_a come from; FALSE: the weight is the noise's (MRC: A alone) */
  gboolean held;
  double  ab_held_db;
  guint8  phase_how;          /* what its channel's weight is (combiner.h's
                               * SkimPhaseHow; 0 = not known)                */
  /* phase_gain_db, phase_a_db and ab_held_db were measured on the decoder's
   * marks and spaces (combiner.h meas_*), not estimated */
  gboolean phase_meas;
  /* what phasing gave it (Dan, 2026-12-05: "−7.9", "+21.6"): the combiner's
   * own estimate where it held the station — over the better antenna
   * (phase_gain_db) and over A alone — one signal and one noise for A, B
   * and the output; NAN where it did not hold it. The three meters' view
   * (snr2_* − the better) stays for the tip: phase_meter_db */
  double  phase_a_db, phase_meter_db;
} SkimStation;

typedef struct _SkimStationTable SkimStationTable;

SkimStationTable *skim_station_table_new(void);
/* See SKIM_STATION_SNAP_HZ_DEFAULT. A new table takes SKIM_ST_SNAP (Hz)
 * from the environment when set, else the default. */
void skim_station_table_set_snap_hz(SkimStationTable *t, double hz);
/* See SKIM_STATION_HOLD_S_DEFAULT; a new table takes SKIM_ST_HOLD (s). */
void skim_station_table_set_hold_s(SkimStationTable *t, double s);
void              skim_station_table_free(SkimStationTable *t);

/* A record left the table (TTL prune, or its frequency was taken over by a
 * different call). st is valid only for the duration of the callback. */
typedef void (*SkimStationGoneFunc)(const SkimStation *st, gpointer user_data);
void skim_station_table_set_gone_cb(SkimStationTable *t, SkimStationGoneFunc cb,
                                    gpointer user_data);

/* A different call reported on the same frequency evicts a record that has
 * been silent this long — the frequency changed hands. A fresher record
 * survives (co-channel pileup is real). */
#define SKIM_STATION_TAKEOVER_US (30 * G_USEC_PER_SEC)

/* Insert or update. Ghost rule: an existing record with the same call within
 * SKIM_STATION_SAMECALL_HZ absorbs the report; the frequency/SNR of the
 * STRONGER report wins. Returns the merged record (owned by the table). */
const SkimStation *skim_station_table_report(SkimStationTable *t,
                                             const SkimStation *st);

guint  skim_station_table_size(const SkimStationTable *t);

/* Find a station by call (any frequency); NULL when unknown. */
const SkimStation *skim_station_table_lookup(const SkimStationTable *t,
                                             const char *call);

typedef void (*SkimStationFunc)(const SkimStation *st, gpointer user_data);
void   skim_station_table_foreach(SkimStationTable *t, SkimStationFunc f,
                                  gpointer user_data);

/* Drop stations not heard for max_age_us as of now_us (the caller's clock —
 * monotonic live, stream time in an offline replay); returns how many were
 * removed. */
guint  skim_station_table_prune(SkimStationTable *t, gint64 now_us,
                                gint64 max_age_us);

G_END_DECLS

#endif /* SKIMMER_STATION_H */
