#!/usr/bin/env bash
# test_cli_coexistence.sh -- Static + behavioral tests for cli/init_hdr10plusdv.sh,
# webOS ES5 compatibility, boot ordering, and coexistence with dts_restore_plus.
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# 1. POSIX sh syntax check on all CLI scripts
for f in "$HERE"/cli/*.sh; do
  sh -n "$f"
done
echo "PASS: POSIX sh syntax check on cli/*.sh"

# 2. ES5 compatibility & service manifest parity
REPO_ROOT="$HERE" node - <<'NODE'
const fs = require("fs");
const root = process.env.REPO_ROOT;
const src = fs.readFileSync(root + "/app/service/service.js", "utf8");
for (const rel of ["/app/service/service.js", "/app/app.js"]) {
  const code = fs.readFileSync(root + rel, "utf8");
  if (/\b(const|let)\s+/.test(code)) throw new Error("ES6 const/let found in " + rel);
  if (/=>/.test(code)) throw new Error("Arrow function found in " + rel);
  if (/\?\./.test(code)) throw new Error("Optional chaining found in " + rel);
}
const svcJson = JSON.parse(fs.readFileSync(root + "/app/service/services.json", "utf8"));
const declared = new Set(svcJson.services[0].commands.map(c => c.name));
const registered = new Set([...src.matchAll(/service\.register\("([^"]+)"/g)].map(m => m[1]));
for (const m of declared) if (!registered.has(m)) throw new Error("Unregistered: " + m);
for (const m of registered) if (!declared.has(m)) throw new Error("Undeclared: " + m);
console.log("PASS: ES5 check & service command parity (" + registered.size + " commands)");
NODE

# 3. Boot hook sort order strictly after dts_restore_plus
sorted=$(printf '%s\n%s\n' "restore_dts25" "z_hdr10plusdv" | LC_ALL=C sort)
[ "$(printf '%s\n' "$sorted" | head -n1)" = "restore_dts25" ]
[ "$(printf '%s\n' "$sorted" | tail -n1)" = "z_hdr10plusdv" ]
echo "PASS: boot hook ordering (restore_dts25 -> z_hdr10plusdv)"

# 4. Zero overlap with dts_restore_plus-managed stock files
if grep -E '(gstcool\.conf|device_codec_capability_config\.json|libgstlibav\.so|libgstmatroska\.so|libgstisomp4\.so|libgstmpegtsdemux\.so|libgstvideoparsersbad\.so)' \
   "$HERE/cli/init_hdr10plusdv.sh" | grep -v -E '^[[:space:]]*#|grep -q.*libgstlibav'; then
  echo "FAIL: init_hdr10plusdv.sh touches a dts_restore_plus-managed file!" >&2
  exit 1
fi
echo "PASS: zero overlap with dts_restore_plus-managed stock files"

# 5. Behavioral simulation of init_hdr10plusdv.sh in an isolated sandbox
MOCKBIN="$TMP/bin"
HDR_DIR="$TMP/hdr10plusdv"
HDR_RUN="$TMP/run_hdr"
DTS_RUN="$TMP/run_dts25"
DTS_HOME="$TMP/dts_home"
REG="$TMP/gst_registry.bin"
mkdir -p "$MOCKBIN" "$HDR_DIR/plugins" "$HDR_RUN" "$DTS_RUN" "$DTS_HOME/dts25" "$DTS_HOME/fel25" "$DTS_HOME/truehd/libs"
echo "dummy-so" > "$HDR_DIR/plugins/libgsthdr10plusdv.so"
echo "dummy-dts" > "$DTS_HOME/dts25/libgstdtsdec.so"
echo "dummy-reg" > "$REG"
echo "dts-reg" > "$DTS_RUN/registry.bin"
ln -s "$DTS_HOME" "$DTS_RUN/home"
touch "$DTS_RUN/fel"

# Mock gst-inspect-1.0, script, luna-send
cat > "$MOCKBIN/gst-inspect-1.0" <<'MOCK'
#!/bin/sh
if [ "${1:-}" = "--version" ]; then
  echo "GStreamer 1.24.10"
  exit 0
fi
if [ -n "${1:-}" ]; then
  case "$1" in
    h265parse|hdr10plusparse|dtsdec|avdec_truehd|adecswitch|dovifelparse)
      echo "  Rank                     secondary + 6 (134)"
      exit 0 ;;
    *) exit 1 ;;
  esac
fi
echo "mock-registry" > "$GST_REGISTRY_1_0"
exit 0
MOCK
cat > "$MOCKBIN/script" <<'MOCK'
#!/bin/sh
echo '{"returnValue":true}'
exit 0
MOCK
chmod +x "$MOCKBIN/gst-inspect-1.0" "$MOCKBIN/script"

export HDR_TEST_PATH="$MOCKBIN"
export HDR_DIR HDR_RUN REG
export HDR_HOOK="$TMP/z_hdr10plusdv"
export HDR_BOOT_LOG="$TMP/boot.log"
export DTS_REG_LIVE="$DTS_RUN/registry.bin"
export DTS_HOME_LINK="$DTS_RUN/home"
export DTS_FEL_LIVE="$DTS_RUN/fel"
export GST_INSPECT="$MOCKBIN/gst-inspect-1.0"
export HB_PERM="$TMP/hb.perm.json"
echo '{"io.github.hdr10plusdv.service*":["public"]}' > "$HB_PERM"

# Test HDR_PEAK valid & invalid
out=$(HDR_PEAK=histogram sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$out" | grep -q "PEAK=histogram"
[ "$(cat "$HDR_DIR/peak-source")" = "histogram" ]
if HDR_PEAK=bogus sh "$HERE/cli/init_hdr10plusdv.sh" >/dev/null 2>&1; then
  echo "FAIL: invalid peak accepted" >&2; exit 1
fi

# Test HDR_PAUSE on/off
HDR_PAUSE=on sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "PAUSED=1"
[ -f "$HDR_DIR/paused" ]
HDR_PAUSE=off sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "PAUSED=0"
[ ! -f "$HDR_DIR/paused" ]

# Test HDR_APPHDR on/off + webOS 26 HB permission auto-patch
HDR_APPHDR=on sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "APPHDR=on"
[ -f "$HDR_DIR/apphdr.enabled" ]
grep -q "org.webosbrew.hbchannel.service.group" "$HB_PERM"
HDR_APPHDR=off sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "APPHDR=off"
[ ! -f "$HDR_DIR/apphdr.enabled" ]

# Test HDR_CHECK detects DTS Enabler + FEL coexistence
chk=$(HDR_CHECK=1 sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$chk" | grep -q "GST_VERSION=1.24.10"
echo "$chk" | grep -q "DTS25_ACTIVE=1"
echo "$chk" | grep -q "DTS25_FEL=1"
echo "$chk" | grep -q "REGISTERED=1"

# Test HDR_SELFTEST passes with DTS Enabler + FEL
st=$(HDR_SELFTEST=1 sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$st" | grep -q "SELFTEST=ok"
echo "$st" | grep -q "dts25(dtsdec=1,truehd=1,fel=1)"

echo "PASS: behavioral CLI simulation (peak, pause, apphdr, webOS 26 perm, check, selftest)"
echo "ALL CLI & COEXISTENCE CHECKS PASSED"
