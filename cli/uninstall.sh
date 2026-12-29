#!/bin/sh
# uninstall.sh -- Cleanly removes HDR10+ -> Dolby Vision without disturbing dts_restore_plus.
set -e

if [ "$(id -u)" != 0 ]; then
  echo "ERROR: must run as root on the TV" >&2
  exit 1
fi

INIT=/var/lib/webosbrew/hdr10plusdv/init_hdr10plusdv.sh
if [ -x "$INIT" ]; then
  HDR_UNINSTALL=1 sh "$INIT"
else
  rm -f /var/lib/webosbrew/init.d/z_hdr10plusdv
  rm -rf /var/lib/webosbrew/hdr10plusdv /run/hdr10plusdv
  echo "UNINSTALLED=1"
fi
echo "HDR10+ -> Dolby Vision removed. (If DTS Enabler is installed, it remains active.)"
