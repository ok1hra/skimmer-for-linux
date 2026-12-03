/* record.c — see record.h. Part of IonoSpotter. GPL-3.0-or-later. */
#include "record.h"

#include <stdio.h>
#include <string.h>

/* One file (a pair, phased) of the recording: a UTC hour at most. */
typedef struct {
  char   *path, *path_b;       /* …/YYYYMMDD-<band>-HHMMZ.cf32 (-b: antenna B) */
  gint64  t0_us;               /* real time of its first block                 */
  gint64  hour;                /* its UTC hour (unix s / 3600)                 */
  guint64 frames;              /* receiver thread; final once the next opens   */
} Seg;

struct _Rec {
  char        *dir, *band;
  char         label[96];
  double       ppm;
  gint64       at_us;          /* real time to start, 0 = at once              */
  guint64      max_frames;
  double       minutes;        /* the whole recording, over its files          */
  /* receiver thread */
  gboolean     started, ended;
  guint64      frames;
  double       rate, centre;
  Seg         *seg;            /* the file being written                        */
  /* writer: a queue of Item */
  GAsyncQueue *q;
  GThread     *th;
  /* a phased band (docs/PHASING.md): antenna B beside A, sample for sample */
  gboolean     paired;
};

/* the writer's queue: a block, or a new file to go on in (the one before it
 * closed, its .meta written), or the end */
typedef struct {
  GBytes *data;
  Seg    *open;
  gboolean end;
} Item;

static void rec_meta_one(Rec *r, const Seg *g, gint64 t1_us, const char *path, const char *pair_line);

static void rec_meta(Rec *r, const Seg *g, gint64 t1_us) {
  if (!r->paired) {
    rec_meta_one(r, g, t1_us, g->path, "");
    return;
  }
  char *ba = g_path_get_basename(g->path), *bb = g_path_get_basename(g->path_b);
  char *la = g_strdup_printf("antenna: A (IN1) of a phased pair\npair_b: %s\n", bb);
  char *lb = g_strdup_printf("antenna: B (IN2) of a phased pair\npair_a: %s\n", ba);
  rec_meta_one(r, g, t1_us, g->path, la);
  rec_meta_one(r, g, t1_us, g->path_b, lb);
  g_free(la);
  g_free(lb);
  g_free(ba);
  g_free(bb);
}

static void rec_meta_one(Rec *r, const Seg *g, gint64 t1_us, const char *path, const char *pair_line) {
  GDateTime *t = g_date_time_new_from_unix_local(g->t0_us / G_USEC_PER_SEC);
  char *start = g_date_time_format(t, "%Y-%m-%d %H:%M:%S %z");
  g_date_time_unref(t);
  char *meta = g_strdup_printf(
      "file: %s\nstart: %s\nstart_unix: %.3f\n"
      "source: ionospotter %s\n"
      "format: cf32 interleaved I,Q — TRUE spectrum orientation\n"
      "center_hz: %.0f\nrate_hz: %.0f\nclock_ppm: %.3f\nframes: %" G_GUINT64_FORMAT "\n"
      "duration_s: %.1f\nwall_s: %.1f\n%s---\n",
      path, start, g->t0_us / 1e6, r->label, r->centre, r->rate, r->ppm, g->frames,
      r->rate > 0 ? g->frames / r->rate : 0.0, (t1_us - g->t0_us) / 1e6, pair_line);
  char *mp = g_strdup_printf("%s.meta", path);
  GError *err = NULL;
  if (!g_file_set_contents(mp, meta, -1, &err)) {
    g_warning("record: %s: %s", mp, err->message);
    g_clear_error(&err);
  }
  g_free(mp);
  g_free(meta);
  g_free(start);
}

static void seg_free(Seg *g) {
  if (!g) { return; }
  g_free(g->path);
  g_free(g->path_b);
  g_free(g);
}

/* The file of the hour `now` falls in: <dir>/YYYYMMDD-<band>-HHMMZ.cf32
 * (2026-12-02, Dan: a file an hour, the day and the band first). */
static Seg *seg_new(Rec *r, gint64 now_us) {
  Seg *g = g_new0(Seg, 1);
  GDateTime *t = g_date_time_new_from_unix_utc(now_us / G_USEC_PER_SEC);
  char *day = g_date_time_format(t, "%Y%m%d"), *hm = g_date_time_format(t, "%H%MZ");
  g_date_time_unref(t);
  g->path = g_strdup_printf("%s/%s-%s-%s.cf32", r->dir, day, r->band, hm);
  if (r->paired) { g->path_b = g_strdup_printf("%s/%s-%s-%s-b.cf32", r->dir, day, r->band, hm); }
  g_free(day);
  g_free(hm);
  g->t0_us = now_us;
  g->hour = now_us / G_USEC_PER_SEC / 3600;
  return g;
}

static void push(Rec *r, GBytes *data, Seg *open, gboolean end) {
  Item *it = g_new0(Item, 1);
  it->data = data;
  it->open = open;
  it->end = end;
  g_async_queue_push(r->q, it);
}

static gpointer rec_writer(gpointer data) {
  Rec *r = data;
  Seg *g = NULL;
  FILE *f = NULL, *fb = NULL;
  guint files = 0;
  /* the file before: closed, its .meta written */
  #define CLOSE_SEG()                                                                   \
    do {                                                                                \
      if (f) { fclose(f); f = NULL; }                                                   \
      if (fb) { fclose(fb); fb = NULL; }                                                \
      if (g) {                                                                          \
        rec_meta(r, g, g_get_real_time());                                              \
        g_message("record: %s done (%.1f min)", g->path, g->frames / r->rate / 60.0);   \
        seg_free(g);                                                                    \
        g = NULL;                                                                       \
      }                                                                                 \
    } while (0)
  for (;;) {
    Item *it = g_async_queue_pop(r->q);
    if (it->open || it->end) {
      CLOSE_SEG();
      const gboolean end = it->end;
      if (it->open) {
        g = it->open;
        files++;
        f = fopen(g->path, "wb");
        if (!f) { g_warning("record: cannot write %s", g->path); }
        if (g->path_b) {
          fb = fopen(g->path_b, "wb");
          if (!fb) { g_warning("record: cannot write %s", g->path_b); }
        }
      }
      g_free(it);
      if (end) { break; }
      continue;
    }
    gsize len;
    const guint8 *d = g_bytes_get_data(it->data, &len);
    /* paired: each block holds A's frames, then B's as many */
    const gsize la = r->paired ? len / 2 : len;
    if (f && fwrite(d, 1, la, f) != la) {
      g_warning("record: %s: write failed — this file stopped", g->path);
      fclose(f);
      f = NULL;
    }
    if (fb && fwrite(d + la, 1, len - la, fb) != len - la) {
      g_warning("record: %s: write failed — this file stopped", g->path_b);
      fclose(fb);
      fb = NULL;
    }
    g_bytes_unref(it->data);
    g_free(it);
  }
  #undef CLOSE_SEG
  g_message("record: %s finished — %u file%s, %.1f min", r->band, files, files == 1 ? "" : "s",
            r->rate > 0 ? r->frames / r->rate / 60.0 : 0.0);
  return NULL;
}

/* Receiver thread: start at the set time, a new file each UTC hour, stop
 * after the set length. */
void skim_rec_push(Rec *r, const float *iq, guint n, double rate, double centre) {
  skim_rec_push2(r, iq, NULL, n, rate, centre);
}

void skim_rec_set_paired(Rec *r) { r->paired = TRUE; }

void skim_rec_push2(Rec *r, const float *iq, const float *iq_b, guint n, double rate,
                    double centre) {
  if (r->ended) { return; }
  const gint64 now = g_get_real_time();
  if (!r->started) {
    if (r->at_us && now < r->at_us) { return; }
    r->rate = rate;
    r->centre = centre;
    r->max_frames = (guint64)(r->minutes * 60.0 * rate);
    r->q = g_async_queue_new();
    r->th = g_thread_new("record", rec_writer, r);
    r->started = TRUE;
    r->seg = seg_new(r, now);
    push(r, NULL, r->seg, FALSE);
    g_message("record: %s started (%.1f min, a file an hour)", r->seg->path, r->minutes);
  } else if (now / G_USEC_PER_SEC / 3600 != r->seg->hour) {
    r->seg = seg_new(r, now);                   /* the writer owns it from here */
    push(r, NULL, r->seg, FALSE);
  }
  const guint take = (guint)MIN((guint64)n, r->max_frames - r->frames);
  const gsize bytes = (gsize)take * 2 * sizeof(float);
  if (r->paired) {
    /* A then B (silence while B is missing: the files stay sample-aligned) */
    guint8 *blk = g_malloc(2 * bytes);
    memcpy(blk, iq, bytes);
    if (iq_b) { memcpy(blk + bytes, iq_b, bytes); } else { memset(blk + bytes, 0, bytes); }
    push(r, g_bytes_new_take(blk, 2 * bytes), NULL, FALSE);
  } else {
    push(r, g_bytes_new(iq, bytes), NULL, FALSE);
  }
  r->frames += take;
  r->seg->frames += take;
  if (r->frames >= r->max_frames) {
    r->ended = TRUE;
    push(r, NULL, NULL, TRUE);
  }
}

/* Teardown: an unfinished recording is closed with what it has. */
void skim_rec_free(Rec *r) {
  if (!r) { return; }
  if (r->started) {
    if (!r->ended) { push(r, NULL, NULL, TRUE); }
    g_thread_join(r->th);
    g_async_queue_unref(r->q);
  }
  g_free(r->dir);
  g_free(r->band);
  g_free(r);
}

Rec *skim_rec_new(const char *dir, const char *band, const char *label, double ppm,
                  gint64 at_us, double minutes) {
  Rec *r = g_new0(Rec, 1);
  r->dir = g_strdup(dir);
  r->band = g_strdup(band);
  g_strlcpy(r->label, label, sizeof(r->label));
  r->ppm = ppm;
  r->at_us = at_us;
  r->minutes = minutes;
  return r;
}
