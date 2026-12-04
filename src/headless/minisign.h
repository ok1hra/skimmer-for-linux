/* minisign.h — a release's signature checked (minisign's format, Ed25519).
 *
 * The updater installs only a release AppImage signed with a key built into
 * this program (release_keys.h): the sha256 the GitHub API publishes guards
 * the download, not its author — whoever could publish a release could
 * otherwise install anything on every IonoSpotter (the audit of 2026-12-03).
 * The secret key never sees GitHub or CI: the maintainer signs by hand,
 *   minisign -Sm ionospotter-X.Y.Z-x86_64.AppImage -t "ionospotter X.Y.Z"
 * and attaches the .minisig beside the AppImage.
 *
 * Formats (https://jedisct1.github.io/minisign/):
 *   public key  base64( "Ed" | key id (8) | Ed25519 public key (32) )
 *   signature   untrusted comment: …
 *               base64( "ED" | key id (8) | Ed25519(BLAKE2b-512(file)) (64) )
 *               trusted comment: …
 *               base64( Ed25519(signature (64) | trusted comment) (64) )
 * "Ed" (the legacy, not prehashed: Ed25519 over the file itself) is read too.
 *
 * Part of IonoSpotter. GPL-3.0-or-later. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* Is `path` signed by `sig` (a .minisig's text) with one of `keys` (base64
 * public keys, NULL-terminated)? The trusted comment into *comment (may be
 * NULL). FALSE with error saying why. */
gboolean skim_minisign_verify_file(const char *path, const char *sig, const char *const *keys,
                                   char **comment, GError **error);

G_END_DECLS
