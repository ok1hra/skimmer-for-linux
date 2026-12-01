/* service.h — skimmer-headless as a systemd user service.
 *
 *   --install-service    writes ~/.config/systemd/user/skimmer-headless.service
 *                        (ExecStart = this AppImage, or this binary) and an
 *                        empty ~/.config/skimmer-for-linux/headless.env, then
 *                        `systemctl --user daemon-reload`; it starts nothing
 *   --uninstall-service  `systemctl --user disable --now`, removes the unit,
 *                        daemon-reload; headless.env and the config stay
 *
 * The unit's restart policy follows the exit codes (headless_main.c):
 *   0  stopped (SIGTERM)          — stays stopped
 *   2  the config is wrong        — stays stopped (RestartPreventExitStatus)
 *   3  no radio ever (no source gives up now: a busy or silent radio is
 *      retried in the process, its page up) — again after 60 s
 *   75 a supervisor restart        — again (RestartForceExitStatus); only
 *                                    with SKIM_SUPERVISED=1, which the unit
 *                                    does NOT set: a restart from the web page
 *                                    re-executes in place, at once, instead
 *                                    of waiting out RestartSec
 * A crash restarts after 60 s too. Lingering (running while logged out) is
 * the user's call: the install prints the command, it never runs it. The
 * UDP receive buffer (skim_hd_rmem_max) is said too and, on a terminal,
 * offered with sudo — a yes runs it, nothing else does.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define SKIM_HD_SERVICE "skimmer-headless"

/* The unit text for exe (absolute) with config (NULL = the default). */
char *skim_hd_service_unit(const char *exe, const char *config);

/* The program to put in ExecStart: $APPIMAGE when running from one, else
 * this binary. Caller frees. */
char *skim_hd_service_exe(void);

/* Print what was done and what to run next on stdout; FALSE + error when
 * a file could not be written / removed. A missing or failing systemctl
 * is reported, not an error. */
gboolean skim_hd_service_install(const char *exe, const char *config, GError **error);
gboolean skim_hd_service_uninstall(GError **error);

/* The kernel's cap on a socket's receive buffer (net.core.rmem_max, bytes;
 * -1: unknown). The Red Pitaya's streams want SKIM_HD_RMEM_WANT: Debian's
 * 208 kB hold ≈ 30 ms of 13 SKRS streams, and a scheduling hiccup longer
 * than that loses datagrams (2026-11-27, hra2: 0.1–0.3 %). Under
 * SKIM_HD_RMEM_MIN the skimmer warns (log, the web page to local users) and
 * --install-service offers to set it. */
#define SKIM_HD_RMEM_WANT (16 * 1024 * 1024)
#define SKIM_HD_RMEM_MIN  (8 * 1024 * 1024)
#define SKIM_HD_SYSCTL_FILE "/etc/sysctl.d/90-skimmer-for-linux.conf"
glong       skim_hd_rmem_max(void);
/* The command that sets it, now and at every boot (root: sudo). */
const char *skim_hd_rmem_command(void);

/* Running as a systemd service (INVOCATION_ID set by systemd). */
gboolean skim_hd_service_under_systemd(void);

/* The unit --install-service wrote is older than KillMode=process: every
 * stop of an AppImage ends in SIGBUS (status=7/BUS) until it is written
 * again. */
gboolean skim_hd_service_unit_stale(void);

G_END_DECLS
