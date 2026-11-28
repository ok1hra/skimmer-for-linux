/* The schedule gate: windows parsed and written back, refusals, the sun
 * against the almanac, windows on and off around midnight and the sun,
 * polar day and night. */
#include "headless/schedule.h"

#include <stdio.h>
#include <stdlib.h>

static int fails;
static void check(const char *what, gboolean ok) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) { fails++; }
}

static gint64 utc(int y, int mo, int d, int h, int mi) {
  GDateTime *t = g_date_time_new_utc(y, mo, d, h, mi, 0);
  const gint64 u = g_date_time_to_unix(t);
  g_date_time_unref(t);
  return u;
}

static gboolean near(int got, int want, int tol) { return abs(got - want) <= tol; }

int main(void) {
  SkimSchedule s;
  char *why = NULL, *t;

  check("empty = always", skim_sched_parse("", &s, NULL) && s.n == 0 && skim_sched_on(&s, 100, 400, 1000));
  check("NULL = always", skim_sched_parse(NULL, &s, NULL) && s.n == 0);
  check("2000-0600: one UTC window", skim_sched_parse("2000-0600", &s, NULL) && s.n == 1 && !skim_sched_uses_sun(&s));
  check("… on at 23:00 and 05:59", skim_sched_on(&s, 23 * 60, 0, 0) && skim_sched_on(&s, 5 * 60 + 59, 0, 0));
  check("… off at 06:00 and 12:00", !skim_sched_on(&s, 6 * 60, 0, 0) && !skim_sched_on(&s, 12 * 60, 0, 0));
  t = skim_sched_text(&s);
  check("… written back as 2000-0600", g_strcmp0(t, "2000-0600") == 0);
  g_free(t);
  check("20-06 (utc= of before)", skim_sched_parse("20-06", &s, NULL) && s.n == 1 && s.w[0].from.min == 1200 &&
                                     s.w[0].to.min == 360);
  check("08:00..10:30", skim_sched_parse("08:00..10:30", &s, NULL) && skim_sched_on(&s, 600, 0, 0) &&
                            !skim_sched_on(&s, 630, 0, 0));
  check("night = sunset..sunrise", skim_sched_parse("night", &s, NULL) && s.n == 1 && skim_sched_uses_sun(&s) &&
                                       s.w[0].from.ref == SKIM_SCHED_SUNSET && s.w[0].to.ref == SKIM_SCHED_SUNRISE);
  check("… on at 22:00, off at noon (rise 06:30, set 15:00)",
        skim_sched_on(&s, 22 * 60, 390, 900) && !skim_sched_on(&s, 720, 390, 900));
  t = skim_sched_text(&s);
  check("… written back as night", g_strcmp0(t, "night") == 0);
  g_free(t);
  check("Sunset - 1h .. SR+30 (spaces, case, hours)",
        skim_sched_parse("Sunset - 1h .. SR+30", &s, NULL) && s.n == 1 && s.w[0].from.min == -60 &&
            s.w[0].to.ref == SKIM_SCHED_SUNRISE && s.w[0].to.min == 30);
  check("… on from 14:00, off at 07:00 (rise 06:30, set 15:00)",
        skim_sched_on(&s, 14 * 60, 390, 900) && skim_sched_on(&s, 6 * 60 + 59, 390, 900) &&
            !skim_sched_on(&s, 7 * 60, 390, 900));
  t = skim_sched_text(&s);
  check("… written back as sunset-60..sunrise+30", g_strcmp0(t, "sunset-60..sunrise+30") == 0);
  g_free(t);
  check("grayline: two windows", skim_sched_parse("grayline", &s, NULL) && s.n == 2);
  check("… on 30 min after sunrise and before sunset, off at noon",
        skim_sched_on(&s, 420, 390, 900) && skim_sched_on(&s, 870, 390, 900) && !skim_sched_on(&s, 720, 390, 900));
  check("night, 1200-1300: two", skim_sched_parse("night, 1200-1300", &s, NULL) && s.n == 2 &&
                                     skim_sched_on(&s, 750, 390, 900));
  check("0800..0800 = the whole day", skim_sched_parse("0800..0800", &s, NULL) && skim_sched_on(&s, 0, 0, 0) &&
                                          skim_sched_on(&s, 1439, 0, 0));
  static const char *const BAD[] = { "2500-0100", "0800", "sunrise*2", "noon..sunset", "08-0900",
                                     "sunset-800..sunrise", "1,2", "a,b,c,d,e,f,g", NULL };
  for (const char *const *b = BAD; *b; b++) {
    char *w = NULL;
    const gboolean ok = skim_sched_parse(*b, &s, &w);
    char *what = g_strdup_printf("refused: \"%s\" (and why)", *b);
    check(what, !ok && w && s.n == 0);
    g_free(what);
    g_free(w);
  }
  check("seven windows refused", !skim_sched_parse("day,day,day,day,day,day,day", &s, &why));
  g_free(why);

  double lat = 0, lon = 0;
  check("JN79 → 49.5 N 15 E", skim_locator_latlon("JN79", &lat, &lon) && lat == 49.5 && lon == 15.0);
  check("jn79fx: the first four", skim_locator_latlon("jn79fx", &lat, &lon) && lat == 49.5 && lon == 15.0);
  check("not a locator", !skim_locator_latlon("ZZ99", &lat, &lon) && !skim_locator_latlon("JN7", &lat, &lon));

  int rise = 0, set = 0;
  /* Prague (50.08 N, 14.42 E), 2026-11-27: rises 07:32 CET, sets 16:05 CET (almanac; solar noon 10:50 UTC) */
  skim_sun_times(utc(2026, 11, 27, 12, 0), 50.08, 14.42, &rise, &set);
  printf("     Prague 2026-11-27: rise %02d:%02d set %02d:%02d UTC\n", rise / 60, rise % 60, set / 60, set % 60);
  check("Prague 27 Nov: sunrise 06:32 UTC ± 3", near(rise, 6 * 60 + 32, 3));
  check("Prague 27 Nov: sunset 15:05 UTC ± 3", near(set, 15 * 60 + 5, 3));
  /* London (51.51 N, 0.13 W), 2026-06-21: rises 04:43 BST, sets 21:21 BST */
  skim_sun_times(utc(2026, 6, 21, 0, 0), 51.51, -0.13, &rise, &set);
  printf("     London 2026-06-21: rise %02d:%02d set %02d:%02d UTC\n", rise / 60, rise % 60, set / 60, set % 60);
  check("London 21 Jun: sunrise 03:43 UTC ± 3", near(rise, 3 * 60 + 43, 3));
  check("London 21 Jun: sunset 20:21 UTC ± 3", near(set, 20 * 60 + 21, 3));
  /* Tokyo (35.68 N, 139.69 E), 2026-03-20: rises 05:45 JST (20:45 UTC the day before), sets 17:53 JST */
  skim_sun_times(utc(2026, 3, 20, 3, 0), 35.68, 139.69, &rise, &set);
  check("Tokyo 20 Mar: sunrise the day before, 20:45 UTC (−195 min ± 4)", near(rise, -195, 4));
  check("Tokyo 20 Mar: sunset 08:53 UTC ± 4", near(set, 8 * 60 + 53, 4));
  skim_sun_times(utc(2026, 12, 21, 12, 0), 80.0, 15.0, &rise, &set);
  check("Svalbard 21 Dec: polar night (set 0, rise 1440)", set == 0 && rise == 1440);
  skim_sched_parse("night", &s, NULL);
  check("… night is the whole day", skim_sched_on(&s, 0, rise, set) && skim_sched_on(&s, 720, rise, set));
  skim_sched_parse("day", &s, NULL);
  check("… day never", !skim_sched_on(&s, 0, rise, set) && !skim_sched_on(&s, 720, rise, set));
  skim_sched_parse("sunset-60..sunrise+60", &s, NULL);
  check("… night ±1 h the whole day too", skim_sched_on(&s, 720, rise, set));
  skim_sun_times(utc(2026, 6, 21, 12, 0), 80.0, 15.0, &rise, &set);
  check("Svalbard 21 Jun: polar day (rise 0, set 1440)", rise == 0 && set == 1440);
  skim_sched_parse("day", &s, NULL);
  check("… day is the whole day", skim_sched_on(&s, 0, rise, set) && skim_sched_on(&s, 1439, rise, set));
  skim_sched_parse("night", &s, NULL);
  check("… night never", !skim_sched_on(&s, 0, rise, set) && !skim_sched_on(&s, 720, rise, set));

  printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
  return fails ? 1 : 0;
}
