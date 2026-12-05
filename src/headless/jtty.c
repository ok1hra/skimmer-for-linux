/* jtty.c — JTTY beside the skimmer (jtty.h).
 *
 * A dial: digi_rx's stream (100 ms blocks) → a queue → its writer thread,
 * which keeps ionospotter-jttyd running and writes the audio to its stdin (a gap
 * in the IQ becomes that much silence, so the helper's clock stays the
 * dial's; a gap over a minute or a helper that died starts a new one) → its
 * reader thread parses the helper's lines into the messages (kept 15 min
 * for the page) and spots their senders.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "jtty.h"

#include <gio/gio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "digi_rx.h"
#include "json.h"
#include "../engine/callsign.h"

const SkimJttyDial SKIM_JTTY_DIALS[] = {
  { "160m", 1839000 }, { "80m", 3572000 }, { "40m", 7078000 }, { "30m", 10140000 },
  { "20m", 14090000 }, { "17m", 18104000 }, { "15m", 21090000 }, { "12m", 24920000 },
  { "10m", 28090000 }, { "6m", 50160000 }, { NULL, 0 },
};

gboolean skim_jtty_covers(double centre, double rate, double dial_hz) {
  const double edge = 0.45 * rate;
  return dial_hz + SKIM_JTTY_LO_HZ >= centre - edge && dial_hz + SKIM_JTTY_HI_HZ <= centre + edge;
}

gboolean skim_jtty_parse_line(const char *line, SkimJttyUpdate *out) {
  memset(out, 0, sizeof *out);
  if (!line || line[0] != 'U' || line[1] != ' ') { return FALSE; }
  long long id = 0;
  int state = 0, snr = 0, used = 0;
  char f[32], s0[32], s1[32];
  if (sscanf(line + 2, "%lld %d %31s %d %31s %31s %n", &id, &state, f, &snr, s0, s1, &used) < 6) { return FALSE; }
  if (state < 0 || state > 3) { return FALSE; }
  out->id = id;
  out->state = state;
  out->freq = g_ascii_strtod(f, NULL);
  out->snr = snr;
  out->start = g_ascii_strtod(s0, NULL);
  out->latest = g_ascii_strtod(s1, NULL);
  if (used > 0) {
    g_strlcpy(out->text, line + 2 + used, sizeof out->text);
    g_strchomp(out->text);
  }
  return isfinite(out->freq);
}

/* the text's words, uppercase, at most n */
static guint words(const char *text, char w[][20], guint n) {
  guint k = 0;
  char **v = g_strsplit_set(text, " ", -1);
  for (char **x = v; *x && k < n; x++) {
    if (!**x) { continue; }
    g_strlcpy(w[k], *x, 20);
    for (char *c = w[k]; *c; c++) { *c = g_ascii_toupper(*c); }
    k++;
  }
  g_strfreev(v);
  return k;
}
static gboolean call_like(const char *w) {
  return strlen(w) >= 3 && strcmp(w, "CQ") != 0 && strcmp(w, "DE") != 0 && strcmp(w, "TEST") != 0 &&
         skim_callsign_is_valid(w);
}

gboolean skim_jtty_sender(const char *text, char *call, gsize size, gboolean *cq) {
  char w[24][20];
  const guint n = words(text ? text : "", w, G_N_ELEMENTS(w));
  *cq = FALSE;
  /* "… DE CALL": the station sending */
  for (guint i = 0; i + 1 < n; i++) {
    if (strcmp(w[i], "DE") == 0 && call_like(w[i + 1])) {
      g_strlcpy(call, w[i + 1], size);
      for (guint k = 0; k < i; k++) { if (strcmp(w[k], "CQ") == 0) { *cq = TRUE; } }
      return TRUE;
    }
  }
  /* "CQ [TEST|DX|…] CALL …" and "CALL CQ" (JTTY's own "CQ KA1ABC CQ") */
  for (guint i = 0; i < n; i++) {
    if (strcmp(w[i], "CQ") != 0) { continue; }
    for (guint k = i + 1; k < n && k <= i + 3; k++) {
      if (call_like(w[k])) { g_strlcpy(call, w[k], size); *cq = TRUE; return TRUE; }
    }
    if (i > 0 && call_like(w[i - 1])) { g_strlcpy(call, w[i - 1], size); *cq = TRUE; return TRUE; }
  }
  return FALSE;
}

char *skim_jtty_find_decoder(void) {
  char *self = g_file_read_link("/proc/self/exe", NULL);
  if (self) {
    char *dir = g_path_get_dirname(self);
    const char *const tries[] = { "ionospotter-jttyd", "vendor/wsjtx-jtty/ionospotter-jttyd",
                                  "../vendor/wsjtx-jtty/ionospotter-jttyd", NULL };
    for (const char *const *t = tries; *t; t++) {
      char *p = g_build_filename(dir, *t, NULL);
      if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE) && !g_file_test(p, G_FILE_TEST_IS_DIR)) {
        char *c = g_canonicalize_filename(p, NULL);
        g_free(p); g_free(dir); g_free(self);
        return c;
      }
      g_free(p);
    }
    g_free(dir);
    g_free(self);
  }
  return g_find_program_in_path("ionospotter-jttyd");
}

/* ---- the whole ------------------------------------------------------------------- */

typedef struct {
  gint64  start_ms;
  guint   n;
  gint16  pcm[];
} Chunk;

typedef struct {
  gint64   key;                        /* slot << 40 | the helper's run << 32 | id */
  guint    slot;
  double   audio_hz;
  int      snr;
  gint64   start_ms, latest_ms, updated_ms;
  int      state;
  char     text[96];
  char     call[20];
} Msg;

typedef struct _SkimHdJtty SkimHdJtty;

typedef struct {
  SkimHdJtty *j;
  guint       idx, rx;
  char        band[16];
  double      dial_hz;
  SkimDigiRx *drx;
  GAsyncQueue *q;                      /* Chunk *, NULL = stop                   */
  GThread    *writer;
  /* the helper (writer thread's) */
  GSubprocess *proc;
  GThread    *reader;
  guint       run;                     /* the helper's number (ids are per run)  */
  gint64      origin_ms;               /* the wall time of its first sample      */
  gint64      fed;                     /* samples written                        */
} Slot;

struct _SkimHdJtty {
  SkimHdJttyConfig cfg;
  char        *decoder;
  guint        nb;
  char       **names;
  Slot         slot[SKIM_JTTY_MAX_SLOTS];
  guint        nslots;
  GMutex       lock;                   /* msgs, fold, counters                   */
  GHashTable  *msgs;                   /* key → Msg *                            */
  GHashTable  *fold;                   /* "CALL band" → last spot (s)            */
  guint64      spots, restarts;
};

static gint64 now_ms(void) { return g_get_real_time() / 1000; }

static void prune(SkimHdJtty *j, gint64 now) {
  GHashTableIter it;
  gpointer v;
  g_hash_table_iter_init(&it, j->msgs);
  while (g_hash_table_iter_next(&it, NULL, &v)) {
    if (((Msg *)v)->updated_ms < now - SKIM_JTTY_KEEP_S * 1000) { g_hash_table_iter_remove(&it); }
  }
  if (g_hash_table_size(j->fold) > 4096) {
    g_hash_table_iter_init(&it, j->fold);
    while (g_hash_table_iter_next(&it, NULL, &v)) {
      if (GPOINTER_TO_SIZE(v) + SKIM_JTTY_FOLD_S < (gsize)(now / 1000)) { g_hash_table_iter_remove(&it); }
    }
  }
}

/* a line of the helper: the message updated; its sender spotted once */
static void take(Slot *s, guint run, gint64 origin_ms, const SkimJttyUpdate *u) {
  SkimHdJtty *j = s->j;
  const gint64 now = now_ms();
  const gint64 key = ((gint64)s->idx << 40) | ((gint64)(run & 0xff) << 32) | (u->id & 0xffffffff);
  char call[20] = "";
  gboolean cq = FALSE, spot = FALSE;
  const gboolean has = skim_jtty_sender(u->text, call, sizeof call, &cq);
  g_mutex_lock(&j->lock);
  prune(j, now);
  Msg *m = g_hash_table_lookup(j->msgs, &key);
  if (!m) {
    m = g_new0(Msg, 1);
    m->key = key;
    m->slot = s->idx;
    g_hash_table_insert(j->msgs, &m->key, m);
  }
  m->audio_hz = u->freq;
  m->snr = u->snr;
  m->start_ms = origin_ms + (gint64)llround(u->start * 1000);
  m->latest_ms = origin_ms + (gint64)llround(u->latest * 1000);
  m->updated_ms = now;
  m->state = u->state;
  g_strlcpy(m->text, u->text, sizeof m->text);
  if (has && !m->call[0]) {
    g_strlcpy(m->call, call, sizeof m->call);
    char *fk = g_strdup_printf("%s %s", call, s->band);
    gpointer last;
    const gsize t = (gsize)(now / 1000);
    if (!(g_hash_table_lookup_extended(j->fold, fk, NULL, &last) && GPOINTER_TO_SIZE(last) + SKIM_JTTY_FOLD_S > t)) {
      g_hash_table_replace(j->fold, fk, GSIZE_TO_POINTER(t));
      j->spots++;
      spot = TRUE;
    } else {
      g_free(fk);
    }
  }
  const double rf = s->dial_hz + u->freq + 47;   /* the signal's middle: 4 tones of 31.25 Hz */
  const int snr = u->snr;
  char text[sizeof m->text];
  g_strlcpy(text, m->text, sizeof text);       /* the message so far, outside the lock */
  g_mutex_unlock(&j->lock);
  if (spot && j->cfg.spot) { j->cfg.spot(call, rf, snr, cq, s->band, now / 1000, text, j->cfg.user); }
}

typedef struct {
  Slot   *s;
  GInputStream *out;
  guint   run;
  gint64  origin_ms;
} ReaderArg;

static gpointer reader_main(gpointer p) {
  ReaderArg *a = p;
  GDataInputStream *d = g_data_input_stream_new(a->out);
  for (;;) {
    gsize len = 0;
    char *line = g_data_input_stream_read_line_utf8(d, &len, NULL, NULL);
    if (!line) { break; }
    SkimJttyUpdate u;
    if (skim_jtty_parse_line(line, &u)) { take(a->s, a->run, a->origin_ms, &u); }
    g_free(line);
  }
  g_object_unref(d);
  g_free(a);
  return NULL;
}

static void helper_stop(Slot *s) {
  if (!s->proc) { return; }
  GOutputStream *in = g_subprocess_get_stdin_pipe(s->proc);
  if (in) { g_output_stream_close(in, NULL, NULL); }   /* EOF: the last window, the terminal lines */
  g_subprocess_wait(s->proc, NULL, NULL);
  if (s->reader) { g_thread_join(s->reader); s->reader = NULL; }
  g_clear_object(&s->proc);
}

static gboolean helper_start(Slot *s, gint64 origin_ms) {
  SkimHdJtty *j = s->j;
  if (!j->decoder) { return FALSE; }
  char f0[16], ftol[16];
  g_snprintf(f0, sizeof f0, "%d", SKIM_JTTY_F0);
  g_snprintf(ftol, sizeof ftol, "%d", SKIM_JTTY_FTOL);
  GError *e = NULL;
  /* nice 10, as the other decoders */
  s->proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE, &e,
                             "nice", "-n", "10", j->decoder, f0, ftol, NULL);
  if (!s->proc) {
    g_warning("jtty: %s: %s", s->band, e->message);
    g_error_free(e);
    return FALSE;
  }
  s->run++;
  s->origin_ms = origin_ms;
  s->fed = 0;
  ReaderArg *a = g_new0(ReaderArg, 1);
  a->s = s;
  a->out = g_subprocess_get_stdout_pipe(s->proc);
  a->run = s->run;
  a->origin_ms = origin_ms;
  s->reader = g_thread_new("skim-jtty-rd", reader_main, a);
  if (s->run > 1) {
    g_mutex_lock(&j->lock);
    j->restarts++;
    g_mutex_unlock(&j->lock);
  }
  return TRUE;
}

static gboolean write_all(Slot *s, const gint16 *pcm, guint n) {
  GOutputStream *in = g_subprocess_get_stdin_pipe(s->proc);
  if (!in) { return FALSE; }
  gsize done = 0;
  const gboolean ok = g_output_stream_write_all(in, pcm, n * sizeof *pcm, &done, NULL, NULL);
  if (ok) { s->fed += n; }
  return ok;
}

static gpointer writer_main(gpointer p) {
  Slot *s = p;
  static const gint16 zeros[SKIM_DIGI_RATE / 10];
  for (;;) {
    Chunk *c = g_async_queue_pop(s->q);
    if (!c->n && c->start_ms < 0) { g_free(c); break; }   /* stop */
    if (s->proc) {
      /* the helper's clock: a gap in the IQ is silence; one over a minute,
       * or a block from before (a clock step), a new helper */
      const gint64 at = s->origin_ms + s->fed * 1000 / SKIM_DIGI_RATE, gap = c->start_ms - at;
      if (gap > 60000 || gap < -2000) { helper_stop(s); }   /* a helper that died: its write fails below */
      else {
        for (gint64 left = gap > 200 ? gap * SKIM_DIGI_RATE / 1000 : 0; left > 0 && s->proc;) {
          const guint k = (guint)MIN(left, (gint64)G_N_ELEMENTS(zeros));
          if (!write_all(s, zeros, k)) { helper_stop(s); break; }
          left -= k;
        }
      }
    }
    if (!s->proc && !helper_start(s, c->start_ms)) { g_free(c); continue; }
    if (!write_all(s, c->pcm, c->n)) {
      g_warning("jtty: %s: the decoder stopped — started again", s->band);
      helper_stop(s);
    }
    g_free(c);
  }
  helper_stop(s);
  return NULL;
}

/* digi_rx's stream (the source's digi thread): into the dial's queue; a
 * helper far behind (30 s queued) drops blocks rather than the IQ thread */
static void on_stream(gint64 start_ms, const gint16 *pcm, guint n, gpointer user) {
  Slot *s = user;
  if (g_async_queue_length(s->q) > 300) { return; }
  Chunk *c = g_malloc(sizeof(Chunk) + n * sizeof(gint16));
  c->start_ms = start_ms;
  c->n = n;
  memcpy(c->pcm, pcm, n * sizeof(gint16));
  g_async_queue_push(s->q, c);
}

SkimHdJtty *skim_hd_jtty_new(const SkimHdJttyConfig *cfg, guint nb, const char *const *names,
                             const double *centres, const double *rates) {
  SkimHdJtty *j = g_new0(SkimHdJtty, 1);
  j->cfg = *cfg;
  j->decoder = cfg->decoder ? g_strdup(cfg->decoder) : skim_jtty_find_decoder();
  j->nb = nb;
  j->names = g_new0(char *, nb + 1);
  for (guint b = 0; b < nb; b++) { j->names[b] = g_strdup(names[b]); }
  g_mutex_init(&j->lock);
  j->msgs = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, g_free);
  j->fold = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint b = 0; b < nb; b++) {
    if (!cfg->band_on || !cfg->band_on[b]) { continue; }
    for (const SkimJttyDial *d = SKIM_JTTY_DIALS; d->band && j->nslots < SKIM_JTTY_MAX_SLOTS; d++) {
      if (!skim_jtty_covers(centres[b], rates[b], d->dial_hz)) { continue; }
      Slot *s = &j->slot[j->nslots];
      s->j = j;
      s->idx = j->nslots++;
      s->rx = b;
      g_strlcpy(s->band, d->band, sizeof s->band);
      s->dial_hz = d->dial_hz;
      s->drx = skim_digi_rx_new(rates[b], centres[b], d->dial_hz, SKIM_JTTY_LO_HZ, SKIM_JTTY_HI_HZ,
                                NULL, 0, NULL, NULL);
      skim_digi_rx_set_stream(s->drx, on_stream, s);
      s->q = g_async_queue_new();
      if (j->decoder) { s->writer = g_thread_new("skim-jtty-wr", writer_main, s); }
    }
  }
  return j;
}

void skim_hd_jtty_free(SkimHdJtty *j) {
  if (!j) { return; }
  for (guint i = 0; i < j->nslots; i++) {
    Slot *s = &j->slot[i];
    if (s->writer) {
      Chunk *stop = g_malloc0(sizeof(Chunk));
      stop->start_ms = -1;
      g_async_queue_push(s->q, stop);              /* after what is queued: nothing heard is lost */
      g_thread_join(s->writer);
    }
    Chunk *c;
    while ((c = g_async_queue_try_pop(s->q))) { g_free(c); }
    g_async_queue_unref(s->q);
    skim_digi_rx_free(s->drx);
  }
  g_hash_table_unref(j->msgs);
  g_hash_table_unref(j->fold);
  g_mutex_clear(&j->lock);
  g_strfreev(j->names);
  g_free(j->decoder);
  g_free(j);
}

void skim_hd_jtty_push_at(SkimHdJtty *j, guint b, const float *iq, guint n, gint64 t_end_us) {
  if (!j) { return; }
  for (guint i = 0; i < j->nslots; i++) {
    if (j->slot[i].rx == b) { skim_digi_rx_feed(j->slot[i].drx, iq, n, t_end_us); }
  }
}

gboolean skim_hd_jtty_band_used(SkimHdJtty *j, guint b) {
  if (!j) { return FALSE; }
  for (guint i = 0; i < j->nslots; i++) { if (j->slot[i].rx == b) { return TRUE; } }
  return FALSE;
}

static void jstr(GString *o, const char *v) {
  g_string_append_c(o, '"');
  skim_json_append(o, v);
  g_string_append_c(o, '"');
}

char *skim_hd_jtty_status_json(SkimHdJtty *j) {
  GString *o = g_string_new("{\"on\":true,\"decoder\":");
  g_string_append(o, j->decoder ? "true" : "false");
  g_string_append(o, ",\"dials\":[");
  for (guint i = 0; i < j->nslots; i++) {
    const Slot *s = &j->slot[i];
    g_string_append_printf(o, "%s{\"band\":", i ? "," : "");
    jstr(o, s->band);
    g_string_append_printf(o, ",\"mode\":\"JTTY\",\"dial_hz\":%.0f,\"rx\":%u,\"lo_hz\":%.0f,\"hi_hz\":%.0f}",
                           s->dial_hz, s->rx, s->dial_hz + SKIM_JTTY_LO_HZ, s->dial_hz + SKIM_JTTY_HI_HZ);
  }
  g_mutex_lock(&j->lock);
  g_string_append_printf(o, "],\"messages\":%u,\"spots\":%" G_GUINT64_FORMAT ",\"restarts\":%" G_GUINT64_FORMAT
                         ",\"recent\":[", g_hash_table_size(j->msgs), j->spots, j->restarts);
  GHashTableIter it;
  gpointer v;
  gboolean first = TRUE;
  const gint64 since = now_ms() - 1800 * 1000;
  g_hash_table_iter_init(&it, j->msgs);
  while (g_hash_table_iter_next(&it, NULL, &v)) {
    const Msg *m = v;
    if (!m->call[0] || m->updated_ms < since) { continue; }
    g_string_append(o, first ? "{\"call\":" : ",{\"call\":");
    first = FALSE;
    jstr(o, m->call);
    g_string_append(o, ",\"band\":");
    jstr(o, j->slot[m->slot].band);
    g_string_append_c(o, '}');
  }
  g_mutex_unlock(&j->lock);
  g_string_append(o, "]}");
  return g_string_free(o, FALSE);
}

static gint by_start(gconstpointer a, gconstpointer b) {
  const Msg *x = *(Msg *const *)a, *y = *(Msg *const *)b;
  return x->start_ms < y->start_ms ? -1 : x->start_ms > y->start_ms;
}

char *skim_hd_jtty_messages_json(SkimHdJtty *j, double dial_hz, gint64 since_ms) {
  const gint64 now = now_ms();
  GString *o = g_string_new(NULL);
  g_string_append_printf(o, "{\"now\":%" G_GINT64_FORMAT ",\"messages\":[", now);
  g_mutex_lock(&j->lock);
  prune(j, now);
  GPtrArray *l = g_ptr_array_new();
  GHashTableIter it;
  gpointer v;
  g_hash_table_iter_init(&it, j->msgs);
  while (g_hash_table_iter_next(&it, NULL, &v)) {
    const Msg *m = v;
    if (m->updated_ms <= since_ms) { continue; }
    if (dial_hz > 0 && fabs(j->slot[m->slot].dial_hz - dial_hz) > 1) { continue; }
    g_ptr_array_add(l, v);
  }
  g_ptr_array_sort(l, by_start);
  static const char *const ST[] = { "growing", "complete", "expired", "ended" };
  for (guint i = 0; i < l->len; i++) {
    const Msg *m = l->pdata[i];
    g_string_append_printf(o, "%s{\"id\":%" G_GINT64_FORMAT ",\"dial\":%.0f,\"band\":", i ? "," : "", m->key,
                           j->slot[m->slot].dial_hz);
    jstr(o, j->slot[m->slot].band);
    g_string_append_printf(o, ",\"audioHz\":%.1f,\"snr\":%d,\"startT\":%" G_GINT64_FORMAT ",\"latestT\":%" G_GINT64_FORMAT
                           ",\"updated\":%" G_GINT64_FORMAT ",\"text\":", m->audio_hz, m->snr, m->start_ms,
                           m->latest_ms, m->updated_ms);
    jstr(o, m->text);
    g_string_append_printf(o, ",\"complete\":%s,\"status\":\"%s\",\"call\":", m->state == 1 ? "true" : "false",
                           ST[CLAMP(m->state, 0, 3)]);
    jstr(o, m->call);
    g_string_append_c(o, '}');
  }
  g_mutex_unlock(&j->lock);
  g_ptr_array_unref(l);
  g_string_append(o, "]}");
  return g_string_free(o, FALSE);
}
