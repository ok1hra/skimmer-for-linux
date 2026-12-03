/* rtty_pairscan.c — see rtty_pairscan.h. The arithmetic is decode_rtty.c's
 * pair_scan, bin_at, tone_centroid and nth_smallest (where each choice is
 * explained); decode_rtty.c keeps its own copy, so the classic engine stays
 * byte for byte as it was.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "rtty_pairscan.h"

#include <fftw3.h>
#include <math.h>
#include <string.h>

#include "fftw_lock.h"

#define HALF     85.0              /* half the 170 Hz shift              */
#define TONE_WIN 2                 /* a tone: the strongest of ± 2 bins  */

struct _SkimRttyPairScan {
  SkimRttyPairScanCfg c;
  fftwf_complex *fin, *fout;
  fftwf_plan     plan;
  float   *win, *wbuf;             /* window [fft], input ring [2 fft]   */
  double  *psd, *sorted, *near_max;
  guint    wpos, wfill, hop_fill;
  gboolean primed;
  double   alpha;
  gboolean acq;
  double   centre_hz, pair_q, lost_s, level;
};

SkimRttyPairScan *skim_rtty_pairscan_new(const SkimRttyPairScanCfg *cfg) {
  SkimRttyPairScan *ps = g_new0(SkimRttyPairScan, 1);
  ps->c = *cfg;
  const guint N = cfg->fft;
  ps->fin = fftwf_alloc_complex(N);
  ps->fout = fftwf_alloc_complex(N);
  skim_fftw_lock();
  ps->plan = fftwf_plan_dft_1d((int)N, ps->fin, ps->fout, FFTW_FORWARD, FFTW_ESTIMATE);
  skim_fftw_unlock();
  ps->win = g_new(float, N);
  ps->wbuf = g_new0(float, 2 * N);
  ps->psd = g_new0(double, N);
  ps->sorted = g_new(double, N);
  ps->near_max = g_new(double, N);
  for (guint i = 0; i < N; i++) { ps->win[i] = 0.5f - 0.5f * cosf(2.0f * (float)G_PI * i / (N - 1)); }
  ps->alpha = (double)cfg->hop / (cfg->rate * 0.8);
  return ps;
}

void skim_rtty_pairscan_free(SkimRttyPairScan *ps) {
  if (!ps) { return; }
  skim_fftw_lock();
  fftwf_destroy_plan(ps->plan);
  skim_fftw_unlock();
  fftwf_free(ps->fin);
  fftwf_free(ps->fout);
  g_free(ps->win); g_free(ps->wbuf); g_free(ps->psd); g_free(ps->sorted); g_free(ps->near_max);
  g_free(ps);
}

static guint bin_at(const SkimRttyPairScan *ps, double hz) {
  const gint N = (gint)ps->c.fft;
  const gint b = (gint)floor(hz / (ps->c.rate / N) + 0.5);
  return (guint)((b % N + N) % N);
}

static double tone_centroid(const SkimRttyPairScan *ps, double hz, double floor_p) {
  const guint N = ps->c.fft, c = bin_at(ps, hz);
  const double bin_hz = ps->c.rate / N;
  double psum = 0.0, wsum = 0.0;
  for (gint d = -TONE_WIN; d <= TONE_WIN; d++) {
    const guint b = (c + (guint)(d + (gint)N)) % N;
    const double w = MAX(ps->psd[b] - floor_p, 0.0);
    psum += w;
    wsum += w * ((b <= N / 2) ? (double)b : (double)b - N) * bin_hz;
  }
  return psum > 0.0 ? wsum / psum : hz;
}

static double nth_smallest(double *v, guint n, guint k) {
  guint lo = 0, hi = n - 1;
  while (lo < hi) {
    const double pivot = v[(lo + hi) / 2];
    guint i = lo, j = hi;
    while (i <= j) {
      while (v[i] < pivot) { i++; }
      while (v[j] > pivot) { j--; }
      if (i <= j) {
        const double t = v[i];
        v[i] = v[j];
        v[j] = t;
        i++;
        if (j == 0) { break; }
        j--;
      }
    }
    if (k <= j) { hi = j; } else if (k >= i) { lo = i; } else { break; }
  }
  return v[k];
}

/* one periodogram + scan; returns the event */
static guint scan(SkimRttyPairScan *ps) {
  const guint N = ps->c.fft;
  for (guint i = 0; i < N; i++) {
    const guint idx = (ps->wpos + i) % N;
    ps->fin[i][0] = ps->wbuf[2 * idx] * ps->win[i];
    ps->fin[i][1] = ps->wbuf[2 * idx + 1] * ps->win[i];
  }
  fftwf_execute(ps->plan);
  for (guint i = 0; i < N; i++) {
    const double p = (double)ps->fout[i][0] * ps->fout[i][0] + (double)ps->fout[i][1] * ps->fout[i][1];
    ps->psd[i] = ps->primed ? ps->psd[i] + ps->alpha * (p - ps->psd[i]) : p;
  }
  ps->primed = TRUE;
  double top = 0.0;
  if (!ps->acq) {                  /* an idle channel decided cheaply first */
    for (guint i = 0; i < N; i++) { top = MAX(top, ps->psd[i]); }
    const double thr = top / (ps->c.acq_ratio - 0.1);
    guint under = 0;
    for (guint i = 0; i < N; i++) { under += ps->psd[i] < thr; }
    if (under <= N / 2) { return 0; }
  }
  memcpy(ps->sorted, ps->psd, N * sizeof(double));
  const double floor_p = MAX(nth_smallest(ps->sorted, N, N / 2), 1e-30);
  if (!ps->acq && top / floor_p < ps->c.acq_ratio) { return 0; }
  const double bin_hz = ps->c.rate / N;
  const double lim = MIN(ps->c.rate / 2.0 - HALF - TONE_WIN * bin_hz, ps->c.centre_lim_hz);
  double lo = -lim, hi = lim;
  if (ps->acq) {
    lo = ps->centre_hz - 3.0 * bin_hz;
    hi = ps->centre_hz + 3.0 * bin_hz;
  }
  for (guint b = 0; b < N; b++) {
    double p = 0.0;
    for (gint d = -TONE_WIN; d <= TONE_WIN; d++) { p = MAX(p, ps->psd[(b + (guint)(d + (gint)N)) % N]); }
    ps->near_max[b] = p;
  }
  double best_q = 0.0, best_c = 0.0, best_sum = 0.0;
  for (double c = lo; c <= hi; c += bin_hz) {
    if (fabs(c) > lim + (ps->acq ? 3.0 * bin_hz : 0.0)) { continue; }
    const double pm = ps->near_max[bin_at(ps, c + HALF)];
    const double pp = ps->near_max[bin_at(ps, c - HALF)];
    const double q = MIN(pm, pp) / floor_p;
    if (q > best_q || (q == best_q && pm + pp > best_sum)) {
      best_q = q;
      best_c = c;
      best_sum = pm + pp;
    }
  }
  ps->pair_q = best_q;
  if (!ps->acq && best_q < ps->c.acq_ratio) { return 0; }
  const double c_ref = 0.5 * (tone_centroid(ps, best_c + HALF, floor_p) +
                              tone_centroid(ps, best_c - HALF, floor_p));
  ps->level = 0.5 * best_sum;
  if (!ps->acq) {
    if (ps->c.acq_lim_hz > 0 && fabs(c_ref) > ps->c.acq_lim_hz) { return 0; }   /* the neighbour's */
    ps->acq = TRUE;
    ps->centre_hz = c_ref;
    ps->lost_s = 0.0;
    return SKIM_RTTY_PS_ACQUIRED;
  }
  ps->centre_hz += 0.3 * (c_ref - ps->centre_hz);
  if (best_q < ps->c.rel_ratio) {
    ps->lost_s += (double)ps->c.hop / ps->c.rate;
    if (ps->lost_s > ps->c.rel_secs) {
      ps->acq = FALSE;
      return SKIM_RTTY_PS_RELEASED;
    }
  } else {
    ps->lost_s = 0.0;
  }
  return 0;
}

guint skim_rtty_pairscan_push(SkimRttyPairScan *ps, const float *iq, guint n, guint *at) {
  guint ev = 0;
  const guint N = ps->c.fft;
  for (guint i = 0; i < n; i++) {
    ps->wbuf[2 * ps->wpos] = iq[2 * i];
    ps->wbuf[2 * ps->wpos + 1] = iq[2 * i + 1];
    ps->wpos = (ps->wpos + 1) % N;
    if (ps->wfill < N) { ps->wfill++; }
    if (++ps->hop_fill >= ps->c.hop && ps->wfill == N) {
      ps->hop_fill = 0;
      const guint e = scan(ps);
      if (e) {
        ev |= e;
        if (at) { *at = i; }
      }
    }
  }
  return ev;
}

gboolean skim_rtty_pairscan_acquired(const SkimRttyPairScan *ps) { return ps->acq; }
double   skim_rtty_pairscan_centre(const SkimRttyPairScan *ps) { return ps->centre_hz; }
double   skim_rtty_pairscan_q(const SkimRttyPairScan *ps) { return ps->pair_q; }
double   skim_rtty_pairscan_level(const SkimRttyPairScan *ps) { return ps->acq ? ps->level : 0.0; }
