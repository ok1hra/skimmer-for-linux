/*
 * ionospotter-datalog-test — [datalog] (src/headless/datalog.h).
 *
 * what= parsed (empty = all, a wrong word named); a session directory of
 * the start's UTC second; meta.jsonl's lines; spots-<day>.tsv with its
 * header once; the RBN reader against a fake telnet feed on loopback: logs
 * in with the call, every line after its arrival in ms, the prompt not
 * taken for a line; the status JSON; a free that stops the reader.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine/combiner.h"
#include "headless/datalog.h"

static int fails, checks;
static void check(const char *what, int ok) {
  checks++;
  if (!ok) { fails++; }
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

static char *slurp_glob(const char *dir, const char *prefix) {
  GDir *d = g_dir_open(dir, 0, NULL);
  char *t = NULL;
  for (const char *n; d && (n = g_dir_read_name(d)) && !t;) {
    if (g_str_has_prefix(n, prefix)) {
      char *p = g_build_filename(dir, n, NULL);
      g_file_get_contents(p, &t, NULL, NULL);
      g_free(p);
    }
  }
  if (d) { g_dir_close(d); }
  return t ? t : g_strdup("");
}

/* the fake RBN: a prompt, the call read, three spots */
static char got_call[32];
static gpointer fake_rbn(gpointer data) {
  GSocket *ls = data;
  GSocket *c = g_socket_accept(ls, NULL, NULL);
  if (!c) { return NULL; }
  const char *prompt = "Welcome to the fake RBN\r\nPlease enter your call: ";
  g_socket_send(c, prompt, strlen(prompt), NULL, NULL);
  char buf[64] = "";
  const gssize n = g_socket_receive(c, buf, sizeof buf - 1, NULL, NULL);
  if (n > 0) {
    buf[n] = '\0';
    g_strlcpy(got_call, g_strstrip(buf), sizeof got_call);
  }
  for (int i = 0; i < 3; i++) {
    char *l = g_strdup_printf("DX de K1TTT-#:   14025.%d  OK1ABC  CW  12 dB  25 WPM  CQ  1200Z\r\n", i);
    g_socket_send(c, l, strlen(l), NULL, NULL);
    g_free(l);
  }
  g_usleep(G_USEC_PER_SEC);
  g_object_unref(c);
  return NULL;
}

int main(void) {
  printf("[datalog]\n");
  guint w = 0;
  char *bad = NULL;
  check("what empty = all", skim_hd_datalog_parse_what("", &w, &bad) && w == SKIM_DL_ALL);
  check("what \"meta, rbn\"", skim_hd_datalog_parse_what("meta, rbn", &w, &bad) && w == (SKIM_DL_META | SKIM_DL_RBN));
  check("what \"meta,iq\": iq named", !skim_hd_datalog_parse_what("meta,iq", &w, &bad) && g_strcmp0(bad, "iq") == 0);
  g_free(bad);
  char *t = skim_hd_datalog_what_text(SKIM_DL_WORDS | SKIM_DL_SPOTS);
  check("the bits as names", strcmp(t, "words,spots") == 0);
  g_free(t);

  char *root = g_dir_make_tmp("skim-dl-XXXXXX", NULL);
  SkimHdDatalog *d = skim_hd_datalog_new(root, SKIM_DL_ALL, NULL);
  check("a session", d != NULL);
  const char *sd = skim_hd_datalog_dir(d);
  char *base = g_path_get_basename(sd);
  check("… named by the start's UTC second", strlen(base) == 16 && base[8] == '-' && base[15] == 'Z');
  g_free(base);
  char *p = skim_hd_datalog_path(d, SKIM_DL_TAP, "tap-20m.log");
  check("a path for what it keeps", p && g_str_has_prefix(p, sd));
  g_free(p);
  skim_hd_datalog_meta(d, "start", "{\"a\":1}");
  skim_hd_datalog_meta(d, "status", NULL);
  char *meta = slurp_glob(sd, "meta.jsonl");
  check("meta.jsonl: a line each, kind and data", strstr(meta, "\"kind\":\"start\",\"data\":{\"a\":1}}\n") &&
        strstr(meta, "\"kind\":\"status\",\"data\":null}\n"));
  g_free(meta);
  skim_hd_datalog_spot(d, 1796376217228, "OK1MCK", "CW", 14046500, 41.6, 25, "20m", NULL, FALSE, NULL);
  const SkimRbnPhase ph = { 3.25, NAN, -1.5, 40.0, 0.2, TRUE, -2.0, NAN, FALSE, SKIM_PHASE_HOW_MRC };
  skim_hd_datalog_spot(d, 1796376218000, "OK1\tX", "CW", 7025000, NAN, NAN, "40m", "peer1", TRUE, &ph);
  char *sp = slurp_glob(sd, "spots-");
  check("spots: the header once (its last column: how), then each spot — a phased one with what combined it",
        g_str_has_prefix(sp, "# t_ms\t") && strstr(sp, "\theld\thow\n") &&
        strstr(sp, "\n1796376217228\t14046.50\tOK1MCK\tCW\t41.6\t25.0\t20m\tlocal\t0\t\t\t\t\t\t\t\t\n") &&
        strstr(sp, "\n1796376218000\t7025.00\tOK1 X\tCW\t\t\t40m\tpeer1\t1\t3.2\t\t-1.5\t40\t0.200\t-2.0\t1\tmrc\n"));
  g_free(sp);
  /* phase-<band>.jsonl: a file a band, a line a call, the members inside */
  skim_hd_datalog_phase(d, "40m", "state", "\"phase\":{\"mode\":\"auto\"},\"groups\":[],\"chans\":[]");
  skim_hd_datalog_phase(d, "40m", "b_missing", "\"on\":true");
  skim_hd_datalog_phase(d, "20m", "watchdog", NULL);
  char *pj = slurp_glob(sd, "phase-40m.jsonl"), *pj2 = slurp_glob(sd, "phase-20m.jsonl");
  check("phase: a file a band, each line its time, kind and members",
        g_str_has_prefix(pj, "{\"t\":") && strstr(pj, ",\"kind\":\"state\",\"phase\":{\"mode\":\"auto\"},\"groups\":[],\"chans\":[]}\n") &&
        strstr(pj, ",\"kind\":\"b_missing\",\"on\":true}\n") && !strstr(pj, "watchdog") &&
        g_str_has_suffix(pj2, ",\"kind\":\"watchdog\"}\n"));
  g_free(pj);
  g_free(pj2);
  char *root2 = g_dir_make_tmp("skim-dl2-XXXXXX", NULL);   /* its own: a session is named by the second */
  SkimHdDatalog *d2 = skim_hd_datalog_new(root2, SKIM_DL_META, NULL);
  skim_hd_datalog_phase(d2, "40m", "state", NULL);
  char *none = g_build_filename(skim_hd_datalog_dir(d2), "phase-40m.jsonl", NULL);
  check("… none without phase in what", !g_file_test(none, G_FILE_TEST_EXISTS));
  g_free(none);
  skim_hd_datalog_free(d2);
  g_free(root2);
  check("what \"phase\"", skim_hd_datalog_parse_what("phase", &w, &bad) && w == SKIM_DL_PHASE);

  GSocket *ls = g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, NULL);
  GInetAddress *lo = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
  GSocketAddress *sa = g_inet_socket_address_new(lo, 0);
  g_socket_bind(ls, sa, TRUE, NULL);
  g_socket_listen(ls, NULL);
  GSocketAddress *bound = g_socket_get_local_address(ls, NULL);
  const guint16 port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(bound));
  GThread *th = g_thread_new("fake-rbn", fake_rbn, ls);
  char *host = g_strdup_printf("127.0.0.1:%u", port);
  const char *const hosts[] = { host, NULL };
  check("no call: no RBN", !skim_hd_datalog_rbn_start(d, hosts, "", NULL));
  check("the RBN reader starts", skim_hd_datalog_rbn_start(d, hosts, "ok1hra", NULL));
  g_thread_join(th);
  g_usleep(G_USEC_PER_SEC / 2);
  check("… logged in with the call", strcmp(got_call, "OK1HRA") == 0);
  char *rbn = slurp_glob(sd, "rbn-127.0.0.1-");
  check("… every line after its time in ms, the prompt not a line",
        strstr(rbn, "\tWelcome to the fake RBN\n") && strstr(rbn, "\tDX de K1TTT-#:   14025.2  OK1ABC") &&
        !strstr(rbn, "enter your call") && g_ascii_isdigit(rbn[0]) && strchr(rbn, '\t') - rbn == 13);
  g_free(rbn);
  char *j = skim_hd_datalog_json(d);
  check("the status: dir, what, the reader's lines", strstr(j, "\"what\":\"meta,words,trace,tap,decodes,spots,rbn,phase\"") &&
        strstr(j, "\"lines\":4"));
  g_free(j);
  const gint64 t0 = g_get_monotonic_time();
  skim_hd_datalog_free(d);
  check("free stops the reader at once", g_get_monotonic_time() - t0 < 3 * G_USEC_PER_SEC);

  g_free(host);
  g_object_unref(bound);
  g_object_unref(sa);
  g_object_unref(lo);
  g_object_unref(ls);
  char *rm = g_strdup_printf("rm -rf '%s'", root);
  if (system(rm) != 0) { /* left in /tmp */ }
  g_free(rm);
  g_free(root);
  printf("%d/%d checks passed\n", checks - fails, checks);
  return fails ? 1 : 0;
}
