/* callev_test.c — gate `callev`: the evidence extractor (callev.c) on
 * synthetic v4 words, and — when the fixture is there — on a real CQWW
 * band-hour's word dump against its recorded spots.
 *
 * Synthetic: each word's rows are its characters, two frames each at
 * log-probability 0, two blank frames between (the network's sharp spikes);
 * its voice = its offset and level, every character the same.
 *   - runner: "CQ TEST K5GN" from one voice → K5GN spotted, once;
 *   - pileup: the runner's "TEST K5GN", a caller's "VE7AP" right after it
 *     from another voice (+20 Hz, +10 dB), the runner's "VE7AP 5NN" → the
 *     caller is never spotted, the runner is;
 *   - glued: "TESTK5GN" (one word, no gap) scores K5GN by free-ends CTC;
 *   - a call MASTER.SCP knows, read once with a rival as likely, waits for
 *     a second reading; read once clearly, it goes out at once.
 * Fixture (/var/tmp/skimmer-iq/callev/<hour>/: words.wtap, words.wtap.map,
 * master.scp, spots.jsonl): ionospotter-callev-replay's decisions, byte for byte
 * — skipped (exit 77) without it.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine/callev.h"
#include "engine/callsign.h"
#include "engine/dcw4_callread.h"
#include "engine/dcw4_kernel.h"
#include "engine/drtty_kws.h"

static int fails;

static void check(gboolean ok, const char *what) {
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) { fails++; }
}

static int cls(char ch) {
  const char *p = strchr(SKIM_DCW4_ALPHABET, ch);
  return p ? (int)(p - SKIM_DCW4_ALPHABET) : 41;
}

/* one word of text from a voice (offset Hz in the channel, level dB), keyed
 * from t0; te = when it reaches the extractor */
static SkimCallevWord *word(const char *text, double t0, double off, double lvl, double te) {
  SkimCallevWord *w = skim_callev_word_new();
  g_strlcpy(w->text, text, sizeof w->text);
  const guint n = (guint)strlen(text);
  w->n = n;
  for (guint i = 0; i < n; i++) {
    w->cs[2 * i] = (gint32)(4 * i);
    w->cs[2 * i + 1] = (gint32)(4 * i + 1);
    w->cl[i] = lvl;
    w->co[i] = off;
  }
  w->r0 = -4;
  w->nrows = 4 + 4 * n + 4;
  w->q = g_new(guint8, (gsize)w->nrows * 42);
  for (guint r = 0; r < w->nrows; r++) {
    guint8 *q = w->q + (gsize)r * 42;
    memset(q, 120, 42);                      /* −30 nats */
    const int f = (int)r - 4;                /* frame from the first character */
    q[f >= 0 && f % 4 < 2 && (guint)(f / 4) < n ? cls(text[f / 4]) : 41] = 0;
  }
  w->fhz = 14025000.0;
  w->hz = w->fhz;
  w->off = off;
  w->lvl = lvl;
  w->flo = lvl - 25.0;
  w->dit = 40.0;
  w->t0 = t0;
  w->t1 = t0 + (4.0 * (n - 1) + 1) / 31.25;
  w->te = te;
  return w;
}

/* one DeepRTTY word: its ITA2 codes (as sent, shifts included; drop a
 * FIGS to lose it), each code 2 sure frames of 4, the printed text given */
static SkimCallevWord *rword(const char *text, const char *sent, gboolean lose_figs, double t0,
                             double off, double lvl) {
  guint8 codes[40];
  guint nc = skim_drtty_ita2_codes(sent, FALSE, codes, 40);
  if (lose_figs) {
    guint k = 0;
    for (guint i = 0; i < nc; i++) { if (codes[i] != 27) { codes[k++] = codes[i]; } }
    nc = k;
  }
  SkimCallevWord *w = skim_callev_word_new();
  w->nc = 33;
  w->fps = 66.667;
  g_strlcpy(w->text, text, sizeof w->text);
  guint n = 0;
  for (guint i = 0; i < nc && n < strlen(text); i++) {
    if (codes[i] == 27 || codes[i] == 31) { continue; }     /* a shift prints nothing */
    w->cs[2 * n] = (gint32)(4 * i);
    w->cs[2 * n + 1] = (gint32)(4 * i + 1);
    w->cl[n] = lvl;
    w->co[n] = off;
    n++;
  }
  w->n = n;
  w->r0 = -4;
  w->nrows = 4 + 4 * nc + 4;
  w->q = g_new(guint8, (gsize)w->nrows * 33);
  for (guint r = 0; r < w->nrows; r++) {
    guint8 *q = w->q + (gsize)r * 33;
    memset(q, 120, 33);
    const int f = (int)r - 4;
    q[f >= 0 && f % 4 < 2 && (guint)(f / 4) < nc ? codes[f / 4] : 32] = 0;
  }
  w->fhz = 7045000.0;
  w->hz = w->fhz;
  w->off = off;
  w->lvl = lvl;
  w->flo = lvl - 25.0;
  w->t0 = t0;
  w->t1 = t0 + (4.0 * (nc - 1) + 1) / 66.667;
  w->te = w->t1 + 3.0;
  /* the decoder's call reader on the word's rows, as decode_rtty_deep.c
   * runs it (its fix) */
  float *fr = g_new(float, (gsize)w->nrows * 33);
  for (guint i = 0; i < w->nrows * 33; i++) { fr[i] = -(float)w->q[i] / 4.0f; }
  SkimDrttyCallreadConfig cc;
  skim_drtty_callread_config_default(&cc);
  SkimDrttyCallreadResult res;
  if (skim_drtty_callread(&cc, fr, w->nrows, text, &res)) { g_strlcpy(w->fix, res.call, sizeof w->fix); }
  g_free(fr);
  return w;
}

static void rsay(SkimCallev *x, const char *text, double t0, double off, double lvl) {
  SkimCallevWord *w = rword(text, text, FALSE, t0, off, lvl);
  skim_callev_feed(x, &w, 1);
}

typedef struct { GPtrArray *calls; } Got;

static void on_spot(const SkimCallevSpot *s, gpointer user) {
  Got *g = user;
  g_ptr_array_add(g->calls, g_strdup(s->call));
}

/* the callers marked "c:" */
static void on_caller(const SkimCallevSpot *s, gpointer user) {
  Got *g = user;
  g_ptr_array_add(g->calls, s->caller ? g_strdup_printf("c:%s", s->call) : g_strdup(s->call));
}

static guint count(const Got *g, const char *call) {
  guint n = 0;
  for (guint i = 0; i < g->calls->len; i++) { n += strcmp(g_ptr_array_index(g->calls, i), call) == 0; }
  return n;
}

/* feed words one at a time, te = the word's end + 3 s */
static void say(SkimCallev *x, const char *text, double t0, double off, double lvl) {
  SkimCallevWord *w = word(text, t0, off, lvl, 0);
  w->te = w->t1 + 3.0;
  skim_callev_feed(x, &w, 1);
}

static void synthetic(const char *dir) {
  char *scp = g_build_filename(dir, "master.scp", NULL);
  g_file_set_contents(scp, "# gate\nK5GN\nVE7AP\nPA6Y\nPA6T\nOK1BR\n", -1, NULL);
  check(skim_callsign_dict_load(scp, NULL), "a MASTER.SCP of five calls");
  g_free(scp);

  printf("=== presets\n");
  SkimCallevPreset p;
  check(skim_callev_preset_parse("balanced", &p) && p == SKIM_CALLEV_BALANCED &&
        skim_callev_preset_parse("FAST", &p) && p == SKIM_CALLEV_FAST &&
        skim_callev_preset_parse("strict", &p) && p == SKIM_CALLEV_STRICT &&
        !skim_callev_preset_parse("current", &p),
        "fast / balanced / strict parse, current is not a preset");

  printf("=== free-ends CTC: a call inside a glued word\n");
  SkimCallevWord *g = word("TESTK5GN", 0, 0, -60, 3);
  float *rows = g_new(float, (gsize)g->nrows * 42);
  for (guint i = 0; i < g->nrows * 42; i++) { rows[i] = -(float)g->q[i] / 4.0f; }
  const double a = skim_dcw4_kws_score(rows, g->nrows, "K5GN", 0.5);
  const double b = skim_dcw4_kws_score(rows, g->nrows, "K5GM", 0.5);
  const double c = skim_dcw4_kws_score(rows, g->nrows, "TESTK5GN", 0.5);
  check(isfinite(a) && a > b + 10, "K5GN in TESTK5GN scores far above K5GM");
  check(c > a, "the whole word explains its frames better than its tail");
  g_free(rows);
  skim_callev_word_free(g);

  printf("=== a runner calling CQ\n");
  Got got = { g_ptr_array_new_with_free_func(g_free) };
  SkimCallev *x = skim_callev_new(SKIM_CALLEV_BALANCED, on_spot, &got);
  double t = 1000.0;
  say(x, "CQ", t, 0, -60);
  say(x, "TEST", t + 0.4, 0, -60);
  say(x, "K5GN", t + 0.9, 0, -60);
  say(x, "OK1BR", t + 30, 400, -70);           /* elsewhere on the band: closes the turn */
  check(count(&got, "K5GN") == 1, "CQ TEST K5GN: K5GN spotted");
  say(x, "TEST", t + 40, 0, -60);
  say(x, "K5GN", t + 40.5, 0, -60);
  say(x, "OK1BR", t + 70, 400, -70);
  check(count(&got, "K5GN") == 1, "… and not again within 10 min");
  skim_callev_free(x);

  printf("=== a pileup: the caller answers, the runner gives him 5NN\n");
  g_ptr_array_set_size(got.calls, 0);
  x = skim_callev_new(SKIM_CALLEV_BALANCED, on_spot, &got);
  t = 2000.0;
  for (int cyc = 0; cyc < 3; cyc++) {
    const double c0 = t + 20.0 * cyc;
    say(x, "TEST", c0, 0, -60);
    say(x, "K5GN", c0 + 0.5, 0, -60);
    say(x, "VE7AP", c0 + 2.0, 20, -50);        /* another voice, right after */
    say(x, "VE7AP", c0 + 4.0, 0, -60);         /* the runner: "VE7AP 5NN" */
    say(x, "5NN", c0 + 4.6, 0, -60);
    say(x, "TU", c0 + 8.0, 20, -50);
  }
  say(x, "OK1BR", t + 100, 400, -70);
  check(count(&got, "VE7AP") == 0, "VE7AP, a caller: never spotted");
  check(count(&got, "K5GN") == 1, "K5GN, the runner: spotted");
  skim_callev_free(x);

  printf("=== the same pileup with the callers on: VE7AP once, as a caller\n");
  {
    Got cg = { g_ptr_array_new_with_free_func(g_free) };
    x = skim_callev_new(SKIM_CALLEV_BALANCED, on_caller, &cg);
    skim_callev_set_callers(x, TRUE);
    for (int cyc = 0; cyc < 3; cyc++) {
      const double c0 = t + 20.0 * cyc;
      say(x, "TEST", c0, 0, -60);
      say(x, "K5GN", c0 + 0.5, 0, -60);
      say(x, "VE7AP", c0 + 2.0, 20, -50);
      say(x, "VE7AP", c0 + 4.0, 0, -60);
      say(x, "5NN", c0 + 4.6, 0, -60);
      say(x, "TU", c0 + 8.0, 20, -50);
    }
    say(x, "OK1BR", t + 100, 400, -70);
    check(count(&cg, "c:VE7AP") == 1 && count(&cg, "VE7AP") == 0, "VE7AP: one caller spot, never an owner's");
    check(count(&cg, "K5GN") == 1 && count(&cg, "c:K5GN") == 0, "K5GN: the owner's spot only, never a caller's");
    skim_callev_free(x);
    g_ptr_array_unref(cg.calls);
  }

  printf("=== a call read once, a rival as likely: it waits\n");
  g_ptr_array_set_size(got.calls, 0);
  x = skim_callev_new(SKIM_CALLEV_BALANCED, on_spot, &got);
  t = 3000.0;
  SkimCallevWord *w = word("PA6Y", t + 0.5, 0, -60, 0);
  /* the last character as likely Y as T: both at log(0.5) */
  const guint last = 4 + 4 * 3;
  for (guint r = last; r < last + 2; r++) {
    guint8 *q = w->q + (gsize)r * 42;
    q[cls('Y')] = 3;                           /* −0.75 */
    q[cls('T')] = 3;
  }
  SkimCallevWord *m = word("CQ", t, 0, -60, 0);
  m->te = w->te = w->t1 + 3.0;
  SkimCallevWord *both[2] = { m, w };
  skim_callev_feed(x, both, 2);
  say(x, "OK1BR", t + 30, 400, -70);
  check(count(&got, "PA6Y") == 0 && count(&got, "PA6T") == 0, "CQ PA6Y/T read once: no spot yet");
  say(x, "CQ", t + 40, 0, -60);
  say(x, "PA6Y", t + 40.5, 0, -60);
  say(x, "OK1BR", t + 70, 400, -70);
  check(count(&got, "PA6Y") == 1, "… read again clearly: PA6Y spotted");
  skim_callev_free(x);
  /* the control: the same once, read clearly, goes out at once */
  g_ptr_array_set_size(got.calls, 0);
  x = skim_callev_new(SKIM_CALLEV_BALANCED, on_spot, &got);
  say(x, "CQ", t, 0, -60);
  say(x, "PA6Y", t + 0.5, 0, -60);
  say(x, "OK1BR", t + 30, 400, -70);
  check(count(&got, "PA6Y") == 1, "CQ PA6Y read once, clearly: spotted at once");
  skim_callev_free(x);

  /* a quiet band (no spots in the last 5 min, after the first 5): a QSO */
  printf("=== a quiet band: \"OK1BR DE VE7AP\" after OK1BR's CQ — VE7AP called it\n");
  g_ptr_array_set_size(got.calls, 0);
  x = skim_callev_new(SKIM_CALLEV_BALANCED, on_spot, &got);
  t = 5000.0;
  say(x, "OK1BR", t, 400, -70);                /* the band's first word: the clock starts */
  t += 400.0;
  say(x, "CQ", t, 0, -60);
  say(x, "CQ", t + 0.4, 0, -60);
  say(x, "DE", t + 0.8, 0, -60);
  say(x, "OK1BR", t + 1.2, 0, -60);
  say(x, "OK1BR", t + 1.8, 0, -60);
  say(x, "K", t + 2.4, 0, -60);
  /* the caller nearly zero beat: another voice (3.9 Hz, 10 dB), yet one a
   * CQ's own bare calls could come from (link_df 4, link_dl 12) */
  say(x, "OK1BR", t + 5.0, 3.9, -50);
  say(x, "DE", t + 5.5, 3.9, -50);
  say(x, "VE7AP", t + 6.0, 3.9, -50);
  say(x, "VE7AP", t + 6.6, 3.9, -50);
  say(x, "K", t + 7.2, 3.9, -50);
  say(x, "K5GN", t + 40, 400, -70);
  check(count(&got, "OK1BR") == 1, "OK1BR, who called CQ: spotted");
  check(count(&got, "VE7AP") == 0, "VE7AP, who answered it: never spotted");
  skim_callev_free(x);

  printf("=== a quiet band: \"CQ SKCC DE S59XYZ\", a call MASTER.SCP does not know\n");
  g_ptr_array_set_size(got.calls, 0);
  x = skim_callev_new(SKIM_CALLEV_BALANCED, on_spot, &got);
  say(x, "OK1BR", 5000.0, 400, -70);
  t = 5400.0;
  for (int cyc = 0; cyc < 3; cyc++) {
    const double c0 = t + 30.0 * cyc;
    say(x, "CQSKCC", c0, 0, -60);
    say(x, "DE", c0 + 0.6, 0, -60);
    say(x, "S59XYZ", c0 + 1.0, 0, -60);
    say(x, "K", c0 + 2.6, 0, -60);
  }
  say(x, "K5GN", t + 100, 400, -70);
  check(count(&got, "S59XYZ") == 1, "S59XYZ, read clearly in three of its turns (P 0.82): spotted");
  skim_callev_free(x);
  /* the control: qso off (a contest's rules), the same words */
  g_ptr_array_set_size(got.calls, 0);
  x = skim_callev_new(SKIM_CALLEV_BALANCED, on_spot, &got);
  skim_callev_set_knob(x, "qso", 0);
  say(x, "OK1BR", 5000.0, 400, -70);
  for (int cyc = 0; cyc < 3; cyc++) {
    const double c0 = t + 30.0 * cyc;
    say(x, "CQSKCC", c0, 0, -60);
    say(x, "DE", c0 + 0.6, 0, -60);
    say(x, "S59XYZ", c0 + 1.0, 0, -60);
    say(x, "K", c0 + 2.6, 0, -60);
  }
  say(x, "K5GN", t + 100, 400, -70);
  check(count(&got, "S59XYZ") == 0, "… with qso off (a contest band): not yet, P under 0.95");
  skim_callev_free(x);
  g_ptr_array_unref(got.calls);
}

/* RTTY's mode (skim_callev_new_rtty) on DeepRTTY's words */
static void synthetic_rtty(const char *dir) {
  char *scp = g_build_filename(dir, "master.scp", NULL);
  g_file_set_contents(scp, "# gate\nJA1ABC\nJA1ABD\nDL5XYZ\nOK1HRA\n", -1, NULL);
  check(skim_callsign_dict_load(scp, NULL), "RTTY: a MASTER.SCP of four calls");
  g_free(scp);
  Got got = { g_ptr_array_new_with_free_func(g_free) };

  printf("=== RTTY: a runner calling CQ (\"CQ TEST JA1ABC JA1ABC\")\n");
  SkimCallev *x = skim_callev_new_rtty(SKIM_CALLEV_BALANCED, on_spot, &got);
  double t = 1000.0;
  for (int cyc = 0; cyc < 2; cyc++) {
    const double c0 = t + 15.0 * cyc;
    rsay(x, "CQ", c0, 0, -60);
    rsay(x, "TEST", c0 + 0.6, 0, -60);
    rsay(x, "JA1ABC", c0 + 1.5, 0, -60);
    rsay(x, "JA1ABC", c0 + 3.0, 0, -60);
  }
  rsay(x, "OK1HRA", t + 100, 300, -70);
  check(count(&got, "JA1ABC") == 1, "JA1ABC, the runner: spotted");
  skim_callev_free(x);

  printf("=== RTTY: a pileup — the caller answers, the runner gives him 599\n");
  g_ptr_array_set_size(got.calls, 0);
  x = skim_callev_new_rtty(SKIM_CALLEV_BALANCED, on_spot, &got);
  t = 2000.0;
  for (int cyc = 0; cyc < 3; cyc++) {
    const double c0 = t + 20.0 * cyc;
    rsay(x, "TEST", c0, 0, -60);
    rsay(x, "JA1ABC", c0 + 0.8, 0, -60);
    rsay(x, "DL5XYZ", c0 + 3.0, 25, -50);      /* another voice */
    rsay(x, "DL5XYZ", c0 + 5.0, 0, -60);       /* the runner: "DL5XYZ 599 015" */
    rsay(x, "599", c0 + 6.0, 0, -60);
    rsay(x, "015", c0 + 6.8, 0, -60);
    rsay(x, "TU", c0 + 10.0, 25, -50);
  }
  rsay(x, "OK1HRA", t + 100, 300, -70);
  check(count(&got, "DL5XYZ") == 0, "DL5XYZ, a caller: never spotted");
  check(count(&got, "JA1ABC") == 1, "JA1ABC, the runner: spotted");
  skim_callev_free(x);

  printf("=== RTTY: the runner's FIGS lost — the text reads JAQABC, the reader JA1ABC\n");
  g_ptr_array_set_size(got.calls, 0);
  x = skim_callev_new_rtty(SKIM_CALLEV_BALANCED, on_spot, &got);
  t = 3000.0;
  for (int cyc = 0; cyc < 2; cyc++) {
    const double c0 = t + 15.0 * cyc;
    rsay(x, "CQ", c0, 0, -60);
    rsay(x, "TEST", c0 + 0.6, 0, -60);
    SkimCallevWord *w = rword("JAQABC", "JA1ABC", TRUE, c0 + 1.5, 0, -60);
    skim_callev_feed(x, &w, 1);
    w = rword("JAQABC", "JA1ABC", TRUE, c0 + 3.0, 0, -60);
    skim_callev_feed(x, &w, 1);
  }
  rsay(x, "OK1HRA", t + 100, 300, -70);
  check(count(&got, "JA1ABC") == 1 && count(&got, "JAQABC") == 0,
        "JA1ABC spotted, JAQABC never");
  skim_callev_free(x);
  g_ptr_array_unref(got.calls);
}

/* the fixture: ionospotter-callev-replay's lines, byte for byte */
static int fixture(const char *tool) {
  const char *root = g_getenv("SKIM_CALLEV_FIXTURE");
  if (!root) { root = "/var/tmp/skimmer-iq/callev"; }
  GDir *d = g_dir_open(root, 0, NULL);
  if (!d) { printf("=== fixture: %s missing — skipped\n", root); return 0; }
  int n = 0;
  const char *e;
  while ((e = g_dir_read_name(d))) {
    char *hd = g_build_filename(root, e, NULL);
    char *want_p = g_build_filename(hd, "spots.jsonl", NULL);
    char *scp = g_build_filename(hd, "master.scp", NULL);
    char *want = NULL;
    if (g_file_get_contents(want_p, &want, NULL, NULL)) {
      printf("=== fixture %s\n", e);
      char *argv[] = { (char *)tool, "--preset", "balanced", "--scp", scp, hd, NULL };
      char *out = NULL;
      gint st = -1;
      g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, &out, NULL, &st, NULL);
      char *msg = g_strdup_printf("%s: the balanced preset's spots as recorded (%zu bytes)", e,
                                  out ? strlen(out) : 0);
      check(st == 0 && out && strcmp(out, want) == 0, msg);
      g_free(msg);
      g_free(out);
      n++;
    }
    g_free(want);
    g_free(scp);
    g_free(want_p);
    g_free(hd);
  }
  g_dir_close(d);
  return n;
}

int main(int argc, char **argv) {
  char *dir = g_dir_make_tmp("callev-XXXXXX", NULL);
  synthetic(dir);
  synthetic_rtty(dir);
  char *scp = g_build_filename(dir, "master.scp", NULL);
  g_unlink(scp);
  g_free(scp);
  g_rmdir(dir);
  g_free(dir);
  if (argc > 1) { fixture(argv[1]); }
  printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
  return fails ? 1 : 0;
}
