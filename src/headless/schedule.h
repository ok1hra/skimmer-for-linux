/* schedule.h — when a band, or one mode of a band, decodes: UTC windows and
 * windows from sunrise and sunset at the station (Dan, 2026-11-27: "časový
 * plán, kde bude kromě času figurovat i čas východu a západu slunce").
 *
 * A schedule is a list of windows, "," between them; no window = always.
 *   HHMM-HHMM, HH-HH          a UTC window (across midnight too)
 *   A..B                      from A to B, each A/B one of:
 *                               HHMM or HH:MM (UTC)
 *                               sunrise, sunset, sunrise+30, sunset-1h …
 *                               (sr / ss for short; ±N minutes, ±Nh hours)
 *   night = sunset..sunrise   day = sunrise..sunset
 *   grayline = sunrise-60..sunrise+60, sunset-60..sunset+60
 * The sun is the station's ([station] locator, its first 4 characters: the
 * square's centre — a minute or four off at most), on the UTC day asked.
 * Where the sun does not rise (polar night) sunset = 00:00 and sunrise =
 * 24:00, so night is the whole day; where it does not set, the other way.
 * A window as long as a day or longer is the whole day; A = B (UTC) too.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define SKIM_SCHED_MAX 6                 /* windows in one schedule              */

typedef enum { SKIM_SCHED_UTC = 0, SKIM_SCHED_SUNRISE, SKIM_SCHED_SUNSET } SkimSchedRef;

typedef struct {
  guint8 ref;                            /* SkimSchedRef                         */
  gint16 min;                            /* UTC: minute of the day; sun: offset  */
} SkimSchedEnd;

typedef struct {
  guint n;                               /* 0 = always                           */
  struct { SkimSchedEnd from, to; } w[SKIM_SCHED_MAX];
} SkimSchedule;

/* text → *s (NULL/"" = always). FALSE: *why says what is wrong (g_free). */
gboolean skim_sched_parse(const char *text, SkimSchedule *s, char **why);
/* The schedule written back ("" = always), as the parser takes it. */
char    *skim_sched_text(const SkimSchedule *s);
gboolean skim_sched_uses_sun(const SkimSchedule *s);

/* A Maidenhead locator's first 4 characters → the square's centre (°,
 * east and north positive). FALSE: not a locator. */
gboolean skim_locator_latlon(const char *loc, double *lat, double *lon);

/* Sunrise and sunset (minutes of the UTC day, may fall outside 0–1440) at
 * lat/lon on the UTC day of unix time t; polar night: set 0, rise 1440;
 * polar day: rise 0, set 1440. */
void     skim_sun_times(gint64 t, double lat, double lon, int *rise, int *set);

/* Is the schedule on at UTC minute m (0–1439) with that day's sun? */
gboolean skim_sched_on(const SkimSchedule *s, int m, int rise, int set);

G_END_DECLS
