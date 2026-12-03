/* drtty_callread_test.c — gate drtty-callread: calls scored on DeepRTTY's
 * posteriors in ITA2 code space, and the call reader (drtty_kws.h).
 *
 *  A. The codes: JA1ABC is J A FIGS 1 LTRS A B C (the 1 the code of Q); a
 *     leading LTRS only when asked; OK1HRA/P ends FIGS / LTRS P.
 *  B. The scorer on synthetic rows (each code a few sure frames, blanks
 *     between, noise frames around): the call sent beats its neighbours by
 *     nats; found inside a glued word (TESTJA1ABC); a sending with a lost
 *     FIGS scores the call 3 nats under a clean one, far over a wrong call.
 *  C. Other-shift readings: JAQABC → JA1ABC among them.
 *  D. The reader (a test MASTER.SCP): rows of JA1ABC sent with the FIGS
 *     lost read as "JAQABC" — the reader gives JA1ABC; rows of OK1HRA with
 *     a clear R read as Z give OK1HRA, a near tie is left as read; a known
 *     reading is never cut to a shorter known call; a call
 *     MASTER.SCP lacks is never written; a clean dictionary call stands.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "engine/callsign.h"
#include "engine/drtty_kernel.h"
#include "engine/drtty_kws.h"

#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail++; printf("FAIL: "); printf(__VA_ARGS__); \
                              printf("\n"); } else { printf("  ok   "); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define NC SKIM_DRTTY_CLASSES
#define BL SKIM_DRTTY_BLANK

/* rows for a code sequence: 4 frames of noise-blank, then each code 2 frames
 * (p_code), 3 blank frames; weak[i] > 0: code i only that sure, the rest of
 * its mass on alt[i] */
static float *rows_for(const guint8 *codes, guint n, const double *weak, const guint8 *alt,
                       guint *T) {
  *T = 4 + n * 5 + 4;
  float *r = g_new(float, (gsize)*T * NC);
  for (guint t = 0; t < *T; t++) {
    for (int k = 0; k < NC; k++) { r[t * NC + k] = (float)log(0.002 / (NC - 1)); }
    r[t * NC + BL] = (float)log(0.998);
  }
  for (guint i = 0; i < n; i++) {
    for (guint f = 0; f < 2; f++) {
      float *row = r + (gsize)(4 + i * 5 + f) * NC;
      const double p = weak && weak[i] > 0 ? weak[i] : 0.97;
      for (int k = 0; k < NC; k++) { row[k] = (float)log(0.03 / (NC - 1)); }
      row[codes[i]] = (float)log(p);
      if (weak && weak[i] > 0) { row[alt[i]] = (float)log(0.97 - p); }
    }
  }
  return r;
}

static gboolean codes_are(const char *text, gboolean lead, const guint8 *want, guint wn) {
  guint8 c[40];
  const guint n = skim_drtty_ita2_codes(text, lead, c, 40);
  return n == wn && memcmp(c, want, n) == 0;
}

int main(void) {
  printf("[A] codes\n");
  {
    const guint8 ja[] = { 11, 3, 27, 23, 31, 3, 25, 14 };
    CHECK(codes_are("JA1ABC", FALSE, ja, 8), "JA1ABC = J A FIGS 1 LTRS A B C");
    const guint8 jal[] = { 31, 11, 3, 27, 23, 31, 3, 25, 14 };
    CHECK(codes_are("JA1ABC", TRUE, jal, 9), "with a leading LTRS when asked");
    const guint8 ok[] = { 24, 15, 27, 23, 31, 20, 10, 3, 27, 29, 31, 22 };
    CHECK(codes_are("OK1HRA/P", FALSE, ok, 12), "OK1HRA/P: … FIGS / LTRS P");
    const guint8 d9[] = { 27, 24, 31, 3, 3 };
    CHECK(codes_are("9AA", FALSE, d9, 5), "9AA starts with FIGS");
    guint8 c[40];
    CHECK(skim_drtty_ita2_codes("JA1#", FALSE, c, 40) == 5, "# is a figure (US-TTY)");
    CHECK(skim_drtty_ita2_codes("JA1@", FALSE, c, 40) == 0, "@ is not ITA2");
  }

  printf("[B] the scorer\n");
  guint8 ja[40];
  const guint nja = skim_drtty_ita2_codes("JA1ABC", FALSE, ja, 40);
  {
    guint T;
    float *r = rows_for(ja, nja, NULL, NULL, &T);
    const double s = skim_drtty_kws_score(r, T, "JA1ABC", 0.5, 3.0);
    const double s1 = skim_drtty_kws_score(r, T, "JA1ABD", 0.5, 3.0);
    const double s2 = skim_drtty_kws_score(r, T, "JA2ABC", 0.5, 3.0);
    const double s3 = skim_drtty_kws_score(r, T, "JAQABC", 0.5, 3.0);
    printf("       JA1ABC %.1f, JA1ABD %.1f, JA2ABC %.1f, JAQABC %.1f\n", s, s1, s2, s3);
    CHECK(s - s1 > 5 && s - s2 > 5, "the call sent beats a neighbour by > 5 nats");
    CHECK(s - s3 > 5, "… and its lost-shift reading JAQABC");
    g_free(r);
    /* glued: TEST then the call, no gap */
    guint8 g[40];
    const guint ng = skim_drtty_ita2_codes("TESTJA1ABC", FALSE, g, 40);
    r = rows_for(g, ng, NULL, NULL, &T);
    const double sg = skim_drtty_kws_score(r, T, "JA1ABC", 0.5, 3.0);
    const double sg1 = skim_drtty_kws_score(r, T, "JA1ABD", 0.5, 3.0);
    CHECK(isfinite(sg) && sg - sg1 > 5, "found inside TESTJA1ABC (%.1f against %.1f)", sg, sg1);
    g_free(r);
    /* the FIGS lost: J A 1(=Q's code) LTRS A B C */
    guint8 lost[40];
    guint nl = 0;
    for (guint i = 0; i < nja; i++) { if (ja[i] != SKIM_DRTTY_FIGS) { lost[nl++] = ja[i]; } }
    r = rows_for(lost, nl, NULL, NULL, &T);
    const double sl = skim_drtty_kws_score(r, T, "JA1ABC", 0.5, 3.0);
    const double sw = skim_drtty_kws_score(r, T, "JA1ABD", 0.5, 3.0);
    printf("       FIGS lost: JA1ABC %.1f (clean %.1f), JA1ABD %.1f\n", sl, s, sw);
    CHECK(fabs((s - sl) - 3.0) < 1.0, "a lost FIGS costs the call its 3 nats (%.1f)", s - sl);
    CHECK(sl - sw > 5, "… and still beats a wrong call");
    g_free(r);
  }

  printf("[C] other-shift readings\n");
  {
    char alt[8][16];
    const guint n = skim_drtty_other_shift("JAQABC", alt, 8);
    gboolean has = FALSE;
    for (guint i = 0; i < n; i++) { has |= strcmp(alt[i], "JA1ABC") == 0; }
    CHECK(has, "JAQABC → JA1ABC among %u", n);
    const guint m = skim_drtty_other_shift("OK1HRA", alt, 8);
    has = FALSE;
    for (guint i = 0; i < m; i++) { has |= strcmp(alt[i], "OKQHRA") == 0; }
    CHECK(has, "OK1HRA → OKQHRA (the digit read as its letter)");
  }

  printf("[D] the reader\n");
  {
    char *dir = g_dir_make_tmp("drtty-XXXXXX", NULL);
    char *scp = g_build_filename(dir, "master.scp", NULL);
    g_file_set_contents(scp, "# test\nJA1ABC\nJA1ABD\nOK1HRA\nOK1HXA\nDL5XYZ\n", -1, NULL);
    GError *err = NULL;
    CHECK(skim_callsign_dict_load(scp, &err), "the test dictionary loads");
    g_clear_error(&err);
    SkimDrttyCallreadConfig cfg;
    skim_drtty_callread_config_default(&cfg);
    SkimDrttyCallreadResult res;
    guint T;
    /* FIGS lost: the text reads JAQABC */
    guint8 lost[40];
    guint nl = 0;
    for (guint i = 0; i < nja; i++) { if (ja[i] != SKIM_DRTTY_FIGS) { lost[nl++] = ja[i]; } }
    float *r = rows_for(lost, nl, NULL, NULL, &T);
    const gboolean f1 = skim_drtty_callread(&cfg, r, T, "JAQABC", &res);
    CHECK(f1 && strcmp(res.call, "JA1ABC") == 0, "JAQABC (FIGS lost) reads JA1ABC (margin %.1f, %u candidates)",
          res.margin, res.candidates);
    g_free(r);
    /* the text says OK1HZA (not known), the rows hold a clear R: OK1HRA */
    guint8 ok[40];
    const guint nok = skim_drtty_ita2_codes("OK1HRA", FALSE, ok, 40);
    r = rows_for(ok, nok, NULL, NULL, &T);
    const gboolean f2 = skim_drtty_callread(&cfg, r, T, "OK1HZA", &res);
    CHECK(f2 && strcmp(res.call, "OK1HRA") == 0, "OK1HZA on rows of a clear R gives OK1HRA (margin %.1f)", res.margin);
    g_free(r);
    /* a near tie (X 0.55, R 0.42): no correction either way */
    double weak[40] = { 0 };
    guint8 alt[40] = { 0 };
    guint8 okx[40];
    const guint nx = skim_drtty_ita2_codes("OK1HXA", FALSE, okx, 40);
    for (guint i = 0; i < nx; i++) { if (okx[i] == 29) { weak[i] = 0.55; alt[i] = 10; } }
    r = rows_for(okx, nx, weak, alt, &T);
    const gboolean f2b = skim_drtty_callread(&cfg, r, T, "OK1HXA", &res);
    CHECK(!f2b, "a near tie between X and R is left as read");
    g_free(r);
    /* a call MASTER.SCP lacks */
    guint8 zz[40];
    const guint nz = skim_drtty_ita2_codes("ZZ9ZZZ", FALSE, zz, 40);
    r = rows_for(zz, nz, NULL, NULL, &T);
    const gboolean f3 = skim_drtty_callread(&cfg, r, T, "ZZ9ZZZ", &res);
    CHECK(!f3, "a call MASTER.SCP lacks is never written");
    g_free(r);
    /* a reading MASTER.SCP knows stands, even with a shorter call in it
     * (JA1ABC, JA1AB both known; the C read weak) */
    {
      char *scp2 = g_build_filename(dir, "m2.scp", NULL);
      g_file_set_contents(scp2, "JA1ABC\nJA1AB\n", -1, NULL);
      skim_callsign_dict_load(scp2, NULL);
      double wk[40] = { 0 };
      guint8 al[40] = { 0 };
      wk[nja - 1] = 0.35;
      al[nja - 1] = BL;
      float *r2 = rows_for(ja, nja, wk, al, &T);
      const gboolean f5 = skim_drtty_callread(&cfg, r2, T, "JA1ABC", &res);
      CHECK(!f5, "JA1ABC read (known) is not cut to the known JA1AB");
      g_free(r2);
      g_unlink(scp2);
      g_free(scp2);
      skim_callsign_dict_load(scp, NULL);
    }
    /* a clean dictionary call stands */
    r = rows_for(ja, nja, NULL, NULL, &T);
    const gboolean f4 = skim_drtty_callread(&cfg, r, T, "JA1ABC", &res);
    CHECK(!f4, "a clean JA1ABC stands (no correction)");
    g_free(r);
    g_unlink(scp);
    g_rmdir(dir);
    g_free(scp);
    g_free(dir);
  }
  printf(g_fail ? "drtty-callread: %d FAILED\n" : "drtty-callread: all passed\n", g_fail);
  return g_fail ? 1 : 0;
}
