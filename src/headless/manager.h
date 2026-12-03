/* manager.h — the manager's password for the web page.
 *
 * Settings, the log and every POST that changes the skimmer need a manager:
 * a client whose address may manage (web.c: [web] settings_from, no proxy,
 * Host this machine) AND that signed in with the manager's password (Dan,
 * 2026-12-03 — an address alone made the whole internet a manager through
 * a TCP tunnel such as ssh -R, frp or ngrok).
 *
 * The password is kept as scrypt (OpenSSL's libcrypto, N=2^15 r=8 p=1) in
 * <state>/manager.pw (0600). Until one is set there is a setup code — random,
 * in the log and in <state>/manager-setup.code (0600) — that the first
 * password must come with: whoever can read the machine's log or its state
 * directory may set it, a stranger who reached the page first may not.
 * `ionospotter --set-password` sets it from the console, no code needed.
 *
 * A signed-in manager holds a cookie skm=ISSUED.NONCE.HMAC (HMAC-SHA256 with
 * <state>/manager.key); a new password makes a new key, so every session
 * ends. Wrong passwords are counted a minute: 5 from one address, 30 in all.
 *
 * Part of IonoSpotter. GPL-3.0-or-later. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define SKIM_MGR_COOKIE      "skm"
#define SKIM_MGR_MAX_AGE_S   (14 * 86400)
#define SKIM_MGR_PW_MIN      8
#define SKIM_MGR_PW_MAX      256
#define SKIM_MGR_TRIES_ADDR  5          /* wrong passwords a minute, one address */
#define SKIM_MGR_TRIES_ALL   30         /* … and from all                        */

typedef struct _SkimHdManager SkimHdManager;

/* dir: the state directory (created 0700). NULL with error when the key or
 * the files cannot be read or written. */
SkimHdManager *skim_hd_manager_new(const char *dir, GError **error);
void           skim_hd_manager_free(SkimHdManager *m);

/* Reads the files again when they changed on disk (--set-password while
 * the skimmer runs): a stat of two files, for every manager's request. */
void        skim_hd_manager_refresh(SkimHdManager *m);

gboolean    skim_hd_manager_has_password(SkimHdManager *m);
/* The setup code while no password is set (made at new()), else NULL. */
const char *skim_hd_manager_setup_code(SkimHdManager *m);
/* Its file, for the messages. */
const char *skim_hd_manager_setup_path(SkimHdManager *m);

/* May addr try a password now? Counts the try against both limits only
 * when it then fails: call skim_hd_manager_failed() after a wrong one. */
gboolean skim_hd_manager_may_try(SkimHdManager *m, const char *addr, gint64 now);
void     skim_hd_manager_failed(SkimHdManager *m, const char *addr, gint64 now);

gboolean skim_hd_manager_check_password(SkimHdManager *m, const char *pw);
/* Sets (or changes) the password: SKIM_MGR_PW_MIN..MAX bytes, a new session
 * key (every session ends), the setup code gone. */
gboolean skim_hd_manager_set_password(SkimHdManager *m, const char *pw, GError **error);
/* The setup code typed matches (case and dashes ignored), constant time. */
gboolean skim_hd_manager_setup_ok(SkimHdManager *m, const char *typed);

char    *skim_hd_manager_session_new(SkimHdManager *m, gint64 now);
gboolean skim_hd_manager_session_ok(SkimHdManager *m, const char *token, gint64 now);

/* The state directory's password set from a console (--set-password): the
 * password from stdin — asked twice without echo on a terminal, else its
 * first line. 0 on success, 2 on an error (printed). */
int skim_hd_manager_set_password_cli(const char *dir);

G_END_DECLS
