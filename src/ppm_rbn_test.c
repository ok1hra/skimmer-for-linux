/* The ppm-against-the-RBN gate: the trimmed mean, then a fake RBN telnet
 * (the login prompt, spots of 60 calls rounded to 100 Hz, this skimmer's own
 * spots among them) against own spots 3 ppm low → +3 ppm suggested on top. */
#include "headless/ppm_rbn.h"

#include <gio/gio.h>
#include <math.h>
#include <stdio.h>

static int fails;
static void check(const char *what, gboolean ok) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) { fails++; }
}

static double khz_of(int i) { return 7000.0 + 1.37 * i + (i % 3) * 7.013; }   /* 40 m, spread */

static gpointer fake_rbn(gpointer data) {
  GSocketListener *l = data;
  GSocketConnection *c = g_socket_listener_accept(l, NULL, NULL, NULL);
  if (!c) { return NULL; }
  GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(c));
  GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(c));
  g_output_stream_write_all(out, "Please enter your call: ", 24, NULL, NULL, NULL);
  char buf[64];
  g_input_stream_read(in, buf, sizeof buf, NULL, NULL);                 /* the login */
  for (int rep = 0; rep < 3; rep++) {
    for (int i = 0; i < 60; i++) {
      char line[160];
      const double khz = round(khz_of(i) * 10.0) / 10.0;                 /* the RBN's 100 Hz */
      g_snprintf(line, sizeof line, "DX de %s-#:%10.1f  T%02dEST        CW    %d dB  25 WPM  CQ      1234Z\r\n",
                 rep == 2 ? "OK1TST" : (i % 2 ? "DL1RBN" : "G4RBN"), khz, i, 10 + i % 20);
      g_output_stream_write_all(out, line, strlen(line), NULL, NULL, NULL);
    }
    g_output_stream_write_all(out, "DX de X-#: nonsense\r\n", 21, NULL, NULL, NULL);
  }
  g_usleep(4 * G_USEC_PER_SEC);
  g_io_stream_close(G_IO_STREAM(c), NULL, NULL);
  g_object_unref(c);
  return NULL;
}

int main(void) {
  double mean = 0, err = 0;
  double few[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
  check("fewer than 20 pairs: no estimate", !skim_ppm_rbn_estimate(few, 10, &mean, &err));
  double v[100];
  for (int i = 0; i < 100; i++) { v[i] = -3.0 + ((i % 7) - 3) * 0.5; }
  v[0] = 400; v[1] = -400;                                              /* outliers, trimmed */
  check("the trimmed mean of 100 offsets around −3 ppm", skim_ppm_rbn_estimate(v, 100, &mean, &err) &&
        fabs(mean + 3.0) < 0.1 && err > 0 && err < 0.2);

  GSocketListener *l = g_socket_listener_new();
  GError *e = NULL;
  const guint16 port = g_socket_listener_add_any_inet_port(l, NULL, &e);
  check("a fake RBN listens", port != 0);
  GThread *srv = g_thread_new("fake-rbn", fake_rbn, l);

  SkimPpmRbn *m = skim_ppm_rbn_new();
  check("no call: refused", !skim_ppm_rbn_start(m, "127.0.0.1", port, "", 2, 1.0, NULL));
  check("started", skim_ppm_rbn_start(m, "127.0.0.1", port, "ok1tst", 2, 1.0, &e));
  check("a second one while it runs: refused", !skim_ppm_rbn_start(m, "127.0.0.1", port, "OK1TST", 2, 1.0, NULL));
  for (int i = 0; i < 60; i++) {                                         /* ours: 3 ppm low */
    char call[8];
    g_snprintf(call, sizeof call, "t%02dest", i);
    skim_ppm_rbn_own_spot(m, call, khz_of(i) * 1000.0 * (1.0 - 3e-6));
  }
  char *j = NULL;
  for (int t = 0; t < 60; t++) {                                         /* the spots arrive */
    g_free(j);
    j = skim_ppm_rbn_json(m);
    if (strstr(j, "\"rbn_spots\":120")) { break; }
    g_usleep(100000);
  }
  printf("     %s\n", j);
  check("120 RBN spots kept (this skimmer's own 60 left out, the nonsense too)", strstr(j, "\"rbn_spots\":120") != NULL);
  check("60 own spots", strstr(j, "\"own_spots\":60") != NULL);
  check("120 pairs", strstr(j, "\"pairs\":120") != NULL);
  double off = NAN, sug = NAN;
  const char *p = strstr(j, "\"offset_ppm\":"), *q = strstr(j, "\"suggested_ppm\":");
  if (p) { off = g_ascii_strtod(p + 13, NULL); }
  if (q) { sug = g_ascii_strtod(q + 16, NULL); }
  check("the offset ≈ −3 ppm (the RBN's rounding averaged out)", fabs(off + 3.0) < 0.6);
  check("suggested ≈ 1 + 3 = 4 ppm", fabs(sug - 4.0) < 0.6);
  g_free(j);
  skim_ppm_rbn_stop(m);
  j = skim_ppm_rbn_json(m);
  check("stopped: not running", strstr(j, "\"running\":false") != NULL);
  g_free(j);
  skim_ppm_rbn_free(m);
  g_thread_join(srv);
  g_object_unref(l);
  printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
  return fails ? 1 : 0;
}
