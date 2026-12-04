/*
 * ionospotter-voacap-test — the VOACAP prediction (headless/voacap.h): the
 * locator, the input card, the output parser on a real voacapl output
 * (tests/voacap/, ZD7 → JO60wa, December 2026, SSN 50), NOAA's SSN file;
 * with the system's voacapl (PATH, or SKIM_VOACAPL) also the card run
 * against that output, and the whole thread — every DXCC, the SSN from a
 * file:// stand-in for NOAA, the JSON the page reads, the kept prediction
 * read back after a restart. Without voacapl those are skipped (said so).
 *
 * ionospotter-voacap-test FIXTURE.out
 * ionospotter-voacap-test --card   the fixture's input (voacapl makes the .out)
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <utime.h>

#include "headless/dxcc.h"
#include "headless/voacap.h"

static int fails, checks;
static void check(const char *what, int ok) {
  checks++;
  if (!ok) { fails++; }
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

#define ZD7_LAT (-15.95)
#define ZD7_LON (-5.70)

static const SkimHdVoacapConfig CFG = {
  .locator = "JO60WA", .power_w = 100, .gain_dbi = 0, .noise_dbw = 145, .min_angle = 3, .req_snr = 24, .ssn = 50,
};

static void parts(const char *fixture, SkimHdVoacapPath *fx) {
  printf("== the locator\n");
  double la = 0, lo = 0;
  check("JO60WA → 50.02 N 13.88 E", skim_hd_voacap_locator("JO60WA", &la, &lo) && fabs(la - 50.0208) < 0.001 &&
                                     fabs(lo - 13.875) < 0.001);
  check("JO60 → its square's centre 50.5 N 13.0 E", skim_hd_voacap_locator("jo60", &la, &lo) && la == 50.5 && lo == 13.0);
  check("JO6 and ZZ00 are no locators", !skim_hd_voacap_locator("JO6", &la, &lo) && !skim_hd_voacap_locator("ZZ00", &la, &lo));

  printf("== the card\n");
  double rla = 0, rlo = 0;
  skim_hd_voacap_locator(CFG.locator, &rla, &rlo);
  char *card = skim_hd_voacap_card("ZD7", ZD7_LAT, ZD7_LON, rla, rlo, &CFG, 2026, 12, 50, SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_MEDIUM));
  check("CIRCUIT: ZD7 transmits, JO60WA receives",
        strstr(card, "\nCIRCUIT   15.95S     5.70W    50.02N    13.88E  S     0\n") != NULL);
  check("SYSTEM: noise 145, 3°, 90 %, 24 dB", strstr(card, "\nSYSTEM       1. 145. 3.00  90. 24.0 3.00 0.10\n") != NULL);
  check("FREQUENCY: the ten bands",
        strstr(card, "\nFREQUENCY  1.83 3.53 5.36 7.0310.1214.0318.0821.0324.9028.03 0.00\n") != NULL);
  check("ANTENNA: isotropic, 100 W at the transmitter",
        strstr(card, "\nANTENNA       1    1    2   30     0.000[default/isotrope     ]  0.0    0.1000\n") != NULL);
  check("MONTH, SUNSPOT, METHOD 30", strstr(card, "\nMONTH      202612.00\nSUNSPOT    50.0\n") &&
                                      g_str_has_suffix(card, "METHOD       30    0\nEXECUTE\nQUIT\n"));
  g_free(card);
  /* the long path and the station sizes (Dan, 2026-12-04) */
  card = skim_hd_voacap_card("ZD7", ZD7_LAT, ZD7_LON, rla, rlo, &CFG, 2026, 12, 50, SKIM_HD_VOACAP_V(1, SKIM_HD_VOACAP_BIG));
  check("the long path: CIRCUIT L 1, a big station 10 dB over (1 kW)",
        strstr(card, "\nCIRCUIT   15.95S     5.70W    50.02N    13.88E  L     1\n") &&
        strstr(card, "isotrope     ]  0.0    1.0000\n"));
  g_free(card);
  card = skim_hd_voacap_card("ZD7", ZD7_LAT, ZD7_LON, rla, rlo, &CFG, 2026, 12, 50, SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_SMALL));
  check("a small station 10 dB under (10 W), the short path", strstr(card, "13.88E  S     0\n") &&
        strstr(card, "isotrope     ]  0.0    0.0100\n"));
  g_free(card);
  check("the variants: sp/m by default, lp+s, nonsense = sp/m",
        skim_hd_voacap_variant(NULL, NULL) == SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_MEDIUM) &&
        skim_hd_voacap_variant("lp", "s") == SKIM_HD_VOACAP_V(1, SKIM_HD_VOACAP_SMALL) &&
        skim_hd_voacap_variant("x", "huge") == SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_MEDIUM));
  SkimHdVoacapConfig odd = CFG;
  odd.gain_dbi = 3;
  card = skim_hd_voacap_card("A\tB", -1.5, 179.25, 0, 0, &odd, 2027, 1, 123.4, SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_MEDIUM));
  check("the gain is in the power (100 W + 3 dBi = 0.1995 kW)", strstr(card, "  0.0    0.1995\n") != NULL);
  check("south and west, a control character blanked", strstr(card, "CIRCUIT    1.50S   179.25E") && strstr(card, "LABEL     A B"));
  check("the month and SSN", strstr(card, "MONTH      2027 1.00\n") && strstr(card, "SUNSPOT   123.4\n"));
  g_free(card);

  printf("== the parser (a real voacapl output)\n");
  char *out = NULL;
  check("the fixture is there", g_file_get_contents(fixture, &out, NULL, NULL));
  check("it holds a prediction", skim_hd_voacap_parse(out, fx));
  /* field 0 of a row is at the hour's MUF, the bands after it: 01 UTC 30 m REL
   * 0.62 SNR 29, 20 m 0.35 / 19, MUF 13.6; 12 UTC 15 m 0.14 / 16, 12 m 0.33 / 20,
   * 10 m 0.22 / 13, MUF 26.8 */
  check("01 UTC 30 m: REL 62 %, SNR 29 dB", fx->rel[4][1] == 62 && fx->snr[4][1] == 29);
  check("01 UTC 20 m: REL 35 %, SNR 19 dB", fx->rel[5][1] == 35 && fx->snr[5][1] == 19);
  check("01 UTC MUF 13.6 MHz", fx->muf10[1] == 136);
  check("12 UTC 15 m: REL 14 %, SNR 16 dB", fx->rel[7][12] == 14 && fx->snr[7][12] == 16);
  check("12 UTC 12 m: REL 33 %, SNR 20 dB", fx->rel[8][12] == 33 && fx->snr[8][12] == 20);
  check("12 UTC 10 m: REL 22 %, SNR 13 dB", fx->rel[9][12] == 22 && fx->snr[9][12] == 13);
  check("12 UTC 160 m: REL 0, SNR −840 clamped to −128", fx->rel[0][12] == 0 && fx->snr[0][12] == -128);
  gboolean all = TRUE;
  for (int b = 0; b < SKIM_HD_VOACAP_NB; b++) {
    for (int h = 0; h < 24; h++) { all = all && fx->rel[b][h] <= 100; }
  }
  check("every band and hour has a REL", all);
  /* hour 24 of VOACAP is 00 UTC */
  check("VOACAP's hour 24 is 00 UTC", fx->muf10[0] > 0);
  SkimHdVoacapPath none;
  check("nothing parsed from nothing", !skim_hd_voacap_parse("no prediction here\n", &none) && none.rel[0][0] == 255);
  g_free(out);

  printf("== NOAA's predicted SSN\n");
  const char *js = "[{\"time-tag\": \"2026-11\", \"predicted_ssn\": 80.6, \"high_ssn\": 90.0},"
                   " {\"time-tag\": \"2026-12\", \"predicted_ssn\": 80.9, \"high25_ssn\": 86.8}]";
  check("2026-12 → 80.9", fabs(skim_hd_voacap_ssn_from_json(js, 2026, 12) - 80.9) < 1e-9);
  check("2027-01 → none", skim_hd_voacap_ssn_from_json(js, 2027, 1) < 0);
  check("an error page → none", skim_hd_voacap_ssn_from_json("<html>503</html>", 2026, 12) < 0);

  printf("== the SSN without the internet\n");
  char *dir = g_dir_make_tmp("voacap-ssn-XXXXXX", NULL);
  char *kept = g_build_filename(dir, "ssn.json", NULL);
  const char *gone = "file:///nonexistent/ionospotter-noaa.json";   /* NOAA out of reach */
  char from[12], *why = NULL;
  /* the release's file (data/): its last month and that month's SSN */
  GBytes *res = g_resources_lookup_data("/ionospotter/data/swpc-predicted-solar-cycle.json", 0, NULL);
  char *bj = res ? g_strndup(g_bytes_get_data(res, NULL), g_bytes_get_size(res)) : NULL;
  if (res) { g_bytes_unref(res); }
  int by = 0, bm = 0;
  for (const char *t = bj; t && (t = strstr(t, "\"time-tag\": \"")); t += 13) { sscanf(t + 13, "%d-%d", &by, &bm); }
  const double bv = skim_hd_voacap_ssn_from_json(bj, by, bm);
  g_free(bj);
  char *what = g_strdup_printf("the release's NOAA file is built in (to %04d-%02d: SSN %.1f)", by, bm, bv);
  check(what, by >= 2026 && bv >= 0);
  g_free(what);
  /* nothing kept: the one built in */
  double v = skim_hd_voacap_ssn(dir, gone, by, bm, from, sizeof(from), &why);
  check("nothing kept, NOAA away: the SSN built in", fabs(v - bv) < 1e-9 && strcmp(from, "builtin") == 0 && !why);
  check("… and nothing written", !g_file_test(kept, G_FILE_TEST_EXISTS));
  /* a month the built-in file does not reach: none, and why */
  v = skim_hd_voacap_ssn(dir, gone, 2099, 1, from, sizeof(from), &why);
  check("a month nothing lists: none, the reason given", v < 0 && why && strstr(why, "2099-01"));
  g_free(why);
  why = NULL;
  /* kept and fresh: taken, NOAA not asked */
  g_file_set_contents(kept, "[{\"time-tag\": \"2026-12\", \"predicted_ssn\": 77.7}]", -1, NULL);
  v = skim_hd_voacap_ssn(dir, gone, 2026, 12, from, sizeof(from), &why);
  check("kept this month: 77.7, NOAA's", fabs(v - 77.7) < 1e-9 && strcmp(from, "noaa") == 0);
  /* kept but 30 days old, NOAA away: the kept one stays (not the built-in) */
  const gint64 old = g_get_real_time() / G_USEC_PER_SEC - 30 * 86400;
  struct utimbuf ut = { (time_t)old, (time_t)old };
  g_utime(kept, &ut);
  v = skim_hd_voacap_ssn(dir, gone, 2026, 12, from, sizeof(from), &why);
  check("kept 30 days ago, NOAA away: the kept 77.7 stays", fabs(v - 77.7) < 1e-9 && strcmp(from, "noaa") == 0 && !why);
  /* kept without the month, NOAA away: the built-in */
  v = skim_hd_voacap_ssn(dir, gone, by, bm, from, sizeof(from), &why);
  check("kept without the month, NOAA away: the built-in", fabs(v - bv) < 1e-9 && strcmp(from, "builtin") == 0);
  /* NOAA back: fetched and kept */
  char *noaa = g_build_filename(dir, "noaa.json", NULL), *url = g_strconcat("file://", noaa, NULL);
  g_file_set_contents(noaa, "[{\"time-tag\": \"2027-06\", \"predicted_ssn\": 66.6}]", -1, NULL);
  v = skim_hd_voacap_ssn(dir, url, 2027, 6, from, sizeof(from), &why);
  char *k2 = NULL;
  g_file_get_contents(kept, &k2, NULL, NULL);
  check("NOAA back: fetched (66.6) and kept", fabs(v - 66.6) < 1e-9 && k2 && strstr(k2, "66.6"));
  g_free(k2);
  g_unlink(noaa);
  g_unlink(kept);
  g_rmdir(dir);
  g_free(url);
  g_free(noaa);
  g_free(kept);
  g_free(dir);
}

/* the card run by the system's voacapl gives the fixture's numbers */
static void card_run(const char *exe, const SkimHdVoacapPath *fx) {
  printf("== the card through voacapl (%s)\n", exe);
  char *dir = g_dir_make_tmp("voacap-test-XXXXXX", NULL);
  double rla = 0, rlo = 0;
  skim_hd_voacap_locator(CFG.locator, &rla, &rlo);
  char *card = skim_hd_voacap_card("ZD7", ZD7_LAT, ZD7_LON, rla, rlo, &CFG, 2026, 12, 50, SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_MEDIUM));
  char *in = g_build_filename(dir, "voacapx.dat", NULL), *res = g_build_filename(dir, "voacapx.out", NULL);
  g_file_set_contents(in, card, -1, NULL);
  char *rd = g_strdup_printf("--run-dir=%s", dir);
  const char *argv[] = { exe, "-s", rd, "/usr/share/voacapl/itshfbc", "voacapx.dat", "voacapx.out", NULL };
  int status = -1;
  g_spawn_sync(dir, (char **)argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
               NULL, NULL, &status, NULL);
  char *out = NULL;
  SkimHdVoacapPath p;
  const gboolean ok = g_file_get_contents(res, &out, NULL, NULL) && skim_hd_voacap_parse(out, &p);
  check("voacapl runs the card", ok);
  /* the fixture was made from this card (--card): the same numbers */
  int worst = 0;
  for (int b = 0; ok && b < SKIM_HD_VOACAP_NB; b++) {
    for (int h = 0; h < 24; h++) { worst = MAX(worst, abs((int)p.rel[b][h] - (int)fx->rel[b][h])); }
  }
  char *what = g_strdup_printf("REL as the fixture's, every band and hour (worst %d %%)", worst);
  check(what, ok && worst == 0);
  g_free(what);
  g_free(out);
  g_unlink(in);
  g_unlink(res);
  char *g1 = g_build_filename(dir, "gain01.dat", NULL), *g2 = g_build_filename(dir, "gain02.dat", NULL);
  g_unlink(g1);
  g_unlink(g2);
  g_rmdir(dir);
  g_free(g1);
  g_free(g2);
  g_free(rd);
  g_free(in);
  g_free(res);
  g_free(card);
  g_free(dir);
}

static gboolean wait_on(SkimHdVoacap *v, double secs) {
  const gint64 end = g_get_monotonic_time() + (gint64)(secs * G_USEC_PER_SEC);
  while (g_get_monotonic_time() < end) {
    char *s = skim_hd_voacap_status_json(v);
    const gboolean on = strstr(s, "\"on\":true") != NULL;
    g_free(s);
    if (on) { return TRUE; }
    g_usleep(100000);
  }
  return FALSE;
}

static void rm_tree(const char *path) {
  GDir *d = g_dir_open(path, 0, NULL);
  if (d) {
    const char *n;
    while ((n = g_dir_read_name(d))) {
      char *p = g_build_filename(path, n, NULL);
      if (g_file_test(p, G_FILE_TEST_IS_DIR)) { rm_tree(p); }
      else { g_unlink(p); }
      g_free(p);
    }
    g_dir_close(d);
  }
  g_rmdir(path);
}

static void whole(const char *exe) {
  printf("== the thread: every DXCC, NOAA's SSN from a file\n");
  check("the map's DXCC list", skim_hd_dxcc_count() > 300);
  char *state = g_dir_make_tmp("voacap-state-XXXXXX", NULL);
  GDateTime *now = g_date_time_new_now_utc();
  char *js = g_strdup_printf("[{\"time-tag\": \"%04d-%02d\", \"predicted_ssn\": 77.7}]",
                             g_date_time_get_year(now), g_date_time_get_month(now));
  g_date_time_unref(now);
  char *jsf = g_build_filename(state, "noaa.json", NULL);
  g_file_set_contents(jsf, js, -1, NULL);
  char *url = g_strconcat("file://", jsf, NULL);
  SkimHdVoacapConfig c = CFG;
  g_strlcpy(c.locator, "JN79SS", sizeof(c.locator));   /* 17 km from the OK label's point */
  c.ssn = -1;
  c.state_dir = state;
  c.voacapl = exe;
  c.ssn_url = url;
  c.delay_s = 0;
  const gint64 t0 = g_get_monotonic_time();
  SkimHdVoacap *v = skim_hd_voacap_new(&c);
  const gboolean on = wait_on(v, 300);
  const double took = (g_get_monotonic_time() - t0) / 1e6;
  char *what = g_strdup_printf("computed (%.1f s)", took);
  check(what, on);
  g_free(what);
  char *s = skim_hd_voacap_status_json(v);
  check("status: NOAA's SSN 77.7", strstr(s, "\"ssn\":77.7,\"ssn_from\":\"noaa\"") != NULL);
  g_free(s);
  char *layer = skim_hd_voacap_json(v, "20m", 12, NULL, -1);
  check("the map's layer: 20 m at 12 UTC, ZD7 in it", g_str_has_prefix(layer, "{\"band\":\"20m\",\"hour\":12,") &&
                                                      strstr(layer, "[\"ZD7\",") != NULL);
  check("a band's second segment is the band", ({ char *l2 = skim_hd_voacap_json(v, "80m-2", 3, NULL, -1);
                                                  gboolean k = g_str_has_prefix(l2, "{\"band\":\"80m\",\"hour\":3,");
                                                  g_free(l2); k; }));
  char *one = skim_hd_voacap_json(v, NULL, -1, "ZD7", -1);
  check("a DXCC's day: 10 bands × 24 hours, the MUF", g_str_has_prefix(one, "{\"p\":\"ZD7\",\"name\":") &&
                                                       strstr(one, "\"rel\":[[") && strstr(one, "\"muf\":["));
  char *lp = skim_hd_voacap_json(v, NULL, -1, "ZD7", SKIM_HD_VOACAP_V(1, SKIM_HD_VOACAP_MEDIUM));
  char *big = skim_hd_voacap_json(v, NULL, -1, "ZD7", SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_BIG));
  check("the default is the short path, a medium station", strstr(one, "\"path\":\"sp\",\"size\":\"m\"") != NULL);
  check("the long path: its own day", strstr(lp, "\"path\":\"lp\",\"size\":\"m\"") && strcmp(strstr(lp, "\"rel\""), strstr(one, "\"rel\"")) != 0);
  check("a big station: its own day", strstr(big, "\"size\":\"b\"") && strcmp(strstr(big, "\"rel\""), strstr(one, "\"rel\"")) != 0);
  g_free(lp);
  g_free(big);
  check("an unknown DXCC", ({ char *u = skim_hd_voacap_json(v, NULL, -1, "QQ9", -1);
                              gboolean k = strstr(u, "no such DXCC") != NULL; g_free(u); k; }));
  check("the home DXCC under 100 km is no path: its day is empty", ({ char *u = skim_hd_voacap_json(v, NULL, -1, "OK", -1);
                              gboolean k = strstr(u, "\"near\":true") && strstr(u, "\"rel\":[[null"); g_free(u); k; }));
  g_free(layer);
  skim_hd_voacap_free(v);

  printf("== after a restart: the kept prediction, no run\n");
  g_unlink(jsf);                                 /* NOAA away: ssn.json kept */
  char *pred = g_build_filename(state, "voacap", "pred.bin", NULL);
  check("pred.bin kept", g_file_test(pred, G_FILE_TEST_EXISTS));
  c.voacapl = "/bin/false";                      /* a run would fail */
  const gint64 t1 = g_get_monotonic_time();
  v = skim_hd_voacap_new(&c);
  const gboolean back = wait_on(v, 20);
  what = g_strdup_printf("back from pred.bin (%.2f s)", (g_get_monotonic_time() - t1) / 1e6);
  check(what, back);
  g_free(what);
  char *again = skim_hd_voacap_json(v, NULL, -1, "ZD7", -1);
  check("the same day for ZD7", strcmp(again, one) == 0);
  g_free(again);
  skim_hd_voacap_free(v);

  printf("== another SSN: computed again (and fails here: /bin/false)\n");
  c.ssn = 120;
  v = skim_hd_voacap_new(&c);
  /* 342 failed runs: seconds, longer on a loaded machine (the gates in parallel) */
  gboolean said = FALSE;
  for (int i = 0; i < 1200 && !said; i++) {
    s = skim_hd_voacap_status_json(v);
    said = strstr(s, "\"on\":false") && strstr(s, "voacapl failed");
    g_free(s);
    if (!said) { g_usleep(100000); }
  }
  check("no prediction, the reason given", said);
  skim_hd_voacap_free(v);
  g_free(one);
  g_free(pred);
  g_free(url);
  g_free(jsf);
  g_free(js);
  rm_tree(state);
  g_free(state);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s FIXTURE.out\n", argv[0]);
    return 2;
  }
  if (strcmp(argv[1], "--card") == 0) {           /* the fixture's card */
    double rla = 0, rlo = 0;
    skim_hd_voacap_locator(CFG.locator, &rla, &rlo);
    char *card = skim_hd_voacap_card("ZD7", ZD7_LAT, ZD7_LON, rla, rlo, &CFG, 2026, 12, 50, SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_MEDIUM));
    fputs(card, stdout);
    g_free(card);
    return 0;
  }
  SkimHdVoacapPath fx;
  parts(argv[1], &fx);
  const char *env = g_getenv("SKIM_VOACAPL");
  char *exe = env ? g_strdup(env) : g_find_program_in_path("voacapl");
  if (exe && g_file_test("/usr/share/voacapl/itshfbc", G_FILE_TEST_IS_DIR)) {
    card_run(exe, &fx);
    whole(exe);
  } else {
    printf("== voacapl is not installed: the runs are skipped (sudo apt install voacapl)\n");
  }
  g_free(exe);
  printf("%d of %d checks failed\n", fails, checks);
  return fails ? 1 : 0;
}
