#!/usr/bin/env bash
# ionospotter AppImage — built in a Debian 12 container (glibc 2.36:
# the oldest base it runs on), x86_64. GLib, libsoup 3, libcurl and OpenSSL
# are not bundled since 0.11 — the system's are used (packaging/install.sh
# --deps-only installs them; AppRun names what is missing).
#
#   packaging/appimage/build.sh [OUTDIR]          (default dist/)
#
# Needs podman (or SKIM_CONTAINER=docker) and the network: the debian:12
# image, its packages, and two pinned downloads (sha256-checked, cached in
# ~/.cache/ionospotter-appimage): linuxdeploy, and ONNX Runtime 1.21.0 (CPU) —
# the DeepCW runtime, bundled; the DeepCW MODEL is never bundled (AGPL,
# --fetch-deepcw-model). The tracked files of this tree go in as they are
# on disk (uncommitted edits included, untracked files not).
#
# In the container: a build with the same flags as the gates
# (debugoptimized), ALL offline gates — the golden one too when its inputs
# are on this machine ($SKIM_GOLDEN_DIR, default /var/tmp/skimmer-iq/golden):
# the decoder built on Debian 12 must copy real air byte for byte as the
# development build does — then the AppImage. smoke.sh checks the result.
#
# Optional: SKIM_CONTAINER_ARGS = more options for the container run, word-
# split — a machine whose resolver adds a wildcard search domain or answers a
# lookup of a name that does not exist slowly fails the gates that expect
# .invalid to fail at once: "--dns 8.8.8.8 --dns-search ."; MESON_TESTTHREADS
# = how many gates run at once (a small or loaded machine: fewer, so the
# timing gates keep their time).
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=$(mkdir -p "${1:-$ROOT/dist}" && cd "${1:-$ROOT/dist}" && pwd)
CACHE=${XDG_CACHE_HOME:-$HOME/.cache}/ionospotter-appimage
GOLDEN=${SKIM_GOLDEN_DIR:-/var/tmp/skimmer-iq/golden}
CT=${SKIM_CONTAINER:-podman}
IMAGE=docker.io/library/debian:12

LINUXDEPLOY_URL=https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-x86_64.AppImage
LINUXDEPLOY_SHA=c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
ORT_URL=https://github.com/microsoft/onnxruntime/releases/download/v1.21.0/onnxruntime-linux-x64-1.21.0.tgz
ORT_SHA=7485c7e7aac6501b27e353dcbe068e45c61ab51fbaf598d13970dfae669d20bf
# the same files, byte for byte (the sha256 above), on this project's own
# release "deps": microsoft/onnxruntime left GitHub (404 since 2026-11-30 at
# the latest), and CI has no cache — tried when the upstream URL fails
MIRROR=https://github.com/ok1hra/ionospotter/releases/download/deps

fetch() {  # url sha256 → $CACHE/<name>, checked; else the mirror's copy
  local f=$CACHE/${1##*/}
  if [[ ! -f $f ]] || ! echo "$2  $f" | sha256sum --quiet -c - 2>/dev/null; then
    echo "appimage: fetching ${1##*/}"
    if ! curl -sSfL -o "$f.part" "$1"; then
      echo "appimage: ${1##*/}: upstream failed, trying the mirror"
      curl -sSfL -o "$f.part" "$MIRROR/${1##*/}"
    fi
    echo "$2  $f.part" | sha256sum --quiet -c - || { echo "appimage: ${1##*/}: sha256 mismatch"; exit 1; }
    mv "$f.part" "$f"
  fi
}
mkdir -p "$CACHE"
fetch "$LINUXDEPLOY_URL" "$LINUXDEPLOY_SHA"
fetch "$ORT_URL" "$ORT_SHA"

# the tree as tracked, as it is on disk
SRC=$(mktemp -d "${TMPDIR:-/tmp}/ionospotter-appimage.XXXXXX")
trap 'rm -rf "$SRC"' EXIT
(cd "$ROOT" && git ls-files -z | tar --null -T - -czf "$SRC/src.tar.gz")
VERSION=$(sed -n "s/^  version : '\(.*\)',$/\1/p" "$ROOT/meson.build")
if ! (cd "$ROOT" && git describe --exact-match --tags HEAD >/dev/null 2>&1); then
  VERSION+="-g$(cd "$ROOT" && git rev-parse --short=7 HEAD)"
  (cd "$ROOT" && git diff --quiet HEAD) || VERSION+="-dirty"
fi

vols=(-v "$SRC:/in:ro" -v "$CACHE:/dl:ro" -v "$OUT:/out" -v "$HERE:/pkg:ro")
[[ -f $GOLDEN/scp/master.scp ]] && vols+=(-v "$GOLDEN:/var/tmp/skimmer-iq/golden:ro")
echo "appimage: ionospotter $VERSION in $IMAGE"
# the build's suffix goes into the program too: a development build
# ("-g<commit>") never replaces itself with a release ([update])
BASE_VERSION=$(sed -n "s/^  version : '\(.*\)',$/\1/p" "$ROOT/meson.build")
extra=()
[[ -n ${SKIM_CONTAINER_ARGS:-} ]] && read -r -a extra <<<"$SKIM_CONTAINER_ARGS"
[[ -n ${MESON_TESTTHREADS:-} ]] && extra+=(-e MESON_TESTTHREADS="$MESON_TESTTHREADS")
"$CT" run --rm "${vols[@]}" "${extra[@]}" -e VERSION="$VERSION" -e BUILD_SUFFIX="${VERSION#"$BASE_VERSION"}" \
  "$IMAGE" bash /pkg/inside.sh
echo "appimage: $OUT/ionospotter-$VERSION-x86_64.AppImage"
