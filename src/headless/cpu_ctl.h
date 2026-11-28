/* cpu_ctl.h — the CPU's turbo and top frequency, set by the skimmer
 * ([cpu] turbo, max_mhz; Settings → System → CPU — Dan, 2026-11-28: a hot
 * PC decodes as well a little slower, and pauses no band for it).
 *
 * The switches are the kernel's: intel_pstate's no_turbo (else cpufreq's
 * boost, acpi-cpufreq and amd-pstate), and each cpufreq policy's
 * scaling_max_freq. They belong to root: once, as root, a systemd-tmpfiles
 * rule (skim_hd_cpu_grant_command) gives this user's group write access at
 * every boot; then the skimmer sets them at its start. Nothing is put back
 * when it stops — they are the machine's settings.
 *
 * SKIM_CPU_SYSFS (the gate's stand-in) replaces /sys/devices/system/cpu.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
  char     driver[32];        /* the first policy's scaling_driver; "" = no cpufreq */
  int      turbo;             /* 1 on, 0 off, -1 no switch                          */
  guint    max_khz;           /* the first policy's scaling_max_freq (0 = unknown)  */
  guint    hw_min_khz, hw_max_khz;   /* its cpuinfo_min/max_freq (with turbo as now) */
  guint    policies;
  gboolean writable;          /* this process may write every switch there is       */
} SkimHdCpu;

void skim_hd_cpu_read(SkimHdCpu *c);

/* Set them: turbo -1 leave, 0 off, 1 on; max_mhz -1 leave, 0 the CPU's own
 * top, else MHz (clamped to what the CPU can, after the turbo). FALSE + the
 * first error (the rest is still tried); a switch the machine lacks is no
 * error. */
gboolean skim_hd_cpu_apply(int turbo, int max_mhz, GError **error);

/* The one-time root command that lets this user's group write the switches
 * at every boot; NULL: the machine has none. */
char *skim_hd_cpu_grant_command(void);

/* {"driver":…,"turbo":true|false|null,"max_mhz":…,"hw_min_mhz":…,"hw_max_mhz":…,
 *  "policies":…,"writable":…,"grant":"…"|null} */
char *skim_hd_cpu_json(void);

G_END_DECLS
