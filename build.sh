#!/usr/bin/env bash
#
# build.sh -- Reproducible cross-build of libgsthdr10plusdv.so (hdr10plusparse)
# for rooted LG webOS 25 & webOS 26 TVs (C5, G5, C4, G4, C3, G3, C2, G2, etc.).
#
# Target ABI (matching LG C5 webOS 25/26 & dts_restore_plus):
#   ELF32 ARM, EABI5 soft-float calls (e_flags 0x05000200) with VFPv3 + NEON,
#   glibc <= 2.35, GStreamer 1.24 (built against Debian 12 bookworm 1.22 headers).
#
# Output in ./out/:
#   libgsthdr10plusdv.so   ARM EABI5 soft-float GStreamer plugin
#   BUILD-REPORT.txt       ELF header, NEEDED, max GLIBC, exports, qemu-arm tests
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$HERE/out}"
GLIBC_CEILING=2.35
APP_VERSION="$(sed -n 's/.*"version"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$HERE/app/appinfo.json" | head -n1)"
PLUGIN_VERSION="${APP_VERSION:-1.0.0}-webos"
mkdir -p "$OUT"

if command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
  OCI=docker
elif command -v podman >/dev/null 2>&1; then
  OCI=podman
else
  echo "ERROR: need a running docker or podman daemon" >&2
  exit 1
fi

$OCI run --rm -i \
  -v "$HERE/src":/plugin:ro \
  -v "$HERE/test":/test:ro \
  -v "$OUT":/out \
  -e GLIBC_CEILING="$GLIBC_CEILING" \
  -e PLUGIN_VERSION="$PLUGIN_VERSION" \
  debian:12-slim /bin/bash -euo pipefail -s <<'CONTAINER_EOF'
export DEBIAN_FRONTEND=noninteractive
SNAPSHOT=20250601T000000Z
rm -f /etc/apt/sources.list.d/debian.sources
printf 'deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/%s bookworm main\n' "$SNAPSHOT" > /etc/apt/sources.list
printf 'Package: *\nPin: origin "snapshot.debian.org"\nPin-Priority: 1001\n' > /etc/apt/preferences.d/snapshot
dpkg --add-architecture armel
apt-get -o Acquire::Retries=5 update -qq
apt-get -o Acquire::Retries=5 -y -qq --allow-downgrades dist-upgrade >/dev/null
apt-get -o Acquire::Retries=5 install -y -qq --no-install-recommends \
  gcc-arm-linux-gnueabi binutils pkg-config qemu-user \
  libgstreamer1.0-dev:armel libglib2.0-dev:armel gstreamer1.0-plugins-bad:armel >/dev/null
cd /tmp
apt-get -o Acquire::Retries=5 download -qq gstreamer1.0-tools:armel >/dev/null 2>&1
dpkg-deb -x gstreamer1.0-tools_*_armel.deb /tmp/tools

R=/out/BUILD-REPORT.txt
exec > >(tee "$R") 2>&1
TEE=$!
trap 'exec >&- 2>&-; wait $TEE' EXIT

export PKG_CONFIG_LIBDIR=/usr/lib/arm-linux-gnueabi/pkgconfig:/usr/share/pkgconfig
so=/out/libgsthdr10plusdv.so

echo "=== hdr10plusparse $PLUGIN_VERSION for LG webOS 25 & 26 (GStreamer 1.24, armel soft-float) ==="
echo "toolchain: $(arm-linux-gnueabi-gcc --version | head -1)"
echo "gstreamer headers: $(pkg-config --modversion gstreamer-1.0), glib $(pkg-config --modversion glib-2.0)"

arm-linux-gnueabi-gcc -march=armv7-a -mfloat-abi=softfp -mfpu=neon -shared -fPIC -O2 -std=gnu11 \
  -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Werror -fvisibility=hidden \
  -ffile-prefix-map=/plugin=. \
  -DVERSION="\"$PLUGIN_VERSION\"" \
  -DPACKAGE='"webos-hdr10plus-dv"' \
  -DGST_PACKAGE_NAME='"webOS HDR10+ to Dolby Vision"' \
  -DGST_PACKAGE_ORIGIN='"https://github.com/webos-hdr10plus-dv"' \
  -I/plugin -o "$so" /plugin/gsthdr10plusdv.c /plugin/hdr10plus_rpu.c \
  $(pkg-config --cflags --libs gstreamer-1.0) -lm -Wl,--no-undefined -Wl,--as-needed

arm-linux-gnueabi-strip --strip-unneeded "$so"

echo; echo "=== ELF header (must be ARM, 0x5000200 soft-float calls) ==="
arm-linux-gnueabi-readelf -h "$so" | grep -E "Class|Machine|Flags"
flags=$(arm-linux-gnueabi-readelf -h "$so" | sed -n 's/.*Flags: *\(0x[0-9a-f]*\).*/\1/p')
[ "$flags" = 0x5000200 ] || { echo "ERROR: unexpected e_flags $flags"; exit 1; }

echo; echo "=== dynamic section (no RPATH/RUNPATH) ==="
arm-linux-gnueabi-readelf -d "$so" | grep -E "NEEDED|RPATH|RUNPATH" || true
if arm-linux-gnueabi-readelf -d "$so" | grep -qE "RPATH|RUNPATH"; then echo "ERROR: rpath"; exit 1; fi

echo; echo "=== GLIBC symbol versions (max must be <= $GLIBC_CEILING) ==="
arm-linux-gnueabi-objdump -T "$so" | grep -oE "GLIBC_[0-9.]+" | sort -V | uniq -c
max=$(arm-linux-gnueabi-objdump -T "$so" | grep -oE "GLIBC_[0-9.]+" | sed 's/GLIBC_//' | sort -V | tail -1)
[ "$(printf '%s\n%s\n' "$max" "$GLIBC_CEILING" | sort -V | tail -1)" = "$GLIBC_CEILING" ] \
  || { echo "ERROR: needs GLIBC_$max > $GLIBC_CEILING"; exit 1; }

echo; echo "=== exported symbols (must be exactly 2: gst_plugin_hdr10plusdv_*) ==="
arm-linux-gnueabi-nm -D --defined-only "$so" | awk '{print $3}' | sort
[ "$(arm-linux-gnueabi-nm -D --defined-only "$so" | wc -l)" = 2 ] || { echo "ERROR: unexpected exports"; exit 1; }

echo; sha256sum "$so"; stat -c '%s bytes' "$so"

echo; echo "=== registration (armel gst-inspect in qemu-arm) ==="
L=/usr/lib/arm-linux-gnueabi
mkdir -p /tmp/core
cp "$L"/gstreamer-1.0/libgstcoreelements.so "$L"/gstreamer-1.0/libgstvideoparsersbad.so /tmp/core/
export QEMU_LD_PREFIX=/usr/arm-linux-gnueabi LD_LIBRARY_PATH=$L:/lib/arm-linux-gnueabi
export GST_PLUGIN_SYSTEM_PATH=/tmp/core GST_PLUGIN_PATH=/out GST_REGISTRY=/tmp/r.bin GST_REGISTRY_FORK=no G_DEBUG=fatal-criticals

qemu-arm /tmp/tools/usr/bin/gst-inspect-1.0 hdr10plusparse > /tmp/i.txt || { echo "ERROR: hdr10plusparse does not register"; exit 1; }
grep -E "Rank|Long-name|Klass|Version" /tmp/i.txt
grep -q "secondary + 6" /tmp/i.txt || { echo "ERROR: unexpected rank"; exit 1; }

echo; echo "=== ARM end-to-end GStreamer pipeline test in qemu-arm ==="
arm-linux-gnueabi-gcc -march=armv7-a -mfloat-abi=softfp -mfpu=neon -O2 -std=gnu11 \
  -Wall -Wextra -Werror -I/plugin \
  /test/test_gst_pipeline.c /plugin/hdr10plus_rpu.c \
  $(pkg-config --cflags --libs gstreamer-1.0) -lm -o /tmp/test_gst_pipeline
qemu-arm /tmp/test_gst_pipeline

echo; echo "OK"
CONTAINER_EOF
echo "Build complete: $OUT/libgsthdr10plusdv.so"
