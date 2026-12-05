/* win_snr — what a digital window's stations give on one antenna against
 * the other, without a decoder (docs/PHASING.md, "The digital modes").
 *
 * A cycle of the window's audio (digi_rx.c: 12 kHz, the dial at 0 Hz) is
 * cut into bins of ~23 Hz over the seconds the stations send; a bin's mean
 * power over its own floor — the 20th-percentile bin within ±375 Hz, the
 * floor BETWEEN the stations while they send, as WSJT-X's decoder takes
 * its baseline — is that bin's SNR. Antenna B against A: the median, over
 * the bins a station holds on either, of SNR_B / SNR_A in dB.
 *
 * Measured on eight recorded FT8 and FT4 windows of 3 min against the
 * decoder's own SNR of the messages both antennas decoded (the medians of
 * the cycles; rp-f08908, 2026-11-26): 30 m FT8 +6.8 (the decoder +6.5),
 * 40 m FT8 −3.2 (−2.0), 40 m FT4 −2.5 (−2.0), 80 m FT8 +0.9 (+1.0), 80 m
 * FT4 +2.1 (+3.2), 160 m FT8 +1.8 (+1.0) dB — the same sign everywhere,
 * within 1.2 dB. Two floors that do not work:
 *   - the slot's silent gap (the last second of an FT8 cycle) reads the
 *     thermal noise: right on a sparse window (30 m +5.6), wrong on a full
 *     one, where what limits a station is the others (40 m +1.8, single
 *     slots from −14 to +19 as an interferer came and went);
 *   - one floor for the whole window (its 20th-percentile bin): the empty
 *     top of a window (few stations send above 3 kHz) is the thermal noise
 *     again — 40 m FT8 read −0.2.
 * One cycle is noisy (30 m: 2 to 14 dB a cycle, 5 to 11 stations) — whoever
 * decides by it averages several (pipeline.h, skim_pipeline_phase_ref_hint).
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define SKIM_WIN_SNR_N        512       /* samples a frame: 23.4 Hz at 12 kHz    */
#define SKIM_WIN_SNR_MAX_BINS 256
#define SKIM_WIN_SNR_FLOOR_Q  0.20      /* the floor: this quantile of the bins … */
#define SKIM_WIN_SNR_FLOOR_W  16        /* … within this many bins either side   */
#define SKIM_WIN_SNR_HELD     2.0       /* a station holds a bin: S/N on either  */
#define SKIM_WIN_SNR_MIN_BINS 3         /* fewer held: no measure                */

/* One antenna's cycle: each bin's mean power from from_s to to_s (of the
 * cycle), lo_hz … hi_hz of the audio; the floor. */
typedef struct {
  guint  nb;
  double on[SKIM_WIN_SNR_MAX_BINS];
  double floor[SKIM_WIN_SNR_MAX_BINS];  /* each bin's own                        */
} SkimWinSpec;

/* FALSE: too short a stretch, or silence (no floor). */
gboolean skim_win_spec(const gint16 *pcm, guint n, guint rate, double lo_hz, double hi_hz,
                       double from_s, double to_s, SkimWinSpec *out);

/* B against A, dB, and the bins a station held (may be NULL). FALSE (NAN,
 * the count still out): fewer than SKIM_WIN_SNR_MIN_BINS, or the two
 * spectra do not match. */
gboolean skim_win_snr_ba(const SkimWinSpec *a, const SkimWinSpec *b, double *ba_db, guint *bins);

/* The seconds of a cycle of period_ms in which its stations send (FT8:
 * 1.0 … 12.4 s of 15; FT4: 1.0 … 4.9 s of 7.5). */
void skim_win_snr_span(guint period_ms, double *from_s, double *to_s);

G_END_DECLS
