/* schedule.c — UTC and sun windows (schedule.h).
 *
 * The sun: NOAA's general solar position (the fractional-year series for
 * the declination and the equation of time) and the hour angle at a zenith
 * of 90.833° (refraction and the disc) — within a minute or two of the
 * almanac at the latitudes a skimmer runs at.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#include "schedule.h"

#include <math.h>
#include <string.h>

/* ---- the sun ----------------------------------------------------------------------- */

void skim_sun_times(gint64 t, double lat, double lon, int *rise, int *set) {
  GDateTime *d = g_date_time_new_from_unix_utc(t);
  const int doy = d ? g_date_time_get_day_of_year(d) : 1;
  const int year = d ? g_date_time_get_year(d) : 2000;
  if (d) { g_date_time_unref(d); }
  const int ndays = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) ? 366 : 365;
  const double g = 2.0 * G_PI / ndays * (doy - 1);   /* noon of the day: (12 − 12) / 24 */
  const double eqt = 229.18 * (0.000075 + 0.001868 * cos(g) - 0.032077 * sin(g) -
                               0.014615 * cos(2 * g) - 0.040849 * sin(2 * g));
  const double decl = 0.006918 - 0.399912 * cos(g) + 0.070257 * sin(g) - 0.006758 * cos(2 * g) +
                      0.000907 * sin(2 * g) - 0.002697 * cos(3 * g) + 0.00148 * sin(3 * g);
  const double phi = lat * G_PI / 180.0;
  const double x = cos(90.833 * G_PI / 180.0) / (cos(phi) * cos(decl)) - tan(phi) * tan(decl);
  if (x > 1.0) {                                  /* the sun stays down        */
    *set = 0;
    *rise = 1440;
    return;
  }
  if (x < -1.0) {                                 /* the sun stays up          */
    *rise = 0;
    *set = 1440;
    return;
  }
  const double ha = acos(x) * 180.0 / G_PI;
  *rise = (int)lround(720.0 - 4.0 * (lon + ha) - eqt);
  *set = (int)lround(720.0 - 4.0 * (lon - ha) - eqt);
}

gboolean skim_locator_latlon(const char *loc, double *lat, double *lon) {
  if (!loc || strlen(loc) < 4) { return FALSE; }
  const char a = g_ascii_toupper(loc[0]), b = g_ascii_toupper(loc[1]);
  if (a < 'A' || a > 'R' || b < 'A' || b > 'R' || !g_ascii_isdigit(loc[2]) || !g_ascii_isdigit(loc[3])) {
    return FALSE;
  }
  *lon = (a - 'A') * 20.0 - 180.0 + (loc[2] - '0') * 2.0 + 1.0;
  *lat = (b - 'A') * 10.0 - 90.0 + (loc[3] - '0') + 0.5;
  return TRUE;
}

/* ---- windows ----------------------------------------------------------------------- */

static int end_minute(const SkimSchedEnd *e, int rise, int set) {
  return e->ref == SKIM_SCHED_SUNRISE ? rise + e->min : e->ref == SKIM_SCHED_SUNSET ? set + e->min : e->min;
}

gboolean skim_sched_on(const SkimSchedule *s, int m, int rise, int set) {
  if (!s || s->n == 0) { return TRUE; }
  for (guint i = 0; i < s->n; i++) {
    const int a = end_minute(&s->w[i].from, rise, set);
    int b = end_minute(&s->w[i].to, rise, set);
    if (b <= a) { b += 1440; }                    /* across midnight           */
    if (b - a >= 1440) { return TRUE; }           /* a whole day or more       */
    for (int k = -1; k <= 1; k++) {
      const int x = m + k * 1440;
      if (x >= a && x < b) { return TRUE; }
    }
  }
  return FALSE;
}

gboolean skim_sched_uses_sun(const SkimSchedule *s) {
  for (guint i = 0; s && i < s->n; i++) {
    if (s->w[i].from.ref != SKIM_SCHED_UTC || s->w[i].to.ref != SKIM_SCHED_UTC) { return TRUE; }
  }
  return FALSE;
}

/* "HHMM", "HH:MM", "HH" (only_hh), "sunrise±N[h]", "sr", "ss"… */
static gboolean end_parse(const char *t, SkimSchedEnd *e, gboolean only_hh) {
  const char *p = NULL;
  if (g_str_has_prefix(t, "sunrise")) { e->ref = SKIM_SCHED_SUNRISE; p = t + 7; }
  else if (g_str_has_prefix(t, "sunset")) { e->ref = SKIM_SCHED_SUNSET; p = t + 6; }
  else if (g_str_has_prefix(t, "sr")) { e->ref = SKIM_SCHED_SUNRISE; p = t + 2; }
  else if (g_str_has_prefix(t, "ss")) { e->ref = SKIM_SCHED_SUNSET; p = t + 2; }
  if (p) {
    e->min = 0;
    if (!*p) { return TRUE; }
    if (*p != '+' && *p != '-') { return FALSE; }
    const int sign = *p == '-' ? -1 : 1;
    char *end = NULL;
    const guint64 v = g_ascii_strtoull(p + 1, &end, 10);
    if (end == p + 1) { return FALSE; }
    guint64 mins = v;
    if (*end == 'h') { mins = v * 60; end++; }
    else if (*end == 'm') { end++; }
    if (*end || mins > 720) { return FALSE; }
    e->min = (gint16)(sign * (int)mins);
    return TRUE;
  }
  e->ref = SKIM_SCHED_UTC;
  guint h = 0, m = 0;
  const gsize l = strlen(t);
  for (gsize i = 0; i < l; i++) {
    if (!g_ascii_isdigit(t[i]) && !(t[i] == ':' && i == 2 && l == 5)) { return FALSE; }
  }
  if (l == 4) { h = (guint)((t[0] - '0') * 10 + (t[1] - '0')); m = (guint)((t[2] - '0') * 10 + (t[3] - '0')); }
  else if (l == 5 && t[2] == ':') { h = (guint)((t[0] - '0') * 10 + (t[1] - '0')); m = (guint)((t[3] - '0') * 10 + (t[4] - '0')); }
  else if (l == 2 && only_hh) { h = (guint)((t[0] - '0') * 10 + (t[1] - '0')); }
  else { return FALSE; }
  if (h > 24 || m > 59 || (h == 24 && m)) { return FALSE; }
  e->min = (gint16)((h * 60 + m) % 1440);
  return TRUE;
}

static gboolean add(SkimSchedule *s, SkimSchedEnd a, SkimSchedEnd b) {
  if (s->n >= SKIM_SCHED_MAX) { return FALSE; }
  s->w[s->n].from = a;
  s->w[s->n].to = b;
  s->n++;
  return TRUE;
}

gboolean skim_sched_parse(const char *text, SkimSchedule *s, char **why) {
  memset(s, 0, sizeof *s);
  if (!text) { return TRUE; }
  char *low = g_ascii_strdown(text, -1);
  char **parts = g_strsplit_set(low, ",;", -1);
  gboolean ok = TRUE;
  for (char **q = parts; *q && ok; q++) {
    char *t = g_strstrip(*q);
    if (!*t) { continue; }
    /* no spaces inside a window: "sunset - 60" is "sunset-60" */
    char *c = t;
    for (char *r = t; *r; r++) { if (!g_ascii_isspace(*r)) { *c++ = *r; } }
    *c = '\0';
    const SkimSchedEnd SR = { SKIM_SCHED_SUNRISE, 0 }, SS = { SKIM_SCHED_SUNSET, 0 };
    if (strcmp(t, "always") == 0) { continue; }
    if (strcmp(t, "night") == 0) { ok = add(s, SS, SR); continue; }
    if (strcmp(t, "day") == 0) { ok = add(s, SR, SS); continue; }
    if (strcmp(t, "grayline") == 0 || strcmp(t, "greyline") == 0) {
      const SkimSchedEnd a = { SKIM_SCHED_SUNRISE, -60 }, b = { SKIM_SCHED_SUNRISE, 60 },
                         x = { SKIM_SCHED_SUNSET, -60 }, y = { SKIM_SCHED_SUNSET, 60 };
      ok = add(s, a, b) && add(s, x, y);
      continue;
    }
    SkimSchedEnd a, b;
    char *dots = strstr(t, "..");
    if (dots) {
      *dots = '\0';
      ok = end_parse(t, &a, FALSE) && end_parse(dots + 2, &b, FALSE) && add(s, a, b);
    } else {
      /* HHMM-HHMM or HH-HH (utc= of before): one '-' between two UTC times */
      char *dash = strchr(t, '-');
      if (!dash || strchr(dash + 1, '-')) { ok = FALSE; continue; }
      *dash = '\0';
      const gboolean hh = strlen(t) == 2 && strlen(dash + 1) == 2;
      ok = end_parse(t, &a, hh) && end_parse(dash + 1, &b, hh) && a.ref == SKIM_SCHED_UTC &&
           b.ref == SKIM_SCHED_UTC && add(s, a, b);
    }
  }
  if (!ok && why) {
    *why = g_strdup_printf("\"%s\": windows like 2000-0600, sunset-60..sunrise+60, night, day or "
                           "grayline, at most %d, \",\" between them", text, SKIM_SCHED_MAX);
  }
  g_strfreev(parts);
  g_free(low);
  if (!ok) { memset(s, 0, sizeof *s); }
  return ok;
}

static void end_text(GString *o, const SkimSchedEnd *e) {
  if (e->ref == SKIM_SCHED_UTC) {
    g_string_append_printf(o, "%02d%02d", e->min / 60, e->min % 60);
    return;
  }
  g_string_append(o, e->ref == SKIM_SCHED_SUNRISE ? "sunrise" : "sunset");
  if (e->min) { g_string_append_printf(o, "%+d", e->min); }
}

char *skim_sched_text(const SkimSchedule *s) {
  GString *o = g_string_new(NULL);
  for (guint i = 0; s && i < s->n; i++) {
    if (i) { g_string_append(o, ", "); }
    const SkimSchedEnd *a = &s->w[i].from, *b = &s->w[i].to;
    if (a->ref == SKIM_SCHED_SUNSET && !a->min && b->ref == SKIM_SCHED_SUNRISE && !b->min) {
      g_string_append(o, "night");
    } else if (a->ref == SKIM_SCHED_SUNRISE && !a->min && b->ref == SKIM_SCHED_SUNSET && !b->min) {
      g_string_append(o, "day");
    } else if (a->ref == SKIM_SCHED_UTC && b->ref == SKIM_SCHED_UTC) {
      end_text(o, a);
      g_string_append_c(o, '-');
      end_text(o, b);
    } else {
      end_text(o, a);
      g_string_append(o, "..");
      end_text(o, b);
    }
  }
  return g_string_free(o, FALSE);
}
