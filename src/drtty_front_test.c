/* drtty_front_test.c — gate drtty-front: DeepRTTY's input from IQ and its
 * read-out (drtty_front.h, drtty_merge.h).
 *
 *  A. The same FSK signal as 800 S/s IQ through skim_drtty_front and as
 *     3200 S/s audio (the pair at 800 Hz, the mark low) through e04's own
 *     front end (skim_drtty_spectrogram_ref): the normalised features within
 *     a third of the model's input QDQ step on average (0.0066 measured),
 *     4 steps at most (a keying transition's splatter in the edge bins).
 *  B. Synthetic IQ read back through the front end, the network, the tokens,
 *     the merger and ITA2 in 12-s windows every 8 s: the message whole at
 *     +6 dB (at −6 dB SNR in 2500 Hz within 5 % CER), with the pair 100 Hz off the
 *     channel's centre (the mixer), and a reversed station read as
 *     reversed; the same station taken with the wrong polarity does not read.
 *  C. The merger: a token both windows saw is taken once, from the more
 *     confident; an unpaired one only by the window owning its half of the
 *     overlap; tokens leave in time order.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "engine/drtty_front.h"
#include "engine/drtty_kernel.h"
#include "engine/drtty_merge.h"

#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail++; printf("FAIL: "); printf(__VA_ARGS__); \
                              printf("\n"); } } while (0)

static guint64 g_rng;
static double urand(void) {
  g_rng ^= g_rng >> 12; g_rng ^= g_rng << 25; g_rng ^= g_rng >> 27;
  return ((double)((g_rng * 2685821657736338717ull) >> 11) + 0.5) / 9007199254740992.0;
}
static double gauss(void) { return sqrt(-2.0 * log(urand())) * cos(2.0 * G_PI * urand()); }

/* ITA2 codes of text as an RTTY program sends them (LTRS first, a shift
 * where the case changes, unshift on space) */
static GArray *ita2_encode(const char *text) {
  static const char ltr[] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV";
  static const char fig[] = "\0003\n- \a87\r$4',!:(5\")2#6019?&\0./;";
  GArray *c = g_array_new(FALSE, FALSE, sizeof(guint8));
  guint8 v = SKIM_DRTTY_LTRS;
  g_array_append_val(c, v);
  gboolean figs = FALSE;
  for (const char *p = text; *p; p++) {
    if (*p == ' ') { v = SKIM_DRTTY_SPACE; g_array_append_val(c, v); figs = FALSE; continue; }
    int k = -1;
    for (int i = 1; i < 32 && k < 0; i++) { if (ltr[i] == *p && i != 4) { k = i; } }
    if (k >= 0) {
      if (figs) { v = SKIM_DRTTY_LTRS; g_array_append_val(c, v); figs = FALSE; }
    } else {
      for (int i = 1; i < 32 && k < 0; i++) { if (fig[i] == *p && i != 4) { k = i; } }
      if (k < 0) { continue; }
      if (!figs) { v = SKIM_DRTTY_FIGS; g_array_append_val(c, v); figs = TRUE; }
    }
    v = (guint8)k;
    g_array_append_val(c, v);
  }
  return c;
}

/* The baseband phase of continuous-phase FSK at `rate`: 1 start, 5 data
 * (LSB first), 1.5 stop at 45.45 Bd, mark idling before and after; mark at
 * +85 Hz (normal: the mark the higher RF frequency) or −85 (reversed). */
static double *fsk_phase(GArray *codes, double rate, double lead_s, double tail_s,
                         gboolean reversed, guint *n_out) {
  const double bit = rate / 45.45;
  GArray *tone = g_array_new(FALSE, FALSE, sizeof(guint8));
  const guint8 one = 1, zero = 0;
  for (guint i = 0; i < (guint)(lead_s * rate); i++) { g_array_append_val(tone, one); }
  double acc = tone->len;
  for (guint c = 0; c < codes->len; c++) {
    const guint8 code = g_array_index(codes, guint8, c);
    for (int b = 0; b < 7; b++) {          /* start, 5 data, the 1.5-bit stop */
      const guint8 val = b == 0 ? zero : (b == 6 ? one : (guint8)((code >> (b - 1)) & 1));
      acc += (b == 6 ? 1.5 : 1.0) * bit;
      while (tone->len < (guint)lround(acc)) { g_array_append_val(tone, val); }
    }
  }
  for (guint i = 0; i < (guint)(tail_s * rate); i++) { g_array_append_val(tone, one); }
  const guint n = tone->len;
  double *ph = g_new(double, n);
  double p = 0;
  for (guint i = 0; i < n; i++) {
    const gboolean mark = g_array_index(tone, guint8, i);
    const double f = (mark ? 85.0 : -85.0) * (reversed ? -1.0 : 1.0);
    p += 2.0 * G_PI * f / rate;
    ph[i] = p;
  }
  g_array_free(tone, TRUE);
  *n_out = n;
  return ph;
}

/* IQ at 800 S/s: the pair at offset_hz, complex noise for snr in 2500 Hz */
static float complex *make_iq(const char *text, double snr_db, double offset_hz,
                              gboolean reversed, guint64 seed, guint *n) {
  GArray *codes = ita2_encode(text);
  double *ph = fsk_phase(codes, SKIM_DRTTY_IQ_RATE, 1.0, 2.0, reversed, n);
  g_rng = seed;
  /* signal power 1; noise N0 · 2500 = 10^(−snr/10), over 800 Hz: N0 · 800 */
  const double sd = sqrt(pow(10.0, -snr_db / 10.0) * SKIM_DRTTY_IQ_RATE / 2500.0 / 2.0);
  float complex *iq = g_new(float complex, *n);
  for (guint i = 0; i < *n; i++) {
    const double a = ph[i] + 2.0 * G_PI * offset_hz * i / SKIM_DRTTY_IQ_RATE;
    iq[i] = (float complex)(cos(a) + gauss() * sd + I * (sin(a) + gauss() * sd));
  }
  g_free(ph);
  g_array_free(codes, TRUE);
  return iq;
}

/* frames of the whole signal -> windows of 12 s every 8 s (on the 2-frame
 * output grid) -> tokens -> merger -> text */
static char *read_iq(const SkimDrttyNet *net, const float complex *iq, guint n, double centre_hz,
                     gboolean reversed) {
  const guint ring = n / SKIM_DRTTY_IQ_HOP + 8;
  SkimDrttyFront *f = skim_drtty_front_new(ring);
  skim_drtty_front_set_pair(f, centre_hz, reversed);
  skim_drtty_front_push(f, iq, n);
  const guint frames = (guint)skim_drtty_front_frames(f);
  const guint W = 1601, H = 1066;                   /* 12 s; 7.995 s = 533 output frames */
  SkimDrttyMerge *m = skim_drtty_merge_new(1600, 0.45 * 7.5 / 45.45 * SKIM_DRTTY_RATE);
  GArray *tok = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  GArray *done = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  float *tile = g_new(float, (gsize)W * SKIM_DRTTY_BINS);
  float *lp = g_new(float, (gsize)skim_drtty_output_frames(W) * SKIM_DRTTY_CLASSES);
  guint32 wi = 0;
  for (guint first = 0;; first += H) {
    const gboolean last = first + W >= frames;
    const guint s = last ? (frames > W ? frames - W : 0) : first;
    const guint T = MIN(W, frames - s);
    skim_drtty_front_tile(f, s, T, tile);
    skim_drtty_normalize(tile, T);
    const guint T1 = skim_drtty_output_frames(T);
    skim_drtty_net_run(net, tile, T, lp, SKIM_DCW4_ISA_AUTO);
    g_array_set_size(tok, 0);
    skim_drtty_tokens(lp, T1, (gint64)s * SKIM_DRTTY_HOP, wi++, tok);
    skim_drtty_merge_push(m, (gint64)s * SKIM_DRTTY_HOP, (gint64)T * SKIM_DRTTY_HOP,
                          (const SkimDrttyToken *)tok->data, tok->len, done);
    if (last) { break; }
  }
  skim_drtty_merge_finish(m, -1, done);
  SkimDrttyIta2 d = { FALSE, TRUE };
  GString *out = g_string_new(NULL);
  for (guint i = 0; i < done->len; i++) {
    const char c = skim_drtty_ita2_step(&d, g_array_index(done, SkimDrttyToken, i).code);
    if (c) { g_string_append_c(out, c); }
  }
  g_free(tile);
  g_free(lp);
  g_array_free(tok, TRUE);
  g_array_free(done, TRUE);
  skim_drtty_merge_free(m);
  skim_drtty_front_free(f);
  return g_strstrip(g_string_free(out, FALSE));
}

static void test_features(void) {
  /* one phase function at 3200 S/s; the IQ is every 4th sample of it */
  GArray *codes = ita2_encode("CQ TEST OK1HRA OK1HRA 599 0123");
  guint n = 0;
  double *ph = fsk_phase(codes, SKIM_DRTTY_RATE, 0.5, 0.5, FALSE, &n);
  n -= n % 4;
  float *audio = g_new(float, n);
  for (guint i = 0; i < n; i++) {
    /* LSB audio: the baseband conjugated onto 800 Hz — the mark at 715 */
    audio[i] = (float)cos(2.0 * G_PI * 800.0 * i / SKIM_DRTTY_RATE - ph[i]);
  }
  const guint niq = n / 4;
  float complex *iq = g_new(float complex, niq);
  for (guint i = 0; i < niq; i++) { iq[i] = (float complex)(cos(ph[4 * i]) + I * sin(ph[4 * i])); }
  const guint fr_ref = 1 + n / SKIM_DRTTY_HOP;
  float *ref = g_new(float, (gsize)fr_ref * SKIM_DRTTY_BINS);
  skim_drtty_spectrogram_ref(audio, n, ref);
  SkimDrttyFront *f = skim_drtty_front_new(fr_ref + 8);
  skim_drtty_front_push(f, iq, niq);
  const guint fr = (guint)skim_drtty_front_frames(f);
  /* front frame j is centred on IQ sample 6 j + 12 = audio sample 24 (j + 2):
   * reference frame j + 2; both from j = 0 on, the reference's edges (its
   * reflect padding) left out */
  const guint T = MIN(fr, fr_ref - 4);
  float *a = g_new(float, (gsize)T * SKIM_DRTTY_BINS), *b = g_new(float, (gsize)T * SKIM_DRTTY_BINS);
  skim_drtty_front_tile(f, 0, T, a);
  memcpy(b, ref + 2 * SKIM_DRTTY_BINS, (gsize)T * SKIM_DRTTY_BINS * sizeof(float));
  skim_drtty_normalize(a, T);
  skim_drtty_normalize(b, T);
  double worst = 0, sum = 0;
  gsize wi = 0;
  for (gsize i = 0; i < (gsize)T * SKIM_DRTTY_BINS; i++) {
    const double d = fabs(a[i] - b[i]);
    sum += d;
    if (d > worst) { worst = d; wi = i; }
  }
  const double mean = sum / ((gsize)T * SKIM_DRTTY_BINS);
  printf("A. IQ front end against e04's on audio: %u frames, |Δ feature| mean %.4f, max %.4f "
         "(frame %zu, bin %zu)\n", T, mean, worst, wi / SKIM_DRTTY_BINS, wi % SKIM_DRTTY_BINS);
  /* a third of a QDQ step on average; the most where a keying transition
   * splatters into the edge bins (±150 Hz), which the 24-sample window at
   * 800 S/s takes a little otherwise than the model's 96 at 3200 */
  CHECK(mean <= 0.01, "the features differ by %.4f on average", mean);
  CHECK(worst <= 0.08, "the features differ by up to %.4f", worst);
  g_free(a); g_free(b); g_free(ref); g_free(iq); g_free(audio); g_free(ph);
  g_array_free(codes, TRUE);
  skim_drtty_front_free(f);
}

static guint edits(const char *a, const char *b) {
  const gsize n = strlen(a), m = strlen(b);
  guint *d = g_new(guint, m + 1);
  for (gsize j = 0; j <= m; j++) { d[j] = (guint)j; }
  for (gsize i = 1; i <= n; i++) {
    guint p = d[0];
    d[0] = (guint)i;
    for (gsize j = 1; j <= m; j++) {
      const guint t = d[j];
      d[j] = MIN(MIN(d[j] + 1, d[j - 1] + 1), p + (a[i - 1] != b[j - 1]));
      p = t;
    }
  }
  const guint r = d[m];
  g_free(d);
  return r;
}

static void test_read(const SkimDrttyNet *net) {
  const char *msg = "CQ TEST JA1ABC JA1ABC DL5XYZ 599 015 015 TU OK1HRA/P TEST";
  /* cer: the most character errors allowed, as a share; < 0: must NOT read */
  struct { double snr, off; gboolean rev, take_rev; double cer; } cs[] = {
    { 6.0, 0.0, FALSE, FALSE, 0.0 },
    { -6.0, 0.0, FALSE, FALSE, 0.05 },
    { 3.0, 100.0, FALSE, FALSE, 0.0 },
    { 3.0, -60.0, TRUE, TRUE, 0.0 },
    { 3.0, 0.0, TRUE, FALSE, -0.5 },
  };
  for (guint k = 0; k < G_N_ELEMENTS(cs); k++) {
    guint n = 0;
    float complex *iq = make_iq(msg, cs[k].snr, cs[k].off, cs[k].rev, 1000 + k, &n);
    char *txt = read_iq(net, iq, n, cs[k].off, cs[k].take_rev);
    const double cer = (double)edits(txt, msg) / (double)strlen(msg);
    printf("B. %+.0f dB, %+.0f Hz, %s%s: CER %.1f %%\n", cs[k].snr, cs[k].off,
           cs[k].rev ? "reversed" : "normal", cs[k].rev != cs[k].take_rev ? " taken wrong" : "",
           100.0 * cer);
    CHECK(cs[k].cer >= 0 ? cer <= cs[k].cer : cer >= -cs[k].cer, "case %u reads \"%s\"", k, txt);
    g_free(txt);
    g_free(iq);
  }
}

static void test_merge(void) {
  /* window 0 [0, 1000), window 1 [600, 1600), guard 50, tolerance 20:
   * the overlap's reliable zone is [650, 950], its middle 800 */
  SkimDrttyMerge *m = skim_drtty_merge_new(50, 20.0);
  GArray *out = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  const SkimDrttyToken w0[] = {
    { 100, 1, 0.9f, 0, 0, 0 }, { 700, 3, 0.6f, 0, 0, 0 }, { 760, 5, 0.9f, 0, 0, 0 },
    { 900, 9, 0.9f, 0, 0, 0 },
  };
  const SkimDrttyToken w1[] = {
    { 610, 7, 0.9f, 1, 0, 0 }, { 705, 3, 0.8f, 1, 0, 0 }, { 870, 6, 0.9f, 1, 0, 0 },
    { 1200, 10, 0.9f, 1, 0, 0 },
  };
  skim_drtty_merge_push(m, 0, 1000, w0, G_N_ELEMENTS(w0), out);
  CHECK(out->len == 0, "the first window commits nothing");
  skim_drtty_merge_push(m, 600, 1000, w1, G_N_ELEMENTS(w1), out);
  skim_drtty_merge_finish(m, -1, out);
  /* 100 (before the zone); 610 is inside window 1's guard: dropped; 700/705
   * pair → 705 (0.8 > 0.6); 760 unpaired before the middle → kept (w0); 870
   * (30 from 900, past the tolerance) unpaired after the middle → kept (w1);
   * 900 unpaired after the middle, window 0's → dropped; 1200 after the zone */
  const gint64 want[] = { 100, 705, 760, 870, 1200 };
  gboolean ok = out->len == G_N_ELEMENTS(want);
  for (guint i = 0; ok && i < out->len; i++) {
    ok = g_array_index(out, SkimDrttyToken, i).sample == want[i];
  }
  printf("C. merger: %u tokens:", out->len);
  for (guint i = 0; i < out->len; i++) { printf(" %ld", (long)g_array_index(out, SkimDrttyToken, i).sample); }
  printf("\n");
  CHECK(ok, "the merged tokens are 100 705 760 870 1200");
  g_array_free(out, TRUE);
  skim_drtty_merge_free(m);
}

int main(void) {
  const char *err = NULL;
  const SkimDrttyNet *net = skim_drtty_net_shared(&err);
  CHECK(net != NULL, "the network: %s", err);
  test_features();
  if (net) { test_read(net); }
  test_merge();
  printf(g_fail ? "drtty-front: %d FAILED\n" : "drtty-front: all passed\n", g_fail);
  return g_fail ? 1 : 0;
}
