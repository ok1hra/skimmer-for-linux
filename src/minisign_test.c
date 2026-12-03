/* ionospotter-minisign-test — a release's signature (src/headless/minisign.h):
 * minisign's prehashed and legacy signatures accepted with the right key;
 * another key, a changed file, an altered trusted comment, a broken or empty
 * signature and an empty key list refused. Part of IonoSpotter.
 * GPL-3.0-or-later. */
#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

#include "headless/minisign.h"
#include "minisign_testkit.h"

static int fails;
static void check(const char *what, gboolean ok) {
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) { fails++; }
}

static gboolean ok_with(const char *path, const char *sig, const char *const *keys, char **comment) {
  GError *e = NULL;
  const gboolean ok = skim_minisign_verify_file(path, sig, keys, comment, &e);
  if (!ok && g_getenv("V")) { printf("    (%s)\n", e->message); }
  g_clear_error(&e);
  return ok;
}

int main(void) {
  char *dir = g_dir_make_tmp("skim-ms-XXXXXX", NULL);
  char *f = g_build_filename(dir, "ionospotter-9.9.9-x86_64.AppImage", NULL);
  g_file_set_contents(f, "#!/bin/sh\necho fake\n", -1, NULL);
  SkimMsKey *k = skim_ms_key_new(), *other = skim_ms_key_new();
  const char *keys[] = { skim_ms_key_pub(other), skim_ms_key_pub(k), NULL };
  const char *only_other[] = { skim_ms_key_pub(other), NULL };
  const char *none[] = { NULL };
  const char *tc = "timestamp:1700000000\tfile:ionospotter-9.9.9-x86_64.AppImage\thashed";

  char *sig = skim_ms_sign(k, f, tc, TRUE), *comment = NULL;
  check("a prehashed (ED) signature with one of the keys", ok_with(f, sig, keys, &comment));
  check("… its trusted comment handed back", comment && strcmp(comment, tc) == 0);
  g_free(comment);
  char **lines = g_strsplit(sig, "\n", -1);
  char *dos = g_strjoinv("\r\n", lines);
  check("… with CRLF line ends too", ok_with(f, dos, keys, NULL));
  g_free(dos);
  g_strfreev(lines);
  char *legacy = skim_ms_sign(k, f, tc, FALSE);
  check("a legacy (Ed) signature", ok_with(f, legacy, keys, NULL));
  check("another key: refused", !ok_with(f, sig, only_other, NULL));
  check("no key built in: refused", !ok_with(f, sig, none, NULL));
  /* the trusted comment altered */
  char *alt = g_strdup(sig);
  char *p = strstr(alt, "9.9.9");
  if (p) { p[0] = '8'; }
  check("an altered trusted comment: refused", !ok_with(f, alt, keys, NULL));
  g_free(alt);
  /* the file changed after signing */
  g_file_set_contents(f, "#!/bin/sh\necho evil\n", -1, NULL);
  check("a changed file: refused", !ok_with(f, sig, keys, NULL));
  check("… legacy too", !ok_with(f, legacy, keys, NULL));
  check("not a signature: refused", !ok_with(f, "untrusted comment: x\nAAAA\ntrusted comment: y\nAAAA\n", keys, NULL));
  check("empty: refused", !ok_with(f, "", keys, NULL));
  check("NULL: refused", !ok_with(f, NULL, keys, NULL));
  g_free(sig);
  g_free(legacy);
  skim_ms_key_free(k);
  skim_ms_key_free(other);
  g_unlink(f);
  g_rmdir(dir);
  g_free(f);
  g_free(dir);
  printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
  return fails ? 1 : 0;
}
