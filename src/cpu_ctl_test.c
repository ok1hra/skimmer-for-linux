/* cpu_ctl_test.c — gate `cpu-ctl`: the CPU's turbo and top frequency on a
 * stand-in sysfs (SKIM_CPU_SYSFS): read, set, clamped, refused without the
 * right to write, and the one-time root command. */
#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "headless/cpu_ctl.h"

static int fails;
static void check(const char *what, gboolean ok) {
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) { fails++; }
}

static void put(const char *dir, const char *rel, const char *v) {
  char *p = g_build_filename(dir, rel, NULL), *d = g_path_get_dirname(p);
  g_mkdir_with_parents(d, 0755);
  g_file_set_contents(p, v, -1, NULL);
  g_free(d);
  g_free(p);
}

static char *get(const char *dir, const char *rel) {
  char *p = g_build_filename(dir, rel, NULL), *t = NULL;
  g_file_get_contents(p, &t, NULL, NULL);
  g_free(p);
  return t ? g_strstrip(t) : g_strdup("");
}

int main(void) {
  char *dir = g_dir_make_tmp("skim-cpu-XXXXXX", NULL);
  g_setenv("SKIM_CPU_SYSFS", dir, TRUE);

  printf("== no cpufreq at all\n");
  {
    SkimHdCpu c;
    skim_hd_cpu_read(&c);
    check("nothing to read, nothing writable, no command", c.turbo == -1 && !c.policies && !c.writable &&
                                                            !skim_hd_cpu_grant_command());
    check("setting nothing there is no error", skim_hd_cpu_apply(0, 1800, NULL));
  }

  printf("== intel_pstate, two policies, turbo on\n");
  put(dir, "intel_pstate/no_turbo", "0\n");
  for (int i = 0; i < 2; i++) {
    char *b = g_strdup_printf("cpufreq/policy%d/", i);
    char *p;
    p = g_strconcat(b, "scaling_driver", NULL); put(dir, p, "intel_pstate\n"); g_free(p);
    p = g_strconcat(b, "scaling_max_freq", NULL); put(dir, p, "4200000\n"); g_free(p);
    p = g_strconcat(b, "cpuinfo_min_freq", NULL); put(dir, p, "400000\n"); g_free(p);
    p = g_strconcat(b, "cpuinfo_max_freq", NULL); put(dir, p, "4200000\n"); g_free(p);
    g_free(b);
  }
  {
    SkimHdCpu c;
    skim_hd_cpu_read(&c);
    check("read: intel_pstate, turbo on, 4200 MHz of 400–4200, 2 policies, writable",
          strcmp(c.driver, "intel_pstate") == 0 && c.turbo == 1 && c.max_khz == 4200000 &&
              c.hw_min_khz == 400000 && c.hw_max_khz == 4200000 && c.policies == 2 && c.writable);
    check("turbo off, 1800 MHz: no_turbo 1, both policies 1800000",
          skim_hd_cpu_apply(0, 1800, NULL) && strcmp(get(dir, "intel_pstate/no_turbo"), "1") == 0 &&
              strcmp(get(dir, "cpufreq/policy0/scaling_max_freq"), "1800000") == 0 &&
              strcmp(get(dir, "cpufreq/policy1/scaling_max_freq"), "1800000") == 0);
    skim_hd_cpu_read(&c);
    check("… read back: turbo off, 1800 MHz", c.turbo == 0 && c.max_khz == 1800000);
    check("left alone (-1, -1): nothing written",
          skim_hd_cpu_apply(-1, -1, NULL) && strcmp(get(dir, "intel_pstate/no_turbo"), "1") == 0 &&
              strcmp(get(dir, "cpufreq/policy0/scaling_max_freq"), "1800000") == 0);
    check("clamped: 99999 MHz = the top, 100 MHz = the bottom, 0 = the CPU's own top",
          skim_hd_cpu_apply(-1, 99999, NULL) && strcmp(get(dir, "cpufreq/policy1/scaling_max_freq"), "4200000") == 0 &&
              skim_hd_cpu_apply(-1, 100, NULL) && strcmp(get(dir, "cpufreq/policy1/scaling_max_freq"), "400000") == 0 &&
              skim_hd_cpu_apply(1, 0, NULL) && strcmp(get(dir, "intel_pstate/no_turbo"), "0") == 0 &&
              strcmp(get(dir, "cpufreq/policy0/scaling_max_freq"), "4200000") == 0);
    char *j = skim_hd_cpu_json();
    printf("       %s\n", j);
    check("json: driver, turbo, MHz, writable, no command needed",
          strstr(j, "\"driver\":\"intel_pstate\"") && strstr(j, "\"turbo\":true") &&
              strstr(j, "\"hw_max_mhz\":4200") && strstr(j, "\"writable\":true") && strstr(j, "\"grant\":null"));
    g_free(j);
  }

  printf("== not ours to write (root's, as on a fresh machine)\n");
  {
    char *t = g_build_filename(dir, "intel_pstate/no_turbo", NULL);
    g_chmod(t, 0444);
    SkimHdCpu c;
    skim_hd_cpu_read(&c);
    GError *e = NULL;
    const gboolean ok = skim_hd_cpu_apply(0, -1, &e);
    /* root may write anyway: the check means something only for a user */
    if (getuid() != 0) {
      check("not writable; the turbo refused, with the file named", !c.writable && !ok && e &&
                                                                     strstr(e->message, "no_turbo"));
    }
    g_clear_error(&e);
    char *cmd = skim_hd_cpu_grant_command();
    printf("       %s\n", cmd ? cmd : "(none)");
    check("the one-time command: a tmpfiles rule for no_turbo and every policy's top, as root, applied now",
          cmd && strstr(cmd, "intel_pstate/no_turbo 0664 root ") && strstr(cmd, "cpufreq/policy*/scaling_max_freq 0664 root ") &&
              strstr(cmd, "sudo tee /etc/tmpfiles.d/ionospotter-cpu.conf") && strstr(cmd, "systemd-tmpfiles --create"));
    char *j = skim_hd_cpu_json();
    check("json: not writable, the command in it", strstr(j, "\"writable\":false") && strstr(j, "\"grant\":\"printf"));
    g_free(j);
    g_free(cmd);
    g_chmod(t, 0644);
    g_free(t);
  }

  printf("== acpi-cpufreq: cpufreq/boost\n");
  {
    char *t = g_build_filename(dir, "intel_pstate/no_turbo", NULL);
    g_unlink(t);
    g_free(t);
    put(dir, "cpufreq/boost", "1\n");
    SkimHdCpu c;
    skim_hd_cpu_read(&c);
    check("turbo read from boost (1 = on); off writes 0",
          c.turbo == 1 && skim_hd_cpu_apply(0, -1, NULL) && strcmp(get(dir, "cpufreq/boost"), "0") == 0);
  }

  printf("%s\n", fails ? "FAILED" : "all ok");
  return fails ? 1 : 0;
}
