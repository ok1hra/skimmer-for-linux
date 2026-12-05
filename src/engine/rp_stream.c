/* rp_stream.c — the SKRS client (rp_stream.h; the wire: rp/agent/ionospotter-rp.c,
 * "SKRS"). Part of skimmer-for-linux. GPL-3.0-or-later.
 *
 * Threads: the receive thread only takes datagrams off the socket (recvmmsg)
 * and hands each to the work thread of its stream (id % NWORK, through that
 * worker's ring); the workers parse them and run the callbacks. One socket
 * carries every stream (13 of them ≈ 5600 datagrams/s, 7.6 MB/s), and what
 * a band's IQ costs on the way (the pairer, band_combine, the WSPR/FT8/JS8
 * front ends) runs on the thread that hands it on — for all bands that is
 * more than one core, and with one thread doing both the receive loop never
 * left its drain, so the keep-alive stopped and the board ended the streams
 * after 5 s (rp-f08908, 2026-11-27, 10 bands; Protocol 1 has had a thread
 * an IP all along). The kernel's buffer is net.core.rmem_max (208 kB on
 * Debian: ≈ 30 ms of all streams) unless the process may force more. */
#include "rp_stream.h"

#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <netdb.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define BLOCK      2048            /* frames a callback, as the P1 client's  */
#define HDR        22
#define MAX_GAP_S  1.0             /* a longer gap starts a new block run    */
#define DGRAM_MAX  1536            /* a datagram's room (SKRS: 22 + 240·6)   */
#define NWORK      4               /* work threads                           */
#define RING       4096            /* datagrams a worker may lag — ≈ 2.9 s
                                    * of its share of 13 streams             */
#define BATCH      64              /* recvmmsg's batch                       */

typedef struct {
  double   rate, centre;
  guint64  next;                   /* the index the block in hand goes on at */
  guint32  epoch;
  gboolean have;
  float    block[2 * BLOCK];
  guint    nb;
  guint64  block_idx;              /* the index of block[0]                  */
  guint64  datagrams, lost, frames;
  volatile gint fresh;             /* switched on again: a new run, no loss  */
} Stream;

typedef struct {                   /* single producer (rx), single consumer  */
  SkimRpStream      *s;
  GThread           *thread;
  guint8            *ring;         /* RING × DGRAM_MAX                       */
  guint16            len[RING];
  volatile gint      head, tail;   /* written by rx / by the worker          */
  GMutex             mu;
  GCond              cond;
  volatile gint      sleeping;
  guint64            drops;        /* datagrams it had no room for           */
} Work;

struct _SkimRpStream {
  char               host[64];
  guint16            port;
  char               device[96];
  int                fd;
  struct sockaddr_in to;
  GThread           *thread;
  volatile gint      run;
  guint              n;
  Stream             st[SKIM_RP_STREAM_MAX];
  volatile gint      acked;        /* -1 none yet, 0 refused, 1 ok           */
  volatile guint     active;       /* bit i: stream i runs (SKRC 4)          */
  volatile gint      clips;
  SkimRpStreamCb     cb;
  gpointer           cb_user;
  SkimRpStreamClosedCb closed_cb;
  gpointer           closed_user;
  guint8             start_msg[7 + 7 * SKIM_RP_STREAM_MAX];
  gsize              start_len;
  Work               work[NWORK];
  guint8            *batch;        /* BATCH × DGRAM_MAX: recvmmsg's landing  */
  int                rcvbuf;       /* the socket buffer the kernel gave      */
};

SkimRpStream *skim_rp_stream_new(const char *host, guint16 port) {
  SkimRpStream *s = g_new0(SkimRpStream, 1);
  g_strlcpy(s->host, host, sizeof(s->host));
  s->port = port;
  s->fd = -1;
  for (int w = 0; w < NWORK; w++) {
    s->work[w].s = s;
    g_mutex_init(&s->work[w].mu);
    g_cond_init(&s->work[w].cond);
  }
  g_snprintf(s->device, sizeof(s->device), "Red Pitaya %s, IonoSpotter's own bitstream", host);
  return s;
}

void skim_rp_stream_set_cb(SkimRpStream *s, SkimRpStreamCb cb, gpointer user) {
  s->cb = cb;
  s->cb_user = user;
}

void skim_rp_stream_set_closed_cb(SkimRpStream *s, SkimRpStreamClosedCb cb, gpointer user) {
  s->closed_cb = cb;
  s->closed_user = user;
}

static void flush_block(SkimRpStream *s, guint id) {
  Stream *x = &s->st[id];
  if (x->nb && s->cb) {
    s->cb(id, x->block, x->nb, x->rate, x->centre, x->epoch, x->block_idx, s->cb_user);
  }
  x->nb = 0;
}

/* frames (n of them, or zeros when src NULL) at index idx into the block */
static void push(SkimRpStream *s, guint id, const guint8 *src, guint n, guint64 idx) {
  Stream *x = &s->st[id];
  for (guint k = 0; k < n; k++) {
    if (!x->nb) { x->block_idx = idx + k; }
    float i = 0, q = 0;
    if (src) {
      const guint8 *b = src + 6 * k;
      gint32 vi = (b[0] << 16) | (b[1] << 8) | b[2];
      gint32 vq = (b[3] << 16) | (b[4] << 8) | b[5];
      if (vi & 0x800000) { vi -= 0x1000000; }
      if (vq & 0x800000) { vq -= 0x1000000; }
      i = (float)vi / 8388608.0f;
      q = -(float)vq / 8388608.0f;              /* the wire is RF-inverted */
    }
    x->block[2 * x->nb] = i;
    x->block[2 * x->nb + 1] = q;
    if (++x->nb == BLOCK) { flush_block(s, id); }
  }
}

/* An SKRS datagram of a stream this worker owns (checked by the receiver). */
static void datagram(SkimRpStream *s, const guint8 *d, gssize len) {
  const guint id = d[5];
  const guint count = (guint)(d[20] << 8 | d[21]);
  if ((gsize)len < HDR + 6u * count) { return; }
  Stream *x = &s->st[id];
  const gint c = (d[7] >> 1) & 3;
  if (c) { g_atomic_int_or(&s->clips, c); }
  const guint32 ep = (guint32)d[8] << 24 | (guint32)d[9] << 16 | (guint32)d[10] << 8 | d[11];
  guint64 idx = 0;
  for (int b = 0; b < 8; b++) { idx = idx << 8 | d[12 + b]; }
  x->datagrams++;
  if (g_atomic_int_get(&x->fresh)) {                                   /* back from off */
    g_atomic_int_set(&x->fresh, 0);
    flush_block(s, id);
    x->have = FALSE;
  }
  if (x->have && ep == x->epoch && idx < x->next) { return; }          /* old, or a duplicate */
  if (x->have && ep == x->epoch && idx > x->next) {
    const guint64 gap = idx - x->next;
    if ((double)gap <= MAX_GAP_S * x->rate) {
      push(s, id, NULL, (guint)gap, x->next);                          /* lost: zeros */
      x->lost += gap;
    } else {
      flush_block(s, id);                                              /* a new run   */
      x->lost += gap;
    }
  } else if (x->have && ep != x->epoch) {
    flush_block(s, id);                                                /* a new epoch */
  }
  x->epoch = ep;
  x->have = TRUE;
  x->frames += count;
  push(s, id, d + HDR, count, idx);
  x->next = idx + count;
}

/* A work thread: its ring's datagrams, in order; at the stop the ring is
 * worked empty and its streams' last blocks handed on. */
static gpointer work_thread(gpointer data) {
  Work *w = data;
  SkimRpStream *s = w->s;
  for (;;) {
    const gint t = g_atomic_int_get(&w->tail);
    if (t == g_atomic_int_get(&w->head)) {
      if (!g_atomic_int_get(&s->run)) { break; }
      g_mutex_lock(&w->mu);
      g_atomic_int_set(&w->sleeping, 1);
      if (t == g_atomic_int_get(&w->head) && g_atomic_int_get(&s->run)) {
        g_cond_wait_until(&w->cond, &w->mu, g_get_monotonic_time() + 50000);
      }
      g_atomic_int_set(&w->sleeping, 0);
      g_mutex_unlock(&w->mu);
      continue;
    }
    datagram(s, w->ring + (gsize)t * DGRAM_MAX, w->len[t]);
    g_atomic_int_set(&w->tail, (t + 1) % RING);
  }
  const guint wi = (guint)(w - s->work);
  for (guint id = wi; id < s->n; id += NWORK) { flush_block(s, id); }
  return NULL;
}

static void wake(Work *w) {
  if (g_atomic_int_get(&w->sleeping)) {
    g_mutex_lock(&w->mu);
    g_cond_signal(&w->cond);
    g_mutex_unlock(&w->mu);
  }
}

/* One datagram off the socket: an SKRC answer here, an SKRS one into its
 * stream's worker's ring (or counted when that ring is full). */
static void route(SkimRpStream *s, const guint8 *d, gssize len, guint *woke) {
  if (len >= 7 && memcmp(d, "SKRC", 4) == 0 && d[4] == 1 && d[5] == 0x81) {
    g_atomic_int_set(&s->acked, d[6] ? 1 : 0);
    return;
  }
  if (len < HDR || len > DGRAM_MAX || memcmp(d, "SKRS", 4) != 0 || d[4] != 1) { return; }
  const guint id = d[5];
  if (id >= s->n) { return; }
  Work *w = &s->work[id % NWORK];
  const gint h = g_atomic_int_get(&w->head);
  const gint nh = (h + 1) % RING;
  if (nh == g_atomic_int_get(&w->tail)) {
    w->drops++;
    return;
  }
  memcpy(w->ring + (gsize)h * DGRAM_MAX, d, (gsize)len);
  w->len[h] = (guint16)len;
  g_atomic_int_set(&w->head, nh);
  *woke |= 1u << (id % NWORK);
}

static gpointer rx_thread(gpointer data) {
  SkimRpStream *s = data;
  gint64 last_ka = 0, last_rx = g_get_monotonic_time();
  gboolean closed = FALSE;
  struct mmsghdr msg[BATCH];
  struct iovec iov[BATCH];
  while (g_atomic_int_get(&s->run)) {
    const gint64 now = g_get_monotonic_time();
    if (now - last_ka >= G_USEC_PER_SEC) {   /* keep-alive, every second, with the mask */
      const guint m = g_atomic_int_get(&s->active);
      const guint8 ka[10] = { 'S', 'K', 'R', 'C', 1, 3, (guint8)(m >> 24), (guint8)(m >> 16),
                              (guint8)(m >> 8), (guint8)m };
      sendto(s->fd, ka, sizeof(ka), 0, (struct sockaddr *)&s->to, sizeof(s->to));
      last_ka = now;
    }
    struct pollfd p = { s->fd, POLLIN, 0 };
    if (poll(&p, 1, 100) > 0 && (p.revents & POLLIN)) {
      for (int round = 0; round < 64; round++) {         /* ≤ 4096 datagrams, then the keep-alive */
        for (int i = 0; i < BATCH; i++) {
          iov[i] = (struct iovec){ s->batch + (gsize)i * DGRAM_MAX, DGRAM_MAX };
          msg[i] = (struct mmsghdr){ .msg_hdr = { .msg_iov = &iov[i], .msg_iovlen = 1 } };
        }
        const int got = recvmmsg(s->fd, msg, BATCH, MSG_DONTWAIT, NULL);
        if (got <= 0) { break; }
        guint woke = 0;
        for (int i = 0; i < got; i++) {
          route(s, s->batch + (gsize)i * DGRAM_MAX, (gssize)msg[i].msg_len, &woke);
        }
        for (int w = 0; w < NWORK; w++) {
          if (woke & (1u << w)) { wake(&s->work[w]); }
        }
        last_rx = g_get_monotonic_time();
        if (got < BATCH) { break; }
      }
    }
    if (!g_atomic_int_get(&s->active)) { last_rx = g_get_monotonic_time(); }  /* all off: silent */
    if (!closed && g_atomic_int_get(&s->acked) == 1 &&
        g_get_monotonic_time() - last_rx > 2 * G_USEC_PER_SEC) {
      closed = TRUE;
      if (s->closed_cb) { s->closed_cb(s->closed_user); }
    }
  }
  return NULL;
}

gboolean skim_rp_stream_start(SkimRpStream *s, const SkimRpStreamSpec *specs, guint n,
                              double clock_ppm, GError **error) {
  skim_rp_stream_stop(s);
  if (n < 1 || n > SKIM_RP_STREAM_MAX) {
    g_set_error(error, SKIM_RP_STREAM_ERROR, SKIM_RP_STREAM_ERROR_FAILED, "%u streams (1–%d)", n,
                SKIM_RP_STREAM_MAX);
    return FALSE;
  }
  struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *ai = NULL;
  char ps[8];
  g_snprintf(ps, sizeof(ps), "%u", s->port);
  if (getaddrinfo(s->host, ps, &hints, &ai) != 0 || !ai) {
    g_set_error(error, SKIM_RP_STREAM_ERROR, SKIM_RP_STREAM_ERROR_FAILED, "cannot resolve %s", s->host);
    return FALSE;
  }
  memcpy(&s->to, ai->ai_addr, sizeof(s->to));
  freeaddrinfo(ai);
  s->fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (s->fd < 0) {
    g_set_error(error, SKIM_RP_STREAM_ERROR, SKIM_RP_STREAM_ERROR_FAILED, "socket: %s", g_strerror(errno));
    return FALSE;
  }
  int big = 16 << 20;                         /* Dan, 2026-11-28 (8 MB before) */
  if (setsockopt(s->fd, SOL_SOCKET, SO_RCVBUFFORCE, &big, sizeof(big)) != 0) {  /* CAP_NET_ADMIN */
    setsockopt(s->fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));                  /* ≤ rmem_max  */
  }
  socklen_t bl = sizeof(s->rcvbuf);
  getsockopt(s->fd, SOL_SOCKET, SO_RCVBUF, &s->rcvbuf, &bl);
  if (!s->batch) { s->batch = g_malloc((gsize)BATCH * DGRAM_MAX); }
  for (int w = 0; w < NWORK; w++) {
    Work *wk = &s->work[w];
    if (!wk->ring) { wk->ring = g_malloc((gsize)RING * DGRAM_MAX); }
    g_atomic_int_set(&wk->head, 0);
    g_atomic_int_set(&wk->tail, 0);
    wk->drops = 0;
  }
  s->n = n;
  guint8 *m = s->start_msg;
  memcpy(m, "SKRC", 4);
  m[4] = 1;
  m[5] = 1;
  m[6] = (guint8)n;
  for (guint i = 0; i < n; i++) {
    Stream *x = &s->st[i];
    memset(x, 0, sizeof(*x));
    x->rate = specs[i].rate;
    x->centre = specs[i].centre_hz;
    const double word = specs[i].centre_hz / (1.0 + clock_ppm * 1e-6);
    const guint32 hz = (guint32)llround(word);
    guint8 *e = m + 7 + 7 * i;
    e[0] = (guint8)i;
    e[1] = (guint8)(hz >> 24); e[2] = (guint8)(hz >> 16); e[3] = (guint8)(hz >> 8); e[4] = (guint8)hz;
    e[5] = specs[i].rate >= 384000 ? 3 : specs[i].rate >= 192000 ? 2 : specs[i].rate >= 96000 ? 1 : 0;
    e[6] = specs[i].input == 2 ? 2 : 1;
  }
  s->start_len = 7 + 7 * n;
  g_atomic_int_set(&s->acked, -1);
  g_atomic_int_set(&s->clips, 0);
  g_atomic_int_set(&s->active, n >= 32 ? 0xffffffffu : (1u << n) - 1u);
  sendto(s->fd, s->start_msg, s->start_len, 0, (struct sockaddr *)&s->to, sizeof(s->to));
  g_atomic_int_set(&s->run, 1);
  for (int w = 0; w < NWORK; w++) {
    s->work[w].thread = g_thread_new("rp-stream-work", work_thread, &s->work[w]);
  }
  s->thread = g_thread_new("rp-stream", rx_thread, s);
  /* the ack, then every stream's first datagram */
  const gint64 end = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
  gint64 resend = g_get_monotonic_time() + 300000;
  while (g_get_monotonic_time() < end) {
    const gint a = g_atomic_int_get(&s->acked);
    if (a == 0) {
      skim_rp_stream_stop(s);
      g_set_error(error, SKIM_RP_STREAM_ERROR, SKIM_RP_STREAM_ERROR_BUSY,
                  "%s refused %u streams (not enough free slots)", s->host, n);
      return FALSE;
    }
    if (a < 0 && g_get_monotonic_time() > resend) {     /* a lost start: once more */
      sendto(s->fd, s->start_msg, s->start_len, 0, (struct sockaddr *)&s->to, sizeof(s->to));
      resend = g_get_monotonic_time() + 300000;
    }
    if (a == 1) {
      guint got = 0;
      for (guint i = 0; i < n; i++) { got += s->st[i].datagrams > 0; }
      if (got == n) { return TRUE; }
    }
    g_usleep(10000);
  }
  const gboolean acked = g_atomic_int_get(&s->acked) == 1;
  skim_rp_stream_stop(s);
  g_set_error(error, SKIM_RP_STREAM_ERROR,
              acked ? SKIM_RP_STREAM_ERROR_NO_IQ : SKIM_RP_STREAM_ERROR_NO_REPLY,
              acked ? "%s: IonoSpotter's own bitstream started, but not every stream came" : "%s: no answer from IonoSpotter's own bitstream", s->host);
  return FALSE;
}

void skim_rp_stream_stop(SkimRpStream *s) {
  if (!s->thread) {
    if (s->fd >= 0) { close(s->fd); s->fd = -1; }
    return;
  }
  const guint8 stop[6] = { 'S', 'K', 'R', 'C', 1, 2 };
  sendto(s->fd, stop, sizeof(stop), 0, (struct sockaddr *)&s->to, sizeof(s->to));
  g_atomic_int_set(&s->run, 0);
  g_thread_join(s->thread);
  s->thread = NULL;
  for (int w = 0; w < NWORK; w++) {             /* each works its ring empty first */
    Work *wk = &s->work[w];
    if (!wk->thread) { continue; }
    g_mutex_lock(&wk->mu);
    g_cond_signal(&wk->cond);
    g_mutex_unlock(&wk->mu);
    g_thread_join(wk->thread);
    wk->thread = NULL;
  }
  close(s->fd);
  s->fd = -1;
}

void skim_rp_stream_free(SkimRpStream *s) {
  if (!s) { return; }
  skim_rp_stream_stop(s);
  for (int w = 0; w < NWORK; w++) {
    g_mutex_clear(&s->work[w].mu);
    g_cond_clear(&s->work[w].cond);
    g_free(s->work[w].ring);
  }
  g_free(s->batch);
  g_free(s);
}

guint64 skim_rp_stream_datagrams(SkimRpStream *s, guint id) { return id < s->n ? s->st[id].datagrams : 0; }
guint64 skim_rp_stream_lost_frames(SkimRpStream *s, guint id) { return id < s->n ? s->st[id].lost : 0; }
guint64 skim_rp_stream_frames(SkimRpStream *s, guint id) { return id < s->n ? s->st[id].frames : 0; }
void skim_rp_stream_set_active(SkimRpStream *s, guint32 mask) {
  const guint all = s->n >= 32 ? 0xffffffffu : (1u << s->n) - 1u;
  mask &= all;
  const guint was = g_atomic_int_get(&s->active);
  if (mask == was) { return; }
  for (guint i = 0; i < s->n; i++) {
    if ((mask >> i) & 1 && !((was >> i) & 1)) { g_atomic_int_set(&s->st[i].fresh, 1); }
  }
  g_atomic_int_set(&s->active, mask);
  if (s->fd >= 0 && s->thread) {
    const guint8 m[10] = { 'S', 'K', 'R', 'C', 1, 4, (guint8)(mask >> 24), (guint8)(mask >> 16),
                           (guint8)(mask >> 8), (guint8)mask };
    sendto(s->fd, m, sizeof(m), 0, (struct sockaddr *)&s->to, sizeof(s->to));
  }
}
guint32 skim_rp_stream_active(SkimRpStream *s) { return g_atomic_int_get(&s->active); }
guint skim_rp_stream_clips(SkimRpStream *s) { return (guint)g_atomic_int_get(&s->clips); }
guint64 skim_rp_stream_ring_drops(SkimRpStream *s) {
  guint64 d = 0;
  for (int w = 0; w < NWORK; w++) { d += s->work[w].drops; }
  return d;
}
int skim_rp_stream_rcvbuf(SkimRpStream *s) { return s->rcvbuf; }
const char *skim_rp_stream_device(SkimRpStream *s) { return s->device; }
