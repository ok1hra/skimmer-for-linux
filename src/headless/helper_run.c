/* helper_run.c — a decoder helper run to its end, killable by a cancel.
 *
 * The cancellable is never handed to g_subprocess_communicate(): GLib (2.74,
 * the AppImage's, and 2.84 alike) corrupts its heap or deadlocks when two
 * threads run communicate with a GCancellable at once — FT8's two decoder
 * threads and WSPR's side by side did. Live: hra2 2026-11-22 23:41Z, 0.8.10
 * aborted after 3 h ("g_mutex_clear() called on uninitialised or locked
 * mutex"); a 4-thread loop of /bin/echo fails 5–8 runs of 10 with one, 0 of
 * 30 without. So a cancel force-exits the child instead, and communicate
 * returns as its pipes close.
 *
 * A helper run to its end is started with clone(CLONE_VM | CLONE_VFORK), never a fork (see
 * skim_hd_helper_run: a fork of the big process stalled the IQ intake), and
 * dies with the process that started it (PR_SET_PDEATHSIG): a stop under
 * systemd signals the skimmer alone (service.c). A kept helper still comes
 * from GSubprocess (once, at its first job).
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "helper_run.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

/* A kept helper: nice 10, but no PR_SET_PDEATHSIG — that fires when the
 * THREAD that started the child ends, not the process, and the pool thread
 * that starts a kept helper ends when it idles (live hra2 2026-11-24:
 * ionospotter-js8d killed 11 times in an hour, a period lost each time and
 * the soft combining's history with it). A kept helper ends on its own
 * when its stdin closes: the skimmer gone (the kernel closes the pipe) or
 * re-executed (the pipe is close-on-exec), or the server freed. */
static void child_setup_kept(gpointer unused) {
  (void)unused;
  if (nice(10) == -1) { /* as it is */ }
}

static void kill_helper(GCancellable *c, gpointer p) {
  (void)c;
  g_subprocess_force_exit(p);
}

/* ---- a helper run to its end: clone(CLONE_VM | CLONE_VFORK), never fork ----- */

/* GSubprocess forks (GLib 2.84 too, with or without a child setup): the
 * kernel copies the whole process's page tables under its mm lock and every
 * page goes copy-on-write until the exec — 40–55 ms a fork of a 2.6 GB
 * IonoSpotter, during which no thread of it can allocate or fault. FT8,
 * FT4 and JS8 start a helper a dial a cycle: 121 forks in 31 s, seven in a
 * row at :00 and :30, and the SKRS receive worker stood 1.5 s, its ring
 * (4096 datagrams) ran over — the "IQ lost on the wire" that the wire never
 * lost (hra3, 2026-12-04, Dan: tcpdump 75 s without a gap, the worker's
 * ring drops = the streams' losses). clone(CLONE_VM | CLONE_VFORK) — as
 * glibc's posix_spawn — shares the memory until the exec: no page tables
 * copied, only the calling thread waits; the child runs on a stack of its
 * own (a plain vfork's child runs on the caller's frame, whose slots the
 * compiler may share with the parent's). The child does what posix_spawn's
 * does (signals blocked over the clone, caught ones back to the default
 * before they are unblocked) plus what posix_spawn
 * cannot: nice 10 and PR_SET_PDEATHSIG. Only system calls between the
 * vfork and the exec; an error comes back through the shared memory. */

typedef struct {
  const char *const *argv;
  const char *cwd;
  int         nul, out, err;
  sigset_t    mask;                              /* the parent's, before all were blocked */
  volatile int error;                            /* errno of a start that failed */
} Child;

/* the child, on its own stack in the parent's memory until the exec: system
 * calls only */
static int child_main(void *arg) {
  Child *c = arg;
  for (int sig = 1; sig < NSIG; sig++) {         /* no handler of ours in the child */
    struct sigaction sa;
    if (sigaction(sig, NULL, &sa) == 0 && sa.sa_handler != SIG_IGN && sa.sa_handler != SIG_DFL) {
      sa.sa_handler = SIG_DFL;
      sa.sa_flags = 0;
      sigaction(sig, &sa, NULL);
    }
  }
  if ((c->nul >= 0 && dup2(c->nul, 0) < 0) || dup2(c->out, 1) < 0 || dup2(c->err, 2) < 0 ||  /* dup2 drops O_CLOEXEC */
      (c->cwd && chdir(c->cwd) != 0)) {
    c->error = errno;
    _exit(127);
  }
  if (nice(10) == -1) { /* as it is */ }
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  pthread_sigmask(SIG_SETMASK, &c->mask, NULL);
  execvp(c->argv[0], (char *const *)c->argv);
  c->error = errno ? errno : ENOEXEC;
  _exit(127);
}

static void kill_pid(GCancellable *c, gpointer p) {
  (void)c;
  kill((pid_t)GPOINTER_TO_INT(p), SIGKILL);
}

gboolean skim_hd_helper_run(const char *const *argv, const char *cwd, const char *name,
                            GCancellable *cancel, char **out, GError **error) {
  *out = NULL;
  if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) { return FALSE; }
  int po[2] = { -1, -1 }, pe[2] = { -1, -1 }, nul = -1;
  /* pipe2, not g_unix_open_pipe: GLib 2.74 takes FD_CLOEXEC only and fails
   * O_CLOEXEC without an error set (debian 12's build, 2026-12-04) */
  if (pipe2(po, O_CLOEXEC) != 0 || pipe2(pe, O_CLOEXEC) != 0) {
    const int e = errno;
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(e), "%s: pipe: %s", name, g_strerror(e));
    for (int k = 0; k < 2; k++) {
      if (po[k] >= 0) { close(po[k]); }
      if (pe[k] >= 0) { close(pe[k]); }
    }
    return FALSE;
  }
  nul = open("/dev/null", O_RDONLY | O_CLOEXEC);
  sigset_t all;
  sigfillset(&all);
  Child ch = { .argv = argv, .cwd = cwd, .nul = nul, .out = po[1], .err = pe[1], .error = 0 };
  pthread_sigmask(SIG_SETMASK, &all, &ch.mask);
  /* the child's own stack, not this frame (see above) */
  const size_t ssz = 256 * 1024;
  void *stk = mmap(NULL, ssz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
  pid_t pid = -1;
  int rc = 0;
  if (stk == MAP_FAILED) {
    rc = errno;
  } else {
    pid = clone(child_main, (char *)stk + ssz, CLONE_VM | CLONE_VFORK | SIGCHLD, &ch);
    rc = pid < 0 ? errno : ch.error;              /* CLONE_VFORK: the child has exec'd or died */
    munmap(stk, ssz);
  }
  pthread_sigmask(SIG_SETMASK, &ch.mask, NULL);
  close(po[1]);
  close(pe[1]);
  if (nul >= 0) { close(nul); }
  if (rc != 0) {
    if (pid > 0) { while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) { } }
    close(po[0]);
    close(pe[0]);
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(rc), "%s: cannot start %s: %s", name,
                argv[0], g_strerror(rc));
    return FALSE;
  }
  /* already cancelled: the handler runs at once */
  const gulong hid = cancel ? g_cancellable_connect(cancel, G_CALLBACK(kill_pid),
                                                    GINT_TO_POINTER(pid), NULL) : 0;
  GString *o = g_string_new(NULL), *e = g_string_new(NULL);
  struct pollfd pf[2] = { { po[0], POLLIN, 0 }, { pe[0], POLLIN, 0 } };
  char buf[4096];
  while (pf[0].fd >= 0 || pf[1].fd >= 0) {        /* both, or a full pipe stalls it */
    if (poll(pf, 2, -1) < 0) {
      if (errno == EINTR) { continue; }
      break;
    }
    for (int k = 0; k < 2; k++) {
      if (pf[k].fd < 0 || !pf[k].revents) { continue; }
      const ssize_t r = read(pf[k].fd, buf, sizeof(buf));
      if (r > 0) {
        g_string_append_len(k ? e : o, buf, r);
      } else if (r == 0 || errno != EINTR) {
        close(pf[k].fd);
        pf[k].fd = -1;                             /* poll skips a negative fd */
      }
    }
  }
  for (int k = 0; k < 2; k++) {
    if (pf[k].fd >= 0) { close(pf[k].fd); }
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
  if (hid) { g_cancellable_disconnect(cancel, hid); }
  gboolean ok = TRUE;
  if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) {
    ok = FALSE;
  } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s failed%s%s", name,
                e->len ? ": " : "", e->len ? g_strstrip(e->str) : "");
    ok = FALSE;
  }
  if (ok) { *out = g_string_free(o, FALSE); } else { g_string_free(o, TRUE); }
  g_string_free(e, TRUE);
  return ok;
}

/* ---- a helper kept running ------------------------------------------------ */

struct _SkimHdHelperServer {
  char        **argv;
  char         *cwd, *name;
  GCancellable *cancel;
  GSubprocess  *p;
  GOutputStream *in;
  GDataInputStream *out;
  gulong        hid;
  volatile gint pid;                             /* the running one, 0 = none */
};

static void server_stop(SkimHdHelperServer *s) {
  if (!s->p) { return; }
  if (s->hid) { g_cancellable_disconnect(s->cancel, s->hid); s->hid = 0; }
  g_atomic_int_set(&s->pid, 0);
  g_subprocess_force_exit(s->p);
  g_clear_object(&s->out);
  s->in = NULL;                                  /* owned by the subprocess */
  g_clear_object(&s->p);
}

SkimHdHelperServer *skim_hd_helper_server_new(const char *const *argv, const char *cwd,
                                              const char *name, GCancellable *cancel) {
  SkimHdHelperServer *s = g_new0(SkimHdHelperServer, 1);
  s->argv = g_strdupv((char **)argv);
  s->cwd = g_strdup(cwd);
  s->name = g_strdup(name);
  s->cancel = cancel ? g_object_ref(cancel) : NULL;
  return s;
}

static gboolean server_start(SkimHdHelperServer *s, GError **error) {
  /* a helper that died while we write to it must not take us along */
  signal(SIGPIPE, SIG_IGN);
  GSubprocessLauncher *l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                                     G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                     G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  g_subprocess_launcher_set_cwd(l, s->cwd);
  g_subprocess_launcher_set_child_setup(l, child_setup_kept, NULL, NULL);
  s->p = g_subprocess_launcher_spawnv(l, (const char *const *)s->argv, error);
  g_object_unref(l);
  if (!s->p) { return FALSE; }
  const char *id = g_subprocess_get_identifier(s->p);
  g_atomic_int_set(&s->pid, id ? atoi(id) : 0);
  s->in = g_subprocess_get_stdin_pipe(s->p);
  s->out = g_data_input_stream_new(g_subprocess_get_stdout_pipe(s->p));
  g_data_input_stream_set_newline_type(s->out, G_DATA_STREAM_NEWLINE_TYPE_LF);
  if (s->cancel) { s->hid = g_cancellable_connect(s->cancel, G_CALLBACK(kill_helper), s->p, NULL); }
  return TRUE;
}

gboolean skim_hd_helper_server_ask(SkimHdHelperServer *s, const char *line, const char *end,
                                   char **out, GError **error) {
  *out = NULL;
  if (s->cancel && g_cancellable_set_error_if_cancelled(s->cancel, error)) { return FALSE; }
  if (!s->p && !server_start(s, error)) { return FALSE; }
  char *req = g_strconcat(line, "\n", NULL);
  const gboolean wrote = g_output_stream_write_all(s->in, req, strlen(req), NULL, NULL, error) &&
                         g_output_stream_flush(s->in, NULL, error);
  g_free(req);
  GString *got = g_string_new(NULL);
  gboolean ok = wrote;
  while (ok) {
    gsize n = 0;
    GError *e = NULL;
    char *ln = g_data_input_stream_read_line_utf8(s->out, &n, NULL, &e);
    if (!ln) {
      if (e) {
        g_propagate_error(error, e);
      } else {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s ended", s->name);
      }
      ok = FALSE;
      break;
    }
    const gboolean done = strcmp(ln, end) == 0;
    if (!done) { g_string_append(got, ln); g_string_append_c(got, '\n'); }
    g_free(ln);
    if (done) { break; }
  }
  if (!ok) {
    server_stop(s);                               /* the next ask starts it again */
    if (s->cancel && g_cancellable_is_cancelled(s->cancel)) {
      g_clear_error(error);
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_CANCELLED, "cancelled");
    }
    g_string_free(got, TRUE);
    return FALSE;
  }
  *out = g_string_free(got, FALSE);
  return TRUE;
}

guint64 skim_hd_helper_server_ticks(SkimHdHelperServer *s) {
  const gint pid = s ? g_atomic_int_get(&s->pid) : 0;
  if (pid <= 0) { return 0; }
  char path[32], buf[1024];
  g_snprintf(path, sizeof path, "/proc/%d/stat", pid);
  FILE *f = fopen(path, "r");
  if (!f) { return 0; }
  const size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = 0;
  const char *p = strrchr(buf, ')');
  unsigned long ut = 0, st = 0;
  if (!p || sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st) != 2) {
    return 0;
  }
  return (guint64)ut + st;
}

void skim_hd_helper_server_free(SkimHdHelperServer *s) {
  if (!s) { return; }
  server_stop(s);
  g_strfreev(s->argv);
  g_free(s->cwd);
  g_free(s->name);
  g_clear_object(&s->cancel);
  g_free(s);
}
