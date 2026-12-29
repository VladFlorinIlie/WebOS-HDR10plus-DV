#!/bin/sh
# init_hdr10plusdv.sh -- Boot hook & control script for HDR10+ -> Dolby Vision P8.1
# on rooted LG webOS 25 & webOS 26 TVs (e.g. LG C5).
#
# Designed to coexist cleanly with josippapez/dts_restore_plus (DTS Enabler):
#   - Never modifies /etc/gst/gstcool.conf, device_codec_capability_config.json,
#     or any stock GStreamer .so file.
#   - Never overwrites /mnt/flash/data/gst_1_0_registry.arm.bin on flash; always
#     bind-mounts a generated registry from /run/hdr10plusdv/registry.bin.
#   - Automatically detects an active dts_restore_plus installation (app or CLI)
#     and includes its plugin paths, TrueHD libs, and FEL plugin in the merged
#     registry scan, verifying both plugins survive before mounting.
#   - Runs a lightweight watcher so if DTS Enabler rebuilds its registry after
#     a setting toggle or update, HDR10+ automatically re-merges on top.
#
# Modes (env vars):
#   (default)           Apply / merge registry (starts watcher only if opted in)
#   HDR_CHECK=1         Read-only preflight / status probe
#   HDR_SYNC=1          Manual resync: re-discover active plugins & rebuild merged registry
#   HDR_WATCHER=on|off  Enable or disable the optional background auto-resync watcher (default: off)
#   HDR_DISABLE=1       Stop watcher, detach our registry bind (restoring dts25 if active)
#   HDR_UNINSTALL=1     Disable + restore app-hdr configd + remove hook & state
#   HDR_APPHDR=on|off   Toggle "Advertise HDR10+ to apps" configd override
#   HDR_PEAK=<mode>     Set peak brightness source (auto|maxscl|histogram|histogram99|luma)
#   HDR_PAUSE=on|off    Pause/resume conversion without unmounting registry
#   HDR_SELFTEST=1      Verify hdr10plusparse registration and coexistence

PATH=${HDR_TEST_PATH:+${HDR_TEST_PATH}:}/usr/sbin:/usr/bin:/sbin:/bin
export PATH

HDR_DIR=${HDR_DIR:-/var/lib/webosbrew/hdr10plusdv}
HDR_PLUGINS=$HDR_DIR/plugins
HDR_SO=$HDR_PLUGINS/libgsthdr10plusdv.so
HDR_INIT=$HDR_DIR/init_hdr10plusdv.sh
HDR_HOOK=${HDR_HOOK:-/var/lib/webosbrew/init.d/z_hdr10plusdv}
HDR_PAUSED=$HDR_DIR/paused
HDR_PEAK_FILE=$HDR_DIR/peak-source
HDR_WATCHER_FLAG=$HDR_DIR/watcher.enabled
HDR_APPHDR_FLAG=$HDR_DIR/apphdr.enabled
HDR_APPHDR_LAST=$HDR_DIR/apphdr.last
HDR_APPHDR_LOG=$HDR_DIR/apphdr.log
HDR_APPHDR_ORIG=$HDR_DIR/apphdr.orig

HDR_RUN=${HDR_RUN:-/run/hdr10plusdv}
HDR_REG_LIVE=$HDR_RUN/registry.bin
HDR_REG_NEW=$HDR_RUN/registry.new
HDR_LOCK=$HDR_RUN/scan.lock
HDR_WATCH_PID=$HDR_RUN/watcher.pid
HDR_WATCH_GEN=$HDR_RUN/watcher.gen
HDR_WATCH_INTERVAL=${HDR_WATCH_INTERVAL:-15}
HDR_PLUGIN_LOG=$HDR_RUN/plugin.log
HDR_BOOT_LOG=${HDR_BOOT_LOG:-/tmp/hdr10plusdv.log}

REG=${REG:-/mnt/flash/data/gst_1_0_registry.arm.bin}
DTS_REG_LIVE=${DTS_REG_LIVE:-/run/dts25/registry.bin}
DTS_HOME_LINK=${DTS_HOME_LINK:-/run/dts25/home}
DTS_FEL_LIVE=${DTS_FEL_LIVE:-/run/dts25/fel}
DTS_APP_INSTALLED=${DTS_APP_INSTALLED:-/media/developer/apps/usr/palm/applications/io.github.josippapez.dtsenabler/installed}
GST_INSPECT=${GST_INSPECT:-/usr/bin/gst-inspect-1.0}
HDR_LOADER=${HDR_LOADER:-/lib/ld-linux.so.3}

HB_GROUP=org.webosbrew.hbchannel.service.group
HB_PERM=${HB_PERM:-/var/luna-service2-dev/client-permissions.d/io.github.hdr10plusdv.service.service.json}

hdr_log() {
  echo "[hdr10plusdv $(date '+%Y-%m-%d %H:%M:%S')] $*" >> "$HDR_BOOT_LOG" 2>&1
}

hdr_toast() {
  timeout 3 luna-send -n 1 luna://com.webos.notification/createToast \
    "{\"message\":\"$1\"}" >/dev/null 2>&1 || true
}

hdr_realpath() {
  realpath "$1" 2>/dev/null || readlink -f "$1" 2>/dev/null || echo "$1"
}

hdr_bound() {
  rp=$(hdr_realpath "$1")
  if grep -q " $rp " /proc/mounts 2>/dev/null; then echo 1; else echo 0; fi
}

hdr_is_our_reg_mounted() {
  [ -f "$HDR_REG_LIVE" ] || return 1
  [ "$(hdr_bound "$REG")" = 1 ] || return 1
  i1=$(stat -Lc '%d:%i' "$REG" 2>/dev/null) || return 1
  i2=$(stat -Lc '%d:%i' "$HDR_REG_LIVE" 2>/dev/null) || return 1
  [ -n "$i1" ] && [ "$i1" = "$i2" ]
}

hdr_gst_sys_path() {
  v=$(cat /etc/systemd/system.conf /etc/systemd/system.conf.d/*.conf 2>/dev/null |
    sed -n 's/^DefaultEnvironment=GST_PLUGIN_PATH_1_0=\([^ "]*\).*/\1/p' | tail -n 1)
  echo "${v:-/usr/lib/gstreamer-1.0:/mnt/lg/res/lglib/gstreamer-1.0}"
}

hdr_gst_version() {
  GST_REGISTRY_FORK=no "$GST_INSPECT" --version 2>/dev/null |
    sed -n 's/^GStreamer \([0-9][0-9.]*\).*/\1/p' | head -n 1
}

hdr_detect_dts25() {
  DTS_ACTIVE=0
  DTS_HOME=""
  DTS_FEL=0

  # Detect whether dts_restore_plus is currently active on this boot.
  if [ -f "$DTS_REG_LIVE" ] || grep -q " /usr/lib/gstreamer-1.0/libgstlibav.so " /proc/mounts 2>/dev/null; then
    DTS_ACTIVE=1
  fi
  [ "$DTS_ACTIVE" = 1 ] || return 0

  if [ -d "$DTS_HOME_LINK" ]; then
    DTS_HOME=$(hdr_realpath "$DTS_HOME_LINK")
  elif [ -d "$DTS_APP_INSTALLED/dts25" ]; then
    DTS_HOME=$DTS_APP_INSTALLED
  elif [ -d /var/lib/webosbrew/dts25 ]; then
    DTS_HOME=/var/lib/webosbrew
  fi

  if [ -e "$DTS_FEL_LIVE" ] && [ -d "$DTS_HOME/fel25" ]; then
    DTS_FEL=1
  fi
}

hdr_hb_permission() {
  [ -f "$HB_PERM" ] || return 0
  grep -q "$HB_GROUP" "$HB_PERM" 2>/dev/null && return 0
  if grep -Eqx '\{"io\.github\.hdr10plusdv\.service\*":\[[^]]*\]\}' "$HB_PERM" 2>/dev/null; then
    sed -i "s/\]}\$/,\"$HB_GROUP\"]}/" "$HB_PERM" 2>/dev/null
    if grep -q "$HB_GROUP" "$HB_PERM" 2>/dev/null; then
      /usr/sbin/ls-control scan-services >/dev/null 2>&1 || true
      hdr_log "hb-permission: added $HB_GROUP to $HB_PERM"
    fi
  fi
}

hdr_refresh_media_workers() (
  for pid in $(pidof starfish-media-pipeline 2>/dev/null); do
    case "$pid" in *[!0-9]*|'') continue ;; esac
    pdir=/proc/$pid
    pstart=$(awk '{ sub(/^.*\) /, ""); print $20 }' "$pdir/stat" 2>/dev/null)
    [ -n "$pstart" ] || continue
    pcmd=$(tr '\000' ' ' 2>/dev/null < "$pdir/cmdline")
    case "$pcmd" in '/usr/sbin/starfish-media-pipeline pipeline_process '*) ;; *) continue ;; esac
    for chk in 1 2; do
      active=$(timeout 3 luna-send -n 1 luna://com.webos.media/getActivePipelines '{}' 2>/dev/null) || exit 0
      active=$(printf '%s' "$active" | tr -d '[:space:]')
      case "$active" in
        '[]') continue ;;
        *"\"pid\":$pid"[,}]*) continue 2 ;;
        '[{'*'"type":"'*'}]') ;;
        *) exit 0 ;;
      esac
      [ "$(printf '%s' "$active" | grep -o '"mediaState":' | wc -l)" -le \
        "$(printf '%s' "$active" | grep -o '"pid":' | wc -l)" ] || exit 0
    done
    [ "$(awk '{ sub(/^.*\) /, ""); print $20 }' "$pdir/stat" 2>/dev/null)" = "$pstart" ] || continue
    if kill -TERM "$pid" 2>/dev/null; then
      hdr_log "media pool: retired idle worker $pid"
    fi
  done
)

hdr_watcher_is_running() {
  [ -f "$HDR_WATCH_PID" ] || return 1
  wpid=$(cat "$HDR_WATCH_PID" 2>/dev/null)
  case "$wpid" in
    ''|*[!0-9]*) return 1 ;;
  esac
  [ -d "/proc/$wpid" ] && grep -q hdr10plusdv "/proc/$wpid/cmdline" 2>/dev/null
}

hdr_watcher_stop() {
  rm -f "$HDR_WATCH_GEN"
  if [ -f "$HDR_WATCH_PID" ]; then
    wpid=$(cat "$HDR_WATCH_PID" 2>/dev/null)
    case "$wpid" in
      ''|*[!0-9]*) ;;
      *)
        if [ -d "/proc/$wpid" ] && grep -q hdr10plusdv "/proc/$wpid/cmdline" 2>/dev/null; then
          kill "$wpid" 2>/dev/null || true
        fi
        ;;
    esac
    rm -f "$HDR_WATCH_PID"
  fi
}

hdr_lock_acquire() {
  mkdir -p "$HDR_RUN" || { hdr_log "ERROR: cannot create $HDR_RUN"; return 1; }
  tries=0
  while ! mkdir "$HDR_LOCK" 2>/dev/null; do
    lpid=$(cat "$HDR_LOCK/pid" 2>/dev/null)
    case "$lpid" in
      ''|*[!0-9]*)
        if [ "$tries" -ge 2 ]; then
          rm -rf "$HDR_LOCK" 2>/dev/null || true
          continue
        fi
        ;;
      *)
        if [ ! -d "/proc/$lpid" ]; then
          rm -rf "$HDR_LOCK" 2>/dev/null || true
          continue
        fi
        ;;
    esac
    tries=$((tries + 1))
    if [ "$tries" -ge 20 ]; then
      hdr_log "ERROR: timed out waiting for registry lock $HDR_LOCK (pid=${lpid:-unknown})"
      return 1
    fi
    sleep 1
  done
  echo $$ > "$HDR_LOCK/pid" 2>/dev/null || true
  return 0
}

hdr_lock_release() {
  rm -rf "$HDR_LOCK" 2>/dev/null || true
}

hdr_path_contains() {
  case ":$1:" in
    *":$2:"*) return 0 ;;
    *) return 1 ;;
  esac
}

# Discover any third-party GStreamer plugin directories referenced in the
# currently active registry ($REG) so non-stock plugins beyond dts_restore_plus
# are also preserved across Apply / Resync.
hdr_collect_extra_plugin_dirs() {
  EXTRA_PLUGINS=0
  [ -r "$REG" ] || return 0
  hdr_real_plugins=$(hdr_realpath "$HDR_PLUGINS")
  extra_dirs=$(LC_ALL=C tr -c 'A-Za-z0-9._/@+-' '\n' < "$REG" 2>/dev/null |
    grep -E '^/.+/lib[^/]+\.so$' | sed 's|/[^/]*$||' | sort -u)
  [ -n "$extra_dirs" ] || return 0
  for d in $extra_dirs; do
    [ -d "$d" ] || continue
    case "$d" in
      /lib|/usr/lib|/lib/*-linux-*|/usr/lib/*-linux-*) continue ;;
    esac
    rp=$(hdr_realpath "$d")
    [ "$d" = "$HDR_PLUGINS" ] || [ "$rp" = "$hdr_real_plugins" ] && continue
    hdr_path_contains "$scan_path" "$d" && continue
    hdr_path_contains "$scan_path" "$rp" && continue
    scan_path="$scan_path:$d"
    EXTRA_PLUGINS=$((EXTRA_PLUGINS + 1))
    hdr_log "discovered extra plugin dir from live registry: $d"
  done
}

_hdr_scan_and_bind_locked() {
  mkdir -p "$HDR_RUN" || { hdr_log "ERROR: cannot create $HDR_RUN"; return 1; }
  chmod 755 "$HDR_RUN" 2>/dev/null || true
  # Ensure plugin log is a regular file writable by non-root media pipeline workers.
  [ -L "$HDR_PLUGIN_LOG" ] && rm -f "$HDR_PLUGIN_LOG"
  touch "$HDR_PLUGIN_LOG" 2>/dev/null && chmod 666 "$HDR_PLUGIN_LOG" 2>/dev/null || true

  if [ ! -s "$HDR_SO" ]; then
    hdr_log "ERROR: $HDR_SO not found"
    return 1
  fi

  hdr_detect_dts25

  scan_path="$(hdr_gst_sys_path)"
  scan_ld=""
  if [ "$DTS_ACTIVE" = 1 ] && [ -n "$DTS_HOME" ]; then
    [ -d "$DTS_HOME/dts25" ] && scan_path="$scan_path:$DTS_HOME/dts25"
    [ "$DTS_FEL" = 1 ] && [ -d "$DTS_HOME/fel25" ] && scan_path="$scan_path:$DTS_HOME/fel25"
    if [ -d "$DTS_HOME/truehd/libs" ]; then
      scan_ld="$DTS_HOME/truehd/libs"
      [ -d "$DTS_HOME/dts25/libs" ] && scan_ld="$scan_ld:$DTS_HOME/dts25/libs"
    fi
  fi
  hdr_collect_extra_plugin_dirs
  scan_path="$scan_path:$HDR_PLUGINS"

  rm -f "$HDR_REG_NEW"
  if [ -n "$scan_ld" ]; then
    LD_LIBRARY_PATH="$scan_ld" \
    GST_REGISTRY_1_0="$HDR_REG_NEW" \
    GST_PLUGIN_PATH_1_0="$scan_path" \
    GST_REGISTRY_FORK=no GST_REGISTRY_UPDATE=yes \
      timeout 35 "$GST_INSPECT" >/dev/null 2>>"$HDR_BOOT_LOG" || {
        hdr_log "ERROR: merged registry scan failed (dts25=$DTS_ACTIVE, extra=$EXTRA_PLUGINS)"
        rm -f "$HDR_REG_NEW"
        return 1
      }
  else
    GST_REGISTRY_1_0="$HDR_REG_NEW" \
    GST_PLUGIN_PATH_1_0="$scan_path" \
    GST_REGISTRY_FORK=no GST_REGISTRY_UPDATE=yes \
      timeout 35 "$GST_INSPECT" >/dev/null 2>>"$HDR_BOOT_LOG" || {
        hdr_log "ERROR: standalone registry scan failed (extra=$EXTRA_PLUGINS)"
        rm -f "$HDR_REG_NEW"
        return 1
      }
  fi

  [ -s "$HDR_REG_NEW" ] || { hdr_log "ERROR: empty registry scan"; return 1; }

  # Proof gate: hdr10plusparse + h265parse must exist, and if dts25 is active
  # its elements must all survive the merged scan.
  for el in h265parse hdr10plusparse; do
    GST_REGISTRY_1_0="$HDR_REG_NEW" GST_REGISTRY_UPDATE=no GST_REGISTRY_FORK=no \
      "$GST_INSPECT" "$el" >/dev/null 2>&1 || {
        hdr_log "ERROR: registry proof failed: missing $el"
        rm -f "$HDR_REG_NEW"
        return 1
      }
  done
  if [ "$DTS_ACTIVE" = 1 ] && [ -n "$DTS_HOME" ]; then
    for el in dtsdec avdec_truehd adecswitch; do
      if [ -f "$DTS_HOME/dts25/libgstdtsdec.so" ] || [ "$el" != dtsdec ]; then
        GST_REGISTRY_1_0="$HDR_REG_NEW" GST_REGISTRY_UPDATE=no GST_REGISTRY_FORK=no \
          "$GST_INSPECT" "$el" >/dev/null 2>&1 || {
            hdr_log "ERROR: coexistence proof failed: dts_restore_plus element $el missing"
            rm -f "$HDR_REG_NEW"
            return 1
          }
      fi
    done
    if [ "$DTS_FEL" = 1 ]; then
      GST_REGISTRY_1_0="$HDR_REG_NEW" GST_REGISTRY_UPDATE=no GST_REGISTRY_FORK=no \
        "$GST_INSPECT" dovifelparse >/dev/null 2>&1 || {
          hdr_log "ERROR: coexistence proof failed: dovifelparse missing"
          rm -f "$HDR_REG_NEW"
          return 1
        }
    fi
  fi

  chmod 644 "$HDR_REG_NEW"
  if [ "$(hdr_bound "$REG")" = 1 ]; then
    umount "$REG" 2>/dev/null || umount -l "$REG" 2>/dev/null || true
  fi
  if ! mv -f "$HDR_REG_NEW" "$HDR_REG_LIVE" 2>>"$HDR_BOOT_LOG"; then
    hdr_log "ERROR: failed to move $HDR_REG_NEW to $HDR_REG_LIVE"
    rm -f "$HDR_REG_NEW"
    [ -f "$DTS_REG_LIVE" ] && mount -n --bind "$DTS_REG_LIVE" "$REG" 2>/dev/null || true
    return 1
  fi
  if ! mount -n --bind "$HDR_REG_LIVE" "$REG" 2>>"$HDR_BOOT_LOG"; then
    hdr_log "ERROR: failed to bind-mount $HDR_REG_LIVE over $REG"
    # If dts25 was active, restore its registry bind immediately.
    [ -f "$DTS_REG_LIVE" ] && mount -n --bind "$DTS_REG_LIVE" "$REG" 2>/dev/null || true
    return 1
  fi

  hdr_log "registry bound (hdr10plusparse=ok, dts25=$DTS_ACTIVE, fel=$DTS_FEL, extra=$EXTRA_PLUGINS)"
  hdr_refresh_media_workers
  return 0
}

hdr_scan_and_bind() {
  hdr_lock_acquire || return 1
  _hdr_scan_and_bind_locked
  rc=$?
  hdr_lock_release
  return "$rc"
}

hdr_watcher_start() {
  hdr_watcher_stop
  mkdir -p "$HDR_RUN"
  wgen="$$-$(date +%s)"
  echo "$wgen" > "$HDR_WATCH_GEN"
  (
    spid=""
    trap '[ -n "$spid" ] && kill "$spid" 2>/dev/null; exit 0' TERM INT
    # Optional background watcher: re-merges if another plugin replaces $REG.
    while [ -f "$HDR_WATCHER_FLAG" ] &&
          [ "$(cat "$HDR_WATCH_GEN" 2>/dev/null)" = "$wgen" ]; do
      sleep "$HDR_WATCH_INTERVAL" &
      spid=$!
      wait "$spid" 2>/dev/null || true
      spid=""
      [ -e "$HDR_HOOK" ] && [ -f "$HDR_WATCHER_FLAG" ] &&
        [ "$(cat "$HDR_WATCH_GEN" 2>/dev/null)" = "$wgen" ] || break
      if ! hdr_is_our_reg_mounted; then
        # Wait briefly so any concurrent plugin Apply finishes cleanly.
        sleep 2 &
        spid=$!
        wait "$spid" 2>/dev/null || true
        spid=""
        if ! hdr_is_our_reg_mounted && [ -e "$HDR_HOOK" ] && [ -f "$HDR_WATCHER_FLAG" ] &&
           [ "$(cat "$HDR_WATCH_GEN" 2>/dev/null)" = "$wgen" ]; then
          hdr_log "watcher: registry changed externally; re-merging"
          hdr_scan_and_bind || true
        fi
      fi
    done
    if [ "$(cat "$HDR_WATCH_GEN" 2>/dev/null)" = "$wgen" ]; then
      rm -f "$HDR_WATCH_PID" "$HDR_WATCH_GEN"
    fi
  ) </dev/null >/dev/null 2>&1 &
  echo "$!" > "$HDR_WATCH_PID"
}

# --- Advertise HDR10+ to apps (opt-in, live configd override) ---
hdr_apphdr_record() {
  ts=$(date +%s)
  line="$ts $1 $2"
  mkdir -p "$HDR_DIR"
  echo "$line" > "$HDR_APPHDR_LAST"
  echo "$line" >> "$HDR_APPHDR_LOG"
  tail -n 50 "$HDR_APPHDR_LOG" > "$HDR_APPHDR_LOG.tmp" 2>/dev/null &&
    mv -f "$HDR_APPHDR_LOG.tmp" "$HDR_APPHDR_LOG" 2>/dev/null || true
}

hdr_apphdr_orig_val() {
  key="$1"
  if [ -f "$HDR_APPHDR_ORIG" ] &&
     grep -Eq "\"$key\"[[:space:]]*:[[:space:]]*true" "$HDR_APPHDR_ORIG" 2>/dev/null; then
    echo "true"
  else
    echo "false"
  fi
}

hdr_apphdr_apply() {
  mode="$1" # on | off
  mkdir -p "$HDR_DIR"
  if [ "$mode" = "on" ]; then
    # Snapshot current configd values once before modifying.
    if [ ! -f "$HDR_APPHDR_ORIG" ]; then
      orig=$(script -q -e -c \
        'luna-send -n 1 luna://com.webos.service.config/getConfigs '\''{"configNames":["tv.model.supportHDR10Plus","tv.config.supportHDR10Plus"]}'\''' \
        /dev/null 2>/dev/null | tr -d '\r\n')
      [ -n "$orig" ] && echo "$orig" > "$HDR_APPHDR_ORIG"
    fi
    reply=$(script -q -e -c \
      'luna-send -n 1 luna://com.webos.service.config/setConfigs '\''{"configs":{"tv.model.supportHDR10Plus":true,"tv.config.supportHDR10Plus":true}}'\''' \
      /dev/null 2>/dev/null | tr -d '\r\n')
    if echo "$reply" | grep -q '"returnValue"[[:space:]]*:[[:space:]]*true'; then
      : > "$HDR_APPHDR_FLAG"
      hdr_apphdr_record "on" "configd HDR10+ flags enabled"
      hdr_log "apphdr: enabled via configd setConfigs"
      echo "APPHDR=on"
      return 0
    else
      hdr_apphdr_record "failed" "configd refused setConfigs: ${reply:-no reply}"
      hdr_log "apphdr: failed: ${reply:-no reply}"
      echo "APPHDR=failed"
      echo "REASON=${reply:-configd did not reply}"
      return 1
    fi
  else
    rm -f "$HDR_APPHDR_FLAG"
    orig_model=$(hdr_apphdr_orig_val "tv.model.supportHDR10Plus")
    orig_config=$(hdr_apphdr_orig_val "tv.config.supportHDR10Plus")
    # Restore captured original values (false on stock LG TVs) without touching other keys.
    reply=$(script -q -e -c \
      "luna-send -n 1 luna://com.webos.service.config/setConfigs '{\"configs\":{\"tv.model.supportHDR10Plus\":$orig_model,\"tv.config.supportHDR10Plus\":$orig_config}}'" \
      /dev/null 2>/dev/null | tr -d '\r\n')
    rm -f "$HDR_APPHDR_ORIG"
    hdr_apphdr_record "off" "configd HDR10+ flags restored (model=$orig_model,config=$orig_config)"
    hdr_log "apphdr: restored via configd setConfigs (model=$orig_model,config=$orig_config)"
    echo "APPHDR=off"
    return 0
  fi
}

hdr_apphdr_boot_apply() {
  hdr_apphdr_apply on >/dev/null 2>&1 && return 0
  # configd may not be ready yet during early init.d boot; retry briefly in background.
  retry_delay=${HDR_APPHDR_RETRY_DELAY:-5}
  (
    i=0
    while [ "$i" -lt 6 ] && [ -f "$HDR_APPHDR_FLAG" ]; do
      sleep "$retry_delay"
      [ -f "$HDR_APPHDR_FLAG" ] || break
      hdr_apphdr_apply on >/dev/null 2>&1 && break
      i=$((i + 1))
    done
  ) </dev/null >/dev/null 2>&1 &
}

# --- Handle explicit control modes ---

if [ "${HDR_APPHDR:-}" = "on" ] || [ "${HDR_APPHDR:-}" = "off" ]; then
  hdr_hb_permission
  hdr_apphdr_apply "$HDR_APPHDR"
  exit $?
fi

if [ -n "${HDR_PEAK:-}" ]; then
  mkdir -p "$HDR_DIR"
  case "$HDR_PEAK" in
    auto|maxscl|histogram|histogram99|luma)
      echo "$HDR_PEAK" > "$HDR_PEAK_FILE"
      hdr_log "peak-source set to $HDR_PEAK"
      echo "PEAK=$HDR_PEAK"
      exit 0
      ;;
    *)
      echo "ERROR=invalid peak source: $HDR_PEAK"
      exit 1
      ;;
  esac
fi

if [ "${HDR_PAUSE:-}" = "on" ]; then
  mkdir -p "$HDR_DIR"
  : > "$HDR_PAUSED"
  hdr_log "conversion paused (registry kept active)"
  echo "PAUSED=1"
  exit 0
elif [ "${HDR_PAUSE:-}" = "off" ]; then
  rm -f "$HDR_PAUSED"
  hdr_log "conversion resumed"
  echo "PAUSED=0"
  exit 0
fi

if [ "${HDR_WATCHER:-}" = "on" ]; then
  mkdir -p "$HDR_DIR"
  : > "$HDR_WATCHER_FLAG"
  if [ -e "$HDR_HOOK" ] && [ -s "$HDR_SO" ]; then
    hdr_watcher_start
  fi
  hdr_log "auto-resync watcher enabled (interval=${HDR_WATCH_INTERVAL}s)"
  echo "WATCHER=on"
  exit 0
elif [ "${HDR_WATCHER:-}" = "off" ]; then
  rm -f "$HDR_WATCHER_FLAG"
  hdr_watcher_stop
  hdr_log "auto-resync watcher disabled"
  echo "WATCHER=off"
  exit 0
fi

if [ "${HDR_SYNC:-0}" = 1 ]; then
  hdr_hb_permission
  if [ ! -s "$HDR_SO" ]; then
    echo "SYNCED=fail"
    echo "REASON=Plugin not installed yet — tap Turn On / Apply first"
    exit 1
  fi
  if hdr_scan_and_bind; then
    if [ -f "$HDR_WATCHER_FLAG" ] && [ -e "$HDR_HOOK" ]; then
      hdr_watcher_start
    else
      hdr_watcher_stop
    fi
    echo "SYNCED=ok"
    echo "DTS25_ACTIVE=$DTS_ACTIVE"
    echo "DTS25_FEL=$DTS_FEL"
    echo "EXTRA_PLUGINS=${EXTRA_PLUGINS:-0}"
    exit 0
  else
    echo "SYNCED=fail"
    echo "REASON=Merged GStreamer registry resync failed; check $HDR_BOOT_LOG"
    exit 1
  fi
fi

if [ "${HDR_CHECK:-0}" = 1 ]; then
  hdr_detect_dts25
  gst_ver=$(hdr_gst_version)
  loader=""
  [ -e "$HDR_LOADER" ] && loader="$HDR_LOADER"
  echo "LOADER=$loader"
  echo "GST_VERSION=$gst_ver"
  echo "PLUGIN_STAGED=$([ -s "$HDR_SO" ] && echo 1 || echo 0)"
  echo "HOOK=$([ -e "$HDR_HOOK" ] && echo 1 || echo 0)"
  echo "REGBIND=$(hdr_bound "$REG")"
  echo "OUR_REG=$(hdr_is_our_reg_mounted && echo 1 || echo 0)"
  echo "REGISTERED=$(GST_REGISTRY_FORK=no "$GST_INSPECT" hdr10plusparse >/dev/null 2>&1 && echo 1 || echo 0)"
  echo "PAUSED=$([ -f "$HDR_PAUSED" ] && echo 1 || echo 0)"
  echo "PEAK=$(cat "$HDR_PEAK_FILE" 2>/dev/null || echo auto)"
  echo "WATCHER_FLAG=$([ -f "$HDR_WATCHER_FLAG" ] && echo 1 || echo 0)"
  echo "WATCHER_RUNNING=$(hdr_watcher_is_running && echo 1 || echo 0)"
  echo "APPHDR_FLAG=$([ -f "$HDR_APPHDR_FLAG" ] && echo 1 || echo 0)"
  echo "APPHDR_LAST=$(head -n1 "$HDR_APPHDR_LAST" 2>/dev/null)"
  echo "DTS25_ACTIVE=$DTS_ACTIVE"
  echo "DTS25_FEL=$DTS_FEL"
  echo "DTSDEC=$(GST_REGISTRY_FORK=no "$GST_INSPECT" dtsdec >/dev/null 2>&1 && echo 1 || echo 0)"
  echo "TRUEHD=$(GST_REGISTRY_FORK=no "$GST_INSPECT" avdec_truehd >/dev/null 2>&1 && echo 1 || echo 0)"
  echo "DOVIFEL=$(GST_REGISTRY_FORK=no "$GST_INSPECT" dovifelparse >/dev/null 2>&1 && echo 1 || echo 0)"
  exit 0
fi

if [ "${HDR_SELFTEST:-0}" = 1 ]; then
  out=$(GST_REGISTRY_FORK=no "$GST_INSPECT" hdr10plusparse 2>&1) || {
    echo "SELFTEST=fail"
    echo "REASON=hdr10plusparse is not registered in the live GStreamer registry"
    exit 1
  }
  rank=$(echo "$out" | grep -m1 'Rank' | tr -s ' ')
  hdr_detect_dts25
  coex="standalone"
  if [ "$DTS_ACTIVE" = 1 ]; then
    d_ok=0; t_ok=0; f_ok=0
    GST_REGISTRY_FORK=no "$GST_INSPECT" dtsdec >/dev/null 2>&1 && d_ok=1
    GST_REGISTRY_FORK=no "$GST_INSPECT" avdec_truehd >/dev/null 2>&1 && t_ok=1
    GST_REGISTRY_FORK=no "$GST_INSPECT" dovifelparse >/dev/null 2>&1 && f_ok=1
    coex="dts25(dtsdec=$d_ok,truehd=$t_ok,fel=$f_ok)"
    if [ "$d_ok" != 1 ] || [ "$t_ok" != 1 ]; then
      echo "SELFTEST=fail"
      echo "REASON=dts_restore_plus coexistence broken ($coex)"
      exit 1
    fi
  fi
  echo "SELFTEST=ok"
  echo "RANK=$rank"
  echo "COEXISTENCE=$coex"
  exit 0
fi

if [ "${HDR_DISABLE:-0}" = 1 ] || [ "${HDR_UNINSTALL:-0}" = 1 ]; then
  hdr_watcher_stop
  rm -f "$HDR_HOOK"
  if hdr_is_our_reg_mounted; then
    umount "$REG" 2>/dev/null || umount -l "$REG" 2>/dev/null || true
    # If dts_restore_plus is active, hand the registry bind straight back to it!
    if [ -f "$DTS_REG_LIVE" ]; then
      mount -n --bind "$DTS_REG_LIVE" "$REG" 2>/dev/null || true
      hdr_log "disabled: restored dts_restore_plus registry bind"
    else
      hdr_log "disabled: restored stock flash registry"
    fi
  fi
  rm -f "$HDR_REG_LIVE" "$HDR_REG_NEW"
  hdr_lock_release
  if [ "${HDR_UNINSTALL:-0}" = 1 ]; then
    [ -f "$HDR_APPHDR_FLAG" ] && hdr_apphdr_apply off >/dev/null 2>&1 || true
    rm -rf "$HDR_DIR" "$HDR_RUN"
    hdr_log "uninstalled completely"
    echo "UNINSTALLED=1"
  else
    echo "DISABLED=1"
  fi
  hdr_refresh_media_workers
  exit 0
fi

# --- Default: Apply / Boot hook ---
hdr_hb_permission

# ABI check: require 32-bit ARM soft-float userspace + GStreamer 1.24.x
if [ ! -e "$HDR_LOADER" ]; then
  hdr_log "REFUSED: $HDR_LOADER missing (not armel soft-float)"
  echo "REFUSED=abi"
  echo "REASON=TV userspace is not 32-bit ARM soft-float"
  exit 1
fi

gst_ver=$(hdr_gst_version)
case "$gst_ver" in
  1.24.*|1.22.*|1.26.*) ;;
  *)
    hdr_log "REFUSED: unsupported GStreamer version '$gst_ver'"
    echo "REFUSED=gstreamer"
    echo "REASON=Unsupported GStreamer version ($gst_ver); expected 1.24.x (webOS 25/26)"
    exit 1
    ;;
esac

if [ -f "$HDR_APPHDR_FLAG" ]; then
  hdr_apphdr_boot_apply
fi

if hdr_scan_and_bind; then
  if [ -f "$HDR_WATCHER_FLAG" ]; then
    hdr_watcher_start
  else
    hdr_watcher_stop
  fi
  echo "APPLIED=ok"
  echo "DTS25_ACTIVE=$DTS_ACTIVE"
  echo "DTS25_FEL=$DTS_FEL"
  echo "EXTRA_PLUGINS=${EXTRA_PLUGINS:-0}"
  exit 0
else
  echo "REFUSED=registry"
  echo "REASON=Merged GStreamer registry scan or coexistence proof failed; check $HDR_BOOT_LOG"
  hdr_toast "HDR10+ to DV could not apply; see /tmp/hdr10plusdv.log"
  exit 1
fi
