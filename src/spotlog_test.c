/*
 * ionospotter-spotlog-test — the page's spots across a restart (src/headless/spotlog.h).
 *
 * Saved and read back the same, newest first; a spot older than keep_s or
 * ahead of the clock is not taken back, nor a line that does not read; a
 * tab in a peer's name does not split its line; the log keeps max spots;
 * a save with nothing new writes nothing; a missing file is no spots.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

#include "engine/combiner.h"
#include "headless/spotlog.h"

#include <math.h>

static int fails, checks;
static gboolean msg_of(const SkimHdSpot *s, gpointer user) {
  g_string_append_printf(user, "%s%s[%s] ", s->call, s->nocq ? "*" : "", s->msg);
  return TRUE;
}

static gboolean nocq_of(const SkimHdSpot *s, gpointer user) {
  g_string_append_printf(user, "%s%s", s->call, s->nocq ? "*" : "");
  if (s->phased) { g_string_append_printf(user, "%+.1f", s->phase_db); }
  g_string_append_c(user, ' ');
  return TRUE;
}
static void check(const char *what, int ok) {
  checks++;
  if (!ok) { fails++; }
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

static SkimHdSpot spot(gint64 t, const char *call, double hz, const char *src) {
  SkimHdSpot s = { 0 };
  s.t = t;
  g_strlcpy(s.call, call, sizeof(s.call));
  g_strlcpy(s.mode, "CW", sizeof(s.mode));
  s.freq_hz = hz;
  s.snr_db = 17;
  s.speed = 25;
  s.phase_meter_db = NAN;
  g_strlcpy(s.src, src, sizeof(s.src));
  return s;
}

typedef struct { GPtrArray *calls; } Got;
static gboolean collect(const SkimHdSpot *s, gpointer user) {
  Got *g = user;
  g_ptr_array_add(g->calls, g_strdup_printf("%s@%.1f/%s", s->call, s->freq_hz, s->src));
  return TRUE;
}
static char *all(SkimHdSpotLog *l) {
  Got g = { g_ptr_array_new_with_free_func(g_free) };
  skim_hd_spotlog_foreach_newest(l, collect, &g);
  g_ptr_array_add(g.calls, NULL);
  char *s = g_strjoinv(" ", (char **)g.calls->pdata);
  g_ptr_array_unref(g.calls);
  return s;
}

static gboolean phase_of(const SkimHdSpot *s, gpointer user) {
  if (!s->phased) { g_string_append_printf(user, "%s- ", s->call); return TRUE; }
  g_string_append_printf(user, "%s%+.1f/%s%s%s ", s->call, s->phase_db,
                         isnan(s->phase_a_db) ? "nan" : "x", s->how ? ":" : "",
                         skim_phase_how_name((SkimPhaseHow)s->how));
  return TRUE;
}

static gboolean first_mode(const SkimHdSpot *s, gpointer user) {
  g_strlcpy(user, s->mode, 8);
  return FALSE;
}

int main(void) {
  char *dir = g_dir_make_tmp("skim-spotlog-XXXXXX", NULL);
  char *path = g_build_filename(dir, "state", "spots.tsv", NULL);   /* the directory is made */
  const gint64 now = 1763583000;

  printf("== saved, read back\n");
  SkimHdSpotLog *a = skim_hd_spotlog_new(7200, 100);
  SkimHdSpot s1 = spot(now - 600, "OK1MCK", 7046500, "");
  SkimHdSpot s2 = spot(now - 60, "DL1ABC", 14025300, "hub\tworker");
  skim_hd_spotlog_add(a, &s1);
  skim_hd_spotlog_add(a, &s2);
  GError *err = NULL;
  check("saved", skim_hd_spotlog_save(a, path, &err));
  g_clear_error(&err);
  SkimHdSpotLog *b = skim_hd_spotlog_new(7200, 100);
  check("both spots back", skim_hd_spotlog_load(b, path, now) == 2);
  char *got = all(b);
  check("the same, newest first, a tab in the source a space", strcmp(got, "DL1ABC@14025300.0/hub worker OK1MCK@7046500.0/") == 0);
  printf("       (%s)\n", got);
  g_free(got);
  skim_hd_spotlog_free(b);

  printf("== not taken back: old, ahead of the clock, bad lines\n");
  b = skim_hd_spotlog_new(300, 100);       /* keep 5 min: OK1MCK (10 min) is too old */
  check("an old spot left out", skim_hd_spotlog_load(b, path, now) == 1);
  skim_hd_spotlog_free(b);
  b = skim_hd_spotlog_new(7200, 100);
  check("spots ahead of the clock left out", skim_hd_spotlog_load(b, path, now - 3600) == 0);
  skim_hd_spotlog_free(b);
  {
    char *text = g_strdup_printf("# ionospotter spots 1\n"
                                 "%" G_GINT64_FORMAT "\t7030000.0\tG3XYZ\tCW\t20.0\t22.0\t\n"
                                 "garbage\n"
                                 "%" G_GINT64_FORMAT "\tx\tG4AAA\tCW\t20.0\t22.0\t\n"
                                 "%" G_GINT64_FORMAT "\t7031000.0\t\tCW\t20.0\t22.0\t\n"
                                 "%" G_GINT64_FORMAT "\t7032000.0\tG5BBB\tC<W\t20.0\t22.0\tpeer\n"
                                 "%" G_GINT64_FORMAT "\t7033000.0\tG6OLD\tCW\t20.0\t22.0\t\n",
                                 now - 100, now - 90, now - 80, now - 70, now - 200);
    g_file_set_contents(path, text, -1, NULL);
    g_free(text);
    b = skim_hd_spotlog_new(7200, 100);
    check("the good lines only (a line out of time order too is left out)",
          skim_hd_spotlog_load(b, path, now) == 2);
    got = all(b);
    check("G5BBB and G3XYZ", strcmp(got, "G5BBB@7032000.0/peer G3XYZ@7030000.0/") == 0);
    g_free(got);
    char mode[8] = "";
    skim_hd_spotlog_foreach_newest(b, first_mode, mode);
    check("a mode with markup read as letters and digits only", strcmp(mode, "C?W") == 0);
    skim_hd_spotlog_free(b);
  }

  printf("== a phased band's spot: phasing's gain across a restart\n");
  {
    SkimHdSpotLog *p = skim_hd_spotlog_new(7200, 100);
    SkimHdSpot q1 = spot(now - 30, "JA1PH", 7012300, "");
    q1.phased = TRUE;
    q1.phase_db = 2.14;
    q1.phase_a_db = NAN;
    q1.ab_db = -4.2;
    q1.ab_deg = 35;
    q1.share_a = 0.25;
    q1.held = TRUE;
    q1.ab_meter_db = -3.0;
    SkimHdSpot q2 = spot(now - 20, "W1UNP", 7013300, "");
    SkimHdSpot q3 = q1;                        /* + the meters' gain: an 8th part */
    q3.t = now - 25;
    g_strlcpy(q3.call, "JA2MT", sizeof q3.call);
    q3.phase_meter_db = -6.0;
    SkimHdSpot q4 = q1;                        /* + what combined it: a 9th part, the 8th "nan" */
    q4.t = now - 28;
    g_strlcpy(q4.call, "JA4HW", sizeof q4.call);
    q4.how = SKIM_PHASE_HOW_MVDR;
    SkimHdSpot q5 = q3;                        /* both */
    q5.t = now - 27;
    g_strlcpy(q5.call, "JA5HB", sizeof q5.call);
    q5.how = SKIM_PHASE_HOW_B;
    skim_hd_spotlog_add(p, &q1);
    skim_hd_spotlog_add(p, &q4);
    skim_hd_spotlog_add(p, &q5);
    skim_hd_spotlog_add(p, &q3);
    skim_hd_spotlog_add(p, &q2);
    check("saved", skim_hd_spotlog_save(p, path, NULL));
    char *text = NULL;
    g_file_get_contents(path, &text, NULL, NULL);
    check("the phased line one field more (+2.1/nan/-4.2/+35/0.25/-3.0/1: G, G_A, B − A, the phase, A's part, the meters' B − A, held), the other as before",
          text && strstr(text, "\tJA1PH\tCW\t17.0\t25.0\t\t+2.1/nan/-4.2/+35/0.25/-3.0/1\n") &&
              strstr(text, "\tW1UNP\tCW\t17.0\t25.0\t\n") &&
              strstr(text, "\tJA2MT\tCW\t17.0\t25.0\t\t+2.1/nan/-4.2/+35/0.25/-3.0/1/-6.0\n"));
    check("what combined a spot is a 9th part (mvdr, b), the meters' gain before it or nan",
          text && strstr(text, "\tJA4HW\tCW\t17.0\t25.0\t\t+2.1/nan/-4.2/+35/0.25/-3.0/1/nan/mvdr\n") &&
              strstr(text, "\tJA5HB\tCW\t17.0\t25.0\t\t+2.1/nan/-4.2/+35/0.25/-3.0/1/-6.0/b\n"));
    g_free(text);
    skim_hd_spotlog_free(p);
    p = skim_hd_spotlog_new(7200, 100);
    check("all five back", skim_hd_spotlog_load(p, path, now) == 5);
    GString *ph = g_string_new(NULL);
    skim_hd_spotlog_foreach_newest(p, phase_of, ph);
    check("… W1UNP not phased, JA1PH +2.1 over the better antenna, none over A; what combined each back too",
          strcmp(ph->str, "W1UNP- JA2MT+2.1/nan JA5HB+2.1/nan:b JA4HW+2.1/nan:mvdr JA1PH+2.1/nan ") == 0);
    printf("       (%s)\n", ph->str);
    g_string_free(ph, TRUE);
    skim_hd_spotlog_free(p);
    /* a file of before: G/G_A only — still read, B − A and the phase unknown */
    char *old = g_strdup_printf("%" G_GINT64_FORMAT "\t7012.3\tJA1OLD\tCW\t17.0\t25.0\t\t+1.5/-0.5\n", now - 10);
    g_file_set_contents(path, old, -1, NULL);
    g_free(old);
    p = skim_hd_spotlog_new(7200, 100);
    check("a G/G_A line of before read", skim_hd_spotlog_load(p, path, now) == 1);
    skim_hd_spotlog_free(p);
  }

  printf("== a station heard not calling (nocq): kept across a restart, phased or not\n");
  {
    SkimHdSpotLog *p = skim_hd_spotlog_new(7200, 100);
    SkimHdSpot n1 = spot(now - 30, "OK1DE", 7012300, "");
    n1.nocq = TRUE;
    SkimHdSpot n2 = spot(now - 20, "OK2DE", 7013300, "");
    n2.nocq = TRUE;
    n2.phased = TRUE;
    n2.phase_db = 1.0; n2.phase_a_db = NAN; n2.ab_db = NAN; n2.ab_deg = NAN; n2.share_a = NAN; n2.ab_meter_db = NAN;
    SkimHdSpot n3 = spot(now - 10, "OK3CQ", 7014300, "");
    skim_hd_spotlog_add(p, &n1);
    skim_hd_spotlog_add(p, &n2);
    skim_hd_spotlog_add(p, &n3);
    check("saved", skim_hd_spotlog_save(p, path, NULL));
    char *text = NULL;
    g_file_get_contents(path, &text, NULL, NULL);
    check("a 9th field nocq (a - for no phasing), the CQ line as before",
          text && strstr(text, "\tOK1DE\tCW\t17.0\t25.0\t\t-\tnocq\n") && strstr(text, "\tOK2DE\tCW\t17.0\t25.0\t\t+1.0/nan/nan/nan/nan/nan/0\tnocq\n") &&
              strstr(text, "\tOK3CQ\tCW\t17.0\t25.0\t\n"));
    g_free(text);
    skim_hd_spotlog_free(p);
    p = skim_hd_spotlog_new(7200, 100);
    check("all three back", skim_hd_spotlog_load(p, path, now) == 3);
    GString *nq = g_string_new(NULL);
    skim_hd_spotlog_foreach_newest(p, nocq_of, nq);
    check("… OK3CQ calling, OK2DE (phased +1.0) and OK1DE not", strcmp(nq->str, "OK3CQ OK2DE*+1.0 OK1DE* ") == 0);
    printf("       (%s)\n", nq->str);
    g_string_free(nq, TRUE);
    skim_hd_spotlog_free(p);
  }

  printf("== a digital mode's message (a 10th field): kept across a restart\n");
  {
    SkimHdSpotLog *p = skim_hd_spotlog_new(7200, 100);
    SkimHdSpot m1 = spot(now - 30, "OK1FT", 14074900, "");
    g_strlcpy(m1.mode, "FT8", sizeof m1.mode);
    g_strlcpy(m1.msg, "CQ OK1FT\tJO60", sizeof m1.msg);      /* a tab must not split it */
    SkimHdSpot m2 = spot(now - 20, "OK2JS", 7078500, "");
    g_strlcpy(m2.mode, "JS8", sizeof m2.mode);
    m2.nocq = TRUE;
    g_strlcpy(m2.msg, "OK2JS: @ALLCALL CQ", sizeof m2.msg);
    skim_hd_spotlog_add(p, &m1);
    skim_hd_spotlog_add(p, &m2);
    check("saved", skim_hd_spotlog_save(p, path, NULL));
    char *text = NULL;
    g_file_get_contents(path, &text, NULL, NULL);
    check("the message a 10th field (- for no phasing, - or nocq)",
          text && strstr(text, "\tOK1FT\tFT8\t17.0\t25.0\t\t-\t-\tCQ OK1FT JO60\n") &&
              strstr(text, "\tOK2JS\tJS8\t17.0\t25.0\t\t-\tnocq\tOK2JS: @ALLCALL CQ\n"));
    g_free(text);
    skim_hd_spotlog_free(p);
    p = skim_hd_spotlog_new(7200, 100);
    check("both back", skim_hd_spotlog_load(p, path, now) == 2);
    GString *ms = g_string_new(NULL);
    skim_hd_spotlog_foreach_newest(p, msg_of, ms);
    check("… with their messages, OK2JS not calling", strcmp(ms->str, "OK2JS*[OK2JS: @ALLCALL CQ] OK1FT[CQ OK1FT JO60] ") == 0);
    printf("       (%s)\n", ms->str);
    g_string_free(ms, TRUE);
    skim_hd_spotlog_free(p);
  }

  printf("== at most max; a save with nothing new; no file\n");
  SkimHdSpotLog *c = skim_hd_spotlog_new(7200, 3);
  for (int i = 0; i < 5; i++) {
    SkimHdSpot s = spot(now - 50 + i, i == 4 ? "LAST" : "X", 7000000 + i, "");
    skim_hd_spotlog_add(c, &s);
  }
  check("3 kept", skim_hd_spotlog_length(c) == 3);
  check("saved", skim_hd_spotlog_save(c, path, NULL));
  g_unlink(path);
  check("nothing new: TRUE, no file written", skim_hd_spotlog_save(c, path, NULL) &&
                                             !g_file_test(path, G_FILE_TEST_EXISTS));
  check("no file: no spots", skim_hd_spotlog_load(c, path, now) == 0);
  skim_hd_spotlog_free(c);
  skim_hd_spotlog_free(a);

  char *rm = g_strdup_printf("rm -rf '%s'", dir);
  g_spawn_command_line_sync(rm, NULL, NULL, NULL, NULL);
  g_free(rm);
  g_free(path);
  g_free(dir);
  printf("%s (%d of %d checks failed)\n", fails ? "FAIL" : "PASS", fails, checks);
  return fails ? 1 : 0;
}
