/* rbn_feed.h — RBN telnet feed: a CW-Skimmer-compatible telnet server.
 *
 * The Reverse Beacon Network does not take spots from skimmers directly:
 * the operator runs the RBN Aggregator, which connects TO the skimmer's
 * telnet server (the CW Skimmer convention, default port 7300), logs in
 * and relays the stream to the network. This module is that server. Any
 * number of clients may connect; each validated spot is broadcast as a
 * classic DX-cluster line:
 *
 *   DX de OK1BR-#:   7032.0  DL1ABC       CW    25 dB  22 WPM  CQ      1234Z
 *
 * Transport only — WHAT may be spotted is the pipeline's RBN policy
 * (always CQ-only, a stricter callsign-score gate than the panadapter,
 * its own dedup and rate budget). The server runs its own GMainContext
 * thread; skim_rbn_feed_spot() may be called from any thread.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#ifndef SKIMMER_RBN_FEED_H
#define SKIMMER_RBN_FEED_H

#include <glib.h>

G_BEGIN_DECLS

typedef struct _SkimRbnFeed SkimRbnFeed;

/* Start the telnet server. mycall names the spotter ("MYCALL-#"). port 0
 * binds an ephemeral port (gates) — skim_rbn_feed_port() tells which. */
SkimRbnFeed *skim_rbn_feed_new(const char *mycall, guint16 port, GError **error);
void         skim_rbn_feed_free(SkimRbnFeed *f);

/* A feed that listens nowhere: its spots go only to its tap and its relay
 * (a worker hands them to its hub this way). Port 0 in the answers. */
SkimRbnFeed *skim_rbn_feed_new_sink(const char *mycall);

/* What phasing did for a spot of a phased band (docs/PHASING.md): the
 * combination over the better antenna alone (G) and over antenna A alone
 * (IN1 — the band unphased), by the combiner's estimate where it held the
 * station (NAN where it did not); meter_db = G by the station's three
 * SNR_2500 meters, the longer and noisier view. It never reaches a line —
 * the tap only. */
typedef struct {
  double gain_db, gain_a_db;
  double ab_db;               /* SNR on B − SNR on A (0 = both alike)       */
  double ab_deg;              /* its phase on B against A (NAN: not known)  */
  double share_a;             /* A's part of it in the output, 0..1 (NAN)   */
  /* held: the combiner held the station — ab_db and share_a are then both
   * its estimate; else ab_db is the meters' and the weight the noise's.
   * ab_meter_db: the meters' B − A always (the longer view) */
  gboolean held;
  double ab_meter_db;
  double meter_db;
  /* meas: gain_db, gain_a_db and ab_db were measured on the decoder's marks
   * and spaces (the same samples for A, B and the output), not estimated */
  gboolean meas;
  /* how: what the station's channel was combined by when it was spotted
   * (combiner.h's SkimPhaseHow — Auto resolved: MRC, MVDR, one antenna
   * alone, a hand-set weight; 0 = not known) */
  guint8 how;
} SkimRbnPhase;

/* Every spot the feed sends, on the spotting thread, before any delay;
 * phase NULL = not a phased band's spot. */
typedef void (*SkimRbnFeedTap)(const char *call, const char *mode, double freq_hz,
                               double snr_db, double speed, const SkimRbnPhase *phase,
                               gpointer user);
void skim_rbn_feed_set_tap(SkimRbnFeed *f, SkimRbnFeedTap tap, gpointer user);

guint16 skim_rbn_feed_port(const SkimRbnFeed *f);

/* What the feed answers a logged-in client's SKIMMER/SETT — the command
 * the RBN Aggregator sends after its login to learn the node's bands
 * (CW Skimmer Server: "SETT: vlNormal 1800.0-1870.0,3500.0-3570.0,…"):
 * "SETT: vl<level> <ranges>". ranges = kHz "lo-hi" pairs, comma
 * separated, ascending; NULL or "" = no answer (the command is ignored,
 * as before). level NULL = "Normal". Any thread, any time. */
void skim_rbn_feed_set_bands(SkimRbnFeed *f, const char *level, const char *ranges);

/* Hold every spot delay_s seconds (0 = none, the default; at most 99)
 * before it goes out. The line keeps the time it was spotted. Set it
 * before the first spot. */
#define SKIM_RBN_FEED_MAX_DELAY_S 99
void skim_rbn_feed_set_delay(SkimRbnFeed *f, guint delay_s);
guint skim_rbn_feed_delay(const SkimRbnFeed *f);

/* Every spot f sends goes to relay too (with relay's own delay) — the
 * RBN's port beside the local feed. relay is borrowed: it must outlive f's
 * spotting. NULL ends it. Set it before the first spot. */
void skim_rbn_feed_set_relay(SkimRbnFeed *f, SkimRbnFeed *relay);

/* The modes whose spots are written to the clients: comma-separated mode
 * names as the spots carry them ("CW,RTTY,FT8"); NULL = every mode (the
 * default), "" = none. Only the lines: the tap and the relay see every spot
 * still (the page, the archive, the RBN's port decide for themselves). Set
 * it before the first spot. */
void skim_rbn_feed_set_modes(SkimRbnFeed *f, const char *modes);

/* Broadcast one spot to every logged-in client (after the delay). Thread-safe. */
void skim_rbn_feed_spot(SkimRbnFeed *f, const char *call, const char *mode,
                        double freq_hz, double snr_db, double speed);
/* The same, a phased band's spot: phase goes to the tap (the line is the same). */
void skim_rbn_feed_spot_phased(SkimRbnFeed *f, const char *call, const char *mode,
                               double freq_hz, double snr_db, double speed,
                               const SkimRbnPhase *phase);

/* A spot another skimmer made (a peer's feed, a hub's worker): sent like
 * skim_rbn_feed_spot() unless this feed sent the call within 300 Hz in the
 * last 600 s, whoever spotted it — then dropped (FALSE) and counted. Every
 * spot, local or not, is noted for this, and a local spot of a call another
 * skimmer's spot already sent is dropped and counted too. Thread-safe. */
gboolean skim_rbn_feed_spot_external(SkimRbnFeed *f, const char *call, const char *mode,
                                     double freq_hz, double snr_db, double speed);
guint64  skim_rbn_feed_dup_dropped(const SkimRbnFeed *f);

/* An FT8/FT4 spot (src/headless/ft8.h): mode "FT8"/"FT4", WSJT-X's SNR, no
 * speed — "FT8  -12 dB  CQ" for a CQ caller, "DE" for any other station
 * sending. Dropped like skim_rbn_feed_spot() when another skimmer sent the
 * call within 300 Hz / 600 s; the tap sees it (speed 0), the relay never:
 * the RBN Aggregator's port carries CW and RTTY (the RBN takes FT8 its own
 * way). Thread-safe. */
void skim_rbn_feed_spot_digital(SkimRbnFeed *f, const char *call, const char *mode,
                                double freq_hz, double snr_db, gboolean cq);

/* Logged-in clients right now / spot lines actually written in total /
 * spots waiting out the delay. */
guint   skim_rbn_feed_clients(const SkimRbnFeed *f);
guint64 skim_rbn_feed_lines(const SkimRbnFeed *f);
guint   skim_rbn_feed_waiting(const SkimRbnFeed *f);

G_END_DECLS

#endif /* SKIMMER_RBN_FEED_H */
