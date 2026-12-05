/* datalog.c — see datalog.h. Part of IonoSpotter. GPL-3.0-or-later. */
#include "datalog.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine/combiner.h"
#include "json.h"

#define RBN_HOST    "telnet.reversebeacon.net"
#define RBN_PORT    7000
#define RBN_RETRY_S 60

char *skim_hd_datalog_what_text(guint what) {
  GString *o = g_string_new(NULL);
  for (guint i = 0; SKIM_DL_NAMES[i]; i++) {
    if (what & (1u << i)) { g_string_append_printf(o, "%s%s", o->len ? "," : "", SKIM_DL_NAMES[i]); }
  }
  return g_string_free(o, FALSE);
}

typedef struct {
  SkimHdDatalog *d;
  char          *host;
  guint16        port;
  GThread       *thread;
  /* under d->lock */
  gboolean       connected;
  guint64        lines;
  char          *error;
} Rbn;

struct _SkimHdDatalog {
  char      *dir;                      /* the session's                       */
  guint      what;
  GMutex     lock;                     /* the files below, the readers' state */
  FILE      *meta;
  FILE      *spots;
  char       spots_day[9];
  GHashTable *phase;                   /* band → FILE* (phase-<band>.jsonl)   */
  GPtrArray *rbn;                      /* Rbn*                                */
  char      *call;
  gint       stop;
  GCancellable *cancel;                /* the readers' connect and reads      */
};

static FILE *open_line(const char *path) {
  FILE *f = fopen(path, "a");
  if (f) { setvbuf(f, NULL, _IOLBF, 0); }
  else { g_warning("datalog: %s: cannot write", path); }
  return f;
}

SkimHdDatalog *skim_hd_datalog_new(const char *dir, guint what, GError **error) {
  GDateTime *now = g_date_time_new_now_utc();
  char *stamp = g_date_time_format(now, "%Y%m%d-%H%M%SZ");
  g_date_time_unref(now);
  char *sdir = g_build_filename(dir, stamp, NULL);
  g_free(stamp);
  if (g_mkdir_with_parents(sdir, 0755) != 0) {
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "%s: %s", sdir, g_strerror(errno));
    g_free(sdir);
    return NULL;
  }
  SkimHdDatalog *d = g_new0(SkimHdDatalog, 1);
  d->dir = sdir;
  d->what = what;
  g_mutex_init(&d->lock);
  d->rbn = g_ptr_array_new();
  d->cancel = g_cancellable_new();
  d->phase = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  if (what & SKIM_DL_META) {
    char *p = g_build_filename(sdir, "meta.jsonl", NULL);
    d->meta = open_line(p);
    g_free(p);
  }
  return d;
}

guint       skim_hd_datalog_what(const SkimHdDatalog *d) { return d->what; }
const char *skim_hd_datalog_dir(const SkimHdDatalog *d) { return d->dir; }

char *skim_hd_datalog_path(const SkimHdDatalog *d, guint bit, const char *name) {
  return d && (d->what & bit) ? g_build_filename(d->dir, name, NULL) : NULL;
}

void skim_hd_datalog_meta(SkimHdDatalog *d, const char *kind, const char *json) {
  if (!d || !d->meta) { return; }
  g_mutex_lock(&d->lock);
  fprintf(d->meta, "{\"t\":%" G_GINT64_FORMAT ",\"kind\":\"%s\",\"data\":%s}\n",
          g_get_real_time() / 1000, kind, json && json[0] ? json : "null");
  g_mutex_unlock(&d->lock);
}

/* text for a TSV field: no tabs, no line breaks */
static void tsv(GString *o, const char *s) {
  g_string_append_c(o, '\t');
  for (const char *c = s ? s : ""; *c; c++) { g_string_append_c(o, *c == '\t' || *c == '\n' || *c == '\r' ? ' ' : *c); }
}

void skim_hd_datalog_spot(SkimHdDatalog *d, gint64 t_ms, const char *call, const char *mode,
                          double freq_hz, double snr_db, double speed, const char *band,
                          const char *src, gboolean nocq, const SkimRbnPhase *ph) {
  if (!d || !(d->what & SKIM_DL_SPOTS)) { return; }
  GDateTime *t = g_date_time_new_from_unix_utc(t_ms / 1000);
  char *day = g_date_time_format(t, "%Y%m%d");
  g_date_time_unref(t);
  char b1[G_ASCII_DTOSTR_BUF_SIZE], b2[G_ASCII_DTOSTR_BUF_SIZE], b3[G_ASCII_DTOSTR_BUF_SIZE],
      b4[G_ASCII_DTOSTR_BUF_SIZE];
  /* a phased band's: what phasing gave, over A, B − A, B's phase, A's part */
  const double pv[6] = { ph ? ph->gain_db : NAN, ph ? ph->gain_a_db : NAN, ph ? ph->ab_db : NAN,
                         ph ? ph->ab_deg : NAN, ph ? ph->share_a : NAN, ph ? ph->ab_meter_db : NAN };
  static const char *const PF[6] = { "%.1f", "%.1f", "%.1f", "%.0f", "%.3f", "%.1f" };
  GString *o = g_string_new(NULL);
  g_string_append_printf(o, "%" G_GINT64_FORMAT "\t%s", t_ms, g_ascii_formatd(b1, sizeof b1, "%.2f", freq_hz / 1000.0));
  tsv(o, call);
  tsv(o, mode);
  g_string_append_printf(o, "\t%s\t%s", isfinite(snr_db) ? g_ascii_formatd(b2, sizeof b2, "%.1f", snr_db) : "",
                         isfinite(speed) ? g_ascii_formatd(b3, sizeof b3, "%.1f", speed) : "");
  tsv(o, band);
  tsv(o, src && src[0] ? src : "local");
  g_string_append_printf(o, "\t%d", nocq ? 1 : 0);
  for (int k = 0; k < 6; k++) {
    g_string_append_printf(o, "\t%s", isfinite(pv[k]) ? g_ascii_formatd(b4, sizeof b4, PF[k], pv[k]) : "");
  }
  g_string_append_printf(o, "\t%s", ph ? (ph->held ? (ph->meas ? "2" : "1") : "0") : "");   /* ab_db the combiner's; 2 = measured */
  g_string_append_printf(o, "\t%s", ph ? skim_phase_how_name((SkimPhaseHow)ph->how) : "");     /* what combined it */
  g_string_append_c(o, '\n');
  g_mutex_lock(&d->lock);
  if (!d->spots || strcmp(d->spots_day, day) != 0) {   /* a file a UTC day */
    if (d->spots) { fclose(d->spots); }
    char *name = g_strdup_printf("spots-%s.tsv", day);
    char *p = g_build_filename(d->dir, name, NULL);
    const gboolean fresh = !g_file_test(p, G_FILE_TEST_EXISTS);
    d->spots = open_line(p);
    if (d->spots && fresh) {
      fputs("# t_ms\tkhz\tcall\tmode\tsnr_db\tspeed\tband\tsource\tnocq\tphase_db\tphase_a_db\tab_db\tab_deg\tshare_a\tab_meter_db\theld\thow\n", d->spots);
    }
    g_strlcpy(d->spots_day, day, sizeof d->spots_day);
    g_free(p);
    g_free(name);
  }
  if (d->spots) { fputs(o->str, d->spots); }
  g_mutex_unlock(&d->lock);
  g_string_free(o, TRUE);
  g_free(day);
}

void skim_hd_datalog_phase(SkimHdDatalog *d, const char *band, const char *kind,
                           const char *members) {
  if (!d || !(d->what & SKIM_DL_PHASE) || !band || !*band) { return; }
  g_mutex_lock(&d->lock);
  FILE *f = NULL;
  if (!g_hash_table_lookup_extended(d->phase, band, NULL, (gpointer *)&f)) {
    char *name = g_strdup_printf("phase-%s.jsonl", band);
    for (char *c = name; *c; c++) { if (*c == '/' || *c == '\\') { *c = '_'; } }
    char *p = g_build_filename(d->dir, name, NULL);
    f = open_line(p);                             /* NULL stays: said once   */
    g_hash_table_insert(d->phase, g_strdup(band), f);
    g_free(p);
    g_free(name);
  }
  if (f) {
    fprintf(f, "{\"t\":%" G_GINT64_FORMAT ",\"kind\":\"%s\"%s%s}\n", g_get_real_time() / 1000, kind,
            members && members[0] ? "," : "", members && members[0] ? members : "");
  }
  g_mutex_unlock(&d->lock);
}

/* ---- the RBN's telnet feed ---------------------------------------------------- */

static void rbn_state(Rbn *r, gboolean connected, const char *error) {
  g_mutex_lock(&r->d->lock);
  r->connected = connected;
  if (error) {
    g_free(r->error);
    r->error = g_strdup(error);
  } else if (connected) {
    g_clear_pointer(&r->error, g_free);
  }
  g_mutex_unlock(&r->d->lock);
}

static gpointer rbn_run(gpointer data) {
  Rbn *r = data;
  SkimHdDatalog *d = r->d;
  FILE *f = NULL;
  char day[9] = "";
  char *login = g_strdup_printf("%s\r\n", d->call);
  while (!g_atomic_int_get(&d->stop)) {
    GSocketClient *cl = g_socket_client_new();
    g_socket_client_set_timeout(cl, 15);
    GError *err = NULL;
    GSocketConnection *c = g_socket_client_connect_to_host(cl, r->host, r->port, d->cancel, &err);
    g_object_unref(cl);
    if (!c) {
      char *e = g_strdup_printf("%s:%u: %s", r->host, r->port, err->message);
      rbn_state(r, FALSE, e);
      g_free(e);
      g_clear_error(&err);
    } else {
      rbn_state(r, TRUE, NULL);
      g_message("datalog: the RBN's feed from %s:%u", r->host, r->port);
      GSocket *sock = g_socket_connection_get_socket(c);
      g_socket_set_timeout(sock, 2);
      gboolean sent = FALSE;
      GString *buf = g_string_new(NULL);
      char rd[4096];
      gint64 quiet = 0;
      while (!g_atomic_int_get(&d->stop)) {
        const gssize n = g_socket_receive(sock, rd, sizeof rd, d->cancel, &err);
        if (n < 0 && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_TIMED_OUT)) {
          g_clear_error(&err);
          if (!sent) { g_socket_send(sock, login, strlen(login), NULL, NULL); sent = TRUE; }
          if (++quiet > 300 / 2) {             /* 5 min without a byte: a dead link */
            rbn_state(r, FALSE, "nothing for 5 minutes — reconnecting");
            break;
          }
          continue;
        }
        if (n <= 0) {
          char *e = g_strdup_printf("the RBN closed the connection%s%s", err ? ": " : "", err ? err->message : "");
          rbn_state(r, FALSE, e);
          g_free(e);
          g_clear_error(&err);
          break;
        }
        quiet = 0;
        g_string_append_len(buf, rd, n);
        if (!sent && (strstr(buf->str, "call") || strstr(buf->str, "login"))) {
          g_socket_send(sock, login, strlen(login), NULL, NULL);
          sent = TRUE;
          char *nl0 = strrchr(buf->str, '\n');      /* the prompt itself is no line */
          g_string_truncate(buf, nl0 ? (gsize)(nl0 - buf->str) + 1 : 0);
        }
        char *nl;
        while ((nl = strchr(buf->str, '\n'))) {
          *nl = '\0';
          if (nl > buf->str && nl[-1] == '\r') { nl[-1] = '\0'; }
          const gint64 ms = g_get_real_time() / 1000;
          GDateTime *t = g_date_time_new_from_unix_utc(ms / 1000);
          char *today = g_date_time_format(t, "%Y%m%d");
          g_date_time_unref(t);
          if (!f || strcmp(day, today) != 0) {   /* a file a UTC day */
            if (f) { fclose(f); }
            char *name = g_strdup_printf("rbn-%s-%u-%s.txt", r->host, r->port, today);
            char *p = g_build_filename(d->dir, name, NULL);
            f = open_line(p);
            g_free(p);
            g_free(name);
            g_strlcpy(day, today, sizeof day);
          }
          g_free(today);
          if (f) { fprintf(f, "%" G_GINT64_FORMAT "\t%s\n", ms, buf->str); }
          g_mutex_lock(&d->lock);
          r->lines++;
          g_mutex_unlock(&d->lock);
          g_string_erase(buf, 0, (gssize)(nl - buf->str) + 1);
        }
        if (buf->len > 65536) { g_string_truncate(buf, 0); }
      }
      g_string_free(buf, TRUE);
      g_io_stream_close(G_IO_STREAM(c), NULL, NULL);
      g_object_unref(c);
      rbn_state(r, FALSE, NULL);
    }
    for (int i = 0; i < RBN_RETRY_S && !g_atomic_int_get(&d->stop); i++) { g_usleep(G_USEC_PER_SEC); }
  }
  if (f) { fclose(f); }
  g_free(login);
  return NULL;
}

gboolean skim_hd_datalog_rbn_start(SkimHdDatalog *d, const char *const *hosts, const char *call,
                                   GError **error) {
  if (!(d->what & SKIM_DL_RBN)) { return TRUE; }
  if (!call || !*call) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                "the RBN wants a call to log in — [feed] call");
    return FALSE;
  }
  g_free(d->call);
  d->call = g_ascii_strup(call, -1);
  static const char *const DEF[] = { RBN_HOST ":7000", NULL };
  if (!hosts || !hosts[0]) { hosts = DEF; }
  for (const char *const *h = hosts; *h; h++) {
    char *host = NULL;
    guint16 port = 0;
    GNetworkAddress *na = G_NETWORK_ADDRESS(g_network_address_parse(*h, RBN_PORT, NULL));
    if (!na) {
      g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "[datalog] rbn \"%s\": host:port", *h);
      return FALSE;
    }
    host = g_strdup(g_network_address_get_hostname(na));
    port = g_network_address_get_port(na);
    g_object_unref(na);
    Rbn *r = g_new0(Rbn, 1);
    r->d = d;
    r->host = host;
    r->port = port;
    g_ptr_array_add(d->rbn, r);
    r->thread = g_thread_new("skim-datalog-rbn", rbn_run, r);
  }
  return TRUE;
}

char *skim_hd_datalog_json(SkimHdDatalog *d) {
  char *dir = skim_json_str(d->dir), *what = skim_hd_datalog_what_text(d->what);
  GString *o = g_string_new(NULL);
  g_string_append_printf(o, "{\"dir\":\"%s\",\"what\":\"%s\",\"rbn\":[", dir, what);
  g_mutex_lock(&d->lock);
  for (guint i = 0; i < d->rbn->len; i++) {
    Rbn *r = d->rbn->pdata[i];
    char *h = skim_json_str(r->host), *e = r->error ? skim_json_str(r->error) : NULL;
    g_string_append_printf(o, "%s{\"host\":\"%s:%u\",\"connected\":%s,\"lines\":%" G_GUINT64_FORMAT ",\"error\":%s%s%s}",
                           i ? "," : "", h, r->port, r->connected ? "true" : "false", r->lines,
                           e ? "\"" : "", e ? e : "null", e ? "\"" : "");
    g_free(h);
    g_free(e);
  }
  g_mutex_unlock(&d->lock);
  g_string_append(o, "]}");
  g_free(dir);
  g_free(what);
  return g_string_free(o, FALSE);
}

void skim_hd_datalog_free(SkimHdDatalog *d) {
  if (!d) { return; }
  g_atomic_int_set(&d->stop, 1);
  g_cancellable_cancel(d->cancel);
  for (guint i = 0; i < d->rbn->len; i++) {
    Rbn *r = d->rbn->pdata[i];
    if (r->thread) { g_thread_join(r->thread); }
    g_free(r->host);
    g_free(r->error);
    g_free(r);
  }
  g_ptr_array_unref(d->rbn);
  if (d->meta) { fclose(d->meta); }
  if (d->spots) { fclose(d->spots); }
  GHashTableIter it;
  gpointer f;
  g_hash_table_iter_init(&it, d->phase);
  while (g_hash_table_iter_next(&it, NULL, &f)) { if (f) { fclose(f); } }
  g_hash_table_unref(d->phase);
  g_mutex_clear(&d->lock);
  g_object_unref(d->cancel);
  g_free(d->call);
  g_free(d->dir);
  g_free(d);
}
