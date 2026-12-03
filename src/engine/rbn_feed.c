/* rbn_feed.c — the CW-Skimmer-dialect telnet server behind the RBN feed
 * (M6).
 *
 * All socket work lives on one dedicated thread running a private
 * GMainContext: the GSocketService accept sources and every client's
 * receive source are attached there, so the client list needs no lock.
 * skim_rbn_feed_spot() formats the spot line on the caller's thread and
 * marshals the broadcast over with g_main_context_invoke().
 *
 * Sockets are non-blocking. A client that cannot take a full line (kernel
 * buffer full — a stalled or dead aggregator) is dropped on the spot: the
 * feed is realtime, there is nothing worth queueing for a reader that
 * stopped reading. The Aggregator reconnects by itself.
 *
 * Every spot also lands in a short table of recent spots (call, kHz, when);
 * skim_rbn_feed_spot_external() — a spot another skimmer made (a peer's
 * telnet feed, a worker of the hub) — consults it and drops a call this feed
 * already sent within RECENT_HZ and RECENT_S, whoever spotted it; a local
 * spot is dropped only when another skimmer's spot of the call went first
 * (without peers or workers the feed sends exactly what it did before). A sink
 * (skim_rbn_feed_new_sink) listens nowhere; with a tap it hands its spots on.
 *
 * A delay (skim_rbn_feed_set_delay) holds each formatted line on a timeout
 * source of the feed's context; a relay feed gets every spot too, through
 * its own skim_rbn_feed_spot() (and its own delay).
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#include "rbn_feed.h"

#include <gio/gio.h>
#include <math.h>
#include <string.h>

#define RBN_GREETING "ionospotter telnet feed\r\n"
#define RBN_PROMPT   "Please enter your call: "

/* Cross-source dedup: the pipeline's own re-spot interval and a little more
 * than its QSY tolerance — two skimmers read one carrier a few Hz apart. */
#define RECENT_S     600
#define RECENT_HZ    300.0

/* What one client may hold (the audit of 2026-12-03: a client that sent
 * 500 MB without a line break grew the process by 500 MB): a line, the
 * clients at once — from one address too (loopback: the RBN Aggregator and
 * a proxy, no limit) — and the time to give a call. */
#define LINE_MAX_B     512
#define CLIENTS_MAX    64
#define CLIENTS_PER_IP 8
#define LOGIN_S        60

typedef struct {
  double   freq_hz;
  gint64   at_us;
  gboolean external;                 /* another skimmer's spot               */
} Recent;

typedef struct {
  SkimRbnFeed       *f;
  GSocketConnection *conn;                     /* owned                      */
  GSocket           *sock;                     /* borrowed from conn         */
  GSource           *rx;
  GString           *rxbuf;
  GSource           *login_to;                 /* LOGIN_S to give a call     */
  char               ip[64];
  gboolean           loop;
  char               login[24];                /* empty until logged in      */
} Client;

struct _SkimRbnFeed {
  char            spotter[24];                 /* "OK1BR-#:" — the DX de …   */
  GMainContext   *ctx;
  GMainLoop      *loop;
  GThread        *thread;
  GSocketService *svc;
  guint16         port;
  GPtrArray      *clients;                     /* Client* — feed thread only */
  volatile gint   nclients;                    /* logged-in (any thread)     */
  volatile gint   lines;                       /* spot lines written         */
  volatile gint   waiting;                     /* lines held by the delay    */
  guint           delay_s;
  SkimRbnFeed    *relay;                       /* borrowed, or NULL          */
  char          **modes;                       /* written to clients; NULL = all */
  SkimRbnFeedTap  tap;
  gpointer        tap_user;
  GMutex          recent_lock;
  GHashTable     *recent;                      /* call → GArray of Recent    */
  gint64          recent_pruned_us;
  volatile gint   dup_dropped;                 /* external spots dropped     */
  GMutex          sett_lock;
  char           *sett;                        /* SKIMMER/SETT's answer line
                                                * (CRLF included), NULL = none */
};

/* --- client lifecycle (feed thread) ---------------------------------------------- */

static void client_free(gpointer data) {
  Client *c = data;
  if (c->login[0]) { g_atomic_int_add(&c->f->nclients, -1); }
  if (c->rx) {
    g_source_destroy(c->rx);
    g_source_unref(c->rx);
  }
  if (c->login_to) {
    g_source_destroy(c->login_to);
    g_source_unref(c->login_to);
  }
  g_io_stream_close(G_IO_STREAM(c->conn), NULL, NULL);
  g_object_unref(c->conn);
  g_string_free(c->rxbuf, TRUE);
  g_free(c);
}

static void client_drop(Client *c) {
  g_ptr_array_remove(c->f->clients, c);        /* frees via client_free      */
}

/* Write the whole string or fail; WOULD_BLOCK counts as failure (see top). */
static gboolean client_send(Client *c, const char *s) {
  gsize len = strlen(s), done = 0;
  while (done < len) {
    gssize n = g_socket_send(c->sock, s + done, len - done, NULL, NULL);
    if (n <= 0)
      return FALSE;
    done += (gsize)n;
  }
  return TRUE;
}

static void client_line(Client *c, char *line) {
  g_strstrip(line);
  if (!c->login[0]) {
    if (!line[0]) {                            /* empty ⇒ ask again          */
      if (!client_send(c, RBN_PROMPT)) { client_drop(c); }
      return;
    }
    for (char *p = line; *p; p++) { *p = g_ascii_toupper(*p); }
    g_strlcpy(c->login, line, sizeof(c->login));
    g_atomic_int_inc(&c->f->nclients);
    char hello[96];
    g_snprintf(hello, sizeof(hello), "%s Hello %s, spots follow.\r\n",
               c->f->spotter, c->login);
    if (!client_send(c, hello)) { client_drop(c); }
    return;
  }
  /* Logged in: this is a one-way feed — cluster commands (SET/…, SH/DX)
   * are accepted and ignored; SKIMMER/SETT (the RBN Aggregator asks it
   * after the login, for the node's bands) is answered; a goodbye acts. */
  if (g_ascii_strcasecmp(line, "SKIMMER/SETT") == 0) {
    g_mutex_lock(&c->f->sett_lock);
    char *sett = g_strdup(c->f->sett);
    g_mutex_unlock(&c->f->sett_lock);
    if (sett && !client_send(c, sett)) { client_drop(c); }
    g_free(sett);
    return;
  }
  if (g_ascii_strcasecmp(line, "bye") == 0 ||
      g_ascii_strcasecmp(line, "quit") == 0) {
    client_drop(c);
  }
}

static gboolean client_rx_cb(GSocket *sock, GIOCondition cond, gpointer data) {
  Client *c = data;
  (void)sock;
  if (cond & (G_IO_HUP | G_IO_ERR)) {
    client_drop(c);
    return G_SOURCE_REMOVE;
  }
  char buf[256];
  for (;;) {
    GError *err = NULL;
    gssize n = g_socket_receive(c->sock, buf, sizeof(buf), NULL, &err);
    if (n > 0) {
      g_string_append_len(c->rxbuf, buf, n);
      if (c->rxbuf->len > 64 * LINE_MAX_B) { break; }    /* judged below    */
      continue;
    }
    if (n < 0 && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK)) {
      g_clear_error(&err);
      break;                                   /* drained                    */
    }
    g_clear_error(&err);                       /* EOF or hard error          */
    client_drop(c);
    return G_SOURCE_REMOVE;
  }
  SkimRbnFeed *f = c->f;                       /* c dies if client_line drops */
  /* no line this long ever comes from a real client */
  const char *first_nl = memchr(c->rxbuf->str, '\n', c->rxbuf->len);
  if ((first_nl ? (gsize)(first_nl - c->rxbuf->str) : c->rxbuf->len) > LINE_MAX_B) {
    client_drop(c);
    return G_SOURCE_REMOVE;
  }
  char *nl;
  while ((nl = strchr(c->rxbuf->str, '\n')) != NULL) {
    *nl = '\0';
    char *line = g_strdup(c->rxbuf->str);
    g_string_erase(c->rxbuf, 0, (gssize)(nl - c->rxbuf->str) + 1);
    guint before = f->clients->len;
    client_line(c, line);                      /* may drop (only) c          */
    g_free(line);
    if (f->clients->len != before)
      return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

static gboolean login_timeout_cb(gpointer data) {
  Client *c = data;
  g_source_unref(c->login_to);                 /* this source ends here      */
  c->login_to = NULL;
  if (!c->login[0]) { client_drop(c); }
  return G_SOURCE_REMOVE;
}

static gboolean incoming_cb(GSocketService *svc, GSocketConnection *conn,
                            GObject *source, gpointer user) {
  (void)svc; (void)source;
  SkimRbnFeed *f = user;
  char ip[64] = "";
  gboolean loop = FALSE;
  GSocketAddress *ra = g_socket_connection_get_remote_address(conn, NULL);
  if (G_IS_INET_SOCKET_ADDRESS(ra)) {
    GInetAddress *a = g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(ra));
    loop = g_inet_address_get_is_loopback(a);
    char *t = g_inet_address_to_string(a);
    g_strlcpy(ip, t, sizeof(ip));
    g_free(t);
  }
  g_clear_object(&ra);
  guint same = 0;
  for (guint i = 0; i < f->clients->len; i++) {
    const Client *o = g_ptr_array_index(f->clients, i);
    same += strcmp(o->ip, ip) == 0;
  }
  if (f->clients->len >= CLIENTS_MAX || (!loop && same >= CLIENTS_PER_IP)) {
    GSocket *s = g_socket_connection_get_socket(conn);
    g_socket_set_blocking(s, FALSE);
    static const char FULL[] = "too many connections - try again later\r\n";
    g_socket_send(s, FULL, sizeof(FULL) - 1, NULL, NULL);
    g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
    return TRUE;
  }
  Client *c = g_new0(Client, 1);
  c->f     = f;
  c->conn  = g_object_ref(conn);
  c->sock  = g_socket_connection_get_socket(conn);
  c->rxbuf = g_string_new(NULL);
  c->loop  = loop;
  g_strlcpy(c->ip, ip, sizeof(c->ip));
  g_socket_set_blocking(c->sock, FALSE);
  g_ptr_array_add(f->clients, c);
  if (!client_send(c, RBN_GREETING RBN_PROMPT)) {
    client_drop(c);
    return TRUE;
  }
  c->login_to = g_timeout_source_new_seconds(LOGIN_S);
  g_source_set_callback(c->login_to, login_timeout_cb, c, NULL);
  g_source_attach(c->login_to, f->ctx);
  c->rx = g_socket_create_source(c->sock, G_IO_IN | G_IO_HUP | G_IO_ERR, NULL);
  g_source_set_callback(c->rx, G_SOURCE_FUNC(client_rx_cb), c, NULL);
  g_source_attach(c->rx, f->ctx);
  return TRUE;
}

/* --- broadcast (marshalled to the feed thread) ------------------------------------ */

typedef struct {
  SkimRbnFeed *f;
  char        *line;
  gboolean     held;                           /* counted in f->waiting      */
} Broadcast;

static gboolean broadcast_cb(gpointer data) {
  Broadcast *b = data;
  if (b->held) {
    g_atomic_int_add(&b->f->waiting, -1);
    b->held = FALSE;
  }
  GPtrArray *cl = b->f->clients;
  for (guint i = cl->len; i > 0; i--) {        /* drops mutate the array     */
    Client *c = g_ptr_array_index(cl, i - 1);
    if (!c->login[0])
      continue;                                /* still at the login prompt  */
    if (client_send(c, b->line)) {
      g_atomic_int_inc(&b->f->lines);
    } else {
      g_ptr_array_remove_index(cl, i - 1);
    }
  }
  return G_SOURCE_REMOVE;
}

static void broadcast_free(gpointer data) {
  Broadcast *b = data;
  if (b->held) { g_atomic_int_add(&b->f->waiting, -1); }   /* never sent    */
  g_free(b->line);
  g_free(b);
}

/* Was call sent within RECENT_HZ / RECENT_S — by anyone (external), or by
 * another skimmer (a local spot)? Noted when not (f->recent_lock). */
static gboolean recent_seen(SkimRbnFeed *f, const char *call, double freq_hz, gint64 now,
                            gboolean external) {
  if (now - f->recent_pruned_us > 60 * G_USEC_PER_SEC) {     /* drop old entries */
    f->recent_pruned_us = now;
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, f->recent);
    while (g_hash_table_iter_next(&it, &k, &v)) {
      GArray *a = v;
      for (guint i = a->len; i > 0; i--) {
        if (now - g_array_index(a, Recent, i - 1).at_us > RECENT_S * G_USEC_PER_SEC) {
          g_array_remove_index_fast(a, i - 1);
        }
      }
      if (!a->len) { g_hash_table_iter_remove(&it); }
    }
  }
  GArray *a = g_hash_table_lookup(f->recent, call);
  if (!a) {
    a = g_array_new(FALSE, FALSE, sizeof(Recent));
    g_hash_table_insert(f->recent, g_strdup(call), a);
  }
  gboolean seen = FALSE;
  for (guint i = 0; i < a->len; i++) {
    Recent *r = &g_array_index(a, Recent, i);
    if (fabs(r->freq_hz - freq_hz) <= RECENT_HZ &&
        now - r->at_us <= RECENT_S * G_USEC_PER_SEC && (external || r->external)) {
      seen = TRUE;
      break;
    }
  }
  if (!seen) {
    const Recent r = { freq_hz, now, external };
    g_array_append_val(a, r);
  }
  return seen;
}

/* The line out (after the delay), the relay, the tap. */
/* digi: NULL = the classic line (speed + WPM/BPS, CQ); "CQ" / "DE" = an
 * FT8/FT4 line, no speed, never relayed (skim_rbn_feed_spot_digital). */
static void spot_out(SkimRbnFeed *f, const char *call, const char *mode, double freq_hz,
                     double snr_db, double speed, const char *digi, const SkimRbnPhase *phase) {
  if (f->tap) { f->tap(call, mode, freq_hz, snr_db, speed, phase, f->tap_user); }
  if (f->relay && !digi) { skim_rbn_feed_spot(f->relay, call, mode, freq_hz, snr_db, speed); }
  if (!f->svc) { return; }                     /* a sink: nobody to write to */
  if (f->modes && !g_strv_contains((const char *const *)f->modes, mode)) { return; }   /* not this mode */
  GDateTime *now = g_date_time_new_now_utc();
  Broadcast *b = g_new0(Broadcast, 1);
  b->f = f;
  /* The classic cluster line the Aggregator parses; frequency in kHz. CW
   * speed is WPM; the digital backends (RTTY/PSK, later) report baud.
   * The kHz field goes through g_ascii_formatd: the dialect requires a
   * DOT, but the GTK app runs under the user's locale and a cs_CZ %8.1f
   * emitted "14009,0" — every parser dropped the lines silently
   * (live-caught 2026-07-19; the whole-number %f fields have no
   * separator and are safe). */
  char khz[G_ASCII_DTOSTR_BUF_SIZE];
  g_ascii_formatd(khz, sizeof(khz), "%8.1f", freq_hz / 1000.0);
  if (digi) {
    /* FT8/FT4: WSJT-X's SNR, no speed; CQ or DE where a CW line has CQ, the
     * time in the same column */
    b->line = g_strdup_printf(
        "DX de %-9s %s  %-12s %-4s %3.0f dB  %-16s%02d%02dZ\r\n",
        f->spotter, khz, call, mode, snr_db, digi,
        g_date_time_get_hour(now), g_date_time_get_minute(now));
  } else {
    b->line = g_strdup_printf(
        "DX de %-9s %s  %-12s %-4s %3.0f dB  %2.0f %s  CQ      %02d%02dZ\r\n",
        f->spotter, khz, call, mode, snr_db, speed,
        g_strcmp0(mode, "CW") == 0 ? "WPM" : "BPS",
        g_date_time_get_hour(now), g_date_time_get_minute(now));
  }
  g_date_time_unref(now);
  if (f->delay_s) {
    b->held = TRUE;
    g_atomic_int_inc(&f->waiting);
    GSource *t = g_timeout_source_new(f->delay_s * 1000);
    g_source_set_callback(t, broadcast_cb, b, broadcast_free);
    g_source_attach(t, f->ctx);
    g_source_unref(t);
  } else {
    g_main_context_invoke_full(f->ctx, G_PRIORITY_DEFAULT, broadcast_cb, b,
                               broadcast_free);
  }
}

void skim_rbn_feed_spot(SkimRbnFeed *f, const char *call, const char *mode,
                        double freq_hz, double snr_db, double speed) {
  skim_rbn_feed_spot_phased(f, call, mode, freq_hz, snr_db, speed, NULL);
}

void skim_rbn_feed_spot_phased(SkimRbnFeed *f, const char *call, const char *mode,
                               double freq_hz, double snr_db, double speed,
                               const SkimRbnPhase *phase) {
  g_return_if_fail(f && call && call[0]);
  /* our own pipelines' policy decides their re-spots; only a spot another
   * skimmer sent first makes ours a duplicate (never without peers/workers) */
  g_mutex_lock(&f->recent_lock);
  const gboolean seen = recent_seen(f, call, freq_hz, g_get_monotonic_time(), FALSE);
  g_mutex_unlock(&f->recent_lock);
  if (seen) {
    g_atomic_int_inc(&f->dup_dropped);
    return;
  }
  spot_out(f, call, mode, freq_hz, snr_db, speed, NULL, phase);
}

gboolean skim_rbn_feed_spot_external(SkimRbnFeed *f, const char *call, const char *mode,
                                     double freq_hz, double snr_db, double speed) {
  g_return_val_if_fail(f && call && call[0], FALSE);
  g_mutex_lock(&f->recent_lock);
  const gboolean seen = recent_seen(f, call, freq_hz, g_get_monotonic_time(), TRUE);
  g_mutex_unlock(&f->recent_lock);
  if (seen) {
    g_atomic_int_inc(&f->dup_dropped);
    return FALSE;
  }
  spot_out(f, call, mode, freq_hz, snr_db, speed, NULL, NULL);
  return TRUE;
}

void skim_rbn_feed_spot_digital(SkimRbnFeed *f, const char *call, const char *mode,
                                double freq_hz, double snr_db, gboolean cq) {
  g_return_if_fail(f && call && call[0]);
  g_mutex_lock(&f->recent_lock);
  const gboolean seen = recent_seen(f, call, freq_hz, g_get_monotonic_time(), FALSE);
  g_mutex_unlock(&f->recent_lock);
  if (seen) {
    g_atomic_int_inc(&f->dup_dropped);
    return;
  }
  spot_out(f, call, mode, freq_hz, snr_db, 0, cq ? "CQ" : "DE", NULL);
}

void skim_rbn_feed_set_tap(SkimRbnFeed *f, SkimRbnFeedTap tap, gpointer user) {
  f->tap = tap;
  f->tap_user = user;
}

guint64 skim_rbn_feed_dup_dropped(const SkimRbnFeed *f) {
  return (guint64)g_atomic_int_get(&((SkimRbnFeed *)f)->dup_dropped);
}

void skim_rbn_feed_set_delay(SkimRbnFeed *f, guint delay_s) {
  f->delay_s = MIN(delay_s, SKIM_RBN_FEED_MAX_DELAY_S);
}

guint skim_rbn_feed_delay(const SkimRbnFeed *f) { return f->delay_s; }

void skim_rbn_feed_set_modes(SkimRbnFeed *f, const char *modes) {
  g_strfreev(f->modes);
  f->modes = NULL;
  if (!modes) { return; }
  char **v = g_strsplit(modes, ",", -1);
  GPtrArray *a = g_ptr_array_new();
  for (char **x = v; *x; x++) {
    if (*g_strstrip(*x)) { g_ptr_array_add(a, g_strdup(*x)); }
  }
  g_ptr_array_add(a, NULL);
  f->modes = (char **)g_ptr_array_free(a, FALSE);
  g_strfreev(v);
}

void skim_rbn_feed_set_relay(SkimRbnFeed *f, SkimRbnFeed *relay) {
  g_return_if_fail(f != relay);
  f->relay = relay;
}

/* --- server lifecycle -------------------------------------------------------------- */

static gpointer feed_thread(gpointer data) {
  SkimRbnFeed *f = data;
  g_main_context_push_thread_default(f->ctx);
  g_main_loop_run(f->loop);
  g_main_context_pop_thread_default(f->ctx);
  return NULL;
}

/* The parts every feed has, a sink included. */
static SkimRbnFeed *feed_alloc(const char *mycall) {
  SkimRbnFeed *f = g_new0(SkimRbnFeed, 1);
  char up[16];
  g_strlcpy(up, mycall, sizeof(up));
  for (char *p = up; *p; p++) { *p = g_ascii_toupper(*p); }
  g_snprintf(f->spotter, sizeof(f->spotter), "%s-#:", g_strstrip(up));
  f->ctx     = g_main_context_new();
  f->loop    = g_main_loop_new(f->ctx, FALSE);
  f->clients = g_ptr_array_new_with_free_func(client_free);
  g_mutex_init(&f->recent_lock);
  g_mutex_init(&f->sett_lock);
  f->recent = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                    (GDestroyNotify)g_array_unref);
  return f;
}

static void feed_dealloc(SkimRbnFeed *f) {
  g_ptr_array_free(f->clients, TRUE);
  g_main_loop_unref(f->loop);
  g_main_context_unref(f->ctx);
  g_hash_table_unref(f->recent);
  g_mutex_clear(&f->recent_lock);
  g_mutex_clear(&f->sett_lock);
  g_free(f->sett);
  g_strfreev(f->modes);
  g_free(f);
}

SkimRbnFeed *skim_rbn_feed_new_sink(const char *mycall) {
  g_return_val_if_fail(mycall && mycall[0], NULL);
  SkimRbnFeed *f = feed_alloc(mycall);
  f->thread = g_thread_new("skim-rbn", feed_thread, f);    /* the delay's timers */
  return f;
}

SkimRbnFeed *skim_rbn_feed_new(const char *mycall, guint16 port, GError **error) {
  g_return_val_if_fail(mycall && mycall[0], NULL);
  SkimRbnFeed *f = feed_alloc(mycall);

  /* Create the service (and bind) with our context as thread-default, so
   * its accept sources — and thus ::incoming — dispatch on the feed thread. */
  g_main_context_push_thread_default(f->ctx);
  f->svc = g_socket_service_new();
  gboolean ok;
  if (port == 0) {
    guint16 got = g_socket_listener_add_any_inet_port(
        G_SOCKET_LISTENER(f->svc), NULL, error);
    f->port = got;
    ok = got != 0;
  } else {
    ok = g_socket_listener_add_inet_port(G_SOCKET_LISTENER(f->svc), port,
                                         NULL, error);
    f->port = port;
  }
  g_signal_connect(f->svc, "incoming", G_CALLBACK(incoming_cb), f);
  g_main_context_pop_thread_default(f->ctx);

  if (!ok) {
    g_object_unref(f->svc);
    feed_dealloc(f);
    return NULL;
  }
  f->thread = g_thread_new("skim-rbn", feed_thread, f);
  return f;
}

static gboolean shutdown_cb(gpointer data) {
  SkimRbnFeed *f = data;
  if (f->svc) {
    g_socket_service_stop(f->svc);
    g_socket_listener_close(G_SOCKET_LISTENER(f->svc));
  }
  g_main_loop_quit(f->loop);
  return G_SOURCE_REMOVE;
}

void skim_rbn_feed_free(SkimRbnFeed *f) {
  if (!f)
    return;
  g_main_context_invoke(f->ctx, shutdown_cb, f);
  g_thread_join(f->thread);
  if (f->svc) { g_object_unref(f->svc); }
  feed_dealloc(f);                             /* thread is gone — safe      */
}

guint16 skim_rbn_feed_port(const SkimRbnFeed *f) { return f->port; }

void skim_rbn_feed_set_bands(SkimRbnFeed *f, const char *level, const char *ranges) {
  g_return_if_fail(f);
  char *sett = ranges && ranges[0]
                 ? g_strdup_printf("SETT: vl%s %s\r\n", level && level[0] ? level : "Normal", ranges)
                 : NULL;
  g_mutex_lock(&f->sett_lock);
  g_free(f->sett);
  f->sett = sett;
  g_mutex_unlock(&f->sett_lock);
}

guint skim_rbn_feed_clients(const SkimRbnFeed *f) {
  return (guint)g_atomic_int_get(&((SkimRbnFeed *)f)->nclients);
}

guint64 skim_rbn_feed_lines(const SkimRbnFeed *f) {
  return (guint64)g_atomic_int_get(&((SkimRbnFeed *)f)->lines);
}

guint skim_rbn_feed_waiting(const SkimRbnFeed *f) {
  return (guint)g_atomic_int_get(&((SkimRbnFeed *)f)->waiting);
}
