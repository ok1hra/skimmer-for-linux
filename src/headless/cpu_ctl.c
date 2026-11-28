/* cpu_ctl.c — see cpu_ctl.h. Part of skimmer-for-linux. GPL-3.0-or-later. */
#include "cpu_ctl.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <grp.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ERR g_quark_from_static_string("skim-cpu")
#define TMPFILES "/etc/tmpfiles.d/skimmer-cpu.conf"

static const char *root(void) {
  const char *r = g_getenv("SKIM_CPU_SYSFS");
  return r && *r ? r : "/sys/devices/system/cpu";
}

static char *path(const char *rel) { return g_build_filename(root(), rel, NULL); }

static gboolean read_uint(const char *p, guint *out) {
  char *t = NULL;
  if (!g_file_get_contents(p, &t, NULL, NULL)) { return FALSE; }
  char *end = NULL;
  const guint64 v = g_ascii_strtoull(g_strstrip(t), &end, 10);
  const gboolean ok = end && end != t && v <= G_MAXUINT;
  if (ok) { *out = (guint)v; }
  g_free(t);
  return ok;
}

static gboolean write_uint(const char *p, guint v, GError **error) {
  char s[24];
  g_snprintf(s, sizeof s, "%u\n", v);
  FILE *f = fopen(p, "w");                      /* sysfs: one write, no temp file */
  if (!f) {
    g_set_error(error, ERR, errno, "%s: %s", p, g_strerror(errno));
    return FALSE;
  }
  const gboolean ok = fputs(s, f) >= 0;
  const int e = errno;
  if (fclose(f) != 0 || !ok) {
    g_set_error(error, ERR, e ? e : EIO, "%s: %s", p, g_strerror(e ? e : EIO));
    return FALSE;
  }
  return TRUE;
}

/* The turbo switch: intel_pstate's no_turbo (1 = turbo off), else cpufreq's
 * boost (1 = on); NULL: none. *inverted: no_turbo. */
static char *turbo_path(gboolean *inverted) {
  char *p = path("intel_pstate/no_turbo");
  if (g_file_test(p, G_FILE_TEST_EXISTS)) { *inverted = TRUE; return p; }
  g_free(p);
  p = path("cpufreq/boost");
  if (g_file_test(p, G_FILE_TEST_EXISTS)) { *inverted = FALSE; return p; }
  g_free(p);
  return NULL;
}

/* The cpufreq policies (cpufreq/policyN), in order. */
static GPtrArray *policies(void) {
  GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
  char *dir = path("cpufreq");
  GDir *d = g_dir_open(dir, 0, NULL);
  for (const char *n; d && (n = g_dir_read_name(d));) {
    if (g_str_has_prefix(n, "policy")) { g_ptr_array_add(a, g_build_filename(dir, n, NULL)); }
  }
  if (d) { g_dir_close(d); }
  g_free(dir);
  g_ptr_array_sort(a, (GCompareFunc)g_strcmp0);  /* policy0, policy1, … (by name) */
  return a;
}

void skim_hd_cpu_read(SkimHdCpu *c) {
  memset(c, 0, sizeof *c);
  c->turbo = -1;
  gboolean inv = FALSE, w = TRUE;
  char *tp = turbo_path(&inv);
  guint v;
  if (tp && read_uint(tp, &v)) { c->turbo = inv ? v == 0 : v != 0; }
  if (tp) { w &= g_access(tp, W_OK) == 0; }
  GPtrArray *pol = policies();
  c->policies = pol->len;
  for (guint i = 0; i < pol->len; i++) {
    char *mx = g_build_filename(pol->pdata[i], "scaling_max_freq", NULL);
    w &= g_access(mx, W_OK) == 0;
    if (i == 0) {
      char *dr = g_build_filename(pol->pdata[i], "scaling_driver", NULL), *t = NULL;
      if (g_file_get_contents(dr, &t, NULL, NULL)) { g_strlcpy(c->driver, g_strstrip(t), sizeof c->driver); }
      g_free(t);
      g_free(dr);
      read_uint(mx, &c->max_khz);
      char *lo = g_build_filename(pol->pdata[i], "cpuinfo_min_freq", NULL);
      char *hi = g_build_filename(pol->pdata[i], "cpuinfo_max_freq", NULL);
      read_uint(lo, &c->hw_min_khz);
      read_uint(hi, &c->hw_max_khz);
      g_free(lo);
      g_free(hi);
    }
    g_free(mx);
  }
  c->writable = (tp || pol->len) && w;
  g_ptr_array_unref(pol);
  g_free(tp);
}

gboolean skim_hd_cpu_apply(int turbo, int max_mhz, GError **error) {
  gboolean ok = TRUE;
  if (turbo >= 0) {
    gboolean inv = FALSE;
    char *tp = turbo_path(&inv);
    if (tp) {
      ok &= write_uint(tp, inv ? (turbo ? 0u : 1u) : (turbo ? 1u : 0u), ok ? error : NULL);
    }
    g_free(tp);
  }
  if (max_mhz >= 0) {
    GPtrArray *pol = policies();
    for (guint i = 0; i < pol->len; i++) {
      guint lo = 0, hi = 0;                    /* the top after the turbo */
      char *lp = g_build_filename(pol->pdata[i], "cpuinfo_min_freq", NULL);
      char *hp = g_build_filename(pol->pdata[i], "cpuinfo_max_freq", NULL);
      char *mx = g_build_filename(pol->pdata[i], "scaling_max_freq", NULL);
      read_uint(lp, &lo);
      read_uint(hp, &hi);
      guint want = max_mhz ? (guint)max_mhz * 1000u : hi;
      if (hi && want > hi) { want = hi; }
      if (want < lo) { want = lo; }
      if (want) { ok &= write_uint(mx, want, ok ? error : NULL); }
      g_free(lp);
      g_free(hp);
      g_free(mx);
    }
    g_ptr_array_unref(pol);
  }
  return ok;
}

char *skim_hd_cpu_grant_command(void) {
  gboolean inv = FALSE;
  char *tp = turbo_path(&inv);
  GPtrArray *pol = policies();
  const gboolean any = tp || pol->len;
  g_ptr_array_unref(pol);
  if (!any) { g_free(tp); return NULL; }
  const struct group *g = getgrgid(getegid());
  char *grp = g_strdup(g && g->gr_name ? g->gr_name : g_get_user_name());
  GString *s = g_string_new("printf '%s\\n'");
  if (tp) { g_string_append_printf(s, " 'z %s 0664 root %s -'", tp, grp); }
  char *glob = g_build_filename(root(), "cpufreq", "policy*", "scaling_max_freq", NULL);
  g_string_append_printf(s, " 'z %s 0664 root %s -'", glob, grp);
  g_string_append(s, " | sudo tee " TMPFILES " >/dev/null && sudo systemd-tmpfiles --create " TMPFILES);
  g_free(glob);
  g_free(grp);
  g_free(tp);
  return g_string_free(s, FALSE);
}

static void jstr(GString *s, const char *v) {
  g_string_append_c(s, '"');
  for (const char *p = v; *p; p++) {
    if (*p == '"' || *p == '\\') { g_string_append_c(s, '\\'); }
    if ((guchar)*p < 0x20) { g_string_append_printf(s, "\\u%04x", *p); continue; }
    g_string_append_c(s, *p);
  }
  g_string_append_c(s, '"');
}

char *skim_hd_cpu_json(void) {
  SkimHdCpu c;
  skim_hd_cpu_read(&c);
  GString *s = g_string_new("{\"driver\":");
  jstr(s, c.driver);
  g_string_append_printf(s, ",\"turbo\":%s,\"max_mhz\":%u,\"hw_min_mhz\":%u,\"hw_max_mhz\":%u,"
                         "\"policies\":%u,\"writable\":%s,\"grant\":",
                         c.turbo < 0 ? "null" : c.turbo ? "true" : "false", c.max_khz / 1000,
                         c.hw_min_khz / 1000, c.hw_max_khz / 1000, c.policies,
                         c.writable ? "true" : "false");
  char *g = c.writable ? NULL : skim_hd_cpu_grant_command();
  if (g) { jstr(s, g); } else { g_string_append(s, "null"); }
  g_free(g);
  g_string_append_c(s, '}');
  return g_string_free(s, FALSE);
}
