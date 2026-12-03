/* drtty_merge.c — see drtty_merge.h. A port of rtty_stream.py's
 * ctc_greedy_tokens, _align and OverlapMerger (e04/DeepRTTY 8374bf8, MIT);
 * the names follow it so the two can be read side by side.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "drtty_merge.h"
#include "drtty_kernel.h"

#include <math.h>
#include <string.h>

guint skim_drtty_tokens(const float *logp, guint T1, gint64 start, guint32 window, GArray *out) {
  guint n = 0, t = 0;
  while (t < T1) {
    /* the run of one argmax class from t */
    guint best = 0;
    const float *row = logp + (gsize)t * SKIM_DRTTY_CLASSES;
    for (guint k = 1; k < SKIM_DRTTY_CLASSES; k++) { if (row[k] > row[best]) { best = k; } }
    float peak = row[best];
    guint e = t + 1;
    while (e < T1) {
      const float *r = logp + (gsize)e * SKIM_DRTTY_CLASSES;
      guint b = 0;
      for (guint k = 1; k < SKIM_DRTTY_CLASSES; k++) { if (r[k] > r[b]) { b = k; } }
      if (b != best) { break; }
      peak = MAX(peak, r[b]);
      e++;
    }
    if (best != SKIM_DRTTY_BLANK) {
      /* (starts + stops − 1) · 0.5 frames × 48 samples: an integer */
      const SkimDrttyToken tk = { start + (gint64)(t + e - 1) * (SKIM_DRTTY_OUT_HOP / 2),
                                  (guint8)best, (float)exp((double)peak), window,
                                  (guint16)MIN(t, 65535u), (guint16)MIN(e - 1, 65535u) };
      g_array_append_val(out, tk);
      n++;
    }
    t = e;
  }
  return n;
}

/* ---- the merger ------------------------------------------------------------ */

struct _SkimDrttyMerge {
  gint64  edge_guard;
  double  tolerance;
  GArray *pending;               /* SkimDrttyToken */
  double  pending_reliable_end;
  double  cutoff;
  guint   windows;
};

SkimDrttyMerge *skim_drtty_merge_new(gint64 edge_guard, double tolerance) {
  SkimDrttyMerge *m = g_new0(SkimDrttyMerge, 1);
  m->edge_guard = edge_guard;
  m->tolerance = tolerance;
  m->pending = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  m->pending_reliable_end = -INFINITY;
  m->cutoff = -INFINITY;
  return m;
}

void skim_drtty_merge_free(SkimDrttyMerge *m) {
  if (!m) { return; }
  g_array_free(m->pending, TRUE);
  g_free(m);
}

typedef struct { const SkimDrttyToken *a, *b; } Pair;

/* Time-constrained alignment of two short token sequences (_align): pairs
 * only within tolerance samples; equal codes cost less than substitutions,
 * both less than leaving two tokens unpaired. Appends to pairs in order. */
static void align(const SkimDrttyToken *a, guint n, const SkimDrttyToken *b, guint mm,
                  double tolerance, GArray *pairs) {
  const double gap = 1.0;
  const guint W = mm + 1;
  double *cost = g_new(double, (gsize)(n + 1) * W);
  guint8 *move = g_new0(guint8, (gsize)(n + 1) * W);   /* 0 pair, 1 a-only, 2 b-only */
  for (guint i = 0; i <= n; i++) { cost[(gsize)i * W] = i * gap; move[(gsize)i * W] = 1; }
  for (guint j = 0; j <= mm; j++) { cost[j] = j * gap; move[j] = 2; }
  move[0] = 0;
  for (guint i = 1; i <= n; i++) {
    const double ta = (double)a[i - 1].sample;
    const guint8 ca = a[i - 1].code;
    for (guint j = 1; j <= mm; j++) {
      double best = cost[(gsize)(i - 1) * W + j] + gap;
      guint8 step = 1;
      if (cost[(gsize)i * W + j - 1] + gap < best) {
        best = cost[(gsize)i * W + j - 1] + gap;
        step = 2;
      }
      const double dt = fabs(ta - (double)b[j - 1].sample);
      if (dt <= tolerance) {
        const double pair = cost[(gsize)(i - 1) * W + j - 1] + 0.5 * dt / tolerance +
                            (ca == b[j - 1].code ? 0.0 : 0.9);
        if (pair <= best) {
          best = pair;
          step = 0;
        }
      }
      cost[(gsize)i * W + j] = best;
      move[(gsize)i * W + j] = step;
    }
  }
  GArray *rev = g_array_new(FALSE, FALSE, sizeof(Pair));
  guint i = n, j = mm;
  while (i || j) {
    const guint8 step = move[(gsize)i * W + j];
    Pair p = { NULL, NULL };
    if (step == 0) { p.a = &a[i - 1]; p.b = &b[j - 1]; i--; j--; }
    else if (step == 1) { p.a = &a[i - 1]; i--; }
    else { p.b = &b[j - 1]; j--; }
    g_array_append_val(rev, p);
  }
  for (guint k = rev->len; k-- > 0;) { g_array_append_val(pairs, g_array_index(rev, Pair, k)); }
  g_array_free(rev, TRUE);
  g_free(cost);
  g_free(move);
}

/* a stable sort by sample (Python's list.sort): insertion, the lists are short */
static void sort_by_sample(SkimDrttyToken *t, guint n) {
  for (guint i = 1; i < n; i++) {
    const SkimDrttyToken x = t[i];
    guint j = i;
    while (j > 0 && t[j - 1].sample > x.sample) { t[j] = t[j - 1]; j--; }
    t[j] = x;
  }
}

guint skim_drtty_merge_push(SkimDrttyMerge *m, gint64 start, gint64 length,
                            const SkimDrttyToken *tok, guint n, GArray *out) {
  const double reliable_start = (double)start + (m->windows ? (double)m->edge_guard : 0.0);
  GArray *tokens = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  for (guint i = 0; i < n; i++) {
    if ((double)tok[i].sample >= reliable_start) { g_array_append_val(tokens, tok[i]); }
  }
  m->windows++;
  if (m->windows == 1) {
    g_array_free(m->pending, TRUE);
    m->pending = tokens;
    m->pending_reliable_end = (double)(start + length - m->edge_guard);
    return 0;
  }
  double zone_start = MAX(reliable_start, m->cutoff);
  double zone_end = m->pending_reliable_end;
  if (zone_end < zone_start) {
    /* no reliable overlap: trust each window up to the middle of the gap */
    zone_start = zone_end = 0.5 * (zone_start + zone_end);
  }
  const double middle = 0.5 * (zone_start + zone_end);
  const guint out0 = out->len;
  GArray *prev = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  GArray *cur = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  for (guint i = 0; i < m->pending->len; i++) {
    const SkimDrttyToken *t = &g_array_index(m->pending, SkimDrttyToken, i);
    const double s = (double)t->sample;
    if (s < zone_start) { g_array_append_val(out, *t); }          /* committed */
    else if (s <= zone_end) { g_array_append_val(prev, *t); }
  }
  for (guint i = 0; i < tokens->len; i++) {
    const SkimDrttyToken *t = &g_array_index(tokens, SkimDrttyToken, i);
    const double s = (double)t->sample;
    if (s >= zone_start && s <= zone_end) { g_array_append_val(cur, *t); }
  }
  GArray *pairs = g_array_new(FALSE, FALSE, sizeof(Pair));
  align((const SkimDrttyToken *)prev->data, prev->len, (const SkimDrttyToken *)cur->data,
        cur->len, m->tolerance, pairs);
  const guint merged0 = out->len;
  for (guint k = 0; k < pairs->len; k++) {
    const Pair *p = &g_array_index(pairs, Pair, k);
    if (p->a && p->b) {
      g_array_append_val(out, *(p->a->score >= p->b->score ? p->a : p->b));
    } else if (p->a && (double)p->a->sample < middle) {
      g_array_append_val(out, *p->a);
    } else if (p->b && (double)p->b->sample >= middle) {
      g_array_append_val(out, *p->b);
    }
  }
  /* unpaired tokens between two pairs come back in a/b order: by time */
  sort_by_sample(&g_array_index(out, SkimDrttyToken, merged0), out->len - merged0);
  g_array_free(pairs, TRUE);
  g_array_free(prev, TRUE);
  g_array_free(cur, TRUE);
  m->cutoff = zone_end;
  g_array_set_size(m->pending, 0);
  for (guint i = 0; i < tokens->len; i++) {
    const SkimDrttyToken *t = &g_array_index(tokens, SkimDrttyToken, i);
    if ((double)t->sample > zone_end) { g_array_append_val(m->pending, *t); }
  }
  g_array_free(tokens, TRUE);
  m->pending_reliable_end = (double)(start + length - m->edge_guard);
  return out->len - out0;
}

guint skim_drtty_merge_finish(SkimDrttyMerge *m, gint64 stream_end, GArray *out) {
  const guint out0 = out->len;
  for (guint i = 0; i < m->pending->len; i++) {
    const SkimDrttyToken *t = &g_array_index(m->pending, SkimDrttyToken, i);
    if (stream_end < 0 || t->sample < stream_end) { g_array_append_val(out, *t); }
  }
  g_array_set_size(m->pending, 0);
  return out->len - out0;
}

/* ---- ITA2 ------------------------------------------------------------------- */

char skim_drtty_ita2_step(SkimDrttyIta2 *d, guint8 code) {
  static const char ltr[32] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV";
  static const char fig[32] = "\0003\n- \a87\r$4',!:(5\")2#6019?&\0./;";
  if (code == SKIM_DRTTY_LTRS) { d->figs = FALSE; return '\0'; }
  if (code == SKIM_DRTTY_FIGS) { d->figs = TRUE; return '\0'; }
  if (code >= 32 || code == SKIM_DRTTY_NUL) { return '\0'; }
  const char c = (d->figs ? fig : ltr)[code];
  if (code == SKIM_DRTTY_SPACE && d->usos) { d->figs = FALSE; }
  return c;
}
