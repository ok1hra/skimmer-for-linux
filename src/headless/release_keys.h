/* release_keys.h — the minisign public keys a release AppImage must be signed
 * with before [update] installs it (minisign.h, update.c).
 *
 * The secret key stays with the maintainer, off GitHub, CI and the machines
 * that run IonoSpotter. A new key: `minisign -G -p ionospotter.pub -s
 * ~/.minisign/ionospotter.key`, its .pub's second line added here — keep the
 * old one until every running IonoSpotter has a build that knows the new
 * one, then remove it.
 *
 * An empty list: this build installs no update by itself (it still reports
 * one).
 *
 * Part of IonoSpotter. GPL-3.0-or-later. */
#pragma once

static const char *const SKIM_RELEASE_KEYS[] = {
  "RWS8yfIV19p1zE5cWwa+Meoww5wy2LT9GzJqMwauyhByQYmUGysY7bE2",   /* CC75DAD715F2C9BC — Dan OK1HRA, 2026-12-03 */
  NULL
};
