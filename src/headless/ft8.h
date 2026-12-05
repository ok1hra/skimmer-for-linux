/* ft8.h — FT8 and FT4 beside the skimmer: the FT8/FT4 dial frequencies that
 * fall inside the bands received are decoded every cycle (15 s / 7.5 s) by
 * WSJT-X's own decoders (ionospotter-ft8d, vendor/wsjtx-ft); each station that
 * transmits goes to the telnet feed like a CW spot (at its own frequency,
 * once in 10 min per band and mode), and every decode of the last 15 min
 * is kept for the web page's FT8 palette.
 *
 * How (the source thread, then a small pool of decoder threads):
 *   - a dial (USB; the signals at dial + lo … hi Hz, 200–3500 by default)
 *     is taken when that window lies within 45 % of the rate around a
 *     receiver's centre — the first receiver that has it, once;
 *   - its IQ is shifted so the window's middle sits at 0, WDSP's resampler
 *     takes it to 12 kHz (a short filter: only what folds around ±12 kHz
 *     must go), a second, sharp one (12 k → 12 k) keeps the window and
 *     nothing below the dial; moved back up and its real part taken, that
 *     is the USB audio WSJT-X decodes, the dial at 0 Hz;
 *   - each UTC cycle (FT8 :00 :15 :30 :45, FT4 every 7.5 s) is captured
 *     whole (the wall clock, the blocks' arrival smoothed as for WSPR; the
 *     start may be up to 0.5 s late — zeros pad it) and handed to the pool,
 *     which writes it as a 12 kHz 16-bit WAV and runs ionospotter-ft8d on it
 *     (nice 10); a cycle still waiting when its next one is complete is
 *     skipped (counted), so a busy machine falls behind by one cycle at most;
 *   - each line is a decode (kept 15 min); its sender — the CQ caller, the
 *     second call of a standard message — is a spot when it is a valid
 *     call (no hash "<…>", no AP-assisted decode), once a band and mode in
 *     10 min (SkimHdFt8SpotCb).
 *
 * A band on both antennas (docs/PHASING.md, "The digital modes"): what the
 * receiver's dials get by skim_hd_ft8_push is the combination; with
 * band_div they take antenna A's and antenna B's IQ beside it
 * (skim_hd_ft8_push_div), each through its own front end, and
 *   - WINDOW: every cycle the window's stations are measured on B against
 *     A (win_snr.h) — for whoever picks the combination's reference antenna;
 *   - MERGED: … and all three are decoded: a message is kept once, with
 *     who decoded it (SkimFt8Decode.src), and spotted once. What the
 *     combination alone, A alone and B alone gave is counted over the
 *     cycles all three decoded (SkimHdFt8Cycle, the status' "div").
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

#define SKIM_FT8_RATE        12000      /* the decoder's input, samples/s        */
#define SKIM_FT8_MAX_SLOTS   24
#define SKIM_FT8_KEEP_S      900        /* decodes kept for the palette (15 min) */
#define SKIM_FT8_FOLD_S      600        /* a sender spotted once a band+mode in this */
#define SKIM_FT8_RECENT_S    1800       /* status: the stations of the last 30 min */

typedef enum { SKIM_FT8_MODE_FT8 = 0, SKIM_FT8_MODE_FT4 = 1 } SkimFt8Mode;

/* "FT8" / "FT4" */
const char *skim_ft8_mode_name(SkimFt8Mode m);
/* the cycle, ms: 15000 / 7500 */
guint skim_ft8_period_ms(SkimFt8Mode m);

/* ---- the frequencies ------------------------------------------------------------ */

typedef struct {
  const char *band;                     /* "20m"                                */
  SkimFt8Mode mode;
  double      dial_hz;                  /* the dial frequency (USB)             */
} SkimFt8Dial;

extern const SkimFt8Dial SKIM_FT8_DIALS[];     /* ends with { NULL, 0, 0 }       */

/* TRUE when a receiver at centre (rate) takes the dial's whole window
 * dial + lo_hz … dial + hi_hz. */
gboolean skim_ft8_covers(double centre, double rate, double dial_hz, double lo_hz, double hi_hz);

/* ---- the DSP: one dial of one receiver ------------------------------------------ */

typedef struct _SkimFt8Rx SkimFt8Rx;
/* A finished cycle: its UTC start (unix ms) and n samples of 12 kHz
 * 16-bit USB audio (the dial at 0 Hz); the callee owns pcm. */
typedef void (*SkimFt8CycleCb)(gint64 start_ms, gint16 *pcm, guint n, gpointer user);

SkimFt8Rx *skim_ft8_rx_new(double rate, double centre, double dial_hz, SkimFt8Mode mode,
                           double lo_hz, double hi_hz, SkimFt8CycleCb cb, gpointer user);
void       skim_ft8_rx_free(SkimFt8Rx *rx);
/* n frames of interleaved I/Q, the last of them at real time t_end_us. */
void       skim_ft8_rx_feed(SkimFt8Rx *rx, const float *iq, guint n, gint64 t_end_us);

/* The cycle as the WAV jt9 reads (YYMMDD_HHMMSS.wav in dir: the name
 * carries the UTC). The path, or NULL + error. */
char *skim_ft8_write_wav(const char *dir, gint64 start_ms, const gint16 *pcm, guint n,
                         GError **error);

/* ---- a decode ------------------------------------------------------------------- */

/* The streams of a band on both antennas: the combination (a band's IQ as
 * every band has it), antenna A alone, antenna B alone. */
enum { SKIM_FT8_SRC_SUM = 0, SKIM_FT8_SRC_A = 1, SKIM_FT8_SRC_B = 2, SKIM_FT8_NSRC = 3 };
/* band_div: nothing beside the band's IQ; the window measured; merged decoding */
enum { SKIM_FT8_DIV_OFF = 0, SKIM_FT8_DIV_WINDOW = 1, SKIM_FT8_DIV_MERGED = 2 };

typedef struct {
  gint64 t_ms;                          /* the cycle's start, unix ms            */
  guint  slot;                          /* the dial (the caller's)               */
  guint8 src;                           /* who decoded it: bits 1 << SKIM_FT8_SRC_*
                                         * (merged decoding; else the one stream) */
  gint8  snr_by[SKIM_FT8_NSRC];         /* … each one's SNR (valid where its bit is) */
  int    snr;                           /* dB in 2500 Hz (WSJT-X); merged: the best */
  double dt;                            /* s                                     */
  int    df;                            /* Hz above the dial                     */
  gboolean ap;                          /* an a-priori (aN) decode               */
  gboolean doubt;                       /* … that WSJT-X marks '?'               */
  char   msg[40];                       /* the message, as WSJT-X prints it      */
  char   call[16];                      /* its sender; "" = none to spot         */
  char   grid[8];                       /* … its locator when the message has it */
  gboolean cq;                          /* … calling CQ / QRZ                    */
} SkimFt8Decode;

/* One line of ionospotter-ft8d's (jt9's) stdout, "HHMMSS snr dt freq ~|+ message
 * [aN]", to a decode (t_ms and slot are the caller's; call and cq from
 * skim_ft8_sender). FALSE for anything else (<DecodeFinished>, noise). */
gboolean skim_ft8_parse_line(const char *line, SkimFt8Decode *out);

/* The station that sent msg (a 77-bit FT8/FT4 message as WSJT-X unpacks
 * it): the caller of "CQ [DX|POTA|NA|…] CALL [GRID]", "QRZ CALL", "DE CALL",
 * the second call of "CALL1 CALL2 …" (also "TU; CALL1 CALL2 …"). FALSE when
 * there is none or it is no valid call: free text, telemetry, a hash
 * "<…>" (even a resolved one). *cq = a CQ/QRZ call. */
gboolean skim_ft8_sender(const char *msg, char *call, gsize call_size, gboolean *cq);

/* The sender's 4-character locator when msg carries one: "CQ … CALL GRID",
 * "CALL1 CALL2 GRID" (never RR73); "" otherwise. grid: 8 bytes. */
void skim_ft8_sender_grid(const char *msg, char grid[8]);

/* ---- the whole: every receiver's dials, the decoders, the spots ------------------ */

/* A station to spot (a decoder thread): mode "FT8"/"FT4", its RF, its
 * locator ("" unknown), the cycle's start (unix s), the message it sent
 * (as WSJT-X prints it — the DX cluster shows it). */
typedef void (*SkimHdFt8SpotCb)(const char *call, const char *mode, double freq_hz, int snr_db,
                                gboolean cq, const char *band, const char *grid, gint64 t,
                                const char *msg, gpointer user);

/* A cycle of a dial that takes both antennas. Told at the cycle's end with
 * the window's measure (merged FALSE; the band's front-end thread), and —
 * merged decoding — once more when all three streams have decoded it
 * (merged TRUE, the counts; a decoder thread). */
typedef struct {
  guint       band;                     /* the receiver                          */
  const char *rx_name;                  /* … its band name                       */
  const char *mode;                     /* "FT8" / "FT4"                         */
  double      dial_hz, lo_hz, hi_hz;    /* the dial; the window, RF              */
  gint64      start_ms;                 /* the cycle                             */
  gboolean    merged;
  guint       n[1 << SKIM_FT8_NSRC];    /* merged: messages by who decoded them —
                                         * the index is SkimFt8Decode.src        */
  double      snr_ba_db;                /* merged: the decoder's SNR on B less on
                                         * A, the median over the messages both
                                         * decoded (NAN under 3)                 */
  guint       snr_n;                    /* … how many                            */
  double      win_ba_db;                /* win_snr.h: the window on B against A
                                         * (NAN: too few stations)               */
  guint       win_bins;
} SkimHdFt8Cycle;
typedef void (*SkimHdFt8CycleCb)(const SkimHdFt8Cycle *c, gpointer user);

typedef struct {
  gboolean    ft8, ft4;                 /* which dials                           */
  guint       depth;                    /* 1–3 (WSJT-X's Fast / Normal / Deep)   */
  double      lo_hz, hi_hz;             /* the audio window above the dial       */
  guint       threads;                  /* decoder threads (≥ 1)                 */
  const char *const *bands;             /* the receivers (names) decoded; NULL = all */
  const guint8 *band_modes;             /* the matrix: per receiver bit 0 FT8, bit 1
                                         * FT4 (NULL = .ft8/.ft4 on .bands)       */
  const char *dir;                      /* state: ft8/ (the decoder's work dir)  */
  const char *decoder;                  /* NULL = skim_ft8_find_decoder()        */
  const char *keep_wav;                 /* a dir: every cycle's WAV is left there
                                         * (<dir>/<band>-<mode>/YYMMDD_HHMMSS.wav,
                                         * the bench against WSJT-X's jt9); NULL  */
  SkimHdFt8SpotCb spot;                 /* NULL = no spots                       */
  const guint8 *band_div;               /* per receiver SKIM_FT8_DIV_* (NULL: OFF) */
  SkimHdFt8CycleCb cycle;               /* a both-antenna dial's cycle; NULL     */
  gpointer    user;
} SkimHdFt8Config;

typedef struct _SkimHdFt8 SkimHdFt8;

/* The bands in receiver order (names, centres) at rate. Never NULL: with no
 * dial covered or no decoder it idles and says why (skim_hd_ft8_status_json). */
SkimHdFt8 *skim_hd_ft8_new(const SkimHdFt8Config *cfg, guint nb, const char *const *names,
                           const double *centres, const double *rates);
void       skim_hd_ft8_free(SkimHdFt8 *f);

/* Source thread: one IQ block of band b (returns at once without a dial). */
void skim_hd_ft8_push(SkimHdFt8 *f, guint b, const float *iq, guint n);
/* Does receiver b hold one of its dials (its IQ is wanted)? NULL: no. */
gboolean skim_hd_ft8_band_used(SkimHdFt8 *f, guint b);
/* Receiver b's FT8 (bit 0) / FT4 (bit 1) dials paused (a schedule): fed
 * nothing; skim_hd_ft8_band_used() is FALSE once all of them are. */
void     skim_hd_ft8_pause(SkimHdFt8 *f, guint b, guint mask);
/* … the last frame at real time t_end_us (the gate's own clock). */
void skim_hd_ft8_push_at(SkimHdFt8 *f, guint b, const float *iq, guint n, gint64 t_end_us);
/* A band on both antennas (band_div): the same block of antenna A alone
 * (src SKIM_FT8_SRC_A) and of B alone (SKIM_FT8_SRC_B), right after the
 * band's own by skim_hd_ft8_push_at with the same time. Nothing where the
 * receiver's band_div is OFF. */
void skim_hd_ft8_push_div(SkimHdFt8 *f, guint b, guint src, const float *iq, guint n,
                          gint64 t_end_us);
/* SKIM_FT8_DIV_* of receiver b's dials (OFF: none, or no dial). */
guint skim_hd_ft8_band_div(SkimHdFt8 *f, guint b);

/* Merged decoding, counted since the start over the cycles all three
 * streams decoded, receiver b's dials together: the cycles and the messages
 * by who decoded them (n[SkimFt8Decode.src]). FALSE: the receiver has no
 * dial on both antennas. Any thread. */
typedef struct {
  guint   mode;                         /* SKIM_FT8_DIV_*                        */
  guint64 cycles;
  guint64 n[1 << SKIM_FT8_NSRC];
  gint64  since_ms;                     /* the first cycle counted (0: none)     */
} SkimHdFt8Div;
gboolean skim_hd_ft8_div(SkimHdFt8 *f, guint b, SkimHdFt8Div *out);

/* What a receiver's FT8/FT4 dials did since the last call (the minute's
 * history, stats.h): spots sent, senders that appeared (none from that
 * receiver in the 10 min before), distinct senders heard, the median SNR of
 * every decode (NaN: none). FALSE (and nothing counted) when the receiver
 * has no FT8/FT4 dial. Any thread; the counts start again. */
typedef struct {
  guint spots, appeared, heard;
  float snr;
} SkimHdFt8Minute;
gboolean skim_hd_ft8_minute(SkimHdFt8 *f, guint b, SkimHdFt8Minute *out);
/* The cycles skipped since the start (a dial's next cycle came while the
 * one before still waited for a decoder: the machine behind). */
guint64 skim_hd_ft8_skipped(SkimHdFt8 *f);
/* Every cycle handed to the decoders since the start, the skipped ones too
 * (merged decoding: each antenna's own) — what the skipped are a part of. */
guint64 skim_hd_ft8_offered(SkimHdFt8 *f);

/* Wait until every cycle handed over so far is decoded (the gate). */
void skim_hd_ft8_drain(SkimHdFt8 *f);

/* The dials taken, "40m FT8 7074.0, 40m FT4 7047.5" (for the log; "" = none). */
char *skim_hd_ft8_dials_text(SkimHdFt8 *f);

/* {"on":true,"decoder":…,"ft8":…,"ft4":…,"depth":…,"lo_hz":…,"hi_hz":…,
 *  "dials":[{"band","mode","dial_hz","rx","lo_hz","hi_hz"[,"rx_band","snr_ba_db","win_ba_db"]}…],
 *  "rx":[{"band","stations","active_ft8","active_ft4","last","div":null|{"mode":"window"|"merged",
 *        "cycles","all","sum","a","b","only_sum","only_a","only_b","since"}}…],
 *  "cycles":…,"decodes":…,"last_cycle":…,
 *  "last_decodes":…,"skipped":…,"spots":…,"error":…} — any thread. */
/* A dial on both antennas has in "dials" also its receiver's band name
 * ("rx_band") and the last cycles' means of B against A in dB (null: none
 * yet): "snr_ba_db", the decoder's SNR over the
 * messages both antennas decoded (merged only), and "win_ba_db", the
 * window's own measure (win_snr.h). "div": the messages by who decoded
 * them, over the cycles all three streams decoded since the start ("since",
 * unix s) — "all" the merged list, "sum" what the combination alone gave. */
char *skim_hd_ft8_status_json(SkimHdFt8 *f);

/* The decodes since since_ms (unix ms) of the dial dial_hz (0 = every
 * dial), oldest first: {"now":ms,"decodes":[{"t","dial","mode","band","snr",
 * "dt","df","msg","call","cq","ap"[,"src":"sab"]}…]} — any thread. src (a
 * merged dial's only): who decoded it — s the combination, a, b. */
char *skim_hd_ft8_decodes_json(SkimHdFt8 *f, double dial_hz, gint64 since_ms);

/* The helper next to this program (or the build tree's), else on PATH.
 * NULL = none. */
char *skim_ft8_find_decoder(void);

/* Run the decoder on a WAV (work dir dir) and parse what it prints;
 * decodes get t_ms and slot from the caller. FALSE + error when it could
 * not run or failed. */
gboolean skim_ft8_decode_file(const char *decoder, const char *dir, const char *wav,
                              SkimFt8Mode mode, guint depth, double lo_hz, double hi_hz,
                              gint64 t_ms, guint slot, GArray *decodes, GCancellable *cancel,
                              GError **error);

G_END_DECLS
