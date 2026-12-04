/* manager.c — see manager.h. Part of IonoSpotter. GPL-3.0-or-later. */
#include "manager.h"

#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define KEY_BYTES  32
#define SALT_BYTES 16
#define HASH_BYTES 32
#define SC_N       32768u
#define SC_R       8u
#define SC_P       1u
#define SC_MAXMEM  (64u << 20)

typedef struct {
  gint64 minute;
  guint  n;
} Tries;

struct _SkimHdManager {
  char       *dir, *pw_path, *key_path, *code_path;
  gboolean    has_pw;
  guint8      salt[SALT_BYTES], hash[HASH_BYTES];
  guint       n, r, p;
  guint8      key[KEY_BYTES];
  char       *code;                  /* the setup code while no password       */
  GHashTable *tries;                 /* address → Tries                        */
  Tries       all;
  gint64      pw_mtime, key_mtime;   /* the files as last read (refresh)       */
};

/* ---- small helpers ----------------------------------------------------------- */

static gboolean rand_bytes(guint8 *b, gsize n) {
  return RAND_bytes(b, (int)n) == 1;
}

static char *hex(const guint8 *b, gsize n) {
  GString *s = g_string_sized_new(2 * n);
  for (gsize i = 0; i < n; i++) { g_string_append_printf(s, "%02x", b[i]); }
  return g_string_free(s, FALSE);
}

static gboolean unhex(const char *s, guint8 *out, gsize n) {
  if (!s || strlen(s) != 2 * n) { return FALSE; }
  for (gsize i = 0; i < n; i++) {
    const int hi = g_ascii_xdigit_value(s[2 * i]), lo = g_ascii_xdigit_value(s[2 * i + 1]);
    if (hi < 0 || lo < 0) { return FALSE; }
    out[i] = (guint8)(hi * 16 + lo);
  }
  return TRUE;
}

/* A file of the state directory written whole, 0600 from the start. */
static gboolean write_private(const char *path, const char *text, GError **error) {
  char *tmp = g_strconcat(path, ".new", NULL);
  const int fd = g_open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  gboolean ok = fd >= 0;
  if (ok) {
    const gsize len = strlen(text);
    ok = write(fd, text, len) == (ssize_t)len;
    ok = (fsync(fd) == 0) && ok;
    ok = (close(fd) == 0) && ok;
  }
  ok = ok && g_rename(tmp, path) == 0;
  if (!ok) {
    g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", path,
                g_strerror(errno));
    g_unlink(tmp);
  }
  g_free(tmp);
  return ok;
}

static gboolean eq_ct(const guint8 *a, const guint8 *b, gsize n) {
  guint d = 0;
  for (gsize i = 0; i < n; i++) { d |= (guint)(a[i] ^ b[i]); }
  return d == 0;
}

static gboolean derive(const char *pw, const guint8 *salt, guint n, guint r, guint p,
                       guint8 out[HASH_BYTES]) {
  return EVP_PBE_scrypt(pw, strlen(pw), salt, SALT_BYTES, n, r, p, SC_MAXMEM, out, HASH_BYTES) == 1;
}

/* ---- the files ----------------------------------------------------------------- */

static gboolean key_new(SkimHdManager *m, GError **error) {
  if (!rand_bytes(m->key, KEY_BYTES)) {
    g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_IO, "no random bytes for the manager's key");
    return FALSE;
  }
  char *h = hex(m->key, KEY_BYTES);
  char *line = g_strconcat(h, "\n", NULL);
  const gboolean ok = write_private(m->key_path, line, error);
  g_free(line);
  g_free(h);
  return ok;
}

static gboolean key_load(SkimHdManager *m, GError **error) {
  char *text = NULL;
  gboolean ok = g_file_get_contents(m->key_path, &text, NULL, NULL) &&
                unhex(g_strstrip(text), m->key, KEY_BYTES);
  g_free(text);
  return ok || key_new(m, error);
}

/* "scrypt N r p SALT HASH" */
static gboolean pw_load(SkimHdManager *m) {
  char *text = NULL;
  m->has_pw = FALSE;
  if (!g_file_get_contents(m->pw_path, &text, NULL, NULL)) { return FALSE; }
  char **f = g_strsplit(g_strstrip(text), " ", -1);
  g_free(text);
  if (g_strv_length(f) == 6 && strcmp(f[0], "scrypt") == 0) {
    m->n = (guint)g_ascii_strtoull(f[1], NULL, 10);
    m->r = (guint)g_ascii_strtoull(f[2], NULL, 10);
    m->p = (guint)g_ascii_strtoull(f[3], NULL, 10);
    m->has_pw = m->n >= 1024 && m->r >= 1 && m->p >= 1 && unhex(f[4], m->salt, SALT_BYTES) &&
                unhex(f[5], m->hash, HASH_BYTES);
  }
  g_strfreev(f);
  if (!m->has_pw) { g_warning("manager: %s is not a password file — ignored", m->pw_path); }
  return m->has_pw;
}

/* The setup code: 10 characters of an alphabet without 0/O, 1/I/L. */
static gboolean code_new(SkimHdManager *m, GError **error) {
  static const char AB[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
  guint8 b[10];
  if (!rand_bytes(b, sizeof(b))) {
    g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_IO, "no random bytes for the setup code");
    return FALSE;
  }
  char c[12];
  for (int i = 0, k = 0; i < 10; i++) {
    if (i == 5) { c[k++] = '-'; }
    c[k++] = AB[b[i] % (sizeof(AB) - 1)];
    c[k] = '\0';
  }
  char *line = g_strconcat(c, "\n", NULL);
  const gboolean ok = write_private(m->code_path, line, error);
  g_free(line);
  if (ok) { m->code = g_strdup(c); }
  return ok;
}

static gint64 mtime_of(const char *path) {
  GStatBuf st;
  return g_stat(path, &st) == 0 ? (gint64)st.st_mtime * 1000000000 + st.st_mtim.tv_nsec : -1;
}

static void stamp(SkimHdManager *m) {
  m->pw_mtime = mtime_of(m->pw_path);
  m->key_mtime = mtime_of(m->key_path);
}

void skim_hd_manager_refresh(SkimHdManager *m) {
  if (mtime_of(m->pw_path) == m->pw_mtime && mtime_of(m->key_path) == m->key_mtime) { return; }
  /* --set-password from a console: its password, its key (every session
   * ends) — and the setup code is no longer needed */
  char *text = NULL;
  if (g_file_get_contents(m->key_path, &text, NULL, NULL)) { unhex(g_strstrip(text), m->key, KEY_BYTES); }
  g_free(text);
  if (pw_load(m)) {
    g_clear_pointer(&m->code, g_free);
    g_message("manager: the password was changed on this machine — every manager signs in again");
  }
  stamp(m);
}

/* ---- the object ------------------------------------------------------------------ */

SkimHdManager *skim_hd_manager_new(const char *dir, GError **error) {
  if (g_mkdir_with_parents(dir, 0700) != 0) {
    g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", dir,
                g_strerror(errno));
    return NULL;
  }
  SkimHdManager *m = g_new0(SkimHdManager, 1);
  m->dir = g_strdup(dir);
  m->pw_path = g_build_filename(dir, "manager.pw", NULL);
  m->key_path = g_build_filename(dir, "manager.key", NULL);
  m->code_path = g_build_filename(dir, "manager-setup.code", NULL);
  m->tries = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  if (!key_load(m, error)) {
    skim_hd_manager_free(m);
    return NULL;
  }
  if (pw_load(m)) {
    g_unlink(m->code_path);
  } else if (!code_new(m, error)) {
    skim_hd_manager_free(m);
    return NULL;
  }
  stamp(m);
  return m;
}

void skim_hd_manager_free(SkimHdManager *m) {
  if (!m) { return; }
  memset(m->key, 0, sizeof(m->key));
  g_free(m->dir);
  g_free(m->pw_path);
  g_free(m->key_path);
  g_free(m->code_path);
  g_free(m->code);
  g_hash_table_unref(m->tries);
  g_free(m);
}

gboolean skim_hd_manager_has_password(SkimHdManager *m) { return m->has_pw; }
const char *skim_hd_manager_setup_code(SkimHdManager *m) { return m->has_pw ? NULL : m->code; }
const char *skim_hd_manager_setup_path(SkimHdManager *m) { return m->code_path; }

/* ---- tries ----------------------------------------------------------------------- */

static guint tries_now(Tries *t, gint64 minute) {
  if (t->minute != minute) { t->minute = minute; t->n = 0; }
  return t->n;
}

gboolean skim_hd_manager_may_try(SkimHdManager *m, const char *addr, gint64 now) {
  const gint64 minute = now / 60;
  if (g_hash_table_size(m->tries) > 4096) { g_hash_table_remove_all(m->tries); }
  Tries *t = g_hash_table_lookup(m->tries, addr ? addr : "?");
  return tries_now(&m->all, minute) < SKIM_MGR_TRIES_ALL &&
         (!t || tries_now(t, minute) < SKIM_MGR_TRIES_ADDR);
}

void skim_hd_manager_failed(SkimHdManager *m, const char *addr, gint64 now) {
  const gint64 minute = now / 60;
  const char *a = addr ? addr : "?";
  Tries *t = g_hash_table_lookup(m->tries, a);
  if (!t) {
    t = g_new0(Tries, 1);
    g_hash_table_insert(m->tries, g_strdup(a), t);
  }
  tries_now(t, minute);
  tries_now(&m->all, minute);
  t->n++;
  m->all.n++;
}

/* ---- the password ---------------------------------------------------------------- */

gboolean skim_hd_manager_check_password(SkimHdManager *m, const char *pw) {
  if (!m->has_pw || !pw || strlen(pw) > SKIM_MGR_PW_MAX) { return FALSE; }
  guint8 h[HASH_BYTES];
  const gboolean ok = derive(pw, m->salt, m->n, m->r, m->p, h) && eq_ct(h, m->hash, HASH_BYTES);
  memset(h, 0, sizeof(h));
  return ok;
}

gboolean skim_hd_manager_set_password(SkimHdManager *m, const char *pw, GError **error) {
  const gsize len = pw ? strlen(pw) : 0;
  if (len < SKIM_MGR_PW_MIN || len > SKIM_MGR_PW_MAX) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                "the password has %d to %d characters", SKIM_MGR_PW_MIN, SKIM_MGR_PW_MAX);
    return FALSE;
  }
  guint8 salt[SALT_BYTES], h[HASH_BYTES];
  if (!rand_bytes(salt, SALT_BYTES) || !derive(pw, salt, SC_N, SC_R, SC_P, h)) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "the password could not be hashed");
    return FALSE;
  }
  char *sh = hex(salt, SALT_BYTES), *hh = hex(h, HASH_BYTES);
  char *line = g_strdup_printf("scrypt %u %u %u %s %s\n", SC_N, SC_R, SC_P, sh, hh);
  gboolean ok = write_private(m->pw_path, line, error);
  g_free(line);
  g_free(sh);
  g_free(hh);
  if (ok) {
    memcpy(m->salt, salt, SALT_BYTES);
    memcpy(m->hash, h, HASH_BYTES);
    m->n = SC_N; m->r = SC_R; m->p = SC_P;
    m->has_pw = TRUE;
    ok = key_new(m, error);                       /* every session ends      */
    g_unlink(m->code_path);
    g_clear_pointer(&m->code, g_free);
    stamp(m);
  }
  memset(h, 0, sizeof(h));
  return ok;
}

static char *code_norm(const char *s) {
  GString *o = g_string_new(NULL);
  for (const char *p = s ? s : ""; *p; p++) {
    if (g_ascii_isalnum(*p)) { g_string_append_c(o, g_ascii_toupper(*p)); }
  }
  return g_string_free(o, FALSE);
}

gboolean skim_hd_manager_setup_ok(SkimHdManager *m, const char *typed) {
  if (m->has_pw || !m->code || !typed) { return FALSE; }
  char *a = code_norm(m->code), *b = code_norm(typed);
  const gboolean ok = strlen(a) == strlen(b) && strlen(a) > 0 &&
                      eq_ct((const guint8 *)a, (const guint8 *)b, strlen(a));
  g_free(a);
  g_free(b);
  return ok;
}

/* ---- sessions -------------------------------------------------------------------- */

static char *mac(SkimHdManager *m, const char *msg) {
  return g_compute_hmac_for_string(G_CHECKSUM_SHA256, m->key, KEY_BYTES, msg, -1);
}

char *skim_hd_manager_session_new(SkimHdManager *m, gint64 now) {
  guint8 nonce[12];
  if (!rand_bytes(nonce, sizeof(nonce))) { return NULL; }
  char *nh = hex(nonce, sizeof(nonce));
  char *msg = g_strdup_printf("%" G_GINT64_FORMAT ".%s", now, nh);
  char *s = mac(m, msg);
  char *t = g_strdup_printf("%s.%s", msg, s);
  g_free(s);
  g_free(msg);
  g_free(nh);
  return t;
}

gboolean skim_hd_manager_session_ok(SkimHdManager *m, const char *token, gint64 now) {
  if (!m->has_pw || !token || strlen(token) > 160) { return FALSE; }
  const char *d2 = strrchr(token, '.');
  if (!d2 || d2 == token) { return FALSE; }
  char *msg = g_strndup(token, (gsize)(d2 - token));
  char *want = mac(m, msg);
  gboolean ok = strlen(want) == strlen(d2 + 1) &&
                eq_ct((const guint8 *)want, (const guint8 *)d2 + 1, strlen(want));
  if (ok) {
    char *end = NULL;
    const gint64 at = g_ascii_strtoll(msg, &end, 10);
    ok = end && *end == '.' && now - at < SKIM_MGR_MAX_AGE_S && at - now < 300;
  }
  g_free(want);
  g_free(msg);
  return ok;
}

/* ---- the console ----------------------------------------------------------------- */

static char *read_line(const char *prompt, gboolean tty) {
  struct termios old, quiet;
  if (tty) {
    fputs(prompt, stderr);
    fflush(stderr);
    tcgetattr(STDIN_FILENO, &old);
    quiet = old;
    quiet.c_lflag &= ~(tcflag_t)ECHO;
    tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
  }
  char buf[SKIM_MGR_PW_MAX + 2];
  char *got = fgets(buf, sizeof(buf), stdin);
  if (tty) {
    tcsetattr(STDIN_FILENO, TCSANOW, &old);
    fputc('\n', stderr);
  }
  if (!got) { return NULL; }
  buf[strcspn(buf, "\r\n")] = '\0';
  char *r = g_strdup(buf);
  memset(buf, 0, sizeof(buf));
  return r;
}

int skim_hd_manager_set_password_cli(const char *dir) {
  GError *err = NULL;
  SkimHdManager *m = skim_hd_manager_new(dir, &err);
  if (!m) {
    fprintf(stderr, "ionospotter: %s\n", err->message);
    g_error_free(err);
    return 2;
  }
  const gboolean tty = isatty(STDIN_FILENO);
  char *a = read_line("The manager's new password: ", tty);
  char *b = tty && a ? read_line("Once more: ", tty) : g_strdup(a);
  int rc = 0;
  if (!a || !b || strcmp(a, b) != 0) {
    fprintf(stderr, "ionospotter: %s\n", !a ? "no password given" : "the two do not match");
    rc = 2;
  } else if (!skim_hd_manager_set_password(m, a, &err)) {
    fprintf(stderr, "ionospotter: %s\n", err->message);
    g_clear_error(&err);
    rc = 2;
  } else {
    fprintf(stderr, "ionospotter: the manager's password is set (%s); a running IonoSpotter "
                    "takes it at once, every manager signs in again\n", m->pw_path);
  }
  if (a) { memset(a, 0, strlen(a)); }
  if (b) { memset(b, 0, strlen(b)); }
  g_free(a);
  g_free(b);
  skim_hd_manager_free(m);
  return rc;
}
