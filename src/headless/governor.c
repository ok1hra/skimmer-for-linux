/* governor.c — see governor.h. Part of skimmer-for-linux. GPL-3.0-or-later. */
#include "governor.h"

/* its log lines' prefix: "thermal", or the instance's own (the FPGA's) */
#define TAG(g) ((g)->cfg.tag ? (g)->cfg.tag : "thermal")

#include <math.h>
#include <string.h>

typedef enum { RT_TEST, RT_ON, RT_OFF } RttyState;
static const char *const RT_NAME[] = { "test", "on", "off" };

typedef struct {
  guint    band;
  gint64   at;                         /* unix s it was paused                 */
  double   at_c;                       /* the mean then                        */
  double   drop_c;                     /* the mean's drop 10 min later; NAN    */
  gint64   tried;                      /* unix s: paused, or its last test end */
} Shed;

struct _SkimHdGovernor {
  SkimHdGovernorConfig cfg;
  /* adaptive RTTY */
  RttyState rt;
  gint64    test_from;                 /* the test's first whole minute        */
  guint     count;                     /* RTTY spots in the test so far        */
  gint      last;                      /* the last test's count, -1 = none yet */
  gint64    next_test;                 /* the next full hour (a minute)        */
  /* the thermal guard */
  guint     nb;
  char      names[SKIM_GOV_MAX_BANDS][16];
  gboolean  can[SKIM_GOV_MAX_BANDS];
  gboolean  shed_on[SKIM_GOV_MAX_BANDS];
  gboolean  off_else[SKIM_GOV_MAX_BANDS];  /* off for another reason (the other
                                        * guard, a schedule): not ours to pick */
  guint     spots[SKIM_GOV_MAX_BANDS][SKIM_GOV_SPOTS_MIN];   /* a ring a band  */
  gboolean  live[SKIM_GOV_MAX_BANDS][SKIM_GOV_SPOTS_MIN];    /* … on that minute */
  guint     spos;
  double   *temps;                     /* a ring of per-second readings        */
  guint     tcap, tlen, tpos;
  double    mean;                      /* NAN: under a minute of readings      */
  guint8    over[SKIM_GOV_OVER_S];     /* a ring: the mean over the limit, a s */
  guint     opos, on;                  /* … its next slot, its seconds over    */
  gint64    over_since, below_since, last_change;            /* unix s, 0 = no;
                                        * over_since: the hot spell's start,
                                        * till 5 min without a second over     */
  Shed      shed[SKIM_GOV_MAX_BANDS];  /* the paused, oldest first             */
  guint     nshed;
  gboolean  told_none;                 /* "nothing left to pause" said         */
  /* the test of a paused band (the rotation): shed[probe_k]'s band on in
   * place of probe_vs, the weakest live one, for probe_min minutes */
  int       probe_k;                   /* -1: none                             */
  guint     probe_band, probe_vs, probe_spots;
  gint64    probe_from, probe_end;     /* unix minutes: the first, the one after */
  double    vs_rate;                   /* probe_vs's spots a minute before it  */
  /* the v4 load guard */
  gboolean  v4[SKIM_GOV_MAX_BANDS];
  gboolean  load_on[SKIM_GOV_MAX_BANDS];
  guint     load_order[SKIM_GOV_MAX_BANDS];    /* paused, oldest first          */
  gint64    load_at[SKIM_GOV_MAX_BANDS];       /* … unix minute of each pause   */
  guint     nload;
  guint8    late[5];                   /* a ring: the last 5 minutes late       */
  guint     lpos;
  double    late_share;                /* the last minute's (NAN: none due)     */
  gint64    last_late, load_change;    /* unix minutes, 0 = never               */
  gboolean  told_load;
  /* the idle guard */
  gboolean  idle_on[SKIM_GOV_MAX_BANDS];
  gint64    quiet_from[SKIM_GOV_MAX_BANDS];   /* unix minute: decoding without a
                                               * spot since (0: not decoding)  */
  gint64    idle_at[SKIM_GOV_MAX_BANDS];      /* parked at (unix minute)        */
  gint64    idle_tried[SKIM_GOV_MAX_BANDS];   /* parked or last tested         */
  int       idle_probe;                       /* the band on test, -1: none    */
  gint64    idle_probe_end;                   /* the minute after its test     */
  guint     idle_probe_spots;
};

static gint64 next_hour(gint64 minute) { return (minute + 59) / 60 * 60; }

SkimHdGovernor *skim_hd_governor_new(const SkimHdGovernorConfig *cfg, gint64 now_min) {
  SkimHdGovernor *g = g_new0(SkimHdGovernor, 1);
  g->cfg = *cfg;
  if (g->cfg.rtty_minutes < 1) { g->cfg.rtty_minutes = 1; }
  if (g->cfg.average_min < 1) { g->cfg.average_min = 1; }
  g->last = -1;
  g->probe_k = -1;
  g->idle_probe = -1;
  if (g->cfg.idle) {
    if (g->cfg.idle_after_min < 1) { g->cfg.idle_after_min = 60; }
    if (g->cfg.idle_probe_min < 1) { g->cfg.idle_probe_min = 5; }
    g_message("idle: a band without a spot for %u min is parked (its slots off on the skimmer's "
              "bitstream), tested for %u min every %u min; one band always stays",
              g->cfg.idle_after_min, g->cfg.idle_probe_min, g->cfg.idle_probe_every_min);
  }
  /* the start tests at once: the minute running now is partial, so the test
   * counts from the next one (the decoders run from now on) */
  g->rt = RT_TEST;
  g->test_from = now_min + 1;
  g->next_test = next_hour(now_min + 1);
  if (g->cfg.rtty_adaptive) {
    g_message("rtty: adaptive — RTTY on now; it stays on when all bands spot more than %u "
              "RTTY spots in %u min, a test at start and each full hour",
              g->cfg.rtty_spots, g->cfg.rtty_minutes);
  }
  g->mean = NAN;
  g->tcap = g->cfg.average_min * 60;
  g->temps = g_new0(double, g->tcap);
  return g;
}

void skim_hd_governor_free(SkimHdGovernor *g) {
  if (!g) { return; }
  g_free(g->temps);
  g_free(g);
}

void skim_hd_governor_set_bands(SkimHdGovernor *g, guint n, const char *const *names,
                                const gboolean *can) {
  g->nb = MIN(n, SKIM_GOV_MAX_BANDS);
  for (guint i = 0; i < g->nb; i++) {
    g_strlcpy(g->names[i], names[i], sizeof(g->names[i]));
    g->can[i] = can ? can[i] : TRUE;
  }
  if (g->cfg.thermal) {
    guint k = 0;
    for (guint i = 0; i < g->nb; i++) { k += g->can[i]; }
    g_message("%s: guard on — over %.1f °C (the %u-min mean of %s) "
              "for %d of the last %d min pauses the band with the fewest spots a minute "
              "(the last %d min), %u of %u bands may be paused (one always stays)", TAG(g), g->cfg.limit_c,
              g->cfg.average_min, g->cfg.sensor ? g->cfg.sensor : "the hottest CPU sensor", SKIM_GOV_OVER_NEED_S / 60, SKIM_GOV_OVER_S / 60,
              SKIM_GOV_SPOTS_MIN, k > 0 ? k - 1 : 0, g->nb);
    if (g->cfg.probe_every_min && g->cfg.probe_min) {
      g_message("%s: a band paused %u min is tested for %u min in place of the one with "
                "the fewest spots; with more spots a minute (2 at least) they change places", TAG(g),
                g->cfg.probe_every_min, g->cfg.probe_min);
    }
  }
}

static void hm(gint64 minute, char out[8]) {
  const gint64 m = ((minute % 1440) + 1440) % 1440;
  g_snprintf(out, 8, "%02d:%02d", (int)(m / 60), (int)(m % 60));
}

static gboolean rotate(SkimHdGovernor *g, gint64 minute, const guint *band_spots);
static gboolean idle_minute(SkimHdGovernor *g, gint64 minute, const guint *band_spots);

gboolean skim_hd_governor_minute(SkimHdGovernor *g, gint64 minute, guint rtty_spots,
                                 const guint *band_spots) {
  g->spos = (g->spos + 1) % SKIM_GOV_SPOTS_MIN;               /* the 30-min ring */
  for (guint i = 0; i < g->nb; i++) {
    g->spots[i][g->spos] = band_spots ? band_spots[i] : 0;
    g->live[i][g->spos] = !(g->cfg.thermal && g->shed_on[i]) && !g->load_on[i] && !g->off_else[i] &&
                          !g->idle_on[i];
  }
  const gboolean rot = rotate(g, minute, band_spots) | idle_minute(g, minute, band_spots);
  if (!g->cfg.rtty_adaptive) { return rot; }
  const gboolean was_on = skim_hd_governor_rtty_on(g);
  const gint64 next = minute + 1;                       /* the minute starting */
  if (g->rt == RT_TEST) {
    if (minute >= g->test_from) { g->count += rtty_spots; }
    if (next >= g->test_from + (gint64)g->cfg.rtty_minutes) {
      g->last = (gint)g->count;
      g->next_test = next_hour(next);
      char at[8];
      hm(g->next_test, at);
      if (g->count > g->cfg.rtty_spots) {
        g->rt = RT_ON;
        g_message("rtty: adaptive — %u RTTY spots in %u min > %u, a contest: RTTY stays on "
                  "(the next test at %s UTC)", g->count, g->cfg.rtty_minutes, g->cfg.rtty_spots, at);
      } else {
        g->rt = RT_OFF;
        g_message("rtty: adaptive — %u RTTY spots in %u min ≤ %u: RTTY off until %s UTC",
                  g->count, g->cfg.rtty_minutes, g->cfg.rtty_spots, at);
      }
    }
  }
  if (g->rt != RT_TEST && next % 60 == 0) {             /* a full hour: test again */
    if (g->rt == RT_OFF) {
      g_message("rtty: adaptive — the full hour: RTTY on for a %u-min test", g->cfg.rtty_minutes);
    }
    g->rt = RT_TEST;
    g->test_from = next;
    g->count = 0;
  }
  return rot || was_on != skim_hd_governor_rtty_on(g);
}

gboolean skim_hd_governor_rtty_on(const SkimHdGovernor *g) {
  return !g->cfg.rtty_adaptive || g->rt != RT_OFF;
}

/* ---- the thermal guard ----------------------------------------------------------- */

/* A band's spots a minute over the minutes of the last 30 it decoded (a
 * band back from a pause 5 min ago is judged by those 5, not by 30 with 25
 * of them empty); 0 without one. */
static double rate(const SkimHdGovernor *g, guint i) {
  guint s = 0, n = 0;
  for (guint k = 0; k < SKIM_GOV_SPOTS_MIN; k++) {
    if (g->live[i][k]) { s += g->spots[i][k]; n++; }
  }
  return n ? (double)s / n : 0;
}

/* The band to pause: the fewest spots a minute among those that may go and
 * decode now (a tie: the later one); -1 when fewer than `keep` + 1 decode —
 * `keep` must stay. */
static int weakest(const SkimHdGovernor *g, guint keep) {
  int best = -1;
  guint live = 0;
  double low = INFINITY;
  for (guint i = 0; i < g->nb; i++) {
    if (!g->can[i] || g->shed_on[i] || g->load_on[i] || g->off_else[i] || g->idle_on[i]) { continue; }
    live++;
    const double r = rate(g, i);
    if (r <= low) { low = r; best = (int)i; }
  }
  return live > keep ? best : -1;
}

/* ---- the rotation: a band paused long is tested now and then ---------------------- *
 * Paused, a band has no spots, so it could never prove its band opened. Each
 * one paused probe_every_min (since its pause or its last test) is tested:
 * on for probe_min minutes in place of the weakest band decoding (the same
 * CPU), its spots a minute against what that band did before. More (and 2
 * spots at least — two dead bands are not swapped for one stray spot): the
 * two change places; else both go back. One test at a time, the band
 * waiting longest first; the pause/restore decisions wait meanwhile. */
static gboolean rotate(SkimHdGovernor *g, gint64 minute, const guint *band_spots) {
  if (!g->cfg.thermal || !g->cfg.probe_every_min || !g->cfg.probe_min) { return FALSE; }
  const gint64 now_s = (minute + 1) * 60;               /* the minute starting  */
  if (g->probe_k >= 0) {
    if (minute >= g->probe_from && band_spots) { g->probe_spots += band_spots[g->probe_band]; }
    if (minute + 1 < g->probe_end) { return FALSE; }
    Shed *s = &g->shed[g->probe_k];
    const double r = (double)g->probe_spots / g->cfg.probe_min;
    const char *pb = g->names[g->probe_band], *vb = g->names[g->probe_vs];
    if (g->probe_spots >= 2 && r > g->vs_rate) {
      s->band = g->probe_vs;                            /* the slot keeps its drop */
      g_message("%s: test — %s %u spots in %u min (%.1f/min) > %s %.1f/min: %s stays on, "
                "%s paused in its place", TAG(g), pb, g->probe_spots, g->cfg.probe_min, r, vb, g->vs_rate,
                pb, vb);
    } else {
      g->shed_on[g->probe_band] = TRUE;
      g->shed_on[g->probe_vs] = FALSE;
      g_message("%s: test — %s %u spots in %u min (%.1f/min), %s %.1f/min: %s paused again, "
                "%s back on", TAG(g), pb, g->probe_spots, g->cfg.probe_min, r, vb, g->vs_rate, pb, vb);
    }
    s->tried = now_s;
    g->probe_k = -1;
    return TRUE;
  }
  int k = -1;
  for (guint j = 0; j < g->nshed; j++) {              /* the one waiting longest */
    if (now_s - g->shed[j].tried >= (gint64)g->cfg.probe_every_min * 60 &&
        (k < 0 || g->shed[j].tried < g->shed[k].tried)) {
      k = (int)j;
    }
  }
  if (k < 0) { return FALSE; }
  const int vs = weakest(g, 0);
  if (vs < 0) { return FALSE; }
  g->probe_k = k;
  g->probe_band = g->shed[k].band;
  g->probe_vs = (guint)vs;
  g->vs_rate = rate(g, (guint)vs);
  g->probe_spots = 0;
  g->probe_from = minute + 1;
  g->probe_end = minute + 1 + g->cfg.probe_min;
  g->shed_on[g->probe_band] = FALSE;
  g->shed_on[vs] = TRUE;
  g_message("%s: test — %s on for %u min in place of %s (%.1f spots/min, the fewest)", TAG(g),
            g->names[g->probe_band], g->cfg.probe_min, g->names[vs], g->vs_rate);
  return TRUE;
}

/* The reserve under the limit a paused band needs before it comes back:
 * what pausing it took off the mean (5 °C at least), and the margin. */
static double need_c(const SkimHdGovernor *g, const Shed *s) {
  const double drop = isnan(s->drop_c) ? SKIM_GOV_MIN_DROP_C : MAX(s->drop_c, SKIM_GOV_MIN_DROP_C);
  return drop + g->cfg.restore_margin_c;
}

gboolean skim_hd_governor_temp(SkimHdGovernor *g, gint64 now_s, double temp_c) {
  if (!g->cfg.thermal) { return FALSE; }
  if (!isnan(temp_c)) {
    g->temps[g->tpos] = temp_c;
    g->tpos = (g->tpos + 1) % g->tcap;
    if (g->tlen < g->tcap) { g->tlen++; }
  }
  if (g->tlen < 60) { return FALSE; }                 /* a minute at least      */
  double sum = 0;
  for (guint k = 0; k < g->tlen; k++) { sum += g->temps[k]; }
  g->mean = sum / g->tlen;
  const double lim = g->cfg.limit_c;
  /* what each pause did: the mean's drop 10 min after it */
  for (guint k = 0; k < g->nshed; k++) {
    Shed *s = &g->shed[k];
    if (isnan(s->drop_c) && now_s - s->at >= SKIM_GOV_NEXT_S) {
      s->drop_c = s->at_c - g->mean;
      if (s->drop_c > 0) {
        g_message("%s: %s paused %d min: %.1f → %.1f °C (−%.1f °C); it comes back once "
                  "the mean stays ≤ %.1f °C for %d min", TAG(g), g->names[s->band], SKIM_GOV_NEXT_S / 60,
                  s->at_c, g->mean, s->drop_c, lim - need_c(g, s), SKIM_GOV_RESTORE_S / 60);
      } else {
        g_message("%s: %s paused %d min: %.1f → %.1f °C, no measurable drop (counted as "
                  "%.0f °C)", TAG(g), g->names[s->band], SKIM_GOV_NEXT_S / 60, s->at_c, g->mean,
                  SKIM_GOV_MIN_DROP_C);
      }
    }
  }
  gboolean changed = FALSE;
  const gboolean over = g->mean > lim;
  g->on += (guint)over - g->over[g->opos];             /* the last 5 min's      */
  g->over[g->opos] = (guint8)over;
  g->opos = (g->opos + 1) % SKIM_GOV_OVER_S;
  if (!g->on) {                                       /* 5 min under: cooled   */
    g->over_since = 0;
    g->told_none = FALSE;
  }
  if (over) {
    g->below_since = 0;
    if (!g->over_since) { g->over_since = now_s; }
    if (g->on >= SKIM_GOV_OVER_NEED_S &&
        (!g->last_change || now_s - g->last_change >= SKIM_GOV_NEXT_S)) {
      const int b = g->probe_k >= 0 ? -1 : weakest(g, 1);   /* not during a test */
      if (b >= 0) {
        Shed *s = &g->shed[g->nshed++];
        s->band = (guint)b;
        s->at = now_s;
        s->at_c = g->mean;
        s->drop_c = NAN;
        s->tried = now_s;
        g->shed_on[b] = TRUE;
        g->last_change = now_s;
        changed = TRUE;
        g_message("%s: %.1f °C (the %u-min mean) over %.1f °C for %.1f of the last %d "
                  "min — %s paused (%.1f spots/min in the last %d min, the fewest)", TAG(g), g->mean,
                  g->cfg.average_min, lim, g->on / 60.0, SKIM_GOV_OVER_S / 60, g->names[b],
                  rate(g, (guint)b), SKIM_GOV_SPOTS_MIN);
      } else if (g->probe_k < 0 && !g->told_none) {
        g->told_none = TRUE;
        g_warning("%s: %.1f °C over %.1f °C, and only one band is left — it stays on", TAG(g),
                  g->mean, lim);
      }
    }
    return changed;
  }
  if (!g->nshed || g->probe_k >= 0) { return changed; }          /* a test: later */
  Shed *s = &g->shed[g->nshed - 1];                   /* the last one first     */
  if (g->mean > lim - need_c(g, s)) {
    g->below_since = 0;
    return FALSE;
  }
  if (!g->below_since) { g->below_since = now_s; }
  if (now_s - g->below_since >= SKIM_GOV_RESTORE_S && now_s - g->last_change >= SKIM_GOV_RESTORE_S) {
    g_message("%s: %.1f °C ≤ %.1f − %.1f °C for %d min — %s back on", TAG(g), g->mean, lim,
              need_c(g, s), SKIM_GOV_RESTORE_S / 60, g->names[s->band]);
    g->shed_on[s->band] = FALSE;
    g->nshed--;
    g->last_change = now_s;
    g->below_since = now_s;                           /* the next waits as long */
    changed = TRUE;
  }
  return changed;
}

gboolean skim_hd_governor_band_shed(const SkimHdGovernor *g, guint i) {
  return g->cfg.thermal && i < g->nb && g->shed_on[i];
}

/* ---- the v4 load guard ------------------------------------------------------------ */

void skim_hd_governor_set_v4(SkimHdGovernor *g, const gboolean *v4) {
  guint n = 0;
  for (guint i = 0; i < g->nb; i++) {
    g->v4[i] = v4 && v4[i] && g->can[i];
    n += g->v4[i];
  }
  g->late_share = NAN;
  if (g->cfg.v4_guard && n) {
    g_message("v4: load guard on — over %.0f %% of a minute's windows late for 3 of the last "
              "5 min pauses the v4 band with the fewest spots a minute, %u of %u may be paused "
              "(one always stays)", 100 * SKIM_GOV_LATE, n - 1, n);
  }
}

/* the v4 band to pause: the fewest spots a minute among those decoding now;
 * -1 when only one is left */
static int weakest_v4(const SkimHdGovernor *g) {
  int best = -1;
  guint live = 0;
  double low = INFINITY;
  for (guint i = 0; i < g->nb; i++) {
    if (!g->v4[i] || g->load_on[i] || (g->cfg.thermal && g->shed_on[i]) || g->off_else[i] ||
        g->idle_on[i]) { continue; }
    live++;
    const double r = rate(g, i);
    if (r <= low) { low = r; best = (int)i; }
  }
  return live > 1 ? best : -1;
}

gboolean skim_hd_governor_load(SkimHdGovernor *g, gint64 minute, double late_share) {
  if (!g->cfg.v4_guard) { return FALSE; }
  g->late_share = late_share;
  const gboolean late = !isnan(late_share) && late_share > SKIM_GOV_LATE;
  g->late[g->lpos] = (guint8)late;
  g->lpos = (g->lpos + 1) % G_N_ELEMENTS(g->late);
  guint n = 0;
  for (guint k = 0; k < G_N_ELEMENTS(g->late); k++) { n += g->late[k]; }
  if (late) { g->last_late = minute; }
  if (n >= 3 && (!g->load_change || minute - g->load_change >= SKIM_GOV_NEXT_S / 60)) {
    const int b = weakest_v4(g);
    if (b >= 0) {
      g->load_on[b] = TRUE;
      g->load_order[g->nload] = (guint)b;
      g->load_at[g->nload++] = minute;
      g->load_change = minute;
      g_message("v4: %.0f %% of the windows late, %u of the last 5 min — %s paused (%.1f "
                "spots/min in the last %d min, the fewest)", 100 * late_share, n, g->names[b],
                rate(g, (guint)b), SKIM_GOV_SPOTS_MIN);
      return TRUE;
    }
    if (!g->told_load) {
      g->told_load = TRUE;
      g_warning("v4: %.0f %% of the windows late, and only one v4 band is left — it stays on",
                100 * late_share);
    }
    return FALSE;
  }
  if (!n) { g->told_load = FALSE; }
  const gint64 calm = SKIM_GOV_RESTORE_S / 60;
  if (g->nload && minute - g->last_late >= calm && minute - g->load_change >= calm) {
    const guint b = g->load_order[--g->nload];
    g->load_on[b] = FALSE;
    g->load_change = minute;
    g_message("v4: no window late for %" G_GINT64_FORMAT " min — %s back on", calm, g->names[b]);
    return TRUE;
  }
  return FALSE;
}

gboolean skim_hd_governor_band_load_shed(const SkimHdGovernor *g, guint i) {
  return g->cfg.v4_guard && i < g->nb && g->load_on[i];
}

double skim_hd_governor_mean_c(const SkimHdGovernor *g) { return g->cfg.thermal ? g->mean : NAN; }

/* ---- status.json --------------------------------------------------------------- */

static void num_or_null(GString *out, const char *fmt, double v) {
  if (isnan(v)) {
    g_string_append(out, "null");
  } else {
    char b[G_ASCII_DTOSTR_BUF_SIZE];
    g_string_append(out, g_ascii_formatd(b, sizeof(b), fmt, v));
  }
}

void skim_hd_governor_json(const SkimHdGovernor *g, GString *out) {
  if (g->cfg.rtty_adaptive) {
    g_string_append_printf(out, ",\"rtty_adaptive\":{\"state\":\"%s\",\"on\":%s,\"spots\":%u,"
                           "\"minutes\":%u,\"count\":%u,\"last\":",
                           RT_NAME[g->rt], skim_hd_governor_rtty_on(g) ? "true" : "false",
                           g->cfg.rtty_spots, g->cfg.rtty_minutes,
                           g->rt == RT_TEST ? g->count : 0);
    if (g->last < 0) {
      g_string_append(out, "null");
    } else {
      g_string_append_printf(out, "%d", g->last);
    }
    /* unix s: the test's end while testing, else the next test */
    const gint64 t = g->rt == RT_TEST ? g->test_from + g->cfg.rtty_minutes : g->next_test;
    g_string_append_printf(out, ",\"until\":%" G_GINT64_FORMAT "}", t * 60);
  }
  guint nv4 = 0;
  for (guint i = 0; i < g->nb; i++) { nv4 += g->v4[i]; }
  if (g->cfg.v4_guard && nv4) {
    /* state: late (the last minute over the bar), paused (bands paused, not
     * late now), ok */
    const gboolean late = !isnan(g->late_share) && g->late_share > SKIM_GOV_LATE;
    guint n = 0;
    for (guint k = 0; k < G_N_ELEMENTS(g->late); k++) { n += g->late[k]; }
    g_string_append_printf(out, ",\"v4_guard\":{\"state\":\"%s\",\"late_min\":%u,\"late_pct\":",
                           late ? "late" : g->nload ? "paused" : "ok", n);
    num_or_null(out, "%.1f", 100 * g->late_share);
    g_string_append(out, ",\"shed\":[");
    for (guint k = 0; k < g->nload; k++) {
      g_string_append_printf(out, "%s{\"band\":\"%s\",\"at\":%" G_GINT64_FORMAT "}", k ? "," : "",
                             g->names[g->load_order[k]], g->load_at[k] * 60);
    }
    g_string_append(out, "]}");
  }
  if (g->cfg.thermal) {
    /* state: hot (over the limit now), cooling (under it with bands paused,
     * the reserve not yet held), ok */
    const char *st = g->mean > g->cfg.limit_c ? "hot" : g->nshed ? "cooling" : "ok";
    g_string_append(out, ",\"thermal\":{\"mean_c\":");
    num_or_null(out, "%.1f", g->mean);
    g_string_append(out, ",\"limit_c\":");
    num_or_null(out, "%.1f", g->cfg.limit_c);
    g_string_append_printf(out, ",\"average_min\":%u,\"state\":\"%s\",\"over_since\":%" G_GINT64_FORMAT
                           ",\"over_s\":%u,\"over_need_s\":%d,", g->cfg.average_min, st,
                           g->over_since, g->on, SKIM_GOV_OVER_NEED_S);
    /* the rotation: its clock, and the test running (null: none) */
    g_string_append_printf(out, "\"probe_every_min\":%u,\"probe_min\":%u,\"probe\":",
                           g->cfg.probe_every_min, g->cfg.probe_min);
    if (g->probe_k >= 0) {
      g_string_append_printf(out, "{\"band\":\"%s\",\"vs\":\"%s\",\"spots\":%u,\"vs_rate\":",
                             g->names[g->probe_band], g->names[g->probe_vs], g->probe_spots);
      num_or_null(out, "%.2f", g->vs_rate);
      g_string_append_printf(out, ",\"from\":%" G_GINT64_FORMAT ",\"until\":%" G_GINT64_FORMAT "}",
                             g->probe_from * 60, g->probe_end * 60);
    } else {
      g_string_append(out, "null");
    }
    g_string_append(out, ",\"shed\":[");
    for (guint k = 0; k < g->nshed; k++) {
      const Shed *s = &g->shed[k];
      g_string_append_printf(out, "%s{\"band\":\"%s\",\"at\":%" G_GINT64_FORMAT ",\"at_c\":",
                             k ? "," : "", g->names[s->band], s->at);
      num_or_null(out, "%.1f", s->at_c);
      g_string_append(out, ",\"drop_c\":");
      num_or_null(out, "%.1f", s->drop_c);
      g_string_append(out, ",\"back_at_c\":");
      num_or_null(out, "%.1f", g->cfg.limit_c - need_c(g, s));
      /* its next test (unix s; null: no rotation) */
      g_string_append(out, ",\"test_at\":");
      if (g->cfg.probe_every_min && g->cfg.probe_min) {
        g_string_append_printf(out, "%" G_GINT64_FORMAT, s->tried + (gint64)g->cfg.probe_every_min * 60);
      } else {
        g_string_append(out, "null");
      }
      g_string_append_c(out, '}');
    }
    g_string_append(out, "]}");
  }
  if (g->cfg.idle) {
    g_string_append_printf(out, ",\"idle\":{\"after_min\":%u,\"probe_every_min\":%u,\"probe_min\":%u,"
                           "\"probe\":", g->cfg.idle_after_min, g->cfg.idle_probe_every_min,
                           g->cfg.idle_probe_min);
    if (g->idle_probe >= 0) {
      g_string_append_printf(out, "{\"band\":\"%s\",\"until\":%" G_GINT64_FORMAT "}",
                             g->names[g->idle_probe], g->idle_probe_end * 60);
    } else {
      g_string_append(out, "null");
    }
    g_string_append(out, ",\"parked\":[");
    gboolean first = TRUE;
    for (guint i = 0; i < g->nb; i++) {
      if (!g->idle_on[i]) { continue; }
      g_string_append_printf(out, "%s{\"band\":\"%s\",\"at\":%" G_GINT64_FORMAT ",\"test_at\":%" G_GINT64_FORMAT "}",
                             first ? "" : ",", g->names[i], g->idle_at[i] * 60,
                             (g->idle_tried[i] + (gint64)g->cfg.idle_probe_every_min) * 60);
      first = FALSE;
    }
    g_string_append(out, "]}");
  }
}

void skim_hd_governor_set_off_elsewhere(SkimHdGovernor *g, guint32 bands) {
  for (guint i = 0; i < g->nb; i++) { g->off_else[i] = (bands >> i) & 1; }
}

/* ---- the idle guard ------------------------------------------------------------- */

gboolean skim_hd_governor_band_idle(const SkimHdGovernor *g, guint i) {
  return g->cfg.idle && i < g->nb && g->idle_on[i];
}

/* Off now for a reason not the idle guard's own. */
static gboolean off_other(const SkimHdGovernor *g, guint i) {
  return (g->cfg.thermal && g->shed_on[i]) || g->load_on[i] || g->off_else[i];
}

/* Minute `minute` just ended: tests end and begin, quiet bands are parked. */
static gboolean idle_minute(SkimHdGovernor *g, gint64 minute, const guint *band_spots) {
  if (!g->cfg.idle) { return FALSE; }
  gboolean changed = FALSE;
  const gint64 next = minute + 1;
  if (g->idle_probe >= 0) {                              /* a test running      */
    const guint b = (guint)g->idle_probe;
    if (minute >= g->idle_probe_end - (gint64)g->cfg.idle_probe_min) {
      g->idle_probe_spots += band_spots ? band_spots[b] : 0;
    }
    if (next >= g->idle_probe_end || off_other(g, b)) {
      if (g->idle_probe_spots > 0) {
        g->quiet_from[b] = next;
        g_message("idle: test — %s %u spots in %u min: it stays on", g->names[b], g->idle_probe_spots,
                  g->cfg.idle_probe_min);
      } else {
        g->idle_on[b] = TRUE;
        g_message("idle: test — %s no spot in %u min: parked again", g->names[b], g->cfg.idle_probe_min);
      }
      g->idle_tried[b] = minute;
      g->idle_probe = -1;
      changed = TRUE;
    }
  }
  guint live = 0;
  for (guint i = 0; i < g->nb; i++) {
    if (!off_other(g, i) && !g->idle_on[i]) { live++; }
  }
  for (guint i = 0; i < g->nb; i++) {
    if (!g->can[i] || (int)i == g->idle_probe) { continue; }
    if (g->idle_on[i]) {
      if (g->idle_probe < 0 && g->cfg.idle_probe_every_min &&
          minute - g->idle_tried[i] >= (gint64)g->cfg.idle_probe_every_min && !off_other(g, i)) {
        g->idle_on[i] = FALSE;                           /* on for a test       */
        g->idle_probe = (int)i;
        g->idle_probe_end = next + g->cfg.idle_probe_min;
        g->idle_probe_spots = 0;
        g_message("idle: test — %s on for %u min (parked %" G_GINT64_FORMAT " min)", g->names[i],
                  g->cfg.idle_probe_min, next - g->idle_at[i]);
        changed = TRUE;
      }
      continue;
    }
    if (off_other(g, i)) { g->quiet_from[i] = 0; continue; }
    if (band_spots && band_spots[i]) { g->quiet_from[i] = next; continue; }
    if (!g->quiet_from[i]) { g->quiet_from[i] = minute; }
    if (next - g->quiet_from[i] >= (gint64)g->cfg.idle_after_min && live > 1) {
      g->idle_on[i] = TRUE;
      g->idle_at[i] = g->idle_tried[i] = minute;
      live--;
      changed = TRUE;
      g_message("idle: %s no spot for %u min — parked", g->names[i], g->cfg.idle_after_min);
    }
  }
  return changed;
}
