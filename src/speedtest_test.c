/*
 * ionospotter-speedtest-test — the connection's speed (headless/speedtest.h):
 * the locate answer and an ndt7 measurement parsed; then a whole test against
 * a stand-in on 127.0.0.1 (no internet): a locate answer naming ws:// URLs, a
 * download that sends for 2 s, an upload that reports what it took in.
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "headless/speedtest.h"

#include <libsoup/soup.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails, checks;
static void check(const char *what, int ok) {
  checks++;
  if (!ok) { fails++; }
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

/* ---- the stand-in ---------------------------------------------------------------- */

static guint port;
static guint64 up_bytes;
static gint64 up_t0;

static void locate(SoupServer *srv, SoupServerMessage *msg, const char *path, GHashTable *q, gpointer user) {
  (void)srv; (void)path; (void)user;
  const char *cn = q ? g_hash_table_lookup(q, "client_name") : NULL;
  char *j = g_strdup_printf(
      "{\"results\":[{\"machine\":\"stand-in\",\"location\":{\"city\":\"Here\",\"country\":\"XX\"},\"urls\":{"
      "\"ws:///ndt/v7/download\":\"ws://127.0.0.1:%u/ndt/v7/download?access_token=a\\u0026client_name=%s\","
      "\"ws:///ndt/v7/upload\":\"ws://127.0.0.1:%u/ndt/v7/upload?access_token=a\\u0026x=1\"}}]}",
      port, cn ? cn : "none", port);
  soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
  soup_server_message_set_response(msg, "application/json", SOUP_MEMORY_TAKE, j, strlen(j));
}

typedef struct { SoupWebsocketConnection *c; gint64 t0; guint id; } Dl;
static gboolean dl_tick(gpointer user) {
  Dl *d = user;
  if (g_get_monotonic_time() - d->t0 > 2 * G_USEC_PER_SEC) {
    soup_websocket_connection_close(d->c, SOUP_WEBSOCKET_CLOSE_NORMAL, NULL);
    g_object_unref(d->c);
    g_free(d);
    return G_SOURCE_REMOVE;
  }
  static guint8 buf[16384];
  soup_websocket_connection_send_binary(d->c, buf, sizeof(buf));
  return G_SOURCE_CONTINUE;
}
static void download(SoupServer *srv, SoupServerMessage *msg, const char *path, SoupWebsocketConnection *c,
                     gpointer user) {
  (void)srv; (void)msg; (void)path; (void)user;
  Dl *d = g_new0(Dl, 1);
  d->c = g_object_ref(c);
  d->t0 = g_get_monotonic_time();
  g_timeout_add(5, dl_tick, d);
}

static void up_msg(SoupWebsocketConnection *c, gint type, GBytes *m, gpointer user) {
  (void)c; (void)type; (void)user;
  up_bytes += g_bytes_get_size(m);
}
static gboolean up_report(gpointer user) {
  SoupWebsocketConnection *c = user;
  if (soup_websocket_connection_get_state(c) != SOUP_WEBSOCKET_STATE_OPEN) {
    g_object_unref(c);
    return G_SOURCE_REMOVE;
  }
  char *j = g_strdup_printf("{\"TCPInfo\":{\"BytesReceived\":%" G_GUINT64_FORMAT ",\"ElapsedTime\":%" G_GINT64_FORMAT "}}",
                            up_bytes, g_get_monotonic_time() - up_t0);
  soup_websocket_connection_send_text(c, j);
  g_free(j);
  return G_SOURCE_CONTINUE;
}
static void upload(SoupServer *srv, SoupServerMessage *msg, const char *path, SoupWebsocketConnection *c,
                   gpointer user) {
  (void)srv; (void)msg; (void)path; (void)user;
  up_bytes = 0;
  up_t0 = g_get_monotonic_time();
  soup_websocket_connection_set_max_incoming_payload_size(c, 1 << 25);
  g_signal_connect(c, "message", G_CALLBACK(up_msg), NULL);
  g_timeout_add(100, up_report, g_object_ref(c));
}

int main(void) {
  printf("== the parts\n");
  char *d = NULL, *u = NULL, *w = NULL;
  check("the locate answer: wss URLs, \\u0026 read as &, the place",
        skim_hd_ndt7_locate_parse("{\"results\":[{\"machine\":\"m1\",\"location\":{\"city\":\"Prague\",\"country\":\"CZ\"},"
                                  "\"urls\":{\"ws:///ndt/v7/download\":\"ws://h/d?t=1\\u0026c=2\","
                                  "\"wss:///ndt/v7/download\":\"wss://h/ndt/v7/download?t=1\\u0026c=2\","
                                  "\"wss:///ndt/v7/upload\":\"wss:\\/\\/h/ndt/v7/upload?t=3\"}}]}",
                                  &d, &u, &w) &&
        strcmp(d, "wss://h/ndt/v7/download?t=1&c=2") == 0 && strcmp(u, "wss://h/ndt/v7/upload?t=3") == 0 &&
        strcmp(w, "Prague, CZ") == 0);
  g_free(d); g_free(u); g_free(w);
  check("no server named: FALSE", !skim_hd_ndt7_locate_parse("{\"results\":[]}", &d, &u, &w) && !d);
  guint64 b = 0, us = 0;
  check("a measurement: TCPInfo first",
        skim_hd_ndt7_measurement("{\"AppInfo\":{\"NumBytes\":5,\"ElapsedTime\":7},\"TCPInfo\":{\"BytesReceived\":1250000,"
                                 "\"ElapsedTime\":1000000,\"RTT\":3}}", &b, &us) && b == 1250000 && us == 1000000);
  check("… else AppInfo", skim_hd_ndt7_measurement("{\"AppInfo\":{\"NumBytes\":10,\"ElapsedTime\":20}}", &b, &us) &&
                          b == 10 && us == 20);
  check("an origin message alone: nothing", !skim_hd_ndt7_measurement("{\"Origin\":\"server\"}", &b, &us));

  printf("== a whole test against a stand-in\n");
  SoupServer *srv = soup_server_new(NULL, NULL);
  GError *err = NULL;
  if (!soup_server_listen_local(srv, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &err)) {
    printf("  (no local server: %s)\n", err->message);
    return 1;
  }
  GSList *uris = soup_server_get_uris(srv);
  port = (guint)g_uri_get_port(uris->data);
  g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);
  char *protos[] = { (char *)"net.measurementlab.ndt.v7", NULL };
  soup_server_add_handler(srv, "/locate", locate, NULL, NULL);
  soup_server_add_websocket_handler(srv, "/ndt/v7/download", NULL, protos, download, NULL, NULL);
  soup_server_add_websocket_handler(srv, "/ndt/v7/upload", NULL, protos, upload, NULL, NULL);
  char *state = g_dir_make_tmp("speedtest-XXXXXX", NULL);
  char *loc = g_strdup_printf("http://127.0.0.1:%u/locate", port);
  SkimHdSpeedtest *s = skim_hd_speedtest_new(state, "9.9.9", loc);
  check("it starts", skim_hd_speedtest_start(s, 2));
  check("one at a time", !skim_hd_speedtest_start(s, 2));
  char *j = NULL;
  const gint64 end = g_get_monotonic_time() + 30 * G_USEC_PER_SEC;
  gboolean seen_up = FALSE;
  while (g_get_monotonic_time() < end) {
    g_main_context_iteration(NULL, FALSE);
    g_usleep(1000);
    g_free(j);
    j = skim_hd_speedtest_json(s);
    seen_up |= strstr(j, "\"phase\":\"upload\"") != NULL;
    if (strstr(j, "\"running\":false")) { break; }
  }
  printf("       %s\n", j);
  check("done, the place named", strstr(j, "\"phase\":\"done\"") && strstr(j, "\"server\":\"Here, XX\""));
  double dn = -1, upm = -1;
  const char *p = strstr(j, "\"down\":"), *q = strstr(j, "\"up\":");
  if (p) { dn = g_ascii_strtod(p + 7, NULL); }
  if (q) { upm = g_ascii_strtod(q + 5, NULL); }
  check("a download speed", dn > 1);
  check("an upload speed (the server's count)", seen_up && upm > 1);
  skim_hd_speedtest_free(s);
  char *kept = g_build_filename(state, "speedtest.json", NULL), *kt = NULL;
  check("kept in speedtest.json", g_file_get_contents(kept, &kt, NULL, NULL) && strstr(kt, "\"up\":"));
  s = skim_hd_speedtest_new(state, "9.9.9", loc);
  char *j2 = skim_hd_speedtest_json(s);
  check("read back after a restart", strstr(j2, "\"server\":\"Here, XX\"") && strstr(j2, "\"phase\":\"done\""));
  skim_hd_speedtest_free(s);
  g_unlink(kept);
  g_rmdir(state);
  g_free(j2); g_free(kt); g_free(kept); g_free(j); g_free(loc); g_free(state);
  g_object_unref(srv);
  printf("%d of %d checks failed\n", fails, checks);
  return fails ? 1 : 0;
}
