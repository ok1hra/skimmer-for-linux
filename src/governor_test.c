/*
 * skimmer-governor-test — what decodes when (src/headless/governor.h).
 *
 * Adaptive RTTY: on at the start and tested at once (the partial minute of
 * the start not counted); a test at or under the limit turns it off until
 * the next full hour, over it keeps it on; each full hour tests again, on or
 * off; without rtty_adaptive it is always on and says nothing.
 * The thermal guard: pauses, returns, and the rotation (a paused band
 * tested in place of the weakest, the two swapped when it spots more).
 * The v4 load guard: late minutes pause the quietest v4 band, one stays,
 * calm minutes bring them back last-in first-out, v3 bands never go.
 * Two guards side by side (the CPU's, the FPGA's): a band off elsewhere is
 * not picked — the next quietest is.
 * The idle guard: bands without a spot for after_min parked (one stays),
 * tested every probe_every_min for probe_min, kept on when they spotted.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "headless/governor.h"

static int fails, checks;
static void check(const char *what, int ok) {
  checks++;
  if (!ok) { fails++; }
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

static void quiet(const gchar *d, GLogLevelFlags l, const gchar *m, gpointer u) {
  (void)d; (void)l; (void)u;
  if (g_getenv("GOVERNOR_VERBOSE")) { printf("    | %s\n", m); }
}

/* 13:57 UTC on some day, in unix minutes */
#define DAY (gint64)(29400000 / 1440 * 1440)
#define AT(h, m) (DAY + (h) * 60 + (m))

static void rtty(void) {
  printf("adaptive RTTY\n");
  SkimHdGovernorConfig c = { .rtty_adaptive = TRUE, .rtty_spots = 100, .rtty_minutes = 2 };
  SkimHdGovernor *g = skim_hd_governor_new(&c, AT(13, 37));       /* start at 13:37:xx */
  check("on at the start", skim_hd_governor_rtty_on(g));
  /* 13:37 is partial: its 500 spots do not count; 13:38 + 13:39 = 60 */
  check("the start's partial minute: no change", !skim_hd_governor_minute(g, AT(13, 37), 500, NULL));
  check("first test minute: still on", !skim_hd_governor_minute(g, AT(13, 38), 30, NULL));
  check("test of 60 ≤ 100 ends: changed", skim_hd_governor_minute(g, AT(13, 39), 30, NULL));
  check("… off", !skim_hd_governor_rtty_on(g));
  GString *j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  check("status says off, last 60, until 14:00",
        strstr(j->str, "\"state\":\"off\"") && strstr(j->str, "\"last\":60") &&
        strstr(j->str, g_strdup_printf("\"until\":%" G_GINT64_FORMAT, AT(14, 0) * 60)));
  g_string_free(j, TRUE);
  for (int m = 40; m < 59; m++) { skim_hd_governor_minute(g, AT(13, m), 0, NULL); }
  check("off through the hour", !skim_hd_governor_rtty_on(g));
  check("13:59 ends: the full hour turns it on", skim_hd_governor_minute(g, AT(13, 59), 0, NULL));
  check("… on at 14:00", skim_hd_governor_rtty_on(g));
  check("14:00 counted", !skim_hd_governor_minute(g, AT(14, 0), 80, NULL));
  check("14:01: 80 + 21 = 101 > 100 — stays on (no change)", !skim_hd_governor_minute(g, AT(14, 1), 21, NULL));
  check("… on: a contest", skim_hd_governor_rtty_on(g));
  for (int m = 2; m < 59; m++) { skim_hd_governor_minute(g, AT(14, m), 0, NULL); }
  skim_hd_governor_minute(g, AT(14, 59), 0, NULL);                         /* 15:00: test */
  check("15:00 tests while on (still on)", skim_hd_governor_rtty_on(g));
  skim_hd_governor_minute(g, AT(15, 0), 50, NULL);
  check("15:00–15:01: exactly 100 is no contest — off",
        skim_hd_governor_minute(g, AT(15, 1), 50, NULL) && !skim_hd_governor_rtty_on(g));
  skim_hd_governor_free(g);

  /* a test that ends on a full hour starts the next one right away */
  g = skim_hd_governor_new(&c, AT(15, 57));
  skim_hd_governor_minute(g, AT(15, 57), 0, NULL);
  skim_hd_governor_minute(g, AT(15, 58), 0, NULL);
  skim_hd_governor_minute(g, AT(15, 59), 0, NULL);                         /* decides, 16:00 */
  check("a test deciding at the full hour: tests again at once (on)", skim_hd_governor_rtty_on(g));
  skim_hd_governor_free(g);

  /* off: always on, no status */
  SkimHdGovernorConfig off = { .rtty_adaptive = FALSE, .rtty_spots = 100, .rtty_minutes = 2 };
  g = skim_hd_governor_new(&off, AT(10, 0));
  gboolean changed = FALSE;
  for (int m = 0; m < 180; m++) { changed |= skim_hd_governor_minute(g, AT(10, m), 0, NULL); }
  j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  check("without rtty_adaptive: always on, never a change, no status",
        skim_hd_governor_rtty_on(g) && !changed && j->len == 0);
  g_string_free(j, TRUE);
  skim_hd_governor_free(g);
}

/* the guard's clock: a second at a time, temp °C, `secs` long; TRUE when any
 * second changed something */
static gint64 now;
static gboolean run(SkimHdGovernor *g, double temp, int secs) {
  gboolean ch = FALSE;
  for (int k = 0; k < secs; k++) { ch |= skim_hd_governor_temp(g, ++now, temp); }
  return ch;
}
static guint shed_count(SkimHdGovernor *g, guint nb) {
  guint n = 0;
  for (guint i = 0; i < nb; i++) { n += skim_hd_governor_band_shed(g, i); }
  return n;
}

static void thermal(void) {
  printf("thermal guard\n");
  SkimHdGovernorConfig c = { .thermal = TRUE, .limit_c = 85, .average_min = 5, .restore_margin_c = 3 };
  SkimHdGovernor *g = skim_hd_governor_new(&c, AT(10, 0));
  const char *names[] = { "80m", "40m", "20m", "15m" };
  const gboolean can[] = { TRUE, TRUE, TRUE, FALSE };             /* 15m: a worker's */
  skim_hd_governor_set_bands(g, 4, names, can);
  /* the last 30 min: 40m quietest, then 80m; 15m (a worker's) quieter still */
  const guint spots[] = { 20, 5, 90, 0 };
  for (int m = 0; m < 30; m++) { skim_hd_governor_minute(g, AT(10, m), 0, spots); }
  now = AT(10, 30) * 60;
  check("a minute of readings before there is a mean",
        !run(g, 70, 59) && isnan(skim_hd_governor_mean_c(g)) && !run(g, 70, 1) &&
        skim_hd_governor_mean_c(g) == 70);
  run(g, 70, 300 - 60);                                          /* a full 5-min window */
  /* a burst: 100 °C for 60 s moves the mean to 76 — nothing happens */
  check("a one-minute burst to 100 °C: nothing paused", !run(g, 100, 60) && !shed_count(g, 4));
  run(g, 70, 300);
  /* hot: 90 °C from now; the 5-min mean is over 85 from the 226th s, then
   * 3 min of the last 5 */
  check("hot, but not yet 3 min over the limit: nothing", !run(g, 90, 225 + 179) && !shed_count(g, 4));
  check("3 min over the limit: a band paused", run(g, 90, 1) && shed_count(g, 4) == 1);
  check("… 40m, the fewest spots (not the worker's 15m)",
        skim_hd_governor_band_shed(g, 1) && !skim_hd_governor_band_shed(g, 3));
  /* still hot: the next one 10 min later, not sooner */
  check("still hot: nothing more for 10 min", !run(g, 90, 599) && shed_count(g, 4) == 1);
  check("10 min on, still hot: 80m paused too", run(g, 90, 1) && skim_hd_governor_band_shed(g, 0));
  GString *j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  check("status: hot, 40m with its drop (none: 90 → 90), 80m", strstr(j->str, "\"state\":\"hot\"") &&
        strstr(j->str, "\"band\":\"40m\"") && strstr(j->str, "\"drop_c\":0.0") &&
        strstr(j->str, "\"band\":\"80m\""));
  g_string_free(j, TRUE);
  check("10 min more, still hot: one band always stays (20m)",
        !run(g, 90, 1200) && shed_count(g, 4) == 2 && !skim_hd_governor_band_shed(g, 2));
  /* cooling: 80m's drop measured 10 min after it was paused was 0 → 5 °C;
   * it needs ≤ 85 − 5 − 3 = 77 °C held for 20 min */
  run(g, 78, 600);
  check("78 °C (under the limit, not by 8 °C): nothing comes back", !run(g, 78, 1500) && shed_count(g, 4) == 2);
  /* 72 °C: the mean is ≤ 77 from the 50th s */
  check("≤ 77 °C for 20 min: not yet at 19:59", !run(g, 72, 49 + 1200) && shed_count(g, 4) == 2);
  check("… at 20:00 the last paused (80m) is back", run(g, 72, 1) &&
        !skim_hd_governor_band_shed(g, 0) && skim_hd_governor_band_shed(g, 1));
  check("the next one only 20 min later", !run(g, 72, 1199) && run(g, 72, 1) && !shed_count(g, 4));
  skim_hd_governor_free(g);

  /* a band whose pause cut 11 °C needs 85 − 11 − 3 = 71 °C */
  g = skim_hd_governor_new(&c, AT(10, 0));
  skim_hd_governor_set_bands(g, 3, names, can);
  now = AT(10, 30) * 60;
  run(g, 95, 360);                                  /* a mean from 60 s, 5 min over */
  check("one paused", shed_count(g, 3) == 1);
  run(g, 84, 600);                                                /* mean 95 → 84 */
  j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  check("its drop recorded: −11 °C, back at ≤ 71 °C",
        strstr(j->str, "\"drop_c\":11.0") && strstr(j->str, "\"back_at_c\":71.0"));
  g_string_free(j, TRUE);
  run(g, 73, 300 + 1500);
  check("73 °C is not reserve enough for it", shed_count(g, 3) == 1);
  run(g, 70, 1500);                                  /* ≤ 71 from the 200th s */
  check("70 °C for 20 min is", shed_count(g, 3) == 0);
  skim_hd_governor_free(g);

  /* hovering at the limit (the 1-min mean, as hra2 runs it): 90 s at 90 °C,
   * 30 s at 75 — the mean dips under 85 each 2 min, over it most of the
   * time. A dip does not start the count again: 40m at once, 80m 10 min on.
   * (Counted on end, the guard held one band off for good, 2026-11-20.) */
  SkimHdGovernorConfig c1 = { .thermal = TRUE, .limit_c = 85, .average_min = 1, .restore_margin_c = 3 };
  g = skim_hd_governor_new(&c1, AT(10, 0));
  skim_hd_governor_set_bands(g, 4, names, can);
  for (int m = 0; m < 30; m++) { skim_hd_governor_minute(g, AT(10, m), 0, spots); }
  now = AT(10, 30) * 60;
  run(g, 70, 60);
  for (int k = 0; k < 4; k++) { run(g, 90, 90); run(g, 75, 30); }       /* 8 min */
  check("hovering, mostly over: a band paused", shed_count(g, 4) == 1 && skim_hd_governor_band_shed(g, 1));
  for (int k = 0; k < 6; k++) { run(g, 90, 90); run(g, 75, 30); }       /* 12 min more */
  check("… still mostly over 10 min on: the next too", shed_count(g, 4) == 2 && skim_hd_governor_band_shed(g, 0));
  j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  check("status: the seconds over the limit in the last 5 min", strstr(j->str, "\"over_s\":") &&
        strstr(j->str, "\"over_need_s\":180"));
  g_string_free(j, TRUE);
  skim_hd_governor_free(g);
  /* over only briefly: 60 s at 95 °C, 120 s at 70 — the mean is over 85 for
   * well under 3 of each 5 min: nothing */
  g = skim_hd_governor_new(&c1, AT(10, 0));
  skim_hd_governor_set_bands(g, 4, names, can);
  now = AT(10, 30) * 60;
  run(g, 70, 60);
  for (int k = 0; k < 20; k++) { run(g, 95, 60); run(g, 70, 120); }    /* 1 h */
  check("over the limit now and then, mostly under: nothing paused", !shed_count(g, 4));
  skim_hd_governor_free(g);

  /* off: nothing ever, no status */
  SkimHdGovernorConfig off = { .thermal = FALSE, .limit_c = 85, .average_min = 5 };
  g = skim_hd_governor_new(&off, AT(10, 0));
  skim_hd_governor_set_bands(g, 3, names, can);
  j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  check("without [thermal]: never pauses, no status", !run(g, 100, 3600) && !shed_count(g, 3) &&
        j->len == 0 && isnan(skim_hd_governor_mean_c(g)));
  g_string_free(j, TRUE);
  skim_hd_governor_free(g);
}

/* ---- the rotation: a paused band tested in place of the weakest ---------------- */

/* a minute: 60 s at temp, then the minute's spots — a paused band's none */
static gint64 mnow;
static guint want[4];
static gboolean tick(SkimHdGovernor *g, double temp) {
  gboolean ch = run(g, temp, 60);
  guint sp[4];
  for (guint i = 0; i < 4; i++) { sp[i] = skim_hd_governor_band_shed(g, i) ? 0 : want[i]; }
  ch |= skim_hd_governor_minute(g, mnow++, 0, sp);
  return ch;
}
static gboolean has(SkimHdGovernor *g, const char *what) {
  GString *j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  const gboolean ok = strstr(j->str, what) != NULL;
  if (!ok && g_getenv("GOVERNOR_VERBOSE")) { printf("    | %s\n", j->str); }
  g_string_free(j, TRUE);
  return ok;
}
/* 80m 20 spots a minute, 40m 5, 20m 90, 15m (a worker's) 0; hot until 40m
 * is paused, then 84 °C: under the limit, not by enough to bring it back */
static SkimHdGovernor *hot_40m(guint every, guint len) {
  SkimHdGovernorConfig c = { .thermal = TRUE, .limit_c = 85, .average_min = 1,
                             .restore_margin_c = 3, .probe_every_min = every, .probe_min = len };
  mnow = AT(10, 0);
  now = mnow * 60;
  SkimHdGovernor *g = skim_hd_governor_new(&c, mnow);
  const char *names[] = { "80m", "40m", "20m", "15m" };
  const gboolean can[] = { TRUE, TRUE, TRUE, FALSE };
  skim_hd_governor_set_bands(g, 4, names, can);
  want[0] = 20; want[1] = 5; want[2] = 90; want[3] = 0;
  for (int m = 0; m < 30; m++) { tick(g, 70); }
  while (!skim_hd_governor_band_shed(g, 1)) { tick(g, 95); }
  return g;
}
/* minutes until a test starts (-1: none within `max`) */
static int until_test(SkimHdGovernor *g, int max) {
  for (int m = 1; m <= max; m++) {
    if (tick(g, 84)) { return m; }
  }
  return -1;
}

static void rotation(void) {
  printf("thermal guard: the rotation\n");
  SkimHdGovernor *g = hot_40m(30, 5);
  check("40m paused, a test due in 30 min", skim_hd_governor_band_shed(g, 1) && has(g, "\"probe\":null"));
  int m = until_test(g, 40);
  check("the test starts 30 min after the pause", m >= 29 && m <= 30);
  check("… 40m on, 80m (the fewest spots a minute decoding; not the worker's 15m) off",
        !skim_hd_governor_band_shed(g, 1) && skim_hd_governor_band_shed(g, 0) &&
        !skim_hd_governor_band_shed(g, 3));
  check("… status: probe 40m vs 80m at 20.00/min", has(g, "\"probe\":{\"band\":\"40m\",\"vs\":\"80m\"") &&
        has(g, "\"vs_rate\":20.00"));
  /* hot during the test: no pause till it ends */
  gboolean ch = FALSE;
  for (int k = 0; k < 4; k++) { ch |= tick(g, 99); }
  check("hot during the test: nothing paused meanwhile", !ch && !skim_hd_governor_band_shed(g, 2));
  check("5 min: 25 spots = 5/min < 20/min: 40m paused again, 80m back", tick(g, 99) &&
        skim_hd_governor_band_shed(g, 1) && !skim_hd_governor_band_shed(g, 0));
  check("… and, hot, the guard pauses again right after", run(g, 99, 2) && skim_hd_governor_band_shed(g, 0));
  skim_hd_governor_free(g);

  /* the band opened: 40m now 30 a minute */
  g = hot_40m(30, 5);
  want[1] = 30;
  until_test(g, 40);
  for (int k = 0; k < 4; k++) { tick(g, 84); }
  check("40m 30/min > 80m 20/min: they change places", tick(g, 84) &&
        !skim_hd_governor_band_shed(g, 1) && skim_hd_governor_band_shed(g, 0));
  check("… the pause is 80m's now, its drop kept", has(g, "\"band\":\"80m\"") && !has(g, "\"band\":\"40m\"") &&
        has(g, "\"probe\":null"));
  /* 80m waits its 30 min; it is now the quietest of the two, so the test
   * at 20/min loses against 40m's 30 */
  m = until_test(g, 40);
  check("80m tested 30 min later, in place of the weakest: 40m (30/min) < 20m (90/min)",
        m >= 29 && m <= 31 && !skim_hd_governor_band_shed(g, 0) && skim_hd_governor_band_shed(g, 1));
  for (int k = 0; k < 5; k++) { tick(g, 84); }
  check("… 20/min < 30/min: 80m off again", skim_hd_governor_band_shed(g, 0) && !skim_hd_governor_band_shed(g, 1));
  skim_hd_governor_free(g);

  /* two dead bands: one stray spot is no reason to swap */
  g = hot_40m(60, 5);
  want[0] = 0;                                         /* 80m dies after the pause */
  for (int k = 0; k < 30; k++) { tick(g, 84); }        /* … its rate falls to 0 */
  want[1] = 0;
  until_test(g, 40);
  want[1] = 1;                                         /* 40m: 1 spot in the first minute */
  tick(g, 84);
  want[1] = 0;
  for (int k = 0; k < 4; k++) { tick(g, 84); }
  check("1 spot in 5 min vs 0/min: no swap (2 at least)", skim_hd_governor_band_shed(g, 1) &&
        !skim_hd_governor_band_shed(g, 0));
  skim_hd_governor_free(g);

  /* probe_every_min=0: never */
  g = hot_40m(0, 5);
  check("probe_every_min=0: no test in 3 h", until_test(g, 180) < 0 && skim_hd_governor_band_shed(g, 1) &&
        has(g, "\"test_at\":null"));
  skim_hd_governor_free(g);
}

/* the v4 load guard: 4 bands, 0–2 run v4, 3 runs v3; spots a minute
 * 20m 9, 40m 1, 80m 4, 30m (v3) 0 */
static void load_guard(void) {
  printf("v4 load guard\n");
  SkimHdGovernorConfig c = { .v4_guard = TRUE };
  gint64 m = AT(10, 0);
  SkimHdGovernor *g = skim_hd_governor_new(&c, m);
  const char *names[] = { "20m", "40m", "80m", "30m" };
  skim_hd_governor_set_bands(g, 4, names, NULL);
  const gboolean v4[] = { TRUE, TRUE, TRUE, FALSE };
  skim_hd_governor_set_v4(g, v4);
  const guint spots[] = { 9, 1, 4, 0 };
  gboolean changed = FALSE;
  for (int k = 0; k < 10; k++) {                  /* 10 calm minutes */
    skim_hd_governor_minute(g, m, 0, spots);
    changed |= skim_hd_governor_load(g, m, 0.0);
    m++;
  }
  check("on time: nothing paused", !changed && !skim_hd_governor_band_load_shed(g, 1));
  int paused_at = -1;
  for (int k = 0; k < 3; k++) {                   /* 3 late minutes in a row */
    skim_hd_governor_minute(g, m, 0, spots);
    if (skim_hd_governor_load(g, m, 0.20) && paused_at < 0) { paused_at = k; }
    m++;
  }
  check("the third late minute pauses a band", paused_at == 2);
  check("… the v4 band with the fewest spots (40m), not the v3 one (30m)",
        skim_hd_governor_band_load_shed(g, 1) && !skim_hd_governor_band_load_shed(g, 3));
  check("… not a thermal pause", !skim_hd_governor_band_shed(g, 1));
  GString *j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  check("status: v4_guard late, 40m in its list", strstr(j->str, "\"v4_guard\":{\"state\":\"late\"") &&
        strstr(j->str, "\"band\":\"40m\""));
  g_string_free(j, TRUE);
  int next = -1;
  for (int k = 0; k < 30; k++) {                  /* still late */
    skim_hd_governor_minute(g, m, 0, spots);
    if (skim_hd_governor_load(g, m, 0.20) && next < 0) { next = k; }
    m++;
  }
  check("still late: the next (80m) 10 min later", next == 9 && skim_hd_governor_band_load_shed(g, 2));
  check("… and 20m always stays", !skim_hd_governor_band_load_shed(g, 0));
  int back = -1;
  for (int k = 0; k < 60; k++) {                  /* calm again */
    skim_hd_governor_minute(g, m, 0, spots);
    if (skim_hd_governor_load(g, m, 0.0) && back < 0) { back = k; }
    m++;
  }
  check("calm 20 min: the last paused (80m) back first", back >= 18 && back <= 20 &&
        !skim_hd_governor_band_load_shed(g, 2));
  check("… then 40m, 20 min after it", !skim_hd_governor_band_load_shed(g, 1));
  check("a minute with no v4 ticks (NaN) is not late",
        !skim_hd_governor_load(g, m, NAN) && !skim_hd_governor_band_load_shed(g, 1));
  skim_hd_governor_free(g);

  SkimHdGovernorConfig off = { .v4_guard = FALSE };
  g = skim_hd_governor_new(&off, m);
  skim_hd_governor_set_bands(g, 4, names, NULL);
  skim_hd_governor_set_v4(g, v4);
  for (int k = 0; k < 10; k++) { skim_hd_governor_minute(g, m, 0, spots); skim_hd_governor_load(g, m, 0.5); m++; }
  check("v4_guard=false: never pauses", !skim_hd_governor_band_load_shed(g, 1));
  skim_hd_governor_free(g);
}

static void elsewhere(void) {
  printf("two guards side by side\n");
  SkimHdGovernorConfig c = { .thermal = TRUE, .limit_c = 85, .average_min = 1, .restore_margin_c = 3,
                             .tag = "fpga-thermal", .sensor = "the Red Pitaya's FPGA" };
  SkimHdGovernor *g = skim_hd_governor_new(&c, AT(10, 0));
  const char *names[] = { "80m", "40m", "20m" };
  const gboolean can[] = { TRUE, TRUE, TRUE };
  skim_hd_governor_set_bands(g, 3, names, can);
  const guint spots[] = { 20, 5, 90 };
  for (int m = 0; m < 30; m++) { skim_hd_governor_minute(g, AT(10, m), 0, spots); }
  now = AT(10, 30) * 60;
  skim_hd_governor_set_off_elsewhere(g, 1u << 1);               /* 40m: the CPU's guard has it */
  run(g, 90, 60 + 180);
  check("40m off elsewhere: this guard pauses 80m, the next quietest",
        skim_hd_governor_band_shed(g, 0) && !skim_hd_governor_band_shed(g, 1));
  check("… and with 80m and 40m off, 20m stays (one band always does)",
        !run(g, 90, 1200) && !skim_hd_governor_band_shed(g, 2));
  skim_hd_governor_free(g);
}

static void idle(void) {
  printf("idle guard\n");
  SkimHdGovernorConfig c = { .idle = TRUE, .idle_after_min = 10, .idle_probe_every_min = 30,
                             .idle_probe_min = 5 };
  SkimHdGovernor *g = skim_hd_governor_new(&c, AT(10, 0));
  const char *names[] = { "10m", "20m", "6m" };
  skim_hd_governor_set_bands(g, 3, names, NULL);
  const guint quiet[] = { 0, 5, 0 };
  gboolean ch = FALSE;
  for (int m = 0; m < 9; m++) { ch |= skim_hd_governor_minute(g, AT(10, m), 0, quiet); }
  check("9 min without a spot: nothing parked yet", !ch && !skim_hd_governor_band_idle(g, 0));
  ch = skim_hd_governor_minute(g, AT(10, 9), 0, quiet);
  check("10 min: 10m and 6m parked, 20m (spotting) on", ch && skim_hd_governor_band_idle(g, 0) &&
        !skim_hd_governor_band_idle(g, 1) && skim_hd_governor_band_idle(g, 2));
  for (int m = 10; m < 39; m++) { skim_hd_governor_minute(g, AT(10, m), 0, quiet); }
  check("30 min parked: not tested yet", skim_hd_governor_band_idle(g, 0));
  ch = skim_hd_governor_minute(g, AT(10, 39), 0, quiet);
  check("… then 10m on for a test, 6m waits its turn", ch && !skim_hd_governor_band_idle(g, 0) &&
        skim_hd_governor_band_idle(g, 2));
  const guint open10[] = { 2, 5, 0 };
  for (int m = 40; m < 44; m++) { skim_hd_governor_minute(g, AT(10, m), 0, open10); }
  skim_hd_governor_minute(g, AT(10, 44), 0, open10);
  check("10m spotted in its test: it stays on; 6m's test starts",
        !skim_hd_governor_band_idle(g, 0) && !skim_hd_governor_band_idle(g, 2));
  for (int m = 45; m < 50; m++) { skim_hd_governor_minute(g, AT(10, m), 0, open10); }
  check("6m silent in its test: parked again", skim_hd_governor_band_idle(g, 2));
  GString *j = g_string_new(NULL);
  skim_hd_governor_json(g, j);
  check("status: idle, 6m parked", strstr(j->str, "\"idle\":{\"after_min\":10") &&
        strstr(j->str, "\"parked\":[{\"band\":\"6m\""));
  g_string_free(j, TRUE);
  skim_hd_governor_free(g);
  g = skim_hd_governor_new(&c, AT(10, 0));
  skim_hd_governor_set_bands(g, 3, names, NULL);
  const guint none[] = { 0, 0, 0 };
  for (int m = 0; m < 12; m++) { skim_hd_governor_minute(g, AT(10, m), 0, none); }
  check("nothing spots anywhere: one band stays on",
        skim_hd_governor_band_idle(g, 0) + skim_hd_governor_band_idle(g, 1) + skim_hd_governor_band_idle(g, 2) == 2);
  skim_hd_governor_free(g);
}

int main(void) {
  g_log_set_default_handler(quiet, NULL);
  rtty();
  thermal();
  rotation();
  load_guard();
  elsewhere();
  idle();
  printf("%d/%d checks passed\n", checks - fails, checks);
  return fails ? 1 : 0;
}
