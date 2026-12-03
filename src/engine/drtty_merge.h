/* drtty_merge.h — e04's streaming read-out of DeepRTTY (examples/python/
 * rtty_stream.py, e04/DeepRTTY 8374bf8, MIT): each window's greedy CTC
 * tokens stamped with an absolute sample time and a score, the windows
 * merged by aligning the tokens in their reliable overlap (OverlapMerger),
 * and one stateful ITA2 decoder over the merged codes (LTRS/FIGS carried
 * across windows, unshift on space).
 *
 * Times are in the model's samples (3200 S/s) from the stream's start.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
  gint64  sample;     /* the CTC spike's run centre, absolute model sample */
  guint8  code;       /* ITA2 code 0…31                                   */
  float   score;      /* exp(the run's peak log-prob)                     */
  guint32 window;     /* which window it came from (the caller's count)   */
  guint16 frame0, frame1; /* its run's first and last output frame there  */
} SkimDrttyToken;

/* Greedy CTC over logp [T1][33] of a window starting at model sample
 * start: argmax per frame, runs of one class, blanks dropped; each token at
 * start + (first + last) · 24 (the run's centre × 48 samples a frame).
 * Appends to out (GArray of SkimDrttyToken); returns the count. */
guint skim_drtty_tokens(const float *logp, guint T1, gint64 start, guint32 window, GArray *out);

typedef struct _SkimDrttyMerge SkimDrttyMerge;

/* edge_guard, tolerance: model samples (e04: 0.5 s = 1600, 0.45 of a
 * character = 0.45 · 7.5 / 45.45 s · 3200 ≈ 237.6). */
SkimDrttyMerge *skim_drtty_merge_new(gint64 edge_guard, double tolerance);
void            skim_drtty_merge_free(SkimDrttyMerge *m);

/* A window's tokens (its start, its length in model samples), windows in
 * order of start. Appends the tokens that became final to out; returns how
 * many. */
guint skim_drtty_merge_push(SkimDrttyMerge *m, gint64 start, gint64 length,
                            const SkimDrttyToken *tok, guint n, GArray *out);

/* The rest (those before stream_end; stream_end < 0: all). */
guint skim_drtty_merge_finish(SkimDrttyMerge *m, gint64 stream_end, GArray *out);

/* ITA2 with LTRS/FIGS state kept between calls. */
typedef struct {
  gboolean figs;
  gboolean usos;      /* unshift to letters after a space (e04's default) */
} SkimDrttyIta2;

/* One code: the character it prints (UTF-8 is not needed: ASCII), '\0' for
 * a shift or NUL; LF and CR come back as '\n' and '\r', the bell as '\a'. */
char skim_drtty_ita2_step(SkimDrttyIta2 *d, guint8 code);

G_END_DECLS
