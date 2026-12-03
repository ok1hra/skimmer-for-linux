/* callev.h — the evidence extractor: CW v4's words → calls → who owns the
 * frequency → spots.
 *
 * The text extractor (callsign.c) sees a stream of text a slot. This one sees
 * every v4 word as an event — when it was keyed, its own frequency and level
 * (measured on its keyed frames), each character's level and offset, and the
 * network's log-posterior rows under it — and decides in three steps:
 *
 *   1. tracks and voices: a band's words gather into frequency tracks
 *      (±60 Hz); inside a track each word goes to the voice of its offset and
 *      level (a caller differs from the runner by a few Hz to 40 Hz and/or
 *      5–25 dB), a glued word ("TESTF4LXP") is cut where its characters'
 *      voice changes; a voice's run of words is a turn;
 *   2. the call: each call-like token joins its voice's group, scored by
 *      free-ends CTC against its readings, MASTER.SCP within two edits and
 *      the group's other candidates — the evidence sums over repeats;
 *   3. the role: a call with CQ/TEST/QRZ in its own turn, or after TU, is
 *      the owner's; "<call> 5NN" / "R <call>" is a caller's; a pileup (a
 *      caller addressed lately) wants the owner evidence in two cycles, a
 *      call another call dominates on the track waits too, and a MASTER.SCP
 *      call read only once must be clearly read (the calibrated P).
 *
 * The prototype and its measurements: /var/tmp/extract (proto/ev.py,
 * proto/l2.py), docs/EXTRACTOR.md. A preset is a set of those knobs; the
 * three of them differ in how long a call waits for its proof.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define SKIM_CALLEV_MAXCH 32           /* characters of a word kept          */

/* One v4 word as it reaches the extractor (decode_cw_v4.c builds it). Times
 * are wall seconds; a NaN level/offset/dit = not measured. */
typedef struct {
  double  d0, d1;                      /* s before it left the decoder: its
                                        * first / last character            */
  double  t0, t1;                      /* keyed: first / last character      */
  double  te;                          /* reached the extractor              */
  guint   slot;                        /* pipeline slot (dedup only)         */
  double  hz;                          /* the slot's signal frequency        */
  double  fhz;                         /* the channel's frequency            */
  char    text[SKIM_CALLEV_MAXCH + 1]; /* as read                            */
  char    fix[SKIM_CALLEV_MAXCH + 1];  /* the call reader's call, or ""      */
  guint   n;                           /* characters with spans (≤ MAXCH)    */
  gint32  cs[2 * SKIM_CALLEV_MAXCH];   /* each character's first, last frame
                                        * (output frames from the word's
                                        * first)                             */
  double  lvl, flo, off, dit;          /* dB, dB, Hz in the channel, ms      */
  double  wsnr;                        /* the window's SNR in 500 Hz (as the
                                        * text path's spots), NAN = none     */
  double  cl[SKIM_CALLEV_MAXCH];       /* each character's level, dB         */
  double  co[SKIM_CALLEV_MAXCH];       /* … and offset, Hz in the channel    */
  gint32  r0;                          /* first row's frame (from the first) */
  guint   nrows;
  guint8 *q;                           /* rows: q = round(−4·logp), 255 = a
                                        * row gone; nrows × nc, owned        */
  guint   nc;                          /* classes a row (CW v4 42, DeepRTTY
                                        * 33; the last the blank) — the
                                        * record's "nc", else 42             */
  double  fps;                         /* output frames a second (31.25,
                                        * DeepRTTY 66.67) — "fps", else 31.25 */
} SkimCallevWord;

SkimCallevWord *skim_callev_word_new(void);
/* From its SKIM_DCW4_WTAP record (decode_cw_v4.c wtap_word: the JSON line,
 * id and ages included or not) — the one reading of a word, live and in a
 * replay; te, t0, t1, slot and hz are the caller's. NULL: no word. */
SkimCallevWord *skim_callev_word_parse(const char *rec);
void            skim_callev_word_free(SkimCallevWord *w);

typedef enum {
  SKIM_CALLEV_FAST = 0,                /* a call read once: P ≥ 0.85         */
  SKIM_CALLEV_BALANCED,                /* P ≥ 0.90, dominance 2× (default)   */
  SKIM_CALLEV_STRICT,                  /* P ≥ 0.95                           */
  SKIM_CALLEV_N_PRESETS
} SkimCallevPreset;

/* "fast" / "balanced" / "strict" (the config's names) */
const char *skim_callev_preset_name(SkimCallevPreset p);
gboolean    skim_callev_preset_parse(const char *s, SkimCallevPreset *out);

typedef struct {
  double t;                            /* wall s: when it was decided        */
  double hz;                           /* its voice's frequency              */
  char   call[SKIM_CALLEV_MAXCH + 1];
  char   corr[SKIM_CALLEV_MAXCH + 1];  /* the call it corrects ("" = none):
                                        * the same voice read better now     */
  double snr_db;                       /* SNR in 500 Hz (the word's window,
                                        * wsnr), else its level over its floor */
  double wpm;
  gboolean caller;                     /* a station heard NOT calling: a caller
                                        * the frequency's owner worked ("<call>
                                        * 5NN", "R <call>") or a bare call
                                        * answering another voice — only with
                                        * skim_callev_set_callers, never for the
                                        * feed (2026-12-02, Dan)               */
} SkimCallevSpot;

typedef void (*SkimCallevSpotFn)(const SkimCallevSpot *s, gpointer user);

typedef struct _SkimCallev SkimCallev;

/* One a band (a pipeline). MASTER.SCP is the engine's dictionary
 * (skim_callsign_dict_*). */
SkimCallev *skim_callev_new(SkimCallevPreset preset, SkimCallevSpotFn fn, gpointer user);
/* The same for DeepRTTY's words (33 classes in ITA2 code space, the calls
 * scored by drtty_kws.c, a lost shift's other reading among the
 * hypotheses) with RTTY's own presets and calibration (docs/EXTRACTOR.md,
 * RTTY). */
SkimCallev *skim_callev_new_rtty(SkimCallevPreset preset, SkimCallevSpotFn fn, gpointer user);
void        skim_callev_free(SkimCallev *x);
/* A knob by its name (Knobs' field, or pcal0…pcal5 = the calibration's
 * weights), before the first word: the replay tool's tuning. FALSE = no
 * such knob. */
gboolean    skim_callev_set_knob(SkimCallev *x, const char *name, double v);

/* Also the callers (SkimCallevSpot.caller), each call once a respot window:
 * one MASTER.SCP knows or read twice. Off by default — the owners' spots
 * are byte for byte the same either way. */
void        skim_callev_set_callers(SkimCallev *x, gboolean on);

/* The words that reached it together (one pipeline block: one te), in the
 * order te grows from one call to the next. Takes the words. */
void skim_callev_feed(SkimCallev *x, SkimCallevWord **w, guint n);

/* Time passes without words (wall s): a turn nobody can add to any more
 * closes. */
void skim_callev_tick(SkimCallev *x, double now);

/* The end of the input (a replay): every turn closes. */
void skim_callev_flush(SkimCallev *x);

G_END_DECLS
