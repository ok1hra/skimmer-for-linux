/* win_snr.c — see win_snr.h. Part of IonoSpotter. GPL-3.0-or-later. */
#include "win_snr.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* in place, radix 2 (n = SKIM_WIN_SNR_N) */
static void fft(double *re, double *im, guint n) {
  for (guint i = 1, j = 0; i < n; i++) {
    guint bit = n >> 1;
    for (; j & bit; bit >>= 1) { j ^= bit; }
    j ^= bit;
    if (i < j) {
      double t = re[i]; re[i] = re[j]; re[j] = t;
      t = im[i]; im[i] = im[j]; im[j] = t;
    }
  }
  for (guint len = 2; len <= n; len <<= 1) {
    const double ang = -2.0 * G_PI / len, wr = cos(ang), wi = sin(ang);
    for (guint i = 0; i < n; i += len) {
      double cr = 1.0, ci = 0.0;
      for (guint k = 0; k < len / 2; k++) {
        const guint a = i + k, b = a + len / 2;
        const double xr = re[b] * cr - im[b] * ci, xi = re[b] * ci + im[b] * cr;
        re[b] = re[a] - xr; im[b] = im[a] - xi;
        re[a] += xr; im[a] += xi;
        const double t = cr * wr - ci * wi;
        ci = cr * wi + ci * wr;
        cr = t;
      }
    }
  }
}

static int cmp_dbl(const void *x, const void *y) {
  const double a = *(const double *)x, b = *(const double *)y;
  return a < b ? -1 : a > b;
}

void skim_win_snr_span(guint period_ms, double *from_s, double *to_s) {
  *from_s = 1.0;
  *to_s = period_ms / 1000.0 - 2.6;
}

gboolean skim_win_spec(const gint16 *pcm, guint n, guint rate, double lo_hz, double hi_hz,
                       double from_s, double to_s, SkimWinSpec *out) {
  memset(out, 0, sizeof(*out));
  const guint N = SKIM_WIN_SNR_N;
  const double hz = (double)rate / N;
  const guint k0 = (guint)ceil(MAX(lo_hz, hz) / hz), k1 = (guint)floor(MIN(hi_hz, rate / 2.0 - hz) / hz);
  if (!pcm || !rate || k1 < k0 || k1 - k0 + 1 > SKIM_WIN_SNR_MAX_BINS) { return FALSE; }
  const guint nb = k1 - k0 + 1;
  static gsize once = 0;
  static double win[SKIM_WIN_SNR_N];
  if (g_once_init_enter(&once)) {
    for (guint i = 0; i < N; i++) { win[i] = 0.5 - 0.5 * cos(2.0 * G_PI * i / N); }
    g_once_init_leave(&once, 1);
  }
  double re[SKIM_WIN_SNR_N], im[SKIM_WIN_SNR_N];
  guint frames = 0;
  const guint64 first = (guint64)llround(MAX(from_s, 0.0) * rate), last = (guint64)llround(MAX(to_s, 0.0) * rate);
  for (guint64 at = first; at + N <= MIN(last, (guint64)n); at += N) {
    for (guint i = 0; i < N; i++) {
      re[i] = pcm[at + i] * win[i];
      im[i] = 0.0;
    }
    fft(re, im, N);
    for (guint k = 0; k < nb; k++) { out->on[k] += re[k0 + k] * re[k0 + k] + im[k0 + k] * im[k0 + k]; }
    frames++;
  }
  if (frames < 8) { return FALSE; }
  for (guint k = 0; k < nb; k++) { out->on[k] /= frames; }
  /* each bin's floor: the low quantile of its neighbourhood (as wide at the
   * window's edges) */
  const guint W = SKIM_WIN_SNR_FLOOR_W;
  const double Q = SKIM_WIN_SNR_FLOOR_Q;
  const guint span = MIN(nb, 2 * W + 1);
  double sorted[SKIM_WIN_SNR_MAX_BINS];
  gboolean any = FALSE;
  for (guint k = 0; k < nb; k++) {
    const guint lo = k < W ? 0 : MIN(k - W, nb - span);
    memcpy(sorted, out->on + lo, span * sizeof(double));
    qsort(sorted, span, sizeof(double), cmp_dbl);
    out->floor[k] = sorted[MIN(span - 1, (guint)(Q * span))];
    any |= out->floor[k] > 0;
  }
  out->nb = nb;
  return any;
}

gboolean skim_win_snr_ba(const SkimWinSpec *a, const SkimWinSpec *b, double *ba_db, guint *bins) {
  *ba_db = NAN;
  if (bins) { *bins = 0; }
  if (!a || !b || !a->nb || a->nb != b->nb) { return FALSE; }
  double d[SKIM_WIN_SNR_MAX_BINS];
  guint m = 0;
  for (guint k = 0; k < a->nb; k++) {
    if (!(a->floor[k] > 0) || !(b->floor[k] > 0)) { continue; }
    const double sa = a->on[k] / a->floor[k] - 1.0, sb = b->on[k] / b->floor[k] - 1.0;
    if (MAX(sa, sb) < SKIM_WIN_SNR_HELD) { continue; }
    d[m++] = 10.0 * log10(MAX(sb, 0.1) / MAX(sa, 0.1));
  }
  if (bins) { *bins = m; }
  if (m < SKIM_WIN_SNR_MIN_BINS) { return FALSE; }
  qsort(d, m, sizeof(double), cmp_dbl);
  *ba_db = d[m / 2];
  return TRUE;
}
