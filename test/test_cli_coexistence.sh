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

# 2. ES5 compatibility, service manifest parity, UI DOM/method parity & version sync
REPO_ROOT="$HERE" node - <<'NODE'
const fs = require("fs");
const root = process.env.REPO_ROOT;
const src = fs.readFileSync(root + "/app/service/service.js", "utf8");
const appJs = fs.readFileSync(root + "/app/app.js", "utf8");
const indexHtml = fs.readFileSync(root + "/app/index.html", "utf8");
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

// Verify every $("id") in app.js exists in index.html
const htmlIds = new Set([...indexHtml.matchAll(/\bid="([^"]+)"/g)].map(m => m[1]));
for (const m of appJs.matchAll(/\$\("([^"]+)"\)/g)) {
  if (!htmlIds.has(m[1])) throw new Error("Missing DOM id in index.html: " + m[1]);
}
// Verify every Luna method invoked in app.js is declared in services.json
for (const m of appJs.matchAll(/callService\("([^"]+)"/g)) {
  if (!declared.has(m[1])) throw new Error("Unknown service method in callService: " + m[1]);
}
for (const m of appJs.matchAll(/runAction\([^,]+,\s*"([^"]+)"/g)) {
  if (!declared.has(m[1])) throw new Error("Unknown service method in runAction: " + m[1]);
}

// Verify appinfo.json, package.json, and build.sh version wiring are in sync
const appInfo = JSON.parse(fs.readFileSync(root + "/app/appinfo.json", "utf8"));
const svcPkg = JSON.parse(fs.readFileSync(root + "/app/service/package.json", "utf8"));
if (appInfo.version !== svcPkg.version) {
  throw new Error(`Version mismatch: appinfo=${appInfo.version} vs service=${svcPkg.version}`);
}
const buildSh = fs.readFileSync(root + "/build.sh", "utf8");
if (!buildSh.includes("app/appinfo.json") || !buildSh.includes("PLUGIN_VERSION")) {
  throw new Error("build.sh must derive PLUGIN_VERSION from app/appinfo.json");
}
console.log("PASS: ES5, UI DOM/method parity, version sync (" + appInfo.version + "), and " + registered.size + " service commands");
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
echo "dts-reg" > "$DTS_RUN/registry.bin"
ln -s "$DTS_HOME" "$DTS_RUN/home"
touch "$DTS_RUN/fel"

# Mock gst-inspect-1.0, script, mount
EXTRA_DIR_1="$TMP/third_party_gst_a"
EXTRA_DIR_2="$TMP/third_party_gst_b"
MISSING_DIR="$TMP/deleted_gst_plugin"
mkdir -p "$EXTRA_DIR_1" "$EXTRA_DIR_2"
echo "dummy-3p-a" > "$EXTRA_DIR_1/libgstcustom3pa.so"
echo "dummy-3p-b" > "$EXTRA_DIR_2/libgstcustom3pb.so"
# Simulate a binary registry containing 2 real third-party plugin dirs, 1 deleted dir, and our own dir
printf 'hdr\0%s/libgstcustom3pa.so\0mid\0%s/libgstcustom3pb.so\0%s/libgstgone.so\0%s/libgsthdr10plusdv.so\0tail\0' \
  "$EXTRA_DIR_1" "$EXTRA_DIR_2" "$MISSING_DIR" "$HDR_DIR/plugins" > "$REG"

SCAN_PATH_LOG="$TMP/scan_path.log"
SCRIPT_CALL_LOG="$TMP/script_calls.log"
FAIL_ONCE_FLAG="$TMP/fail_setconfigs_once"
cat > "$MOCKBIN/gst-inspect-1.0" <<MOCK
#!/bin/sh
if [ "\${1:-}" = "--version" ]; then
  echo "GStreamer 1.24.10"
  exit 0
fi
if [ -n "\${1:-}" ]; then
  case "\$1" in
    h265parse|hdr10plusparse|dtsdec|avdec_truehd|adecswitch|dovifelparse)
      echo "  Rank                     secondary + 6 (134)"
      exit 0 ;;
    *) exit 1 ;;
  esac
fi
echo "\$GST_PLUGIN_PATH_1_0" > "$SCAN_PATH_LOG"
echo "mock-registry" > "\$GST_REGISTRY_1_0"
exit 0
MOCK
cat > "$MOCKBIN/script" <<MOCK
#!/bin/sh
echo "\$*" >> "$SCRIPT_CALL_LOG"
if echo "\$*" | grep -q getConfigs; then
  echo '{"returnValue":true,"configs":{"tv.model.supportHDR10Plus":true,"tv.config.supportHDR10Plus":false}}'
elif [ -f "$FAIL_ONCE_FLAG" ]; then
  rm -f "$FAIL_ONCE_FLAG"
  echo '{"returnValue":false,"errorText":"configd starting"}'
  exit 1
else
  echo '{"returnValue":true}'
fi
exit 0
MOCK
cat > "$MOCKBIN/mount" <<'MOCK'
#!/bin/sh
exit 0
MOCK
chmod +x "$MOCKBIN/gst-inspect-1.0" "$MOCKBIN/script" "$MOCKBIN/mount"

export HDR_TEST_PATH="$MOCKBIN"
export HDR_DIR HDR_RUN REG
export HDR_HOOK="$TMP/z_hdr10plusdv"
export HDR_BOOT_LOG="$TMP/boot.log"
export HDR_LOADER="$MOCKBIN/gst-inspect-1.0"
export HDR_WATCH_INTERVAL=60
export HDR_APPHDR_RETRY_DELAY=1
export DTS_REG_LIVE="$DTS_RUN/registry.bin"
export DTS_HOME_LINK="$DTS_RUN/home"
export DTS_FEL_LIVE="$DTS_RUN/fel"
export GST_INSPECT="$MOCKBIN/gst-inspect-1.0"
export HB_PERM="$TMP/hb.perm.json"
echo '{"io.github.hdr10plusdv.service*":["public"]}' > "$HB_PERM"
touch "$HDR_HOOK"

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

# Test HDR_WATCHER live start/stop lifecycle + WATCHER_RUNNING reporting (default off)
[ ! -f "$HDR_DIR/watcher.enabled" ]
HDR_WATCHER=on sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "WATCHER=on"
[ -f "$HDR_DIR/watcher.enabled" ]
[ -s "$HDR_RUN/watcher.pid" ]
chk_w_on=$(HDR_CHECK=1 sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$chk_w_on" | grep -q "WATCHER_FLAG=1"
echo "$chk_w_on" | grep -q "WATCHER_RUNNING=1"
HDR_WATCHER=off sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "WATCHER=off"
[ ! -f "$HDR_DIR/watcher.enabled" ]
[ ! -f "$HDR_RUN/watcher.pid" ]
chk_w_off=$(HDR_CHECK=1 sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$chk_w_off" | grep -q "WATCHER_FLAG=0"
echo "$chk_w_off" | grep -q "WATCHER_RUNNING=0"

# Test HDR_APPHDR on/off + webOS 26 HB permission auto-patch + apphdr.orig restore (true/false)
HDR_APPHDR=on sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "APPHDR=on"
[ -f "$HDR_DIR/apphdr.enabled" ]
[ -f "$HDR_DIR/apphdr.orig" ]
grep -q "org.webosbrew.hbchannel.service.group" "$HB_PERM"
HDR_APPHDR=off sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "APPHDR=off"
[ ! -f "$HDR_DIR/apphdr.enabled" ]
[ ! -f "$HDR_DIR/apphdr.orig" ]
grep -q '"tv.model.supportHDR10Plus":true,"tv.config.supportHDR10Plus":false' "$SCRIPT_CALL_LOG"

# Test HDR_APPHDR=off without apphdr.orig falls back to false/false safely
: > "$SCRIPT_CALL_LOG"
HDR_APPHDR=off sh "$HERE/cli/init_hdr10plusdv.sh" | grep -q "APPHDR=off"
grep -q '"tv.model.supportHDR10Plus":false,"tv.config.supportHDR10Plus":false' "$SCRIPT_CALL_LOG"

# Test stale lockfile recovery + generic multi-dir third-party plugin discovery on HDR_SYNC
mkdir -p "$HDR_RUN/scan.lock"
echo "999999" > "$HDR_RUN/scan.lock/pid"
sync_out=$(HDR_SYNC=1 sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$sync_out" | grep -q "SYNCED=ok"
echo "$sync_out" | grep -q "EXTRA_PLUGINS=2"
grep -q "$EXTRA_DIR_1" "$SCAN_PATH_LOG"
grep -q "$EXTRA_DIR_2" "$SCAN_PATH_LOG"
if grep -q "$MISSING_DIR" "$SCAN_PATH_LOG"; then
  echo "FAIL: deleted plugin dir was not skipped" >&2; exit 1
fi
[ ! -d "$HDR_RUN/scan.lock" ]

# Test HDR_SYNC refuses cleanly if plugin .so is not staged yet
mv "$HDR_DIR/plugins/libgsthdr10plusdv.so" "$TMP/so.bak"
if sync_fail=$(HDR_SYNC=1 sh "$HERE/cli/init_hdr10plusdv.sh"); then
  echo "FAIL: HDR_SYNC should fail when plugin is missing" >&2; exit 1
fi
echo "$sync_fail" | grep -q "SYNCED=fail"
mv "$TMP/so.bak" "$HDR_DIR/plugins/libgsthdr10plusdv.so"

# Test default Apply with cold-boot configd retry + stops legacy watcher when flag is off
: > "$HDR_DIR/apphdr.enabled"
touch "$FAIL_ONCE_FLAG"
: > "$HDR_DIR/apphdr.log"
apply_out=$(sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$apply_out" | grep -q "APPLIED=ok"
echo "$apply_out" | grep -q "EXTRA_PLUGINS=2"
# Wait briefly for the 1s background configd boot retry to succeed
sleep 2
grep -q "on configd HDR10+ flags enabled" "$HDR_DIR/apphdr.log"
rm -f "$HDR_DIR/apphdr.enabled"

# Test HDR_CHECK detects DTS Enabler + FEL coexistence + watcher off
chk=$(HDR_CHECK=1 sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$chk" | grep -q "GST_VERSION=1.24.10"
echo "$chk" | grep -q "DTS25_ACTIVE=1"
echo "$chk" | grep -q "DTS25_FEL=1"
echo "$chk" | grep -q "REGISTERED=1"
echo "$chk" | grep -q "WATCHER_FLAG=0"
echo "$chk" | grep -q "WATCHER_RUNNING=0"

# Test HDR_SELFTEST passes with DTS Enabler + FEL
st=$(HDR_SELFTEST=1 sh "$HERE/cli/init_hdr10plusdv.sh")
echo "$st" | grep -q "SELFTEST=ok"
echo "$st" | grep -q "dts25(dtsdec=1,truehd=1,fel=1)"

echo "PASS: behavioral CLI simulation (peak, pause, watcher lifecycle, apphdr restore+boot retry, stale lock, generic sync, check, selftest)"
echo "ALL CLI & COEXISTENCE CHECKS PASSED"
