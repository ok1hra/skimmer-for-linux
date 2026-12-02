/* drtty_stream_test.c — gate drtty-stream: the DeepRTTY engine's backend
 * (decode_rtty_deep.c) on synthetic channels, as the pipeline drives it —
 * 800 S/s IQ in 25-ms blocks, SKIM_DRTTY_SYNC=1 (the windows inline).
 *
 *  A. A station 60 Hz above the channel's centre at +3 dB SNR in 2500 Hz:
 *     its message whole, then an over's break mark once it stops; the pair
 *     held (held_pair) from its first text on.
 *  B. At −6 dB: within 10 % CER.
 *  C. A reversed station (the mark the lower RF tone): read — the first
 *     window chose its polarity.
 *  D. Two overs 8 s apart: both, each closed by a break mark.
 *  E. A station 300 Hz off the centre (the neighbouring channel's): nothing.
 *  F. Noise alone: nothing.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "engine/decode_rtty_deep.h"
#include "engine/drtty_kernel.h"

#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail++; printf("FAIL: "); printf(__VA_ARGS__); \
                              printf("\n"); } } while (0)

#define RATE 800.0

static guint64 g_rng;
static double urand(void) {
  g_rng ^= g_rng >> 12; g_rng ^= g_rng << 25; g_rng ^= g_rng >> 27;
  return ((double)((g_rng * 2685821657736338717ull) >> 11) + 0.5) / 9007199254740992.0;
}
static double gauss(void) { return sqrt(-2.0 * log(urand())) * cos(2.0 * G_PI * urand()); }

/* the tone sequence (1 = mark) of text as an RTTY program sends it */
static void keying(const char *text, GArray *tone) {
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
  const double bit = RATE / 45.45;
  double acc = tone->len;
  const guint8 one = 1;
  for (guint i = 0; i < (guint)(0.3 * RATE); i++) { g_array_append_val(tone, one); }
  acc = tone->len;
  for (guint i = 0; i < c->len; i++) {
    const guint8 code = g_array_index(c, guint8, i);
    for (int b = 0; b < 7; b++) {
      const guint8 val = b == 0 ? 0 : (b == 6 ? 1 : (guint8)((code >> (b - 1)) & 1));
      acc += (b == 6 ? 1.5 : 1.0) * bit;
      while (tone->len < (guint)lround(acc)) { g_array_append_val(tone, val); }
    }
  }
  for (guint i = 0; i < (guint)(0.3 * RATE); i++) { g_array_append_val(tone, one); }
  g_array_free(c, TRUE);
}

typedef struct {
  const char *text;       /* NULL = silence (the carrier off) */
  double      secs;       /* silence's length                 */
} Part;

/* IQ: the parts one after another, the pair at offset_hz, noise for snr in
 * 2500 Hz throughout */
static float *make_iq(const Part *parts, guint np, double snr_db, double offset_hz,
                      gboolean reversed, guint64 seed, guint *n_out) {
  GArray *tone = g_array_new(FALSE, FALSE, sizeof(guint8));   /* 0/1 tone, 2 = off */
  for (guint k = 0; k < np; k++) {
    if (parts[k].text) {
      keying(parts[k].text, tone);
    } else {
      const guint8 off = 2;
      for (guint i = 0; i < (guint)(parts[k].secs * RATE); i++) { g_array_append_val(tone, off); }
    }
  }
  const guint n = tone->len;
  float *iq = g_new(float, 2 * (gsize)n);
  g_rng = seed;
  const double sd = sqrt(pow(10.0, -snr_db / 10.0) * RATE / 2500.0 / 2.0);
  double ph = 0;
  for (guint i = 0; i < n; i++) {
    const guint8 t = g_array_index(tone, guint8, i);
    double re = 0, im = 0;
    if (t != 2) {
      const double f = offset_hz + (t ? 85.0 : -85.0) * (reversed ? -1.0 : 1.0);
      ph += 2.0 * G_PI * f / RATE;
      re = cos(ph);
      im = sin(ph);
    }
    iq[2 * i] = (float)(re + gauss() * sd);
    iq[2 * i + 1] = (float)(im + gauss() * sd);
  }
  g_array_free(tone, TRUE);
  *n_out = n;
  return iq;
}

typedef struct { GString *text; guint held_blocks, blocks_sending; } Out;

static void run(const float *iq, guint n, Out *o) {
  const SkimDecodeBackend *b = skim_decode_rtty_deep();
  gpointer ch = b->channel_new(RATE);
  o->text = g_string_new(NULL);
  const guint blk = 20;                     /* 25 ms */
  for (guint i = 0; i + blk <= n; i += blk) {
    SkimDecode d;
    memset(&d, 0, sizeof d);
    if (b->process(ch, iq + 2 * i, blk, &d)) { g_string_append(o->text, d.text); }
    double c;
    if (b->held_pair(ch, &c)) { o->held_blocks++; }
  }
  b->channel_free(ch);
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

/* the text without the break marks and the edge spaces */
static char *bare(const char *s) {
  gchar **v = g_strsplit(s, "\xC2\xB7", -1);
  gchar *j = g_strjoinv(" ", v);
  g_strfreev(v);
  gchar **w = g_strsplit_set(g_strstrip(j), " ", -1);
  GString *o = g_string_new(NULL);
  for (gchar **p = w; *p; p++) {
    if (!**p) { continue; }
    if (o->len) { g_string_append_c(o, ' '); }
    g_string_append(o, *p);
  }
  g_strfreev(w);
  g_free(j);
  return g_string_free(o, FALSE);
}

static guint breaks(const char *s) {
  guint n = 0;
  for (const char *p = s; (p = strstr(p, "\xC2\xB7")); p += 2) { n++; }
  return n;
}

int main(void) {
  g_setenv("SKIM_DRTTY_SYNC", "1", TRUE);
  const char *why = NULL;
  CHECK(skim_decode_rtty_deep_available(&why), "the network: %s", why);
  const char *msg = "CQ TEST JA1ABC JA1ABC DL5XYZ 599 015 015 TU OK1HRA/P TEST";

  struct {
    const char *name;
    double snr, off;
    gboolean rev, two;
    double cer;           /* < 0: must read nothing */
  } cs[] = {
    { "A +3 dB, +60 Hz", 3.0, 60.0, FALSE, FALSE, 0.0 },
    { "B -6 dB, -40 Hz", -6.0, -40.0, FALSE, FALSE, 0.10 },
    { "C reversed, +3 dB, +20 Hz", 3.0, 20.0, TRUE, FALSE, 0.0 },
    { "D two overs", 3.0, -100.0, FALSE, TRUE, 0.0 },
    { "E +300 Hz (the neighbour's)", 3.0, 300.0, FALSE, FALSE, -1.0 },
  };
  for (guint k = 0; k < G_N_ELEMENTS(cs); k++) {
    Part one[] = { { NULL, 2.0 }, { msg, 0 }, { NULL, 8.0 } };
    Part two[] = { { NULL, 2.0 }, { msg, 0 }, { NULL, 8.0 }, { msg, 0 }, { NULL, 8.0 } };
    guint n = 0;
    float *iq = cs[k].two ? make_iq(two, 5, cs[k].snr, cs[k].off, cs[k].rev, 77 + k, &n)
                          : make_iq(one, 3, cs[k].snr, cs[k].off, cs[k].rev, 77 + k, &n);
    Out o = { 0 };
    const gint64 t0 = g_get_monotonic_time();
    run(iq, n, &o);
    const double s = (g_get_monotonic_time() - t0) / 1e6;
    char *b = bare(o.text->str);
    const char *want = cs[k].two ? "CQ TEST JA1ABC JA1ABC DL5XYZ 599 015 015 TU OK1HRA/P TEST "
                                   "CQ TEST JA1ABC JA1ABC DL5XYZ 599 015 015 TU OK1HRA/P TEST"
                                 : msg;
    const double cer = (double)edits(b, want) / (double)strlen(want);
    printf("%-30s CER %5.1f %%, %u break(s), held %.1f s, %.1f s CPU: \"%s\"\n", cs[k].name,
           100.0 * cer, breaks(o.text->str), o.held_blocks * 0.025, s, o.text->str);
    if (cs[k].cer >= 0) {
      CHECK(cer <= cs[k].cer, "%s: CER %.1f %%", cs[k].name, 100.0 * cer);
      CHECK(breaks(o.text->str) == (cs[k].two ? 2u : 1u), "%s: %u break marks", cs[k].name,
            breaks(o.text->str));
      /* held_pair once text has left: from the first window (4 s) on */
      CHECK(o.held_blocks * 0.025 > 4.0, "%s: the pair held %.1f s", cs[k].name, o.held_blocks * 0.025);
    } else {
      CHECK(o.text->len == 0, "%s: reads \"%s\"", cs[k].name, o.text->str);
    }
    g_free(b);
    g_string_free(o.text, TRUE);
    g_free(iq);
  }
  {
    Part noise[] = { { NULL, 30.0 } };
    guint n = 0;
    float *iq = make_iq(noise, 1, 0.0, 0.0, FALSE, 99, &n);
    Out o = { 0 };
    run(iq, n, &o);
    printf("%-30s \"%s\"\n", "F noise alone", o.text->str);
    CHECK(o.text->len == 0, "noise alone reads \"%s\"", o.text->str);
    g_string_free(o.text, TRUE);
    g_free(iq);
  }
  SkimRttyDeepStats st;
  skim_decode_rtty_deep_stats(&st);
  printf("networks run: %" G_GUINT64_FORMAT ", %.2f s CPU; pairs held now %u\n", st.windows,
         st.cpu_ns / 1e9, st.pairs);
  CHECK(st.pairs == 0, "no pair counted once every channel is gone (%u)", st.pairs);
  printf(g_fail ? "drtty-stream: %d FAILED\n" : "drtty-stream: all passed\n", g_fail);
  return g_fail ? 1 : 0;
}
