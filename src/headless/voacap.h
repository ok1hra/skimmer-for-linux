/* voacap.h — a VOACAP propagation prediction from every DXCC to this station.
 *
 * The page shows it beside what IonoSpotter hears: a layer of the azimuthal
 * map (the reliability from each DXCC on one band at one UTC hour) and, for
 * a spot's DXCC, a wheel of 24 hours × the bands. The engine is the system's
 * voacapl (the Linux port of NTIA/ITS VOACAP, Debian package `voacapl`): one
 * run a DXCC — 24 hours, ten bands (160–10 m), method 30, the DXCC's map
 * point transmitting, this station's locator receiving — about 0.06 s each,
 * once a day (a new month, a new sunspot number). The sunspot number is
 * NOAA SWPC's predicted smoothed SSN for the month, fetched once a month and
 * kept — without the internet the kept one, else the file built in (data/,
 * the release's) — or [voacap] ssn. The results are kept in <state>/voacap/ and not
 * computed again after a restart. docs/VOACAP.md.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* the bands predicted, low to high, and the frequency each is computed at */
#define SKIM_HD_VOACAP_NB 10
extern const char *const SKIM_HD_VOACAP_BAND[SKIM_HD_VOACAP_NB];
extern const double      SKIM_HD_VOACAP_MHZ[SKIM_HD_VOACAP_NB];

typedef struct {
  char        locator[8];   /* the station's (4 or 6 characters); "" = none    */
  double      power_w;      /* the stations heard: their power, W              */
  double      gain_dbi;     /* their antenna's gain plus ours, dBi             */
  double      noise_dbw;    /* our site's man-made noise at 3 MHz, −dBW         */
  double      min_angle;    /* the lowest take-off angle, degrees              */
  double      req_snr;      /* the SNR a CW signal needs, dB in 1 Hz           */
  double      ssn;          /* < 0: NOAA's predicted smoothed SSN of the month */
  const char *state_dir;    /* its own directory goes in here (voacap/)        */
  const char *voacapl;      /* NULL = voacapl from PATH                        */
  const char *itshfbc;      /* NULL = /usr/share/voacapl/itshfbc               */
  const char *ssn_url;      /* NULL = NOAA SWPC's predicted-solar-cycle.json   */
  guint       delay_s;      /* the first run after this many seconds           */
} SkimHdVoacapConfig;

/* One path: REL 0–100 % (255 = not computed), SNR dB (−128 … 127), MUF in
 * 0.1 MHz, for each band and UTC hour (0–23). */
typedef struct {
  guint8  rel[SKIM_HD_VOACAP_NB][24];
  gint8   snr[SKIM_HD_VOACAP_NB][24];
  guint16 muf10[24];
} SkimHdVoacapPath;

/* What is computed (Dan, 2026-12-04): the short and the long path (round
 * the other side of the Earth, VOACAP's CIRCUIT "L"), each for a small, a
 * medium and a big station — medium = power_w and gain_dbi, small 10 dB
 * under, big 10 dB over. A variant = SKIM_HD_VOACAP_V(long, size). */
enum { SKIM_HD_VOACAP_SMALL = 0, SKIM_HD_VOACAP_MEDIUM = 1, SKIM_HD_VOACAP_BIG = 2, SKIM_HD_VOACAP_NS = 3 };
#define SKIM_HD_VOACAP_NV        (2 * SKIM_HD_VOACAP_NS)
#define SKIM_HD_VOACAP_V(lp, sz) ((lp) ? SKIM_HD_VOACAP_NS + (sz) : (sz))
#define SKIM_HD_VOACAP_SIZE_DB   10.0
/* "sp"/"lp" and "s"/"m"/"b" (NULL, or anything else: sp, m) → a variant */
int skim_hd_voacap_variant(const char *path, const char *size);

typedef struct _SkimHdVoacap SkimHdVoacap;

/* Starts its thread (the first run after delay_s); never NULL. */
SkimHdVoacap *skim_hd_voacap_new(const SkimHdVoacapConfig *c);
void          skim_hd_voacap_free(SkimHdVoacap *v);
/* status.json's "voacap": {on, why, busy, done, n (runs: DXCCs × variants),
 * ssn, ssn_from (noaa, builtin, config), month, made, size_db, bands} — on = a
 * prediction is there to show */
char         *skim_hd_voacap_status_json(SkimHdVoacap *v);
/* GET /api/voacap: with band and hour (0–23) the map's layer (every DXCC's
 * REL and SNR); with p a DXCC's prefix its wheel (REL and SNR a band and
 * hour, the MUF an hour); else the status. variant: SKIM_HD_VOACAP_V. */
char         *skim_hd_voacap_json(SkimHdVoacap *v, const char *band, int hour, const char *prefix, int variant);

/* ---- the parts, for the gate ------------------------------------------------- */

/* A Maidenhead locator (4 or 6 characters) → its centre. */
gboolean skim_hd_voacap_locator(const char *loc, double *lat, double *lon);
/* The voacapl input of one path (the transmitter at tx, us at rx), the
 * variant's path and station size. */
char    *skim_hd_voacap_card(const char *tx_label, double tx_lat, double tx_lon,
                             double rx_lat, double rx_lon, const SkimHdVoacapConfig *c,
                             int year, int month, double ssn, int variant);
/* voacapl's output (method 30) → the path; FALSE when it holds no hour. */
gboolean skim_hd_voacap_parse(const char *out, SkimHdVoacapPath *p);
/* NOAA's predicted-solar-cycle.json → the month's predicted SSN; < 0 none. */
double   skim_hd_voacap_ssn_from_json(const char *json, int year, int month);
/* The month's SSN as the thread takes it: dir/ssn.json while it has the
 * month and is under 20 days old, else fetched from url (NULL = NOAA's) and
 * kept; out of reach: the kept one, else the one built in. *from = "noaa"
 * or "builtin"; < 0 none, *why says why (g_free). */
double   skim_hd_voacap_ssn(const char *dir, const char *url, int year, int month, char *from, gsize fromsz,
                            char **why);

G_END_DECLS
