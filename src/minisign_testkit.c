/* minisign_testkit.c — see minisign_testkit.h. Part of IonoSpotter. GPL-3.0-or-later. */
#include "minisign_testkit.h"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <string.h>

struct _SkimMsKey {
  EVP_PKEY *sk;
  guint8    id[8];
  char     *pub;
};

SkimMsKey *skim_ms_key_new(void) {
  SkimMsKey *k = g_new0(SkimMsKey, 1);
  EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
  EVP_PKEY_keygen_init(c);
  EVP_PKEY_keygen(c, &k->sk);
  EVP_PKEY_CTX_free(c);
  RAND_bytes(k->id, sizeof(k->id));
  guint8 raw[42] = { 'E', 'd' };
  memcpy(raw + 2, k->id, 8);
  size_t len = 32;
  EVP_PKEY_get_raw_public_key(k->sk, raw + 10, &len);
  k->pub = g_base64_encode(raw, sizeof(raw));
  return k;
}

void skim_ms_key_free(SkimMsKey *k) {
  if (!k) { return; }
  EVP_PKEY_free(k->sk);
  g_free(k->pub);
  g_free(k);
}

const char *skim_ms_key_pub(SkimMsKey *k) { return k->pub; }

static void sign(EVP_PKEY *sk, const guint8 *m, gsize n, guint8 out[64]) {
  EVP_MD_CTX *c = EVP_MD_CTX_new();
  size_t len = 64;
  EVP_DigestSignInit(c, NULL, NULL, NULL, sk);
  EVP_DigestSign(c, out, &len, m, n);
  EVP_MD_CTX_free(c);
}

char *skim_ms_sign(SkimMsKey *k, const char *path, const char *trusted, gboolean prehash) {
  char *data = NULL;
  gsize n = 0;
  if (!g_file_get_contents(path, &data, &n, NULL)) { return NULL; }
  guint8 s[74] = { 'E', prehash ? 'D' : 'd' };
  memcpy(s + 2, k->id, 8);
  if (prehash) {
    guint8 h[64];
    unsigned int hl = 0;
    EVP_Digest(data, n, h, &hl, EVP_blake2b512(), NULL);
    sign(k->sk, h, 64, s + 10);
  } else {
    sign(k->sk, (const guint8 *)data, n, s + 10);
  }
  g_free(data);
  const gsize tl = strlen(trusted);
  guint8 *gm = g_malloc(64 + tl), gs[64];
  memcpy(gm, s + 10, 64);
  memcpy(gm + 64, trusted, tl);
  sign(k->sk, gm, 64 + tl, gs);
  g_free(gm);
  char *b1 = g_base64_encode(s, sizeof(s)), *b2 = g_base64_encode(gs, sizeof(gs));
  char *out = g_strdup_printf("untrusted comment: signature from the gate's key\n%s\ntrusted comment: %s\n%s\n",
                              b1, trusted, b2);
  g_free(b1);
  g_free(b2);
  return out;
}
