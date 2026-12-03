/*
 * ionospotter-waterfall-test — the waterfall's DSP (src/headless/waterfall.h).
 *
 * A tone at a known offset and level lands in its pixel at its level (the
 * full band and zoomed in), the half-overlapping FFTs come at the hop, the
 * spectrum is in true orientation (a tone below the centre on the left),
 * and a window outside the band is empty.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "headless/waterfall.h"

static int fails, checks;
static void check(const char *what, int ok) {
  checks++;
  if (!ok) { fails++; }
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

typedef struct { float *acc; guint n, frames; } Acc;

static void on_frame(const float *p, guint n, gpointer user) {
  Acc *a = user;
  for (guint k = 0; k < n; k++) { a->acc[k] += p[k]; }
  a->frames++;
}

static guint argmax(const guint8 *v, guint n) {
  guint m = 0;
  for (guint i = 1; i < n; i++) { if (v[i] > v[m]) { m = i; } }
  return m;
}

int main(void) {
  const double rate = 96000, centre = 14045500;
  const guint N = skim_hd_wf_fft_size(rate);
  printf("== FFT size\n");
  check("8192 at 96 kHz, 16384 at 192 kHz",
        N == 8192 && skim_hd_wf_fft_size(192000) == 16384);

  /* two tones: +12 kHz at -40 dBFS, -30 kHz at -60 dBFS; a little noise */
  const guint frames = 96000;                     /* one second            */
  float *iq = g_new(float, 2 * frames);
  GRand *r = g_rand_new_with_seed(7);
  for (guint i = 0; i < frames; i++) {
    const double t = i / rate;
    const double a1 = 0.01, a2 = 0.001;
    iq[2 * i] = (float)(a1 * cos(2 * G_PI * 12000 * t) + a2 * cos(2 * G_PI * -30000 * t) +
                        1e-6 * g_rand_double_range(r, -1, 1));
    iq[2 * i + 1] = (float)(a1 * sin(2 * G_PI * 12000 * t) + a2 * sin(2 * G_PI * -30000 * t) +
                            1e-6 * g_rand_double_range(r, -1, 1));
  }
  g_rand_free(r);
  SkimWfAnalyser *an = skim_wf_analyser_new(N);
  Acc acc = { g_new0(float, N), N, 0 };
  /* fed in odd-sized blocks, as a source does */
  for (guint off = 0; off < frames;) {
    const guint n = MIN(1023u, frames - off);
    skim_wf_analyser_feed(an, iq + 2 * off, n, on_frame, &acc);
    off += n;
  }
  for (guint k = 0; k < N; k++) { acc.acc[k] /= acc.frames; }
  printf("== the frames\n");
  check("half-overlapping: (96000 - 8192) / 4096 + 1 = 22 frames in a second", acc.frames == 22);

  printf("== the whole band, 1024 px\n");
  guint8 row[1024];
  skim_hd_wf_render(acc.acc, N, rate, centre, centre - rate / 2, centre + rate / 2, 1024, row);
  const guint p = argmax(row, 1024);
  /* +12 kHz: (12000 + 48000) / 96000 × 1024 = 640 */
  check("the +12 kHz tone in pixel 640 (true orientation)", p == 640);
  char what[96];
  g_snprintf(what, sizeof(what), "… at -40 dBFS: byte %u ≈ (−40 + 160) × 2 = 240", row[p]);
  check(what, abs((int)row[p] - 240) <= 2);
  /* -30 kHz: (−30000 + 48000) / 96000 × 1024 = 192 */
  g_snprintf(what, sizeof(what), "the −30 kHz tone in pixel 192 at -60 dBFS (byte %u ≈ 200)", row[192]);
  check(what, abs((int)row[192] - 200) <= 2 && row[191] < row[192] && row[193] < row[192]);
  check("the floor far from both well below them", row[400] < 120 && row[900] < 120);

  printf("== zoomed in: 1 kHz around the +12 kHz tone, 100 px\n");
  guint8 z[100];
  skim_hd_wf_render(acc.acc, N, rate, centre, centre + 11500, centre + 12500, 100, z);
  const guint zp = argmax(z, 100);
  check("the tone in the middle (pixel 49 or 50), a bin wide", zp == 49 || zp == 50);
  check("… at the same level", abs((int)z[zp] - 240) <= 2);
  check("… and 300 Hz off it, down by more than 60 dB", z[20] < z[zp] - 120);

  printf("== the history's bytes render as the power does\n");
  {
    /* a history row: the averaged power as bytes, display order */
    guint8 *disp = g_new(guint8, N), hb[1024], hp[1024];
    for (guint d = 0; d < N; d++) {
      const float v = acc.acc[(d + N / 2) % N];
      const double db = v > 0 ? 10 * log10(v) : -300;
      disp[d] = (guint8)CLAMP(lround((db - SKIM_WF_DB_FLOOR) * 2), 0, 255);
    }
    gboolean same = TRUE;
    const double win[3][2] = { { -48000, 48000 }, { 11500, 12500 }, { -31000, -29000 } };
    for (int k = 0; k < 3; k++) {
      skim_hd_wf_render(acc.acc, N, rate, centre, centre + win[k][0], centre + win[k][1], 1024, hp);
      skim_hd_wf_render_bytes(disp, N, rate, centre, centre + win[k][0], centre + win[k][1], 1024, hb);
      for (guint i = 0; i < 1024; i++) { same = same && hb[i] == hp[i]; }
    }
    check("whole band, 1 kHz and 2 kHz windows: byte for byte the same picture", same);
    g_free(disp);
  }

  printf("== outside the band\n");
  guint8 o[64];
  skim_hd_wf_render(acc.acc, N, rate, centre, centre + 60000, centre + 70000, 64, o);
  gboolean zero = TRUE;
  for (guint i = 0; i < 64; i++) { zero = zero && o[i] == 0; }
  check("a window past the band's edge is all 0", zero);

  printf("== the audio: tuned on the +12 kHz tone, and 300 Hz off it\n");
  {
    /* µ-law back to linear, then the level at the BFO tone (Goertzel) */
    double lvl[2], rms[2];
    const double tune[2] = { 12000, 12300 };
    for (int k = 0; k < 2; k++) {
      SkimWfAudio *au = skim_wf_audio_new(rate, tune[k], 100);
      for (guint off = 0; off < frames;) {
        const guint n = MIN(1023u, frames - off);
        skim_wf_audio_feed(au, iq + 2 * off, n);
        off += n;
      }
      guint32 ts0 = 99;
      GByteArray *pcm = skim_wf_audio_take(au, &ts0);
      if (k == 0) check("the first packet's timestamp is 0", ts0 == 0);
      const double lv = skim_wf_audio_level(au);
      if (k == 0) {
        g_snprintf(what, sizeof(what), "the S-meter's level on the -40 dBFS tone: %.1f dBFS", lv);
        check(what, lv > -41.5 && lv < -38.5);
      } else {
        /* the loudest 10 ms of the second: the filters' start is in it */
        g_snprintf(what, sizeof(what), "… 300 Hz off it, 100 Hz wide, 20 dB under it at least: %.1f dBFS", lv);
        check(what, lv < -60);
      }
      double s1 = 0, s2 = 0, e = 0;
      const double cf = 2 * cos(2 * G_PI * SKIM_WF_AUDIO_BFO / SKIM_WF_AUDIO_RATE);
      const guint skip = 2000;                    /* the filters and AGC settle */
      for (guint i = skip; i < pcm->len; i++) {
        const guint8 u = ~pcm->data[i];
        const int t = ((u & 0x0f) << 3) + 0x84, v = (t << ((u & 0x70) >> 4)) - 0x84;
        const double x = ((u & 0x80) ? -v : v) / 32768.0;
        const double s0 = x + cf * s1 - s2;
        s2 = s1; s1 = s0;
        e += x * x;
      }
      const guint n = pcm->len - skip;
      lvl[k] = sqrt(s1 * s1 + s2 * s2 - cf * s1 * s2) / n;
      rms[k] = sqrt(e / n);
      if (k == 0) {
        g_snprintf(what, sizeof(what), "8 kHz out: %u bytes a second (µ-law)", pcm->len);
        check(what, pcm->len >= 7900 && pcm->len <= 8000);
      }
      g_byte_array_unref(pcm);
      skim_wf_audio_free(au);
    }
    g_snprintf(what, sizeof(what), "tuned on it: a loud 600 Hz tone (rms %.2f, at 600 Hz %.2f)", rms[0], lvl[0]);
    check(what, rms[0] > 0.15 && lvl[0] > 0.6 * rms[0] / 1.4142);
    /* 300 Hz off with a 100 Hz passband: the AGC lifts the residue, so the
     * test is the tone at the BFO (600 Hz) falling far below the tuned case */
    g_snprintf(what, sizeof(what), "300 Hz off, 100 Hz wide: the 600 Hz tone gone (%.4f vs %.2f)", lvl[1], lvl[0]);
    check(what, lvl[1] < lvl[0] / 30);
  }

  printf("== the audio's modes: CW pitch, USB, LSB, stereo I/Q (2026-12-02)\n");
  {
    /* one run: the audio of the +12 kHz tone in a mode, as linear samples
     * (µ-law; I/Q: I and Q interleaved), and the S-meter's level */
    double lv = 0;
    double *got = NULL;
    guint ng = 0;
    #define RUN(off, bw, mode, pitch)                                                   \
      do {                                                                              \
        SkimWfAudio *au = skim_wf_audio_new_mode(rate, (off), (bw), (mode), (pitch));   \
        for (guint o2 = 0; o2 < frames;) {                                              \
          const guint n2 = MIN(1023u, frames - o2);                                     \
          skim_wf_audio_feed(au, iq + 2 * o2, n2);                                      \
          o2 += n2;                                                                     \
        }                                                                               \
        GByteArray *pc = skim_wf_audio_take(au, NULL);                                  \
        (void)skim_wf_audio_level(au);                                                  \
        g_free(got);                                                                    \
        if ((mode) == SKIM_WF_MODE_IQ) {                                                \
          ng = pc->len / 2;                                                             \
          got = g_new(double, ng);                                                      \
          for (guint q2 = 0; q2 < ng; q2++) {                                           \
            gint16 v2;                                                                  \
            memcpy(&v2, pc->data + 2 * q2, 2);                                          \
            got[q2] = GINT16_FROM_LE(v2) / 32768.0;                                     \
          }                                                                             \
        } else {                                                                        \
          ng = pc->len;                                                                 \
          got = g_new(double, ng);                                                      \
          for (guint q2 = 0; q2 < ng; q2++) {                                           \
            const guint8 u = ~pc->data[q2];                                             \
            const int t2 = ((u & 0x0f) << 3) + 0x84, v2 = (t2 << ((u & 0x70) >> 4)) - 0x84; \
            got[q2] = ((u & 0x80) ? -v2 : v2) / 32768.0;                                \
          }                                                                             \
        }                                                                               \
        g_byte_array_unref(pc);                                                         \
        skim_wf_audio_free(au);                                                         \
      } while (0)
    /* the level at f Hz (Goertzel) of the mono audio, past the filters' start */
    #define AT(f) ({                                                                     \
      double g1 = 0, g2 = 0;                                                            \
      const double cf2 = 2 * cos(2 * G_PI * (f) / SKIM_WF_AUDIO_RATE);                  \
      for (guint q2 = 2000; q2 < ng; q2++) { const double g0 = got[q2] + cf2 * g1 - g2; g2 = g1; g1 = g0; } \
      sqrt(g1 * g1 + g2 * g2 - cf2 * g1 * g2) / (ng - 2000); })
    RUN(12000, 100, SKIM_WF_MODE_CW, 800);
    double a8 = AT(800), a6 = AT(600);
    g_snprintf(what, sizeof(what), "CW, pitch 800 Hz: the carrier at 800 Hz (%.3f), not at 600 (%.4f)", a8, a6);
    check(what, a8 > 0.05 && a6 < a8 / 30);
    RUN(11000, 2400, SKIM_WF_MODE_USB, 0);
    const double u1 = AT(1000);
    g_snprintf(what, sizeof(what), "USB, the dial 1 kHz under the tone: heard at 1000 Hz (%.3f)", u1);
    check(what, u1 > 0.05);
    RUN(13000, 2400, SKIM_WF_MODE_LSB, 0);
    const double l1 = AT(1000);
    g_snprintf(what, sizeof(what), "LSB, the dial 1 kHz over the tone: heard at 1000 Hz (%.3f)", l1);
    check(what, l1 > 0.05);
    RUN(13000, 2400, SKIM_WF_MODE_USB, 0);
    const double o1 = AT(1000);
    g_snprintf(what, sizeof(what), "USB, the tone in the other sideband (1 kHz under the dial): gone (%.4f vs %.3f)", o1, u1);
    check(what, o1 < u1 / 30);
    (void)lv;
    RUN(11300, 3000, SKIM_WF_MODE_IQ, 0);
    /* I + jQ against e^{±j 2π 700 t}: the tone 700 Hz over the middle turns forward */
    double pr = 0, pi = 0, mr = 0, mi = 0;
    const guint ns = ng / 2;
    for (guint q2 = 2000; q2 < ns; q2++) {
      const double I2 = got[2 * q2], Q2 = got[2 * q2 + 1], ph = 2 * G_PI * 700.0 * q2 / SKIM_WF_AUDIO_RATE;
      pr += I2 * cos(ph) + Q2 * sin(ph); pi += Q2 * cos(ph) - I2 * sin(ph);    /* × e^{-jφ} */
      mr += I2 * cos(ph) - Q2 * sin(ph); mi += Q2 * cos(ph) + I2 * sin(ph);    /* × e^{+jφ} */
    }
    const double fwd = hypot(pr, pi) / (ns - 2000), back = hypot(mr, mi) / (ns - 2000);
    g_snprintf(what, sizeof(what), "I/Q stereo, 8000 frames a second (%u): the tone 700 Hz over the middle at +700 (%.3f), not −700 (%.4f)",
               ns, fwd, back);
    check(what, ns >= 7900 && ns <= 8000 && fwd > 0.05 && back < fwd / 30);
    g_free(got);
    #undef RUN
    #undef AT
  }

  printf("== the audio's timestamps (the page's NetEq orders and conceals by them)\n");
  {
    SkimWfAudio *au = skim_wf_audio_new(rate, 12000, 100);
    guint fed = 0;                                /* 8 kHz samples made */
    for (int s = 0; s < 3; s++) {                 /* 3 s, nobody taking */
      for (guint off = 0; off < frames;) {
        const guint n = MIN(1023u, frames - off);
        skim_wf_audio_feed(au, iq + 2 * off, n);
        off += n;
      }
    }
    guint32 ts = 0;
    GByteArray *a = skim_wf_audio_take(au, &ts);
    fed = ts + a->len;
    g_snprintf(what, sizeof(what), "3 s untaken: the newest 2 s wait (%u bytes), ts past the dropped (%u)", a->len, ts);
    check(what, a->len == SKIM_WF_AUDIO_RATE * 2 && ts == fed - a->len && ts >= SKIM_WF_AUDIO_RATE * 0.9);
    skim_wf_audio_feed(au, iq, frames / 10);
    guint32 ts2 = 0;
    GByteArray *b = skim_wf_audio_take(au, &ts2);
    g_snprintf(what, sizeof(what), "the next packet follows on (ts %u = %u)", ts2, fed);
    check(what, ts2 == fed && b->len > 0);
    g_byte_array_unref(a);
    g_byte_array_unref(b);
    skim_wf_audio_free(au);
  }

  skim_wf_analyser_free(an);
  g_free(acc.acc);
  g_free(iq);
  printf("\n%s (%d of %d checks failed)\n", fails ? "FAIL" : "PASS", fails, checks);
  return fails ? 1 : 0;
}
