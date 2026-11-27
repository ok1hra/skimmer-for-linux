/* ppm_rbn.c — see ppm_rbn.h. Part of skimmer-for-linux. GPL-3.0-or-later. */
#include "ppm_rbn.h"

#include <gio/gio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RBN_HOST "telnet.reversebeacon.net"
#define RBN_PORT 7000
#define PAIR_S   120                         /* the same call within this many s */
#define PAIR_HZ  1000.0                      /* … and this close                  */
#define MAX_KEEP 200000

typedef struct { char call[16]; double hz; gint64 t; } Spot;

struct _SkimPpmRbn {
  GMutex   lock;
  GThread *thread;
  volatile gint stop;
  gboolean running;
  gint64   started, ends;                    /* unix s                           */
  double   ppm_now;
  char    *host, *call;
  guint16  port;
  GArray  *rbn, *own;                        /* Spot                             */
  char    *error;
};

SkimPpmRbn *skim_ppm_rbn_new(void) {
  SkimPpmRbn *m = g_new0(SkimPpmRbn, 1);
  g_mutex_init(&m->lock);
  m->rbn = g_array_new(FALSE, FALSE, sizeof(Spot));
  m->own = g_array_new(FALSE, FALSE, sizeof(Spot));
  return m;
}

static int dcmp(const void *a, const void *b) {
  const double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

gboolean skim_ppm_rbn_estimate(const double *ppm, guint n, double *mean, double *err) {
  /* the RBN rounds to 100 Hz (±7 ppm at 7 MHz, ±3.5 at 14): a pair off by
   * more than 300 Hz is another station or a split; then 10 % off each end */
  double *v = g_new(double, n ? n : 1);
  guint k = 0;
  for (guint i = 0; i < n; i++) {
    if (isfinite(ppm[i])) { v[k++] = ppm[i]; }
  }
  qsort(v, k, sizeof(double), dcmp);
  const guint cut = k / 10;
  double s = 0, s2 = 0;
  guint m = 0;
  for (guint i = cut; i + cut < k; i++, m++) {
    s += v[i];
    s2 += v[i] * v[i];
  }
  g_free(v);
  if (m < 20) { return FALSE; }
  *mean = s / m;
  const double var = s2 / m - *mean * *mean;
  *err = sqrt(var > 0 ? var : 0) / sqrt((double)m);
  return TRUE;
}

/* "DX de SPOTTER-#:  14025.1  OK1ABC  CW 12 dB 25 WPM CQ 1234Z" → spotter, kHz, call */
static gboolean rbn_line(const char *line, char *spotter, gsize ss, char *call, gsize cs, double *hz) {
  while (*line == ' ' || *line == '\a') { line++; }
  if (g_ascii_strncasecmp(line, "DX de ", 6) != 0) { return FALSE; }
  const char *colon = strchr(line + 6, ':');
  if (!colon) { return FALSE; }
  g_strlcpy(spotter, line + 6, MIN(ss, (gsize)(colon - line - 6) + 1));
  char *dash = strchr(spotter, '-');
  if (dash) { *dash = '\0'; }
  char **t = g_strsplit_set(colon + 1, " \t\r\n", -1);
  GPtrArray *tok = g_ptr_array_new();
  for (char **q = t; *q; q++) {
    if (**q) { g_ptr_array_add(tok, *q); }
  }
  gboolean ok = FALSE;
  if (tok->len >= 3) {
    char *end = NULL;
    const double khz = g_ascii_strtod(tok->pdata[0], &end);
    const char *mode = tok->pdata[2];
    if (end && !*end && khz > 1000 && khz < 60000 && (strcmp(mode, "CW") == 0 || strcmp(mode, "RTTY") == 0)) {
      g_strlcpy(call, tok->pdata[1], cs);
      for (char *x = call; *x; x++) { *x = g_ascii_toupper(*x); }
      *hz = khz * 1000.0;
      ok = TRUE;
    }
  }
  g_ptr_array_free(tok, TRUE);
  g_strfreev(t);
  return ok;
}

static void fail(SkimPpmRbn *m, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void fail(SkimPpmRbn *m, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char *e = g_strdup_vprintf(fmt, ap);
  va_end(ap);
  g_mutex_lock(&m->lock);
  g_free(m->error);
  m->error = e;
  g_mutex_unlock(&m->lock);
}

static gpointer run(gpointer data) {
  SkimPpmRbn *m = data;
  GSocketClient *cl = g_socket_client_new();
  g_socket_client_set_timeout(cl, 15);
  GError *err = NULL;
  GSocketConnection *c = g_socket_client_connect_to_host(cl, m->host, m->port, NULL, &err);
  if (!c) {
    fail(m, "%s:%u: %s", m->host, m->port, err->message);
    g_clear_error(&err);
  } else {
    GSocket *sock = g_socket_connection_get_socket(c);
    g_socket_set_timeout(sock, 2);
    char *login = g_strdup_printf("%s\r\n", m->call);
    gboolean sent = FALSE;
    GString *buf = g_string_new(NULL);
    char rd[4096];
    while (!g_atomic_int_get(&m->stop) && g_get_real_time() / G_USEC_PER_SEC < m->ends) {
      const gssize n = g_socket_receive(sock, rd, sizeof rd, NULL, &err);
      if (n < 0 && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_TIMED_OUT)) {
        g_clear_error(&err);
        if (!sent) { g_socket_send(sock, login, strlen(login), NULL, NULL); sent = TRUE; }
        continue;
      }
      if (n <= 0) {
        fail(m, "the RBN closed the connection%s%s", err ? ": " : "", err ? err->message : "");
        g_clear_error(&err);
        break;
      }
      g_string_append_len(buf, rd, n);
      if (!sent && (strstr(buf->str, "call") || strstr(buf->str, "login"))) {
        g_socket_send(sock, login, strlen(login), NULL, NULL);
        sent = TRUE;
        g_string_truncate(buf, 0);
        continue;
      }
      char *nl;
      while ((nl = strchr(buf->str, '\n'))) {
        *nl = '\0';
        char spotter[32] = "", call[16] = "";
        double hz = 0;
        if (rbn_line(buf->str, spotter, sizeof spotter, call, sizeof call, &hz) &&
            g_ascii_strcasecmp(spotter, m->call) != 0) {      /* not this skimmer's own */
          Spot s = { .hz = hz, .t = g_get_real_time() / G_USEC_PER_SEC };
          g_strlcpy(s.call, call, sizeof s.call);
          g_mutex_lock(&m->lock);
          if (m->rbn->len < MAX_KEEP) { g_array_append_val(m->rbn, s); }
          g_mutex_unlock(&m->lock);
        }
        g_string_erase(buf, 0, (gssize)(nl - buf->str) + 1);
      }
      if (buf->len > 65536) { g_string_truncate(buf, 0); }
    }
    g_string_free(buf, TRUE);
    g_free(login);
    g_io_stream_close(G_IO_STREAM(c), NULL, NULL);
    g_object_unref(c);
  }
  g_object_unref(cl);
  g_mutex_lock(&m->lock);
  m->running = FALSE;
  m->ends = MIN(m->ends, g_get_real_time() / G_USEC_PER_SEC);
  g_mutex_unlock(&m->lock);
  return NULL;
}

gboolean skim_ppm_rbn_start(SkimPpmRbn *m, const char *host, guint16 port, const char *call,
                            guint minutes, double ppm_now, GError **error) {
  if (!call || !*call) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                "the RBN wants a call to log in — Feed → Call");
    return FALSE;
  }
  g_mutex_lock(&m->lock);
  if (m->running) {
    g_mutex_unlock(&m->lock);
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_BUSY, "a measurement runs already");
    return FALSE;
  }
  g_mutex_unlock(&m->lock);
  if (m->thread) { g_thread_join(m->thread); m->thread = NULL; }
  g_mutex_lock(&m->lock);
  g_array_set_size(m->rbn, 0);
  g_array_set_size(m->own, 0);
  g_clear_pointer(&m->error, g_free);
  g_free(m->host);
  g_free(m->call);
  m->host = g_strdup(host && *host ? host : RBN_HOST);
  m->port = port ? port : RBN_PORT;
  m->call = g_ascii_strup(call, -1);
  m->ppm_now = ppm_now;
  m->started = g_get_real_time() / G_USEC_PER_SEC;
  m->ends = m->started + 60 * (gint64)CLAMP(minutes, 2u, 30u);
  m->running = TRUE;
  g_atomic_int_set(&m->stop, 0);
  g_mutex_unlock(&m->lock);
  m->thread = g_thread_new("ppm-rbn", run, m);
  return TRUE;
}

void skim_ppm_rbn_stop(SkimPpmRbn *m) {
  if (!m) { return; }
  g_atomic_int_set(&m->stop, 1);
  if (m->thread) { g_thread_join(m->thread); m->thread = NULL; }
}

void skim_ppm_rbn_own_spot(SkimPpmRbn *m, const char *call, double freq_hz) {
  if (!m || !call) { return; }
  g_mutex_lock(&m->lock);
  if (m->running && m->own->len < MAX_KEEP) {
    Spot s = { .hz = freq_hz, .t = g_get_real_time() / G_USEC_PER_SEC };
    g_strlcpy(s.call, call, sizeof s.call);
    for (char *x = s.call; *x; x++) { *x = g_ascii_toupper(*x); }
    g_array_append_val(m->own, s);
  }
  g_mutex_unlock(&m->lock);
}

char *skim_ppm_rbn_json(SkimPpmRbn *m) {
  g_mutex_lock(&m->lock);
  /* pairs: each RBN spot against this skimmer's nearest spot of the call
   * (its spots by call first: tens of thousands of RBN spots in 10 min) */
  GHashTable *by = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify)g_array_unref);
  for (guint k = 0; k < m->own->len; k++) {
    Spot *o = &g_array_index(m->own, Spot, k);
    GArray *a = g_hash_table_lookup(by, o->call);
    if (!a) { a = g_array_new(FALSE, FALSE, sizeof(guint)); g_hash_table_insert(by, o->call, a); }
    g_array_append_val(a, k);
  }
  GArray *ppm = g_array_new(FALSE, FALSE, sizeof(double));
  for (guint i = 0; i < m->rbn->len; i++) {
    const Spot *r = &g_array_index(m->rbn, Spot, i);
    const GArray *a = g_hash_table_lookup(by, r->call);
    double best = NAN, bd = PAIR_HZ;
    for (guint j = 0; a && j < a->len; j++) {
      const Spot *o = &g_array_index(m->own, Spot, g_array_index(a, guint, j));
      if (llabs(o->t - r->t) > PAIR_S) { continue; }
      const double d = o->hz - r->hz;
      if (fabs(d) < fabs(bd)) { bd = d; best = d; }
    }
    if (!isnan(best) && fabs(best) <= 300) {
      const double p = best / r->hz * 1e6;
      g_array_append_val(ppm, p);
    }
  }
  g_hash_table_destroy(by);
  double mean = 0, err = 0;
  const gboolean got = skim_ppm_rbn_estimate((const double *)ppm->data, ppm->len, &mean, &err);
  GString *o = g_string_new(NULL);
  g_string_append_printf(o, "{\"running\":%s,\"started\":%" G_GINT64_FORMAT ",\"ends\":%" G_GINT64_FORMAT
                         ",\"rbn_spots\":%u,\"own_spots\":%u,\"pairs\":%u,\"ppm_now\":%.2f",
                         m->running ? "true" : "false", m->started, m->ends, m->rbn->len, m->own->len,
                         ppm->len, m->ppm_now);
  if (got) {
    g_string_append_printf(o, ",\"offset_ppm\":%.2f,\"error_ppm\":%.2f,\"suggested_ppm\":%.2f", mean, err,
                           m->ppm_now - mean);
  } else {
    g_string_append(o, ",\"offset_ppm\":null,\"error_ppm\":null,\"suggested_ppm\":null");
  }
  g_string_append(o, ",\"error\":");
  if (m->error) {
    char *e = g_strescape(m->error, NULL);
    g_string_append_printf(o, "\"%s\"}", e);
    g_free(e);
  } else {
    g_string_append(o, "null}");
  }
  g_array_free(ppm, TRUE);
  g_mutex_unlock(&m->lock);
  return g_string_free(o, FALSE);
}

void skim_ppm_rbn_free(SkimPpmRbn *m) {
  if (!m) { return; }
  skim_ppm_rbn_stop(m);
  g_array_free(m->rbn, TRUE);
  g_array_free(m->own, TRUE);
  g_free(m->host);
  g_free(m->call);
  g_free(m->error);
  g_mutex_clear(&m->lock);
  g_free(m);
}
