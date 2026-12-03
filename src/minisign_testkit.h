/* minisign_testkit.h — a key pair and signatures in minisign's format, for
 * the gates only (minisign_test.c, update_test.c). The product never signs.
 * Part of IonoSpotter. GPL-3.0-or-later. */
#pragma once

#include <glib.h>

typedef struct _SkimMsKey SkimMsKey;

SkimMsKey *skim_ms_key_new(void);
void       skim_ms_key_free(SkimMsKey *k);
/* the public key as minisign's .pub second line (base64) */
const char *skim_ms_key_pub(SkimMsKey *k);
/* a .minisig of the file at path; prehash = "ED" (minisign's default), else
 * the legacy "Ed" */
char *skim_ms_sign(SkimMsKey *k, const char *path, const char *trusted, gboolean prehash);
