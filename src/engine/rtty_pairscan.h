/* rtty_pairscan.h — an RTTY pair finder for one channel: the classic RTTY
 * backend's (decode_rtty.c pair_scan) with its numbers as parameters, for
 * the DeepRTTY engine.
 *
 * A Hann periodogram (fft points, a hop), EMA-averaged (τ 0.8 s); the best
 * mark/space pair 170 Hz apart with its centre within ±centre_lim_hz of the
 * channel's centre, scored by the WEAKER tone over the median bin (a lone
 * carrier never wins); acquired when that ratio reaches acq_ratio, then
 * centre-tracked (the scan narrowed to ±3 bins around it, the centre moved
 * 0.3 of the way to the tones' floor-subtracted centroids each scan), and
 * released once the ratio has stayed under rel_ratio for rel_secs.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
  double rate;            /* complex S/s                                   */
  guint  fft, hop;        /* periodogram points and hop (samples)          */
  double acq_ratio;       /* weaker tone / median bin to acquire           */
  double rel_ratio;       /* … under which the release clock runs          */
  double rel_secs;        /* … for this long, then released                */
  double centre_lim_hz;   /* a pair's centre within ± this of the channel's */
  double acq_lim_hz;      /* … a new pair's within ± this (0 = centre_lim_hz):
                           * half the bank's spacing, so a pair between two
                           * channels is the nearer one's only               */
} SkimRttyPairScanCfg;

typedef struct _SkimRttyPairScan SkimRttyPairScan;

SkimRttyPairScan *skim_rtty_pairscan_new(const SkimRttyPairScanCfg *cfg);
void              skim_rtty_pairscan_free(SkimRttyPairScan *ps);

enum { SKIM_RTTY_PS_ACQUIRED = 1, SKIM_RTTY_PS_RELEASED = 2 };

/* n interleaved I,Q samples. Returns the events of this call (a mask); at
 * an event, *at (if given) = its sample within the call (the last one's). */
guint skim_rtty_pairscan_push(SkimRttyPairScan *ps, const float *iq, guint n, guint *at);

gboolean skim_rtty_pairscan_acquired(const SkimRttyPairScan *ps);
/* the tracked centre, Hz from the channel's centre */
double   skim_rtty_pairscan_centre(const SkimRttyPairScan *ps);
/* the last scan's weaker tone over the median bin (power ratio) */
double   skim_rtty_pairscan_q(const SkimRttyPairScan *ps);
/* the stronger tone's averaged power (the periodogram's units) */
double   skim_rtty_pairscan_level(const SkimRttyPairScan *ps);

G_END_DECLS
