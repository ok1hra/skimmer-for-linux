#!/usr/bin/env bash
# sign-release.sh — sign a release's AppImage with the release key and attach
# the .minisig (README "Making a release", step 5). Run it after CI attached
# its AppImage to the release.
#
#   tools/sign-release.sh [X.Y.Z]        default: the version in meson.build
#     --paste      the key pasted too, never read from the clipboard
#     --ask        minisign asks for the password itself (typed on the terminal)
#     --dry-run    sign and check, upload nothing
#     --force      sign again although the release has a valid .minisig
#     --pub FILE   the public key to check against (packaging/ionospotter.pub)
#     --repo O/R   (ok1hra/ionospotter)
#
# Neither the secret key nor its password touches this disk. The key comes
# from the clipboard when it is there (wl-paste, xclip, xsel or pbpaste), else
# it is pasted into the terminal; the password is pasted into the terminal.
# Nothing pasted is shown — a star a character and the count answer it — and
# the script goes on by itself when the paste ends. The clipboard is cleared
# after each. Both go to minisign through pipes; nothing here keeps them, and
# none of it reaches the shell's history.
set -euo pipefail
cd "$(dirname "$0")/.."

REPO=ok1hra/ionospotter
PUB=packaging/ionospotter.pub
PASTE=0 ASK=0 DRY=0 FORCE=0 VER=
while [ $# -gt 0 ]; do
  case "$1" in
    --paste) PASTE=1 ;;
    --ask) ASK=1 ;;
    --dry-run) DRY=1 ;;
    --force) FORCE=1 ;;
    --pub) PUB=$2; shift ;;
    --repo) REPO=$2; shift ;;
    -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
    -*) echo "unknown option $1" >&2; exit 2 ;;
    *) VER=${1#v} ;;
  esac
  shift
done
[ -n "$VER" ] || VER=$(sed -n "s/^ *version *: *'\([0-9.]*\)'.*/\1/p" meson.build | head -1)
TAG=v$VER
ASSET=ionospotter-$VER-x86_64.AppImage
for c in gh minisign sha256sum; do
  command -v "$c" >/dev/null || { echo "$c is not installed" >&2; exit 1; }
done
[ -f "$PUB" ] || { echo "no public key $PUB" >&2; exit 1; }

die() { echo "$*" >&2; exit 1; }
echo "release $TAG of $REPO, $ASSET"

# 1. the release as the updater will see it: published, CI done, the asset there
read -r draft pre < <(gh release view "$TAG" -R "$REPO" --json isDraft,isPrerelease \
  -q '"\(.isDraft) \(.isPrerelease)"') || die "no release $TAG"
[ "$draft" = false ] || echo "note: $TAG is a draft — the spotters see it only once it is published"
[ "$pre" = false ] || echo "note: $TAG is a prerelease — the spotters never take it"
run=$(gh run list -R "$REPO" --branch "$TAG" -L 1 --json status,conclusion -q '.[0] | "\(.status) \(.conclusion)"' 2>/dev/null || true)
case "$run" in
  "completed success") ;;
  "") echo "note: no CI run found for $TAG" ;;
  completed*) die "CI for $TAG ended \"${run#completed }\" — not signed" ;;
  *) die "CI for $TAG still runs ($run): it replaces the AppImage at its end — sign after it" ;;
esac
digest=$(gh api "repos/$REPO/releases/tags/$TAG" -q ".assets[] | select(.name == \"$ASSET\") | .digest // \"\"")
[ -n "$digest" ] || die "$TAG has no $ASSET (or GitHub gives no digest for it)"

W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT

# 2. a valid signature there already?
if gh release download "$TAG" -R "$REPO" -p "$ASSET.minisig" -D "$W" 2>/dev/null; then
  gh release download "$TAG" -R "$REPO" -p "$ASSET" -D "$W"
  if minisign -Vm "$W/$ASSET" -p "$PUB" -x "$W/$ASSET.minisig" >/dev/null 2>&1; then
    [ "$FORCE" = 1 ] || { echo "$ASSET.minisig is there and valid — nothing to do (--force signs again)"; exit 0; }
  else
    echo "$ASSET.minisig is there but does NOT verify — signing again"
  fi
  rm -f "$W/$ASSET.minisig"
else
  gh release download "$TAG" -R "$REPO" -p "$ASSET" -D "$W"
fi
got=sha256:$(sha256sum "$W/$ASSET" | cut -d' ' -f1)
[ "$got" = "$digest" ] || die "the download's $got is not the release's $digest"
echo "downloaded, $digest"

# 3. the secret key (the clipboard, else pasted), then its password (pasted)
CLIP=
if [ "$PASTE" = 0 ]; then
  if [ -n "${WAYLAND_DISPLAY:-}" ] && command -v wl-paste >/dev/null; then CLIP=wayland
  elif [ -n "${DISPLAY:-}" ] && command -v xclip >/dev/null; then CLIP=xclip
  elif [ -n "${DISPLAY:-}" ] && command -v xsel >/dev/null; then CLIP=xsel
  elif command -v pbpaste >/dev/null; then CLIP=pbpaste
  fi
fi
clip_get() {
  case "$CLIP" in
    wayland) wl-paste -n 2>/dev/null || true ;;
    xclip) xclip -o -selection clipboard 2>/dev/null || true ;;
    xsel) xsel -bo 2>/dev/null || true ;;
    pbpaste) pbpaste 2>/dev/null || true ;;
  esac
}
clip_clear() {
  case "$CLIP" in
    wayland) wl-copy --clear 2>/dev/null || true ;;
    xclip) printf '' | xclip -selection clipboard 2>/dev/null || true ;;
    xsel) xsel -bc 2>/dev/null || true ;;
    pbpaste) printf '' | pbcopy 2>/dev/null || true ;;
  esac
}
TTY0=
tty_back() { [ -n "$TTY0" ] && { printf '\e[?2004l'; stty "$TTY0"; TTY0=; }; return 0; }
trap 'tty_back; clip_clear; KEY=; PW=; rm -rf "$W"' EXIT
looks_key() { [[ "$1" == "untrusted comment: "*$'\n'* ]] && [ "$(printf '%s\n' "$1" | grep -c .)" = 2 ]; }

# read_secret LINES VAR — what is pasted into the terminal, not shown but
# answered: a star a character (up to 40) and the count. It goes on by itself
# when the paste ends (the terminal marks a paste — bracketed paste — else
# half a second without input), at the LINES-th line break, or at Enter.
# Backspace takes a character back, Ctrl+C stops.
read_secret() {
  local lines=$1 out= c seq nl=0 got=0 inpaste=0 n
  if [ ! -t 0 ]; then                      # not a terminal (a pipe, the tests): lines
    local i l
    for ((i = 0; i < lines; i++)); do IFS= read -r l || break; out+=${out:+$'\n'}$l; done
    printf -v "$2" '%s' "$out"; return 0
  fi
  TTY0=$(stty -g); stty -echo -icanon min 1 time 0
  printf '\e[?2004h'
  while :; do
    if [ "$got" = 1 ] && [ "$inpaste" = 0 ]; then
      IFS= read -rsn1 -d '' -t 0.5 c || break     # quiet after the input: done
    else
      IFS= read -rsn1 -d '' c || break
    fi
    case "$c" in
      $'\e') seq=; IFS= read -rsn5 -d '' -t 0.1 seq || true
             case "$seq" in
               '[200~') inpaste=1 ;;
               '[201~') inpaste=0; [ -n "$out" ] && break ;;
             esac
             continue ;;
      $'\n'|$'\r')
             [ -z "$out" ] && continue
             nl=$((nl + 1)); [ "$nl" -ge "$lines" ] && break
             out+=$'\n' ;;
      $'\x7f'|$'\b') out=${out%?} ;;
      *) out+=$c; got=1 ;;
    esac
    n=${#out}
    printf '\r\e[K  %s %d' "$(printf '%*s' $((n < 40 ? n : 40)) '' | tr ' ' '*')" "$n"
  done
  tty_back
  printf '\r\e[K'
  printf -v "$2" '%s' "$out"
}

KEY=
if [ -n "$CLIP" ]; then KEY=$(clip_get); fi
if looks_key "$KEY"; then
  clip_clear
  echo "✓ the secret key from the clipboard ($CLIP), the clipboard cleared"
else
  KEY=
  echo "paste the secret key here (both lines of the key file; Ctrl+Shift+V):"
  read_secret 2 KEY
  looks_key "$KEY" || die "that is not a minisign secret key (\"untrusted comment: …\" and one line of base64)"
  clip_clear
  echo "✓ the secret key (${#KEY} characters)"
fi

PW=
if [ "$ASK" = 0 ]; then
  echo "copy the key's password and paste it here (Ctrl+Shift+V) — it goes on by itself:"
  read_secret 1 PW
  [ -n "$PW" ] || die "no password"
  clip_clear
  echo "✓ the password (${#PW} characters)${CLIP:+, the clipboard cleared}"
fi

# 4. sign, check, upload — the key and the password reach minisign through pipes
if [ "$ASK" = 1 ]; then
  minisign -Sm "$W/$ASSET" -s <(printf '%s\n' "$KEY") || die "minisign did not sign"
else
  minisign -Sm "$W/$ASSET" -s <(printf '%s\n' "$KEY") < <(printf '%s\n' "$PW") >/dev/null 2>"$W/err" \
    || die "minisign did not sign: $(tr -s '\n' ' ' <"$W/err")"
fi
KEY= PW=
out=$(minisign -Vm "$W/$ASSET" -p "$PUB" -x "$W/$ASSET.minisig") || die "the new signature does not verify with $PUB — not uploaded"
case "$out" in *"$ASSET"*) ;; *) die "the trusted comment does not name $ASSET (the updater requires it) — not uploaded" ;; esac
printf '%s\n' "$out" | sed 's/^/  /'
if [ "$DRY" = 1 ]; then
  echo "--dry-run: nothing uploaded"
  exit 0
fi
gh release upload "$TAG" -R "$REPO" --clobber "$W/$ASSET.minisig"
echo "$ASSET.minisig attached to $TAG — the spotters take $VER at their next update hour"
