/* minisign.c — see minisign.h. Part of IonoSpotter. GPL-3.0-or-later. */
#include "minisign.h"

#include <openssl/evp.h>
#include <string.h>

#define ERR g_quark_from_static_string("skim-minisign")

typedef struct {
  guint8 alg[2], id[8], pk[32];
} PubKey;

/* base64 → exactly n bytes */
static gboolean b64_exact(const char *text, guint8 *out, gsize n) {
  char *t = g_strstrip(g_strdup(text ? text : ""));
  gsize len = 0;
  guchar *b = t[0] ? g_base64_decode(t, &len) : NULL;
  const gboolean ok = b && len == n;
  if (ok) { memcpy(out, b, n); }
  g_free(b);
  g_free(t);
  return ok;
}

static gboolean ed25519_ok(const guint8 pk[32], const guint8 sig[64], const guint8 *msg, gsize len) {
  EVP_PKEY *k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pk, 32);
  EVP_MD_CTX *c = EVP_MD_CTX_new();
  const gboolean ok = k && c && EVP_DigestVerifyInit(c, NULL, NULL, NULL, k) == 1 &&
                      EVP_DigestVerify(c, sig, 64, msg, len) == 1;
  EVP_MD_CTX_free(c);
  EVP_PKEY_free(k);
  return ok;
}

static gboolean blake2b512(const guint8 *d, gsize n, guint8 out[64]) {
  unsigned int len = 0;
  return EVP_Digest(d, n, out, &len, EVP_blake2b512(), NULL) == 1 && len == 64;
}

gboolean skim_minisign_verify_file(const char *path, const char *sig, const char *const *keys,
                                   char **comment, GError **error) {
  if (comment) { *comment = NULL; }
  /* the four lines */
  char **ln = g_strsplit(sig ? sig : "", "\n", -1);
  guint n = 0;
  const char *l[4] = { NULL };
  for (char **p = ln; *p && n < 4; p++) {
    const gsize k = strlen(*p);
    if (k && (*p)[k - 1] == '\r') { (*p)[k - 1] = '\0'; }    /* only that: a comment's spaces are signed */
    if ((*p)[0]) { l[n++] = *p; }
  }
  guint8 s[74], gs[64];
  const char *tc = n == 4 && g_str_has_prefix(l[2], "trusted comment: ") ? l[2] + 17 : NULL;
  if (n < 4 || !g_str_has_prefix(l[0], "untrusted comment:") || !tc || !b64_exact(l[1], s, sizeof(s)) ||
      !b64_exact(l[3], gs, sizeof(gs))) {
    g_set_error(error, ERR, 1, "not a minisign signature");
    g_strfreev(ln);
    return FALSE;
  }
  const gboolean prehashed = s[0] == 'E' && s[1] == 'D';
  if (!prehashed && !(s[0] == 'E' && s[1] == 'd')) {
    g_set_error(error, ERR, 2, "a signature of an unknown kind");
    g_strfreev(ln);
    return FALSE;
  }
  /* the key it names, among ours */
  PubKey key;
  gboolean found = FALSE;
  for (const char *const *k = keys; k && *k && !found; k++) {
    guint8 raw[42];
    if (b64_exact(*k, raw, sizeof(raw)) && raw[0] == 'E' && raw[1] == 'd' && memcmp(raw + 2, s + 2, 8) == 0) {
      memcpy(key.alg, raw, 2);
      memcpy(key.id, raw + 2, 8);
      memcpy(key.pk, raw + 10, 32);
      found = TRUE;
    }
  }
  if (!found) {
    g_set_error(error, ERR, 3, "signed with a key this IonoSpotter does not know (id %02X%02X%02X%02X%02X%02X%02X%02X)",
                s[9], s[8], s[7], s[6], s[5], s[4], s[3], s[2]);
    g_strfreev(ln);
    return FALSE;
  }
  /* the file */
  GMappedFile *m = g_mapped_file_new(path, FALSE, error);
  if (!m) {
    g_strfreev(ln);
    return FALSE;
  }
  const guint8 *d = (const guint8 *)g_mapped_file_get_contents(m);
  const gsize len = g_mapped_file_get_length(m);
  guint8 h[64];
  gboolean ok = prehashed ? blake2b512(d ? d : (const guint8 *)"", len, h) && ed25519_ok(key.pk, s + 10, h, 64)
                          : ed25519_ok(key.pk, s + 10, d ? d : (const guint8 *)"", len);
  g_mapped_file_unref(m);
  if (!ok) {
    g_set_error(error, ERR, 4, "the signature does not match the file");
    g_strfreev(ln);
    return FALSE;
  }
  /* the trusted comment, signed with the signature */
  const gsize tl = strlen(tc);
  guint8 *gm = g_malloc(64 + tl);
  memcpy(gm, s + 10, 64);
  memcpy(gm + 64, tc, tl);
  ok = ed25519_ok(key.pk, gs, gm, 64 + tl);
  g_free(gm);
  if (!ok) {
    g_set_error(error, ERR, 5, "the trusted comment was altered");
  } else if (comment) {
    *comment = g_strdup(tc);
  }
  g_strfreev(ln);
  return ok;
}
