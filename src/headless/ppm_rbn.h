/* ppm_rbn.h — the board's clock measured against the RBN (Settings → Red
 * Pitaya → Clock ppm → Measure; Dan, 2026-11-27: "jak se kalibruje ppm, má
 * na to být tlačítko").
 *
 * For a few minutes it reads the RBN's telnet feed (telnet.reversebeacon.net
 * port 7000, logged in under the station's call) and keeps the other
 * skimmers' spots; the skimmer hands it its own spots as they go out. A pair
 * = the same call within 2 minutes and 1 kHz; its offset in ppm is (ours −
 * theirs) / theirs × 10⁶. The RBN rounds to 100 Hz, so one pair says little:
 * the trimmed mean of many does (the rounding averages out over stations).
 * ppm to use = the ppm in force now − that mean (spots low = a negative
 * offset = a higher ppm, as config.c's note says: 53 Hz low at 14 045 kHz =
 * +3.77).
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct _SkimPpmRbn SkimPpmRbn;

SkimPpmRbn *skim_ppm_rbn_new(void);
void        skim_ppm_rbn_free(SkimPpmRbn *m);

/* Starts a measurement (one at a time): host:port (NULL = the RBN's), the
 * call to log in with and the own skimmer's name on the RBN (its spots are
 * not a reference: "CALL" matches "CALL-#"), minutes (2–30), the ppm in
 * force now. FALSE + error while one runs or without a call. */
gboolean skim_ppm_rbn_start(SkimPpmRbn *m, const char *host, guint16 port, const char *call,
                            guint minutes, double ppm_now, GError **error);
void     skim_ppm_rbn_stop(SkimPpmRbn *m);

/* One of this skimmer's spots (any thread): its call, its RF in Hz. */
void     skim_ppm_rbn_own_spot(SkimPpmRbn *m, const char *call, double freq_hz);

/* {"running","started","ends","rbn_spots","own_spots","pairs","offset_ppm",
 *  "error_ppm","ppm_now","suggested_ppm","error"} — offsets null without 20 pairs. */
char    *skim_ppm_rbn_json(SkimPpmRbn *m);

/* The arithmetic alone (the gate): pairs' offsets in ppm → the trimmed mean
 * and its standard error; FALSE with fewer than 20 left after the trim. */
gboolean skim_ppm_rbn_estimate(const double *ppm, guint n, double *mean, double *err);

G_END_DECLS
