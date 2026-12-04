/* speedtest.c — M-Lab's ndt7 from this PC (speedtest.h).
 *
 * One thread a test, its own GMainContext and SoupSession: the locate API
 * (a GET), then the download (the server sends binary messages for ~10 s; we
 * count them) and the upload (we send 64 KiB messages for 10 s; the server's
 * measurements — TCPInfo.BytesReceived over its ElapsedTime — say what got
 * through). libsoup's WebSocket has no buffered amount, so the upload keeps
 * at most WINDOW bytes beyond what the server last said it took in.
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "headless/speedtest.h"

#include "headless/json.h"

#include <libsoup/soup.h>
#include <string.h>

#define LOCATE  "https://locate.measurementlab.net/v2/nearest/ndt/ndt7"
#define PROTO   "net.measurementlab.ndt.v7"
#define CHUNK   (64 * 1024)
#define WINDOW  (16u * 1024 * 1024)

struct _SkimHdSpeedtest {
  GMutex        mu;
  char         *path, *version, *locate;
  GThread      *th;
  GCancellable *cancel;
  guint         secs;
  /* under mu */
  gboolean      running;
  char          phase[12];
  double        live, down, up;      /* Mbit/s; < 0 none */
  char         *server, *error;
  gint64        t;                   /* the result's time (unix s) */
};

/* ---- the parts --------------------------------------------------------------- */

static char *re_get(const char *text, const char *pat) {
  GRegex *re = g_regex_new(pat, G_REGEX_DOTALL, 0, NULL);
  GMatchInfo *mi = NULL;
  char *out = NULL;
  if (re && text && g_regex_match(re, text, 0, &mi)) { out = g_match_info_fetch(mi, 1); }
  if (mi) { g_match_info_free(mi); }
  if (re) { g_regex_unref(re); }
  return out;
}

/* Go's JSON writes & as \u0026 (and may write / as \/) */
static char *unescape_url(char *u) {
  if (!u) { return NULL; }
  GString *o = g_string_new(NULL);
  for (const char *p = u; *p; p++) {
    if (g_str_has_prefix(p, "\\u0026")) { g_string_append_c(o, '&'); p += 5; }
    else if (p[0] == '\\' && p[1] == '/') { g_string_append_c(o, '/'); p++; }
    else { g_string_append_c(o, *p); }
  }
  g_free(u);
  return g_string_free(o, FALSE);
}

gboolean skim_hd_ndt7_locate_parse(const char *json, char **down, char **up, char **where) {
  *down = *up = *where = NULL;
  /* the first result: wss (TLS) where it is offered, else ws */
  for (int tls = 1; tls >= 0 && !*down; tls--) {
    const char *s = tls ? "wss" : "ws";
    char *pd = g_strdup_printf("\"%s:///ndt/v7/download\"\\s*:\\s*\"([^\"]+)\"", s);
    char *pu = g_strdup_printf("\"%s:///ndt/v7/upload\"\\s*:\\s*\"([^\"]+)\"", s);
    *down = unescape_url(re_get(json, pd));
    *up = unescape_url(re_get(json, pu));
    g_free(pd);
    g_free(pu);
    if (!*down || !*up) { g_clear_pointer(down, g_free); g_clear_pointer(up, g_free); }
  }
  if (!*down) { return FALSE; }
  char *city = re_get(json, "\"city\"\\s*:\\s*\"([^\"]*)\""), *cc = re_get(json, "\"country\"\\s*:\\s*\"([^\"]*)\"");
  char *mach = re_get(json, "\"machine\"\\s*:\\s*\"([^\"]*)\"");
  *where = city && *city ? g_strdup_printf("%s%s%s", city, cc && *cc ? ", " : "", cc ? cc : "")
                         : g_strdup(mach ? mach : "M-Lab");
  g_free(city);
  g_free(cc);
  g_free(mach);
  return TRUE;
}

gboolean skim_hd_ndt7_measurement(const char *json, guint64 *bytes, guint64 *us) {
  static const char *const WHERE[][3] = {
    { "\"TCPInfo\"\\s*:\\s*\\{([^}]*)\\}", "\"BytesReceived\"\\s*:\\s*([0-9]+)", "\"ElapsedTime\"\\s*:\\s*([0-9]+)" },
    { "\"AppInfo\"\\s*:\\s*\\{([^}]*)\\}", "\"NumBytes\"\\s*:\\s*([0-9]+)", "\"ElapsedTime\"\\s*:\\s*([0-9]+)" },
  };
  for (guint k = 0; k < G_N_ELEMENTS(WHERE); k++) {
    char *obj = re_get(json, WHERE[k][0]);
    char *b = obj ? re_get(obj, WHERE[k][1]) : NULL, *t = obj ? re_get(obj, WHERE[k][2]) : NULL;
    const gboolean ok = b && t;
    if (ok) {
      *bytes = g_ascii_strtoull(b, NULL, 10);
      *us = g_ascii_strtoull(t, NULL, 10);
    }
    g_free(obj);
    g_free(b);
    g_free(t);
    if (ok && *us > 0) { return TRUE; }
  }
  return FALSE;
}

/* ---- the state --------------------------------------------------------------- */

static void set_phase(SkimHdSpeedtest *s, const char *phase) {
  g_mutex_lock(&s->mu);
  g_strlcpy(s->phase, phase, sizeof(s->phase));
  s->live = -1;
  g_mutex_unlock(&s->mu);
}

static void set_live(SkimHdSpeedtest *s, double mbps) {
  g_mutex_lock(&s->mu);
  s->live = mbps;
  g_mutex_unlock(&s->mu);
}

static void keep(SkimHdSpeedtest *s) {
  if (!s->path) { return; }
  g_mutex_lock(&s->mu);
  char *srv = skim_json_str(s->server ? s->server : "");
  char *j = g_strdup_printf("{\"down\":%.3f,\"up\":%.3f,\"server\":\"%s\",\"t\":%" G_GINT64_FORMAT "}\n",
                            s->down, s->up, srv, s->t);
  g_mutex_unlock(&s->mu);
  g_file_set_contents(s->path, j, -1, NULL);
  g_free(j);
  g_free(srv);
}

static void load(SkimHdSpeedtest *s) {
  char *text = NULL;
  if (!s->path || !g_file_get_contents(s->path, &text, NULL, NULL)) { return; }
  char *d = re_get(text, "\"down\"\\s*:\\s*([0-9.]+)"), *u = re_get(text, "\"up\"\\s*:\\s*([0-9.]+)");
  char *srv = re_get(text, "\"server\"\\s*:\\s*\"([^\"]*)\""), *t = re_get(text, "\"t\"\\s*:\\s*([0-9]+)");
  if (d && u && t) {
    s->down = g_ascii_strtod(d, NULL);
    s->up = g_ascii_strtod(u, NULL);
    s->t = g_ascii_strtoll(t, NULL, 10);
    s->server = g_strdup(srv ? srv : "");
    g_strlcpy(s->phase, "done", sizeof(s->phase));
  }
  g_free(d);
  g_free(u);
  g_free(srv);
  g_free(t);
  g_free(text);
}

/* ---- one direction ----------------------------------------------------------- */

typedef struct {
  SkimHdSpeedtest         *s;
  GMainContext            *ctx;
  GMainLoop               *loop;
  SoupWebsocketConnection *c;
  GError                  *err;
  gboolean                 up, closing, done;
  gint64                   t0, tlast, deadline;
  guint64                  bytes, sent, srv_bytes, srv_us;
  GBytes                  *chunk;
} Ws;

static void on_connected(GObject *src, GAsyncResult *res, gpointer user) {
  Ws *w = user;
  w->c = soup_session_websocket_connect_finish(SOUP_SESSION(src), res, &w->err);
  g_main_loop_quit(w->loop);
}

static void on_message(SoupWebsocketConnection *c, gint type, GBytes *msg, gpointer user) {
  (void)c;
  Ws *w = user;
  const gint64 now = g_get_monotonic_time();
  if (type == SOUP_WEBSOCKET_DATA_BINARY) {
    w->bytes += g_bytes_get_size(msg);
    w->tlast = now;
    if (!w->up && now > w->t0) { set_live(w->s, (double)w->bytes * 8.0 / (double)(now - w->t0)); }
  } else {
    gsize n = 0;
    const char *d = g_bytes_get_data(msg, &n);
    char *text = g_strndup(d, n);
    guint64 b = 0, us = 0;
    if (w->up && skim_hd_ndt7_measurement(text, &b, &us)) {
      w->srv_bytes = b;
      w->srv_us = us;
      set_live(w->s, (double)b * 8.0 / (double)us);
    }
    g_free(text);
  }
}

static void on_closed(SoupWebsocketConnection *c, gpointer user) {
  (void)c;
  Ws *w = user;
  w->done = TRUE;
  g_main_loop_quit(w->loop);
}

static void on_error(SoupWebsocketConnection *c, GError *e, gpointer user) {
  (void)c;
  Ws *w = user;
  if (!w->err) { w->err = g_error_copy(e); }
}

static void close_once(Ws *w) {
  if (w->closing) { return; }
  w->closing = TRUE;
  if (soup_websocket_connection_get_state(w->c) == SOUP_WEBSOCKET_STATE_OPEN) {
    soup_websocket_connection_close(w->c, SOUP_WEBSOCKET_CLOSE_NORMAL, NULL);
  }
  w->deadline = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;   /* the close's answer */
}

/* every 2 ms: the upload's messages, the deadline, a cancel */
static gboolean tick(gpointer user) {
  Ws *w = user;
  const gint64 now = g_get_monotonic_time();
  if (g_cancellable_is_cancelled(w->s->cancel) && !w->err) {
    g_set_error(&w->err, G_IO_ERROR, G_IO_ERROR_CANCELLED, "stopped");
    close_once(w);
  }
  if (now >= w->deadline) {
    if (w->closing) {
      w->done = TRUE;
      g_main_loop_quit(w->loop);
      return G_SOURCE_REMOVE;
    }
    close_once(w);
    return G_SOURCE_CONTINUE;
  }
  if (w->up && !w->closing && soup_websocket_connection_get_state(w->c) == SOUP_WEBSOCKET_STATE_OPEN) {
    for (int i = 0; i < 8 && w->sent < w->srv_bytes + WINDOW; i++) {
      gsize n = 0;
      const void *d = g_bytes_get_data(w->chunk, &n);
      soup_websocket_connection_send_binary(w->c, d, n);
      w->sent += n;
    }
  }
  return G_SOURCE_CONTINUE;
}

/* one direction; its speed in Mbit/s, < 0 and *err on a failure */
static double run_ws(SkimHdSpeedtest *s, SoupSession *sess, GMainContext *ctx, const char *url, gboolean up,
                     GError **err) {
  Ws w = { .s = s, .ctx = ctx, .up = up };
  w.loop = g_main_loop_new(ctx, FALSE);
  SoupMessage *msg = soup_message_new("GET", url);
  if (!msg) {
    g_set_error(err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "a bad URL from M-Lab");
    g_main_loop_unref(w.loop);
    return -1;
  }
  char *protos[] = { (char *)PROTO, NULL };
  soup_session_websocket_connect_async(sess, msg, NULL, protos, G_PRIORITY_DEFAULT, s->cancel, on_connected, &w);
  g_main_loop_run(w.loop);
  g_object_unref(msg);
  if (!w.c) {
    g_propagate_prefixed_error(err, w.err, "%s: ", up ? "upload" : "download");
    g_main_loop_unref(w.loop);
    return -1;
  }
  soup_websocket_connection_set_max_incoming_payload_size(w.c, 1 << 25);
  g_signal_connect(w.c, "message", G_CALLBACK(on_message), &w);
  g_signal_connect(w.c, "closed", G_CALLBACK(on_closed), &w);
  g_signal_connect(w.c, "error", G_CALLBACK(on_error), &w);
  if (up) {
    guint8 *buf = g_malloc(CHUNK);
    for (gsize i = 0; i < CHUNK; i += 4) {
      const guint32 r = g_random_int();
      memcpy(buf + i, &r, 4);
    }
    w.chunk = g_bytes_new_take(buf, CHUNK);
  }
  w.t0 = w.tlast = g_get_monotonic_time();
  /* the upload ends when we say; the download when the server does (a guard) */
  w.deadline = w.t0 + (gint64)(up ? s->secs : s->secs + 5) * G_USEC_PER_SEC;
  GSource *t = g_timeout_source_new(2);
  g_source_set_callback(t, tick, &w, NULL);
  g_source_attach(t, ctx);
  if (!w.done) { g_main_loop_run(w.loop); }
  g_source_destroy(t);
  g_source_unref(t);
  g_signal_handlers_disconnect_by_data(w.c, &w);
  g_object_unref(w.c);
  if (w.chunk) { g_bytes_unref(w.chunk); }
  g_main_loop_unref(w.loop);
  double mbps = -1;
  if (up) {
    if (w.srv_us > 0) { mbps = (double)w.srv_bytes * 8.0 / (double)w.srv_us; }
  } else if (w.tlast > w.t0 && w.bytes > 0) {
    mbps = (double)w.bytes * 8.0 / (double)(w.tlast - w.t0);
  }
  if (mbps < 0) {
    if (w.err) { g_propagate_prefixed_error(err, w.err, "%s: ", up ? "upload" : "download"); }
    else { g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "%s: the server measured nothing", up ? "upload" : "download"); }
  } else {
    g_clear_error(&w.err);
  }
  return mbps;
}

/* ---- the test ---------------------------------------------------------------- */

static gpointer thread_main(gpointer user) {
  SkimHdSpeedtest *s = user;
  GMainContext *ctx = g_main_context_new();
  g_main_context_push_thread_default(ctx);
  char *ua = g_strdup_printf("ionospotter/%s", s->version);
  SoupSession *sess = soup_session_new_with_options("user-agent", ua, "timeout", 20, NULL);
  GError *err = NULL;
  char *down = NULL, *up = NULL, *where = NULL;
  double dm = -1, um = -1;

  set_phase(s, "locate");
  char *url = g_strdup_printf("%s%sclient_name=ionospotter&client_version=%s", s->locate,
                              strchr(s->locate, '?') ? "&" : "?", s->version);
  SoupMessage *m = soup_message_new("GET", url);
  GBytes *body = m ? soup_session_send_and_read(sess, m, s->cancel, &err) : NULL;
  if (m && body && soup_message_get_status(m) != SOUP_STATUS_OK) {
    g_set_error(&err, G_IO_ERROR, G_IO_ERROR_FAILED, "M-Lab's locate: HTTP %u", soup_message_get_status(m));
  }
  if (!err && body) {
    gsize n = 0;
    const char *d = g_bytes_get_data(body, &n);
    char *text = g_strndup(d, n);
    if (!skim_hd_ndt7_locate_parse(text, &down, &up, &where)) {
      g_set_error(&err, G_IO_ERROR, G_IO_ERROR_FAILED, "M-Lab's locate named no ndt7 server");
    }
    g_free(text);
  } else if (!err) {
    g_set_error(&err, G_IO_ERROR, G_IO_ERROR_FAILED, "M-Lab's locate: no answer");
  }
  if (body) { g_bytes_unref(body); }
  if (m) { g_object_unref(m); }
  g_free(url);

  if (!err) {
    set_phase(s, "download");
    dm = run_ws(s, sess, ctx, down, FALSE, &err);
  }
  if (!err) {
    set_phase(s, "upload");
    um = run_ws(s, sess, ctx, up, TRUE, &err);
  }
  g_mutex_lock(&s->mu);
  s->running = FALSE;
  s->live = -1;
  g_clear_pointer(&s->error, g_free);
  if (err) {
    g_strlcpy(s->phase, "error", sizeof(s->phase));
    s->error = g_strdup(err->message);
  } else {
    g_strlcpy(s->phase, "done", sizeof(s->phase));
    s->down = dm;
    s->up = um;
    g_free(s->server);
    s->server = g_strdup(where ? where : "");
    s->t = g_get_real_time() / G_USEC_PER_SEC;
  }
  g_mutex_unlock(&s->mu);
  if (err) { g_message("speedtest: %s", err->message); }
  else {
    g_message("speedtest (M-Lab ndt7, %s): down %.1f Mbit/s, up %.1f Mbit/s", where, dm, um);
    keep(s);
  }
  g_clear_error(&err);
  g_free(down);
  g_free(up);
  g_free(where);
  g_object_unref(sess);
  g_free(ua);
  g_main_context_pop_thread_default(ctx);
  g_main_context_unref(ctx);
  return NULL;
}

SkimHdSpeedtest *skim_hd_speedtest_new(const char *state_dir, const char *version, const char *locate_url) {
  SkimHdSpeedtest *s = g_new0(SkimHdSpeedtest, 1);
  g_mutex_init(&s->mu);
  s->path = state_dir ? g_build_filename(state_dir, "speedtest.json", NULL) : NULL;
  s->version = g_strdup(version && *version ? version : "0");
  s->locate = g_strdup(locate_url && *locate_url ? locate_url : LOCATE);
  s->live = s->down = s->up = -1;
  g_strlcpy(s->phase, "", sizeof(s->phase));
  load(s);
  return s;
}

gboolean skim_hd_speedtest_start(SkimHdSpeedtest *s, guint secs) {
  g_mutex_lock(&s->mu);
  if (s->running) {
    g_mutex_unlock(&s->mu);
    return FALSE;
  }
  s->running = TRUE;
  s->live = -1;
  g_clear_pointer(&s->error, g_free);
  g_mutex_unlock(&s->mu);
  if (s->th) { g_thread_join(s->th); }        /* the last one ended: its thread back */
  g_clear_object(&s->cancel);
  s->cancel = g_cancellable_new();
  s->secs = secs ? CLAMP(secs, 2, 15) : 10;
  s->th = g_thread_new("skim-speedtest", thread_main, s);
  return TRUE;
}

void skim_hd_speedtest_free(SkimHdSpeedtest *s) {
  if (!s) { return; }
  if (s->cancel) { g_cancellable_cancel(s->cancel); }
  if (s->th) { g_thread_join(s->th); }
  g_clear_object(&s->cancel);
  g_mutex_clear(&s->mu);
  g_free(s->path);
  g_free(s->version);
  g_free(s->locate);
  g_free(s->server);
  g_free(s->error);
  g_free(s);
}

static void num(GString *o, const char *k, double v) {
  if (v >= 0) { g_string_append_printf(o, ",\"%s\":%.2f", k, v); }
  else { g_string_append_printf(o, ",\"%s\":null", k); }
}

char *skim_hd_speedtest_json(SkimHdSpeedtest *s) {
  GString *o = g_string_new(NULL);
  g_mutex_lock(&s->mu);
  g_string_append_printf(o, "{\"running\":%s,\"phase\":\"%s\"", s->running ? "true" : "false", s->phase);
  num(o, "live", s->live);
  num(o, "down", s->t ? s->down : -1);
  num(o, "up", s->t ? s->up : -1);
  g_string_append(o, ",\"server\":\"");
  skim_json_append(o, s->server ? s->server : "");
  g_string_append_printf(o, "\",\"t\":%" G_GINT64_FORMAT ",\"error\":", s->t);
  if (s->error) {
    g_string_append_c(o, '"');
    skim_json_append(o, s->error);
    g_string_append_c(o, '"');
  } else {
    g_string_append(o, "null");
  }
  g_string_append_c(o, '}');
  g_mutex_unlock(&s->mu);
  return g_string_free(o, FALSE);
}
