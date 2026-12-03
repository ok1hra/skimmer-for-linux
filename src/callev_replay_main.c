/* ionospotter-callev-replay — the evidence extractor (callev.c) over a word dump.
 *
 *   ionospotter-callev-replay [--preset fast|balanced|strict] [--rtty] [--scp FILE] [--knob NAME=V]... DIR
 *
 * --rtty: DeepRTTY's words (SKIM_DRTTY_WTAP's dump) in the extractor's RTTY
 * mode (skim_callev_new_rtty); a dump whose words say "nc":33 is taken so
 * anyway.
 * DIR holds a replay's SKIM_DCW4_WTAP dump: words.wtap (a JSON line a v4
 * word) and words.wtap.map (stream µs, wall µs, slot, Hz, id — a line a word
 * the extractor ate, in that order). The words go in as the pipeline hands
 * them over (by wall time, a block at a time); every spot comes out as a
 * line {"ev":"spot","w":…,"hz":…,"call":…,"snr":…,"wpm":…[,"corr":…]} —
 * what the live pipeline decides on the same words (SKIM_CALLEV_TRACE), in
 * the prototype's format (/var/tmp/extract/proto/run.py), so compare's
 * analysis and the bench score it the same way.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine/callev.h"
#include "engine/callsign.h"

typedef struct {
  double te, hz;
  guint  slot;
} MapRec;

typedef struct {
  SkimCallevWord *w;
  guint64 id;
} Rec;

static int rec_t0(const void *a, const void *b) {
  const Rec *x = a, *y = b;
  if (x->w->t0 != y->w->t0) { return x->w->t0 < y->w->t0 ? -1 : 1; }
  return (x->id > y->id) - (x->id < y->id);
}

static int rec_te(const void *a, const void *b) {
  const Rec *x = a, *y = b;
  if (x->w->te != y->w->te) { return x->w->te < y->w->te ? -1 : 1; }
  if (x->w->t0 != y->w->t0) { return x->w->t0 < y->w->t0 ? -1 : 1; }
  return (x->id > y->id) - (x->id < y->id);
}

static void on_spot(const SkimCallevSpot *s, gpointer user) {
  (void)user;
  char t[G_ASCII_DTOSTR_BUF_SIZE], hz[G_ASCII_DTOSTR_BUF_SIZE], snr[G_ASCII_DTOSTR_BUF_SIZE];
  printf("{\"ev\":\"spot\",\"w\":%s,\"hz\":%s,\"call\":\"%s\",\"snr\":%s,\"wpm\":%.0f",
         g_ascii_formatd(t, sizeof t, "%.3f", s->t), g_ascii_formatd(hz, sizeof hz, "%.1f", s->hz),
         s->call, g_ascii_formatd(snr, sizeof snr, "%.1f", s->snr_db), s->wpm);
  if (s->corr[0]) { printf(",\"corr\":\"%s\"", s->corr); }
  printf("}\n");
}

int main(int argc, char **argv) {
  const char *preset_s = "balanced", *scp = NULL;
  gboolean proto = FALSE, rtty = FALSE;
  const char *dir = NULL;
  GPtrArray *knobs = g_ptr_array_new();
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--preset") == 0 && i + 1 < argc) { preset_s = argv[++i]; }
    else if (strcmp(argv[i], "--scp") == 0 && i + 1 < argc) { scp = argv[++i]; }
    else if (strcmp(argv[i], "--proto-dedup") == 0) { proto = TRUE; }
    else if (strcmp(argv[i], "--rtty") == 0) { rtty = TRUE; }
    else if (strcmp(argv[i], "--knob") == 0 && i + 1 < argc) { g_ptr_array_add(knobs, argv[++i]); }
    else if (argv[i][0] != '-' && !dir) { dir = argv[i]; }
    else {
      g_printerr("usage: ionospotter-callev-replay [--preset fast|balanced|strict] [--rtty] [--scp FILE] [--proto-dedup] [--knob NAME=V]... DIR\n");
      return 2;
    }
  }
  SkimCallevPreset preset;
  if (!dir || !skim_callev_preset_parse(preset_s, &preset)) {
    g_printerr("usage: ionospotter-callev-replay [--preset fast|balanced|strict] [--rtty] [--scp FILE] [--proto-dedup] [--knob NAME=V]... DIR\n");
    return 2;
  }
  char *scp_def = g_build_filename(g_get_user_config_dir(), "ionospotter", "master.scp", NULL);
  GError *err = NULL;
  if (!skim_callsign_dict_load(scp ? scp : scp_def, &err)) {
    g_printerr("ionospotter-callev-replay: MASTER.SCP: %s\n", err ? err->message : "?");
    return 2;
  }
  g_free(scp_def);

  /* the map: which words the extractor ate, when, from which slot */
  GHashTable *map = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
  char *mp = g_build_filename(dir, "words.wtap.map", NULL);
  FILE *fm = fopen(mp, "r");
  if (!fm) { g_printerr("ionospotter-callev-replay: %s: cannot read\n", mp); return 2; }
  char line[1 << 16];
  while (fgets(line, sizeof line, fm)) {
    gint64 ts, wall;
    guint slot;
    double hz;
    guint64 id;
    if (sscanf(line, "%" G_GINT64_FORMAT " %" G_GINT64_FORMAT " %u %lf %" G_GUINT64_FORMAT,
               &ts, &wall, &slot, &hz, &id) != 5) { continue; }
    gint64 *k = g_new(gint64, 1);
    *k = (gint64)id;
    MapRec *m = g_new(MapRec, 1);
    m->te = wall / 1e6;
    m->hz = hz;
    m->slot = slot;
    g_hash_table_replace(map, k, m);
  }
  fclose(fm);
  g_free(mp);

  /* the words */
  char *wp = g_build_filename(dir, "words.wtap", NULL);
  FILE *fw = fopen(wp, "r");
  if (!fw) { g_printerr("ionospotter-callev-replay: %s: cannot read\n", wp); return 2; }
  GArray *recs = g_array_new(FALSE, FALSE, sizeof(Rec));
  GString *buf = g_string_new(NULL);
  while (fgets(line, sizeof line, fw)) {
    g_string_append(buf, line);
    if (buf->len == 0 || buf->str[buf->len - 1] != '\n') { continue; }   /* a long line */
    const char *l = buf->str;
    const char *ip = strstr(l, "\"id\":");
    const gint64 id = ip ? g_ascii_strtoll(ip + 5, NULL, 10) : -1;
    MapRec *m = g_hash_table_lookup(map, &id);
    if (!m) { g_string_truncate(buf, 0); continue; }
    SkimCallevWord *w = skim_callev_word_parse(l);
    if (w && w->nc == 33) { rtty = TRUE; }
    if (!w) { g_string_truncate(buf, 0); continue; }
    w->te = m->te;
    w->t0 = m->te - w->d0;
    w->t1 = m->te - w->d1;
    w->slot = m->slot;
    w->hz = m->hz;
    Rec r = { .w = w, .id = (guint64)id };
    g_array_append_val(recs, r);
    g_string_truncate(buf, 0);
  }
  fclose(fw);
  g_free(wp);
  g_string_free(buf, TRUE);
  g_hash_table_unref(map);

  /* --proto-dedup: as the prototype loads them — by keying time, the same
   * word from two slots once, the earlier keyed (words.py load), which a live
   * run cannot know yet; without it the extractor drops the copy that came
   * second, as live (the default: the replay is the live pipeline's) */
  qsort(recs->data, recs->len, sizeof(Rec), rec_t0);
  GArray *keep = g_array_new(FALSE, FALSE, sizeof(Rec));
  guint lo = 0;
  for (guint i = 0; i < recs->len; i++) {
    if (!proto) { g_array_append_val(keep, g_array_index(recs, Rec, i)); continue; }
    Rec *r = &g_array_index(recs, Rec, i);
    while (lo < keep->len && r->w->t0 - g_array_index(keep, Rec, lo).w->t0 >= 0.5) { lo++; }
    gboolean dup = FALSE;
    const double f = isfinite(r->w->off) ? r->w->fhz + r->w->off : r->w->hz;
    for (guint j = lo; j < keep->len && !dup; j++) {
      const SkimCallevWord *x = g_array_index(keep, Rec, j).w;
      const double fx = isfinite(x->off) ? x->fhz + x->off : x->hz;
      dup = strcmp(x->text, r->w->text) == 0 && fabs(fx - f) < 15;
    }
    if (dup) { skim_callev_word_free(r->w); continue; }
    g_array_append_val(keep, *r);
  }
  g_array_unref(recs);
  qsort(keep->data, keep->len, sizeof(Rec), rec_te);

  SkimCallev *x = rtty ? skim_callev_new_rtty(preset, on_spot, NULL)
                       : skim_callev_new(preset, on_spot, NULL);
  for (guint i = 0; i < knobs->len; i++) {
    const char *kv = g_ptr_array_index(knobs, i), *eq = strchr(kv, '=');
    char *name = eq ? g_strndup(kv, eq - kv) : NULL;
    if (!eq || !skim_callev_set_knob(x, name, g_ascii_strtod(eq + 1, NULL))) {
      g_printerr("callev-replay: no knob %s\n", kv);
      return 2;
    }
    g_free(name);
  }
  SkimCallevWord **batch = g_new(SkimCallevWord *, keep->len ? keep->len : 1);
  for (guint i = 0; i < keep->len;) {
    guint n = 0;
    const double te = g_array_index(keep, Rec, i).w->te;
    while (i < keep->len && g_array_index(keep, Rec, i).w->te == te) {
      batch[n++] = g_array_index(keep, Rec, i).w;
      i++;
    }
    skim_callev_feed(x, batch, n);
  }
  skim_callev_flush(x);
  skim_callev_free(x);
  g_free(batch);
  g_array_unref(keep);
  return 0;
}
