#!/usr/bin/env bash
# IonoSpotter's installer for Debian and Ubuntu (x86_64).
#
#   curl -fsSLO https://raw.githubusercontent.com/ok1hra/ionospotter/main/packaging/install.sh
#   less install.sh          # read it first
#   bash install.sh
#
# What it does, and nothing else:
#   1. installs the system libraries the AppImage takes from the system
#      (GLib, libsoup 3, libcurl, OpenSSL — their security fixes then come
#      with apt) and fuse3, minisign, curl, ca-certificates — with sudo;
#      and voacapl (VOACAP, the propagation prediction on the page) where
#      the system's apt has it;
#   2. downloads the latest release's AppImage to ~/ionospotter/
#      (ionospotter-x86_64.AppImage), checks its sha256 against the release
#      and its minisign signature against the key below;
#   3. asks for the web page's manager password (ionospotter --set-password)
#      and offers to run it as a systemd user service (--install-service,
#      which also offers the UDP buffer the Red Pitaya needs).
# It changes nothing else on the system. Hardening the service (its own
# user, a sandbox, a firewall, a proxy for a public address) is up to you:
# README.md, "Running it on a public address".
#
#   --deps-only        step 1 only (the smoke test, a manual install)
#   --dir DIR          where the AppImage goes (default ~/ionospotter)
#   --yes              no questions: no password asked, no service installed
#
# Part of IonoSpotter. GPL-3.0-or-later.
set -euo pipefail

REPO=ok1hra/ionospotter
# minisign's public key of the releases (src/headless/release_keys.h has the same)
PUBKEY="RWS8yfIV19p1zE5cWwa+Meoww5wy2LT9GzJqMwauyhByQYmUGysY7bE2"   # CC75DAD715F2C9BC, also packaging/ionospotter.pub
DIR=$HOME/ionospotter
DEPS_ONLY= YES=
while (($#)); do
  case $1 in
    --deps-only) DEPS_ONLY=1 ;;
    --dir) DIR=$2; shift ;;
    --yes) YES=1 ;;
    -h|--help) sed -n '2,/^set -e/p' "$0" | sed 's/^# \{0,1\}//;$d'; exit 0 ;;
    *) echo "install.sh: unknown option $1" >&2; exit 2 ;;
  esac
  shift
done

say() { printf '\033[1m==> %s\033[0m\n' "$*"; }
die() { printf 'install.sh: %s\n' "$*" >&2; exit 1; }
ask() {  # question → 0 for yes (the default)
  [[ -n $YES || ! -t 0 ]] && return 1
  local a; read -r -p "$1 [Y/n] " a; [[ -z $a || $a == [yYaA]* ]]
}

[[ $(uname -s) == Linux && $(uname -m) == x86_64 ]] || die "IonoSpotter runs on x86_64 Linux only"
command -v apt-get >/dev/null || die "no apt-get: not Debian or Ubuntu — install by hand (README.md, Install)"
SUDO=
if [[ $(id -u) != 0 ]]; then
  command -v sudo >/dev/null || die "neither root nor sudo"
  SUDO=sudo
fi

# ---- 1. the system's libraries ------------------------------------------------------
# a package by its name, or its t64 twin (Debian 13, Ubuntu 24.04 renamed some)
pkg() {
  local p
  for p in "${1}t64" "$1"; do
    if apt-cache show "$p" >/dev/null 2>&1; then echo "$p"; return; fi
  done
  die "no package $1 (or ${1}t64) in this system's apt sources"
}
say "the system's libraries (apt)"
$SUDO apt-get update -qq
PKGS=("$(pkg libglib2.0-0)" libsoup-3.0-0 "$(pkg libcurl4)" "$(pkg libssl3)" fuse3 ca-certificates curl)
apt-cache show minisign >/dev/null 2>&1 && PKGS+=(minisign)
apt-cache show voacapl >/dev/null 2>&1 && PKGS+=(voacapl)     # [voacap]: the page's prediction
echo "    ${PKGS[*]}"
$SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends "${PKGS[@]}" >/dev/null
[[ -n $DEPS_ONLY ]] && { say "done (--deps-only)"; exit 0; }

# ---- 2. the AppImage ------------------------------------------------------------------
say "the latest release of $REPO"
REL=$(curl -fsSL -H 'Accept: application/vnd.github+json' "https://api.github.com/repos/$REPO/releases/latest") ||
  die "GitHub's API did not answer"
TAG=$(printf '%s' "$REL" | grep -o '"tag_name": *"v[0-9.]*"' | head -1 | grep -o 'v[0-9.]*')
[[ -n $TAG ]] || die "no release found"
VER=${TAG#v}
NAME=ionospotter-$VER-x86_64.AppImage
URL=https://github.com/$REPO/releases/download/$TAG/$NAME
# the asset's digest as the release publishes it: between its "name" and its
# "browser_download_url" (the last key of an asset; "uploader" nests between)
SHA=$(printf '%s' "$REL" | tr -d '\n' | sed -n "s/.*\"name\": *\"$NAME\"//p" | sed 's/"browser_download_url".*//' |
      grep -o '"digest": *"sha256:[0-9a-f]*"' | grep -o '[0-9a-f]\{64\}' || true)
[[ -n $SHA ]] || die "the release publishes no sha256 for $NAME"
mkdir -p "$DIR"
NEW=$DIR/.ionospotter-x86_64.AppImage.download
echo "    $NAME"
curl -fL --progress-bar -o "$NEW" "$URL" || die "the download failed"
[[ $(sha256sum < "$NEW" | cut -d' ' -f1) == "$SHA" ]] || { rm -f "$NEW"; die "sha256 does not match the release — removed"; }
echo "    sha256 ok"
if [[ -n $PUBKEY ]] && command -v minisign >/dev/null; then
  curl -fsSL -o "$NEW.minisig" "$URL.minisig" || { rm -f "$NEW"; die "the release has no signature ($NAME.minisig)"; }
  if ! minisign -V -q -P "$PUBKEY" -m "$NEW" -x "$NEW.minisig"; then
    rm -f "$NEW" "$NEW.minisig"; die "the signature does not match — removed"
  fi
  rm -f "$NEW.minisig"
  echo "    signature ok (minisign)"
else
  echo "    (signature not checked: ${PUBKEY:+no minisign}${PUBKEY:-this installer has no key})"
fi
chmod 755 "$NEW"
out=$("$NEW" --version 2>&1) || { echo "$out" >&2; rm -f "$NEW"; die "the new AppImage does not run here"; }
AI=$DIR/ionospotter-x86_64.AppImage
[[ -e $AI ]] && mv -f "$AI" "$AI.prev"
mv -f "$NEW" "$AI"
echo "    $out → $AI"

# ---- 3. the manager's password, the service ------------------------------------------
STATE=${XDG_STATE_HOME:-$HOME/.local/state}/ionospotter
if [[ ! -f $STATE/manager.pw ]]; then
  if ask "Set the web page's manager password now (Settings, Log and every change need it)?"; then
    "$AI" --set-password
  else
    echo "    later: $AI --set-password (or the page's setup code, in its log)"
  fi
fi
if systemctl --user is-active --quiet ionospotter 2>/dev/null; then
  say "the service runs: restarting it on the new version"
  systemctl --user restart ionospotter
elif ask "Run IonoSpotter as a systemd user service (starts at boot)?"; then
  "$AI" --install-service
fi
say "installed: $AI"
cat <<EOF
    The page: http://localhost:8074/ (from this machine: the manager signs in there).
    On a public address read README.md, "Running it on a public address" first:
    its own user, a sandbox, a firewall and a proxy are yours to set up.
EOF
