/* waterfall.h — the web page's waterfall: a band's spectrum, live, to the
 * viewers that watch it (WebSocket /ws/waterfall).
 *
 * Nothing is computed for a band nobody watches: the source thread's push
 * checks one counter and returns. A watched band is windowed (4-term
 * Blackman-Harris) and transformed in FFTs of SKIM_WF_FFT bins (twice that
 * at 192 kHz: ~11.7 Hz a bin), half overlapping; the power of the last
 * frames is kept in a short ring. Each viewer asks for its own window of
 * the band (lo–hi Hz), its width in pixels and its rows a second; each row
 * averages the frames since the viewer's last one and goes out as one byte
 * a pixel (the strongest bin under it, 0.5 dB a step from -160 dBFS).
 *
 * Over the link (the remote viewer in mind):
 *   viewer → skimmer, text: "band=I&lo=HZ&hi=HZ&w=PX&rate=ROWS_PER_S" (any
 *     time; the next row follows it), "a=SEQ" (row SEQ arrived);
 *   skimmer → viewer, text once: {"type":"hello","rate":Hz,"fft":N,
 *     "bands":[{"name":…,"centre_hz":…},…]};
 *   binary, a row: u8 version (1), u8 band, u16 w, u32 seq, f64 unix time,
 *     f64 lo Hz, f64 hi Hz, then w bytes — little-endian.
 * Audio (a signal heard in the browser): "audio=1&af=HZ&bw=HZ" tunes
 *   the viewer's own demodulator to af with a passband of bw (CW 50–500 Hz)
 *   — the band shifted, WDSP's resampler to 8 kHz, a second one at 8 kHz as
 *   the narrow filter, a 600 Hz BFO, an AGC — and "audio=0" stops it;
 *   "&mode=usb|lsb" hears af as an SSB dial (passband 300 … 300 + bw Hz,
 *   bw 1–3 kHz), "&pitch=HZ" (300–1200) moves CW's tone, "&mode=iq" sends
 *   the passband (bw 0.5–7 kHz) around af as stereo I/Q: version 5, n
 *   samples of int16 I, int16 Q (32 kB/s); the
 *   audio goes out every SKIM_WF_AUDIO_TICK_MS as binary: u8 version (4),
 *   u8 band, u16 n, u32 seq, u32 ts (the 8 kHz sample index of the first
 *   byte, one count for the viewer across retunings; more than 2 s waiting
 *   drops the oldest and ts jumps over them), n bytes of G.711 µ-law at 8 kHz (8 kB/s), then f32
 *   the passband's level in dBFS (the loudest 10 ms of the packet, before
 *   the AGC: the page's S-meter). The page plays it through WebRTC's NetEq
 *   (web/neteq/). It runs only while on; SKIM_WF_MAX_LISTENERS at once.
 * History: the band keeps a full-resolution row every 0.2 s for 4 minutes
 *   while watched; "hist=ROWS" (with a new window) asks for the picture so
 *   far at the new window and width — binary: u8 version (3), u8 band, u16
 *   w, u32 count, f64 lo, f64 hi, count × (f64 unix time, w bytes), newest
 *   first — so a zoom or a move is drawn sharp, never stretched.
 * A row goes out only while fewer than about two seconds' worth are
 * unacknowledged: a slow link gets fewer, longer-averaged rows instead of
 * a growing queue. At most SKIM_WF_MAX_VIEWERS viewers at once.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>
#include <libsoup/soup.h>

G_BEGIN_DECLS

#define SKIM_WF_FFT          8192     /* bins at 48 and 96 kHz (192: twice)  */
#define SKIM_WF_MAX_VIEWERS  8
#define SKIM_WF_MAX_W        2048     /* pixels a row                         */
#define SKIM_WF_DB_FLOOR     (-160.0) /* byte 0                               */
#define SKIM_WF_AUDIO_RATE   8000     /* the audio's sample rate               */
#define SKIM_WF_AUDIO_BFO    600.0    /* Hz: the tone a carrier is heard at (CW,
                                       * unless the page asks another pitch)  */
#define SKIM_WF_SSB_LOW      300.0    /* Hz: an SSB passband's low edge        */
enum { SKIM_WF_MODE_CW, SKIM_WF_MODE_USB, SKIM_WF_MODE_LSB, SKIM_WF_MODE_IQ };
#define SKIM_WF_AUDIO_TICK_MS 20      /* an audio packet each (NetEq's frame)  */
#define SKIM_WF_MAX_LISTENERS 4

typedef struct _SkimHdWaterfall SkimHdWaterfall;

/* names/centres: the bands in receiver order; rate: the IQ rate. */
SkimHdWaterfall *skim_hd_waterfall_new(guint nb, const char *const *names,
                                       const double *centres, const double *rates);
void             skim_hd_waterfall_free(SkimHdWaterfall *w);

/* Source thread: one IQ block (interleaved float I/Q, n frames) of band b.
 * Returns at once while nobody watches the band. */
void skim_hd_waterfall_push(SkimHdWaterfall *w, guint b, const float *iq, guint n,
                            double rate, double centre);
/* … of a phased band: its own IQ (the combination; NULL = nobody asked for
 * it, skim_hd_waterfall_wants), antenna A's and antenna B's — a viewer
 * sees and hears the one it asked for (src=s|a|b on its socket; the
 * monitor switch: only its own picture and sound, never what is decoded). */
enum { SKIM_WF_SRC_SUM, SKIM_WF_SRC_A, SKIM_WF_SRC_B, SKIM_WF_SRC_N };
void skim_hd_waterfall_push3(SkimHdWaterfall *w, guint b, const float *iq, const float *a,
                             const float *ib, guint n, double rate, double centre);

/* Main thread: a new viewer (the waterfall takes its own reference);
 * visitor: its sign-in token (visitors.h), NULL for a free client. */
void  skim_hd_waterfall_add(SkimHdWaterfall *w, SoupWebsocketConnection *c, const char *peer,
                            const char *visitor);

/* What a signed-in visitor's viewer watches, at each of its requests (band
 * NULL: it left) — conn tells its viewers apart. Main thread. */
typedef void (*SkimWfViewCb)(const char *visitor, gconstpointer conn, const char *band, double lo,
                             double hi, gboolean audio, double af, gpointer user);
void  skim_hd_waterfall_set_view_cb(SkimHdWaterfall *w, SkimWfViewCb cb, gpointer user);
guint skim_hd_waterfall_viewers(SkimHdWaterfall *w);
guint skim_hd_waterfall_listeners(SkimHdWaterfall *w);
/* Does anybody watch band b now (its IQ is wanted)? NULL: no. */
gboolean skim_hd_waterfall_watched(SkimHdWaterfall *w, guint b);
/* … and what of it: a bit a source (1 << SKIM_WF_SRC_*). */
guint    skim_hd_waterfall_wants(SkimHdWaterfall *w, guint b);

/* ---- the DSP, for the gate ---------------------------------------------------- */

guint skim_hd_wf_fft_size(double rate);

typedef struct _SkimWfAnalyser SkimWfAnalyser;
typedef void (*SkimWfFrameCb)(const float *power, guint n, gpointer user);
SkimWfAnalyser *skim_wf_analyser_new(guint n);
void            skim_wf_analyser_free(SkimWfAnalyser *a);
/* Frames in; each completed FFT (hop n/2) gives its power, FFT order,
 * normalised so a full-scale complex tone on a bin is 1 (0 dBFS). */
void skim_wf_analyser_feed(SkimWfAnalyser *a, const float *iq, guint n, SkimWfFrameCb cb,
                           gpointer user);

/* Power (FFT order, n bins of a band at centre, rate) to w bytes covering
 * lo–hi Hz: the strongest bin under each pixel; 0 outside the band. */
void skim_hd_wf_render(const float *power, guint n, double rate, double centre, double lo,
                       double hi, guint w, guint8 *out);

/* A history row (n bytes, display order) to w bytes covering lo–hi: the
 * strongest under each pixel. */
void skim_hd_wf_render_bytes(const guint8 *disp, guint n, double rate, double centre,
                             double lo, double hi, guint w, guint8 *out);

/* One listener's CW demodulator (see Audio above): IQ of a band, the
 * tuned frequency's offset from its centre, the passband → µ-law at 8 kHz. */
typedef struct _SkimWfAudio SkimWfAudio;
SkimWfAudio *skim_wf_audio_new(double rate, double offset, double bw);
/* … in a mode (SKIM_WF_MODE_*; pitch: CW's tone; offset: the tuned
 * frequency − the band's centre, an SSB dial or the I/Q's middle). */
SkimWfAudio *skim_wf_audio_new_mode(double rate, double offset, double bw, int mode, double pitch);
void         skim_wf_audio_free(SkimWfAudio *a);
void         skim_wf_audio_feed(SkimWfAudio *a, const float *iq, guint n);
/* what waits (the caller unrefs); ts (may be NULL) = its first sample's index */
GByteArray  *skim_wf_audio_take(SkimWfAudio *a, guint32 *ts);
/* the passband's level, dBFS: its loudest 10 ms since the last call */
double       skim_wf_audio_level(SkimWfAudio *a);

G_END_DECLS
