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
  libglib2.0-dev libwebsockets-dev libfftw3-dev libcurl4-openssl-dev libsoup-3.0-dev \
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

cp /dl/linuxdeploy-x86_64.AppImage /build/linuxdeploy && chmod +x /build/linuxdeploy
/build/linuxdeploy --appdir $A \
  -e $A/usr/bin/ionospotter \
  -e $A/usr/bin/ionospotter-wsprd \
  -e $A/usr/bin/ionospotter-ft8d \
  -e $A/usr/bin/ionospotter-js8d \
  -e $A/usr/bin/ionospotter-jttyd \
  -l $A/usr/lib/libonnxruntime.so.1.21.0 \
  -d /pkg/ionospotter.desktop -i /pkg/ionospotter.svg
ln -sf libonnxruntime.so.1.21.0 $A/usr/lib/libonnxruntime.so.1
LINUXDEPLOY_OUTPUT_VERSION=$VERSION /build/linuxdeploy --appdir $A --output appimage
mv IonoSpotter*-x86_64.AppImage "/out/ionospotter-$VERSION-x86_64.AppImage"
