/* stats.h — ionospotter's history: a record a minute for seven days,
 * a record per 15 minutes for 90 days, an hourly one for two years.
 *
 * Per band and mode (CW, RTTY): spots sent, stations that appeared, active
 * decoders, calls the fold held back, spots the learned gate scored below
 * its threshold, the median SNR of the spots, the share of the minute the
 * thermal guard had the band paused. FT8 (FT8 and FT4 together, ft8.h):
 * spots sent, the senders that appeared (none from that band in the 10 min
 * before), as "active" the senders heard in the minute, the median SNR of
 * its decodes, the thermal share — no fold or gate (NaN). CW also the
 * share of the minute the CW v4 guard had it paused (the CPU behind). JS8 (all its
 * submodes, js8.h) the same as FT8: spots (the page's, confirmed or not),
 * senders that appeared, senders heard, median SNR, thermal share.
 * Globally: CPU (this process, the CW and RTTY pipelines' share, and the
 * helper programs it runs: ionospotter-ft8d, ionospotter-js8d, ionospotter-wsprd), the
 * CPU temperature (peak), lost
 * IQ, feed clients, whether the radio streamed and which one.
 *
 * The three rings live in a fixed-size file (~43 MB, held in memory too)
 * under ~/.local/state/ionospotter/stats.bin; every few minutes and at
 * exit the slots changed since are written into it in place (a few kB), so
 * a restart — every settings change is one — keeps the graphs.
 * Bands are matched by name: a band added later starts empty, a band
 * dropped from the config loses its history at the next save. Older files
 * are read and carried over: version 1 (no CPU split), 3 (no CPU
 * temperature), 4 (no thermal pauses), 5 (no FT8, no helpers' CPU), 6
 * (no JS8), 7 (8 bands, no Red Pitaya series), 8 (no overflows, peaks,
 * clips), 9 (no losses), 10 (no CW v4 guard's pauses) and 11 (no totals
 * behind the losses) with those empty.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define SKIM_STATS_MINUTES (7 * 24 * 60)
#define SKIM_STATS_BANDS   16             /* both IPs of a Red Pitaya (v8; 8 before) */
#define SKIM_STATS_MODES   4              /* 0 = CW, 1 = RTTY, 2 = FT8 (+FT4), 3 = JS8 */
#define SKIM_STATS_FT8     2
#define SKIM_STATS_JS8     3

typedef enum {
  SKIM_SM_SPOTS,           /* sent to the feed in the minute                 */
  SKIM_SM_STATIONS,        /* stations that appeared in the minute           */
  SKIM_SM_ACTIVE,          /* active decoders at the end of the minute       */
  SKIM_SM_FOLDED,          /* calls the twin fold held back                  */
  SKIM_SM_GATE_BELOW,      /* spots the learned gate scored below threshold  */
  SKIM_SM_SNR,             /* median SNR of the minute's spots (NaN: none)   */
  SKIM_SM_THERMAL,         /* share of the minute the thermal guard had the
                            * band paused, 0–1 (NaN: the guard is off)       */
  SKIM_SM_LOAD,            /* share of the minute the CW v4 guard had the
                            * band's CW paused (the CPU behind), 0–1 (NaN:
                            * the guard is off; v11 — Dan, 2026-12-02)       */
  SKIM_SM_N,
} SkimStatsBandMetric;

typedef enum {
  SKIM_SG_CPU,             /* % of one core (the minute's mean since v2)     */
  SKIM_SG_LOST,            /* % of the minute's IQ frames lost on the wire   */
  SKIM_SG_CLIENTS,         /* telnet feed clients                            */
  SKIM_SG_STREAMING,       /* 1 = the radio streamed                         */
  SKIM_SG_RADIO,           /* which [radio] host, 1-based (0 = none)         */
  SKIM_SG_CPU_CW,          /* % of one core: the CW pipelines' threads       */
  SKIM_SG_CPU_RTTY,        /* % of one core: the RTTY pipelines' threads     */
  SKIM_SG_CPU_TEMP,        /* °C: the hottest CPU sensor, the minute's peak  */
  SKIM_SG_CPU_HELPERS,     /* % of one core: the helper programs run (the FT8,
                            * JS8 and WSPR decoders), outside SKIM_SG_CPU    */
  SKIM_SG_RP_TEMP,         /* °C: the Red Pitaya's FPGA, the minute's peak
                            * (the agent's status; NaN without it)           */
  SKIM_SG_RP_LOAD,         /* the board's 1-minute load average              */
  SKIM_SG_RP_MBPS_A,       /* Mb/s the board sent from IP A (eth0) …         */
  SKIM_SG_RP_MBPS_B,       /* … and from IP B (mvl0): every client's         */
  SKIM_SG_RP_OVF,          /* the board's FIFO overflows (and the skimmer
                            * bitstream's ring overruns) in the minute       */
  SKIM_SG_RP_PEAK1,        /* dBFS: the ADC's loudest peak, IN1 …            */
  SKIM_SG_RP_PEAK2,        /* … IN2 (the skimmer's bitstream only)           */
  SKIM_SG_RP_CLIP1,        /* 5.3-ms windows IN1 clipped in, the minute …    */
  SKIM_SG_RP_CLIP2,        /* … IN2 (the skimmer's bitstream only)           */
  /* what the decoders let go because the machine was behind (v10; Dan,
   * 2026-11-28: "jak poznám, že některý dekodér zahazuje") — NaN where
   * nothing of the kind runs */
  SKIM_SG_DIGI_DROP,       /* % of the minute's IQ the FT8/JS8/WSPR front ends'
                            * queues dropped (more than 2 s behind)          */
  SKIM_SG_PIPE_DROP,       /* IQ blocks the CW/RTTY pipelines dropped         */
  SKIM_SG_FT8_SKIP,        /* FT8/FT4 cycles skipped (the decoders behind)    */
  SKIM_SG_JS8_SKIP,        /* JS8 periods skipped (the same)                  */
  SKIM_SG_V4_LATE,         /* % of CW v4's windows skipped (its workers late) */
  SKIM_SG_RP_BOOT,         /* the Red Pitaya restarted (v11): its uptime fell, or
                            * both IPs silent ≥ 90 s while its status is unreadable */
  /* v12: what the counted losses are a part of (the Losses table's "/ of
   * how many" — Dan, 2026-12-05: a bare count does not say half or a
   * thousandth) */
  SKIM_SG_PIPE_BLOCKS,     /* IQ blocks handed to the CW/RTTY pipelines       */
  SKIM_SG_FT8_CYCLES,      /* FT8/FT4 cycles handed to the decoders           */
  SKIM_SG_JS8_PERIODS,     /* JS8 periods handed to the decoders              */
  SKIM_SG_RP_PKTS,         /* packets the Red Pitaya's instances sent         */
  SKIM_SG_N,
} SkimStatsGlobalMetric;

typedef struct {
  float band[SKIM_STATS_BANDS][SKIM_STATS_MODES][SKIM_SM_N];
  float glob[SKIM_SG_N];
} SkimStatsMinute;

typedef struct _SkimStats SkimStats;

/* Open (or start) the history at path for these bands (config order). A
 * file that is missing, foreign or of another size starts a fresh ring. */
SkimStats *skim_stats_open(const char *path, const char *const *bands, guint nb);
void       skim_stats_free(SkimStats *s);      /* saves first                 */

/* The record of the minute starting at unix_minute × 60 s (overwrites the
 * slot a week back). Bands in config order, as opened. */
void skim_stats_put(SkimStats *s, gint64 unix_minute, const SkimStatsMinute *m);

/* Write what changed to the file: the new slots in place, or the whole
 * ring (atomically) when the file is missing, old or of other bands. */
gboolean skim_stats_save(SkimStats *s, GError **error);

/* The hours (1..17520, two years) ending at now_minute (a later minute
 * than the present for a window in the past: pass that window's end), in buckets of
 * step minutes (0 = automatic: at most ~720 buckets), from the finest ring
 * that covers them, as a JSON body (see stats.c). */
char *skim_stats_json(SkimStats *s, gint64 now_minute, guint hours, guint step);

/* The largest sum over the bands of one metric of one mode, minute by
 * minute, over the `minutes` (≤ 7 days) ending at now_minute; NaN when no
 * minute holds it. CW v4's compute check: the most CW decoders that were
 * ever active at once this week. */
float skim_stats_peak_sum(const SkimStats *s, gint64 now_minute, guint minutes, guint mode,
                          SkimStatsBandMetric metric);

G_END_DECLS
