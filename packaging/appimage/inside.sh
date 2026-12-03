#!/usr/bin/env bash
# Runs INSIDE the debian:12 container (build.sh starts it): /in/src.tar.gz
# the tree, /dl the pinned downloads, /out the AppImage, /pkg this
# directory. Not meant to be run by hand.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive APPIMAGE_EXTRACT_AND_RUN=1
export ARCH=x86_64   # appimagetool: the armhf agent in usr/share is a second architecture

apt-get update -qq
apt-get install -y -qq --no-install-recommends \
  build-essential gfortran g++ libboost1.81-dev meson ninja-build pkg-config file ca-certificates \
  libglib2.0-dev libwebsockets-dev libfftw3-dev libcurl4-openssl-dev libsoup-3.0-dev libssl-dev \
  gcc-arm-linux-gnueabihf libc6-dev-armhf-cross \
  curl python3 openssh-client >/dev/null             # (the last three: the gates — rp-manage needs ssh-keygen)

# build and gates as an ordinary user: root writes where a gate proves a
# write must fail (the MASTER.SCP updater's read-only state file)
useradd -m builder
mkdir -p /build/src && tar -xzf /in/src.tar.gz -C /build/src && chown -R builder /build
cd /build
runuser -u builder -- meson setup b src --buildtype=debugoptimized \
  -Dbuild_suffix="${BUILD_SUFFIX:-}" -Dft8=enabled -Djs8=enabled -Drp_agent=enabled >/dev/null   # a release always has FT8, JS8, the RP agent
runuser -u builder -- meson compile -C b
runuser -u builder -- meson test -C b --print-errorlogs

# AppDir: the program, ONNX Runtime beside it (the binary's RUNPATH finds
# libonnxruntime.so.1 there; SKIM_ORT_LIB still wins — a system runtime
# with CUDA), the licences
A=/build/AppDir
mkdir -p $A/usr/bin $A/usr/lib $A/usr/share/doc/ionospotter $A/usr/share/doc/onnxruntime
cp b/ionospotter b/vendor/wsprd/ionospotter-wsprd $A/usr/bin/   # + WSJT-X's wsprd ([wspr])
cp b/vendor/wsjtx-ft/ionospotter-ft8d $A/usr/bin/   # + WSJT-X's FT8/FT4 ([ft8]; brings libgfortran)
cp b/vendor/js8call/ionospotter-js8d $A/usr/bin/    # + JS8Call-improved's JS8 ([js8]; libstdc++)
cp b/vendor/wsjtx-jtty/ionospotter-jttyd $A/usr/bin/ # + WSJT-X 3.3's JTTY (a band's jtty; libgfortran)
# + the Red Pitaya agent (static armhf, for the board — rp_manage.c installs
# it); in share/, where linuxdeploy does not look for x86 libraries
mkdir -p $A/usr/share/ionospotter && cp b/ionospotter-rp-armhf b/ionospotter_rp_122_88.bit $A/usr/share/ionospotter/
tar -xzf /dl/onnxruntime-linux-x64-1.21.0.tgz -C /build
ORT=/build/onnxruntime-linux-x64-1.21.0
cp $ORT/lib/libonnxruntime.so.1.21.0 $A/usr/lib/
cp $ORT/LICENSE $ORT/ThirdPartyNotices.txt $A/usr/share/doc/onnxruntime/
cp src/LICENSE src/README.md $A/usr/share/doc/ionospotter/

# The libraries that face the network — and all they bring — come from the
# system, not from here (since 0.11; the audit of 2026-12-03): a fix of
# libsoup, GLib, curl or OpenSSL reaches IonoSpotter with the system's
# updates instead of waiting for the next release. Bundled stay those the
# system may lack or has under another soname: FFTW, libgfortran/quadmath,
# ONNX Runtime and libwebsockets (17 on Debian 12, 19 on 13 — the TCI
# client's; it takes the system's libssl.so.3). AppRun names what is
# missing (packaging/appimage/AppRun); README.md "Install" lists it.
SYSTEM_LIBS=(
  'libglib-2.0.so*' 'libgobject-2.0.so*' 'libgio-2.0.so*' 'libgmodule-2.0.so*'
  'libsoup-3.0.so*' 'libcurl.so*' 'libssl.so*' 'libcrypto.so*'
  'libnghttp2.so*' 'libpsl.so*' 'libidn2.so*' 'libunistring.so*' 'librtmp.so*' 'libssh2.so*'
  'libgssapi_krb5.so*' 'libkrb5.so*' 'libkrb5support.so*' 'libk5crypto.so*' 'libcom_err.so*'
  'libkeyutils.so*' 'libldap*.so*' 'liblber*.so*' 'libsasl2.so*'
  'libgnutls.so*' 'libnettle.so*' 'libhogweed.so*' 'libgmp.so*' 'libtasn1.so*' 'libp11-kit.so*'
  'libbrotli*.so*' 'libzstd.so*' 'libz.so*' 'libsqlite3.so*' 'libffi.so*' 'libpcre2-8.so*'
  'libmount.so*' 'libblkid.so*' 'libselinux.so*' 'libcap.so*'
)
EXCL=()
for l in "${SYSTEM_LIBS[@]}"; do EXCL+=(--exclude-library "$l"); done

cp /dl/linuxdeploy-x86_64.AppImage /build/linuxdeploy && chmod +x /build/linuxdeploy
/build/linuxdeploy --appdir $A "${EXCL[@]}" \
  -e $A/usr/bin/ionospotter \
  -e $A/usr/bin/ionospotter-wsprd \
  -e $A/usr/bin/ionospotter-ft8d \
  -e $A/usr/bin/ionospotter-js8d \
  -e $A/usr/bin/ionospotter-jttyd \
  -l $A/usr/lib/libonnxruntime.so.1.21.0 \
  -d /pkg/ionospotter.desktop -i /pkg/ionospotter.svg \
  --custom-apprun /pkg/AppRun
ln -sf libonnxruntime.so.1.21.0 $A/usr/lib/libonnxruntime.so.1
# nothing of the list above may have slipped in (a dependency's dependency)
left=$(cd $A/usr/lib && shopt -s nullglob && for l in "${SYSTEM_LIBS[@]}"; do for f in $l; do echo "$f"; done; done)
if [[ -n $left ]]; then echo "inside.sh: system libraries in the AppDir: $left" >&2; exit 1; fi
echo "inside.sh: bundled: $(cd $A/usr/lib && ls | tr '\n' ' ')"
LINUXDEPLOY_OUTPUT_VERSION=$VERSION /build/linuxdeploy --appdir $A "${EXCL[@]}" --output appimage
mv IonoSpotter*-x86_64.AppImage "/out/ionospotter-$VERSION-x86_64.AppImage"
