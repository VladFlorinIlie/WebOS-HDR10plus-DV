/* SPDX-License-Identifier: LGPL-2.1-or-later
 * service.js -- webOS JS service backend for HDR10+ to Dolby Vision Profile 8.1.
 * Coexists cleanly with DTS Enabler (josippapez/dts_restore_plus).
 */
"use strict";

var Service = require("webos-service");
var childProcess = require("child_process");

/* webos-service calls LG's activitymanager by default and exits 5s after the
 * last call; on webOS 25/26 that causes "Message not processed." when the
 * service is unprivileged or during cold-start/shutdown races. Manage our own
 * call counter with a 30s idle timeout, matching Homebrew Channel & DTS Enabler. */
var IDLE_EXIT_MS = 30000;
function KeepAlive(idleMs, exitFn) {
  this.calls = 0;
  this.timer = null;
  this.idleMs = idleMs;
  this.exit = exitFn;
  this.idle();
}
KeepAlive.prototype.idle = function () {
  var self = this;
  clearTimeout(this.timer);
  this.timer = setTimeout(function () {
    if (self.calls === 0) { self.exit(); } else { self.idle(); }
  }, this.idleMs);
};
KeepAlive.prototype.create = function (spec, callback) {
  this.calls++;
  if (callback) { callback({ returnValue: true }); }
};
KeepAlive.prototype.adopt = function (activity, callback) {
  this.calls++;
  if (callback) { callback({ payload: { returnValue: true } }); }
};
KeepAlive.prototype.complete = function (activity, callback) {
  if (--this.calls <= 0) { this.calls = 0; this.idle(); }
  if (callback) { callback({ returnValue: true }); }
};

var service = new Service(
  "io.github.hdr10plusdv.service",
  new KeepAlive(IDLE_EXIT_MS, function () { process.exit(0); })
);

var HBC_EXEC = "luna://org.webosbrew.hbchannel.service/exec";
var APP_ID = "io.github.hdr10plusdv";
var HDR_DIR = "/var/lib/webosbrew/hdr10plusdv";
var HDR_INIT = HDR_DIR + "/init_hdr10plusdv.sh";
var HDR_HOOK = "/var/lib/webosbrew/init.d/z_hdr10plusdv";

var APPBASE_SH = [
  'APPBASE=""',
  'for d in /media/developer/apps/usr/palm/applications/' + APP_ID + ' /usr/palm/applications/' + APP_ID + '; do',
  '  if [ -d "$d/payload" ]; then APPBASE="$d"; break; fi',
  'done'
].join("\n");

function isRootProcess() {
  try {
    return typeof process.getuid === "function" && process.getuid() === 0;
  } catch (e) {
    return false;
  }
}

function rootExec(command, retried) {
  if (isRootProcess()) {
    /* When elevated (uid 0), run /bin/sh directly without hopping through
     * hbchannel.service/exec. */
    return new Promise(function (resolve) {
      var env = {};
      var k;
      for (k in process.env) {
        if (Object.prototype.hasOwnProperty.call(process.env, k) && k !== "LD_PRELOAD") {
          env[k] = process.env[k];
        }
      }
      childProcess.execFile(
        "/bin/sh",
        ["-c", "unset LD_PRELOAD\n" + command],
        { env: env, maxBuffer: 2 * 1024 * 1024, timeout: 60000 },
        function (err, stdout, stderr) {
          resolve({
            stdout: String(stdout || ""),
            stderr: String(stderr || ""),
            ok: !err
          });
        }
      );
    });
  }
  return new Promise(function (resolve, reject) {
    service.call(HBC_EXEC, { command: "unset LD_PRELOAD\n" + command }, function (msg) {
      var p = (msg && msg.payload) ? msg.payload : {};
      var out = (p.stdoutString !== undefined) ? p.stdoutString : (p.stdout || "");
      var err = (p.stderrString !== undefined) ? p.stderrString : (p.stderr || "");
      var noOutput = p.stdout === undefined && p.stderr === undefined &&
                     p.stdoutString === undefined && p.stderrString === undefined;
      if (p.returnValue === false && noOutput) {
        if (!retried && /^Message not processed/.test(p.errorText || "")) {
          rootExec(command, true).then(resolve, reject);
          return;
        }
        reject(new Error(p.errorText || "Root command failed (elevate this service or grant Homebrew Channel exec permission)"));
        return;
      }
      resolve({ stdout: out, stderr: err, ok: p.returnValue !== false });
    });
  });
}

function parseKV(text) {
  var map = {};
  var lines = String(text || "").split(/\r?\n/);
  for (var i = 0; i < lines.length; i++) {
    var line = lines[i];
    var idx = line.indexOf("=");
    if (idx > 0) {
      var key = line.slice(0, idx).trim();
      var val = line.slice(idx + 1).trim();
      if (/^[A-Z0-9_]+$/.test(key)) {
        map[key] = val;
      }
    }
  }
  return map;
}

function respondErr(message, err) {
  message.respond({
    returnValue: false,
    errorText: (err && err.message) ? err.message : String(err)
  });
}

service.register("status", function (message) {
  var cmd = [
    APPBASE_SH,
    'MODEL=$(sed -n \'s/.*"model_name"[[:space:]]*:[[:space:]]*"\\([^"]*\\)".*/\\1/p\' /var/run/nyx/device_info.json 2>/dev/null | head -n1)',
    'WEBOS=$(sed -n \'s/.*"webos_release"[[:space:]]*:[[:space:]]*"\\([^"]*\\)".*/\\1/p\' /var/run/nyx/os_info.json 2>/dev/null | head -n1)',
    'echo "MODEL=${MODEL:-LG webOS TV}"',
    'echo "WEBOS=${WEBOS:-unknown}"',
    'echo "PAYLOAD_OK=$([ -n "$APPBASE" ] && [ -s "$APPBASE/payload/libgsthdr10plusdv.so" ] && echo 1 || echo 0)"',
    'INIT_SH="' + HDR_INIT + '"',
    '[ -x "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'if [ -f "$INIT_SH" ]; then HDR_CHECK=1 sh "$INIT_SH"; fi'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    message.respond({
      returnValue: true,
      model: kv.MODEL || "LG webOS TV",
      webos: kv.WEBOS || "unknown",
      gstVersion: kv.GST_VERSION || "unknown",
      loader: kv.LOADER || "",
      payloadOk: kv.PAYLOAD_OK === "1",
      staged: kv.PLUGIN_STAGED === "1",
      hookInstalled: kv.HOOK === "1",
      regBound: kv.REGBIND === "1",
      ourReg: kv.OUR_REG === "1",
      registered: kv.REGISTERED === "1",
      paused: kv.PAUSED === "1",
      peak: kv.PEAK || "auto",
      watcher: kv.WATCHER_FLAG === "1",
      watcherRunning: kv.WATCHER_RUNNING === "1",
      appHdr: kv.APPHDR_FLAG === "1",
      appHdrLast: kv.APPHDR_LAST || "",
      dts25Active: kv.DTS25_ACTIVE === "1",
      dts25Fel: kv.DTS25_FEL === "1",
      dtsDec: kv.DTSDEC === "1",
      trueHd: kv.TRUEHD === "1",
      doviFel: kv.DOVIFEL === "1"
    });
  }).catch(function (err) { respondErr(message, err); });
});

service.register("enable", function (message) {
  var cmd = [
    APPBASE_SH,
    'if [ -z "$APPBASE" ] || [ ! -s "$APPBASE/payload/libgsthdr10plusdv.so" ]; then',
    '  echo "REFUSED=payload"; echo "REASON=Bundled libgsthdr10plusdv.so not found in app directory"; exit 1',
    'fi',
    'mkdir -p "' + HDR_DIR + '/plugins" /var/lib/webosbrew/init.d',
    'cp -f "$APPBASE/payload/libgsthdr10plusdv.so" "' + HDR_DIR + '/plugins/libgsthdr10plusdv.so.new"',
    'chmod 755 "' + HDR_DIR + '/plugins/libgsthdr10plusdv.so.new"',
    'mv -f "' + HDR_DIR + '/plugins/libgsthdr10plusdv.so.new" "' + HDR_DIR + '/plugins/libgsthdr10plusdv.so"',
    'cp -f "$APPBASE/payload/init_hdr10plusdv.sh" "' + HDR_INIT + '.new"',
    'chmod 755 "' + HDR_INIT + '.new"',
    'mv -f "' + HDR_INIT + '.new" "' + HDR_INIT + '"',
    'ln -sf "' + HDR_INIT + '" "' + HDR_HOOK + '"',
    'rm -f "' + HDR_DIR + '/paused"',
    'sh "' + HDR_INIT + '"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    if (kv.APPLIED === "ok") {
      message.respond({
        returnValue: true,
        applied: true,
        dts25Active: kv.DTS25_ACTIVE === "1",
        dts25Fel: kv.DTS25_FEL === "1",
        extraPlugins: parseInt(kv.EXTRA_PLUGINS || "0", 10) || 0
      });
    } else {
      message.respond({
        returnValue: false,
        errorText: kv.REASON || res.stderr || res.stdout || "Enable failed"
      });
    }
  }).catch(function (err) { respondErr(message, err); });
});

service.register("sync", function (message) {
  var cmd = [
    APPBASE_SH,
    'INIT_SH="' + HDR_INIT + '"',
    '[ -f "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'HDR_SYNC=1 sh "$INIT_SH"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    if (res.ok && kv.SYNCED === "ok") {
      message.respond({
        returnValue: true,
        synced: true,
        dts25Active: kv.DTS25_ACTIVE === "1",
        dts25Fel: kv.DTS25_FEL === "1",
        extraPlugins: parseInt(kv.EXTRA_PLUGINS || "0", 10) || 0
      });
    } else {
      message.respond({
        returnValue: false,
        errorText: kv.REASON || res.stderr || res.stdout || "Registry resync failed"
      });
    }
  }).catch(function (err) { respondErr(message, err); });
});

service.register("disable", function (message) {
  var cmd = [
    APPBASE_SH,
    'INIT_SH="' + HDR_INIT + '"',
    '[ -f "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'HDR_DISABLE=1 sh "$INIT_SH"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    if (res.ok && kv.DISABLED === "1") {
      message.respond({ returnValue: true, disabled: true });
    } else {
      message.respond({
        returnValue: false,
        errorText: kv.REASON || res.stderr || res.stdout || "Disable failed"
      });
    }
  }).catch(function (err) { respondErr(message, err); });
});

service.register("uninstall", function (message) {
  var cmd = [
    APPBASE_SH,
    'INIT_SH="' + HDR_INIT + '"',
    '[ -f "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'HDR_UNINSTALL=1 sh "$INIT_SH"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    if (res.ok && kv.UNINSTALLED === "1") {
      message.respond({ returnValue: true, uninstalled: true });
    } else {
      message.respond({
        returnValue: false,
        errorText: kv.REASON || res.stderr || res.stdout || "Uninstall failed"
      });
    }
  }).catch(function (err) { respondErr(message, err); });
});

service.register("selftest", function (message) {
  var cmd = [
    APPBASE_SH,
    'INIT_SH="' + HDR_INIT + '"',
    '[ -f "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'HDR_SELFTEST=1 sh "$INIT_SH"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    message.respond({
      returnValue: kv.SELFTEST === "ok",
      rank: kv.RANK || "",
      coexistence: kv.COEXISTENCE || "",
      errorText: kv.REASON || (kv.SELFTEST === "ok" ? "" : (res.stderr || res.stdout))
    });
  }).catch(function (err) { respondErr(message, err); });
});

service.register("setPeak", function (message) {
  var mode = (message.payload && message.payload.mode) ? String(message.payload.mode) : "auto";
  if (!/^(auto|maxscl|histogram|histogram99|luma)$/.test(mode)) {
    respondErr(message, new Error("Invalid peak mode: " + mode));
    return;
  }
  var cmd = [
    APPBASE_SH,
    'INIT_SH="' + HDR_INIT + '"',
    '[ -f "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'HDR_PEAK="' + mode + '" sh "$INIT_SH"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    if (res.ok && kv.PEAK === mode) {
      message.respond({ returnValue: true, mode: mode });
    } else {
      message.respond({
        returnValue: false,
        errorText: kv.ERROR || res.stderr || res.stdout || "Failed to update peak source"
      });
    }
  }).catch(function (err) { respondErr(message, err); });
});

service.register("setWatcher", function (message) {
  var enabled = !!(message.payload && message.payload.enabled);
  var mode = enabled ? "on" : "off";
  var cmd = [
    APPBASE_SH,
    'INIT_SH="' + HDR_INIT + '"',
    '[ -f "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'HDR_WATCHER="' + mode + '" sh "$INIT_SH"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    var ok = res.ok && kv.WATCHER === mode;
    message.respond({
      returnValue: ok,
      enabled: kv.WATCHER === "on",
      errorText: ok ? "" : (res.stderr || res.stdout || "Failed to update watcher setting")
    });
  }).catch(function (err) { respondErr(message, err); });
});

service.register("setAppHdr", function (message) {
  var enabled = !!(message.payload && message.payload.enabled);
  var mode = enabled ? "on" : "off";
  var cmd = [
    APPBASE_SH,
    'INIT_SH="' + HDR_INIT + '"',
    '[ -f "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'HDR_APPHDR="' + mode + '" sh "$INIT_SH"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    var ok = (kv.APPHDR === mode);
    message.respond({
      returnValue: ok,
      enabled: kv.APPHDR === "on",
      errorText: ok ? "" : (kv.REASON || res.stderr || "configd update failed")
    });
  }).catch(function (err) { respondErr(message, err); });
});

service.register("setPaused", function (message) {
  var paused = !!(message.payload && message.payload.paused);
  var mode = paused ? "on" : "off";
  var cmd = [
    APPBASE_SH,
    'INIT_SH="' + HDR_INIT + '"',
    '[ -f "$INIT_SH" ] || INIT_SH="$APPBASE/payload/init_hdr10plusdv.sh"',
    'HDR_PAUSE="' + mode + '" sh "$INIT_SH"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    var kv = parseKV(res.stdout);
    var expected = paused ? "1" : "0";
    if (res.ok && kv.PAUSED === expected) {
      message.respond({ returnValue: true, paused: paused });
    } else {
      message.respond({
        returnValue: false,
        errorText: res.stderr || res.stdout || "Failed to update pause state"
      });
    }
  }).catch(function (err) { respondErr(message, err); });
});

service.register("logs", function (message) {
  var cmd = [
    'echo "=== Live Conversions (/run/hdr10plusdv/plugin.log) ==="',
    'tail -n 16 /run/hdr10plusdv/plugin.log 2>/dev/null || echo "(no HDR10+ videos played yet since boot)"',
    'echo ""',
    'echo "=== Boot / Registry Log (/tmp/hdr10plusdv.log) ==="',
    'tail -n 12 /tmp/hdr10plusdv.log 2>/dev/null || echo "(no boot log yet)"'
  ].join("\n");

  rootExec(cmd).then(function (res) {
    message.respond({ returnValue: true, log: res.stdout || "" });
  }).catch(function (err) { respondErr(message, err); });
});
