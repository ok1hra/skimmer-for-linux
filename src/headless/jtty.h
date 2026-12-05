/* jtty.h — JTTY beside the skimmer (a band's `jtty` in [bands]).
 *
 * JTTY is WSJT-X 3.3's asynchronous keyboard mode (4-GFSK, 31.25 Bd, 1.888 s
 * frames; no UTC cycles). Every JTTY dial (WSJT-X's frequency list) a
 * received band holds is decoded all the time: its 12 kHz USB audio
 * (digi_rx.c, as a stream) goes to ionospotter-jttyd's stdin as it comes — WSJT-X's
 * own receiver (vendor/wsjtx-jtty), one process a dial, kept running — and
 * the messages it prints grow in place (growing → complete, or expired when
 * no frame follows for ~8 s). A message that names its sender — "CQ … CALL",
 * "… DE CALL", "CALL CQ" — is a spot, once a call and band in 10 min, at the
 * dial + its audio frequency. JTTY checks each frame (FEC, CRC-12, the source
 * grammar) before it shows a letter, so the call is taken as decoded; it must
 * still look like a callsign.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define SKIM_JTTY_MAX_SLOTS 16
#define SKIM_JTTY_KEEP_S    900         /* messages kept for the page (15 min)   */
#define SKIM_JTTY_FOLD_S    600         /* a call+band spotted once in 10 min    */
#define SKIM_JTTY_LO_HZ     200         /* the window above each dial            */
#define SKIM_JTTY_HI_HZ     2800
#define SKIM_JTTY_F0        1500        /* the decoder's own channel: F0 ± FTOL  */
#define SKIM_JTTY_FTOL      300         /* (the calling window, 1200–1800 Hz)    */

typedef struct {
  const char *band;
  double      dial_hz;
} SkimJttyDial;

/* WSJT-X's JTTY dials (models/FrequencyList.cpp, v3.3.0-beta5), NULL-terminated. */
extern const SkimJttyDial SKIM_JTTY_DIALS[];

/* The dial's window lies inside 45 % of the rate around the receiver's centre. */
gboolean skim_jtty_covers(double centre, double rate, double dial_hz);

/* One line of ionospotter-jttyd ("U id state freq snr start latest text"). */
typedef struct {
  gint64 id;
  int    state;                        /* 0 growing, 1 complete, 2 expired, 3 ended */
  double freq;                         /* audio Hz, the latest frame's lowest tone  */
  int    snr;                          /* dB, the first frame's                     */
  double start, latest;                /* s from the stream's first sample          */
  char   text[96];
} SkimJttyUpdate;
gboolean skim_jtty_parse_line(const char *line, SkimJttyUpdate *out);

/* The sender a message's text names (a valid callsign) into call; *cq when
 * it calls CQ. FALSE: none (yet). */
gboolean skim_jtty_sender(const char *text, char *call, gsize size, gboolean *cq);

/* A spot (a reader thread): its call, RF Hz, dB, CQ or DE, band, the time,
 * the message so far (it may still grow). */
typedef void (*SkimHdJttySpotCb)(const char *call, double freq_hz, int snr_db, gboolean cq,
                                 const char *band, gint64 t, const char *msg, gpointer user);

typedef struct {
  const gboolean *band_on;             /* the matrix: per receiver (NULL = none) */
  const char     *decoder;             /* NULL = skim_jtty_find_decoder()       */
  SkimHdJttySpotCb spot;
  gpointer        user;
} SkimHdJttyConfig;

typedef struct _SkimHdJtty SkimHdJtty;

/* names[]/centres[]/rates[] of the nb receivers. */
SkimHdJtty *skim_hd_jtty_new(const SkimHdJttyConfig *cfg, guint nb, const char *const *names,
                             const double *centres, const double *rates);
void        skim_hd_jtty_free(SkimHdJtty *j);
/* Receiver b's IQ (interleaved float), the last frame arrived at t_end_us. */
void        skim_hd_jtty_push_at(SkimHdJtty *j, guint b, const float *iq, guint n, gint64 t_end_us);
gboolean    skim_hd_jtty_band_used(SkimHdJtty *j, guint b);
/* {"on":true,"decoder":bool,"dials":[{band,dial_hz,rx,lo_hz,hi_hz}],"messages":N,
 *  "spots":N,"restarts":N,"recent":[{call,band}…]} */
char       *skim_hd_jtty_status_json(SkimHdJtty *j);
/* The messages of one dial (0 = all) updated after since_ms, for the palette:
 * {"now":ms,"messages":[{id,dial,band,audioHz,snr,startT,latestT,updated,text,
 *  complete,status,call}…]} — startT/latestT in unix ms. */
char       *skim_hd_jtty_messages_json(SkimHdJtty *j, double dial_hz, gint64 since_ms);
char       *skim_jtty_find_decoder(void);

G_END_DECLS
