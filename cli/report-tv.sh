#!/bin/sh
# report-tv.sh -- Read-only diagnostic report for LG webOS 25/26 HDR10+ -> DV.
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH

echo "=== Identity ==="
cat /var/run/nyx/device_info.json 2>/dev/null || true
echo
uname -a
echo "GStreamer: $(GST_REGISTRY_FORK=no /usr/bin/gst-inspect-1.0 --version 2>/dev/null | head -n2 | tr '\n' ' ')"

echo; echo "=== Status ==="
if [ -x /var/lib/webosbrew/hdr10plusdv/init_hdr10plusdv.sh ]; then
  HDR_CHECK=1 sh /var/lib/webosbrew/hdr10plusdv/init_hdr10plusdv.sh
else
  echo "NOT_INSTALLED"
fi

echo; echo "=== Registry Mounts ==="
grep gst_1_0_registry /proc/mounts 2>/dev/null || echo "(no registry bind mount)"

echo; echo "=== Parser Ranks ==="
for el in h265parse hdr10plusparse dovifelparse; do
  r=$(GST_REGISTRY_FORK=no /usr/bin/gst-inspect-1.0 "$el" 2>/dev/null | grep -m1 'Rank' | tr -s ' ')
  echo "  $el: ${r:-not registered}"
done

echo; echo "=== Plugin Log (last 30 lines) ==="
tail -n 30 /run/hdr10plusdv/plugin.log 2>/dev/null || echo "(no plugin log yet)"

echo; echo "=== Boot Log (last 30 lines) ==="
tail -n 30 /tmp/hdr10plusdv.log 2>/dev/null || echo "(no boot log yet)"
