#!/bin/sh
# install.sh -- CLI/SSH installer for webOS HDR10+ -> Dolby Vision Profile 8.1
# Coexists cleanly with josippapez/dts_restore_plus (DTS Enabler).
#
# Usage (as root on the TV):
#   sh install.sh [--apphdr] [--watcher] [--peak auto|maxscl|histogram|histogram99|luma]
set -e

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
HDR_DIR=/var/lib/webosbrew/hdr10plusdv
HDR_PLUGINS=$HDR_DIR/plugins
HDR_HOOK=/var/lib/webosbrew/init.d/z_hdr10plusdv

APPHDR=0
WATCHER=0
PEAK=""

while [ $# -gt 0 ]; do
  case "$1" in
    --apphdr) APPHDR=1 ;;
    --watcher) WATCHER=1 ;;
    --peak)
      [ $# -ge 2 ] || { echo "ERROR: --peak requires a value" >&2; exit 1; }
      shift
      PEAK="$1"
      ;;
    --help|-h)
      echo "Usage: sh install.sh [--apphdr] [--watcher] [--peak auto|maxscl|histogram|histogram99|luma]"
      exit 0
      ;;
    *) echo "Unknown option: $1" >&2; exit 1 ;;
  esac
  shift
done

if [ "$(id -u)" != 0 ]; then
  echo "ERROR: must run as root on the TV (via SSH)" >&2
  exit 1
fi

SO_SRC=""
if [ -s "$HERE/libgsthdr10plusdv.so" ]; then
  SO_SRC="$HERE/libgsthdr10plusdv.so"
elif [ -s "$HERE/../out/libgsthdr10plusdv.so" ]; then
  SO_SRC="$HERE/../out/libgsthdr10plusdv.so"
else
  echo "ERROR: libgsthdr10plusdv.so not found next to install.sh" >&2
  exit 1
fi

echo "=== Installing HDR10+ -> Dolby Vision Profile 8.1 ==="
mkdir -p "$HDR_PLUGINS" /var/lib/webosbrew/init.d
cp -f "$SO_SRC" "$HDR_PLUGINS/libgsthdr10plusdv.so.new"
chmod 755 "$HDR_PLUGINS/libgsthdr10plusdv.so.new"
mv -f "$HDR_PLUGINS/libgsthdr10plusdv.so.new" "$HDR_PLUGINS/libgsthdr10plusdv.so"

cp -f "$HERE/init_hdr10plusdv.sh" "$HDR_DIR/init_hdr10plusdv.sh.new"
chmod 755 "$HDR_DIR/init_hdr10plusdv.sh.new"
mv -f "$HDR_DIR/init_hdr10plusdv.sh.new" "$HDR_DIR/init_hdr10plusdv.sh"

ln -sf "$HDR_DIR/init_hdr10plusdv.sh" "$HDR_HOOK"

if [ -n "$PEAK" ]; then
  HDR_PEAK="$PEAK" sh "$HDR_DIR/init_hdr10plusdv.sh"
fi

if [ "$WATCHER" = 1 ]; then
  HDR_WATCHER=on sh "$HDR_DIR/init_hdr10plusdv.sh"
fi

if [ "$APPHDR" = 1 ]; then
  HDR_APPHDR=on sh "$HDR_DIR/init_hdr10plusdv.sh" || true
fi

sh "$HDR_DIR/init_hdr10plusdv.sh"
echo
echo "=== Running self-test ==="
HDR_SELFTEST=1 sh "$HDR_DIR/init_hdr10plusdv.sh"
echo
echo "Done! Play an HDR10+ HEVC file in Media Player, Plex, Stremio, Moonfin, or Jellyfin."
echo "Check live detections anytime with: cat /run/hdr10plusdv/plugin.log"
echo "To remove cleanly: sh $HERE/uninstall.sh"
