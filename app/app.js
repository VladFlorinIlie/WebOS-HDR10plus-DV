/* SPDX-License-Identifier: LGPL-2.1-or-later
 * app.js -- ES5 webOS TV frontend for HDR10+ to Dolby Vision Profile 8.1.
 */
(function () {
  "use strict";

  var SERVICE_URI = "luna://io.github.hdr10plusdv.service";
  var state = {
    registered: false,
    paused: false,
    watcher: false,
    appHdr: false,
    peak: "auto",
    confirmUninstall: false
  };

  function $(id) { return document.getElementById(id); }

  function setToast(msg, isErr) {
    var el = $("toast");
    el.textContent = msg || "";
    el.className = isErr ? "toast err" : "toast";
  }

  function callServiceOnce(method, params, cb) {
    if (typeof window.webOS === "undefined" || !window.webOS.service) {
      if (typeof window.PalmServiceBridge !== "undefined") {
        var bridge = new window.PalmServiceBridge();
        bridge.onservicecallback = function (raw) {
          var res = {};
          try { res = JSON.parse(raw); } catch (e) { res = { returnValue: false, errorText: String(raw) }; }
          cb(res);
        };
        bridge.call(SERVICE_URI + "/" + method, JSON.stringify(params || {}));
        return;
      }
      cb({ returnValue: false, errorText: "webOS service bridge unavailable (run on TV)" });
      return;
    }
    window.webOS.service.request(SERVICE_URI, {
      method: method,
      parameters: params || {},
      onSuccess: function (res) { cb(res); },
      onFailure: function (res) { cb(res || { returnValue: false, errorText: "Service call failed" }); }
    });
  }

  function callService(method, params, cb, retried) {
    callServiceOnce(method, params, function (res) {
      if (!retried && res && res.returnValue === false && /^Message not processed/.test(res.errorText || "")) {
        setTimeout(function () { callService(method, params, cb, true); }, 250);
        return;
      }
      cb(res);
    });
  }

  function setBusy(busy) {
    var btns = document.querySelectorAll("button");
    for (var i = 0; i < btns.length; i++) {
      btns[i].disabled = !!busy;
    }
  }

  function renderStatus(s) {
    state.registered = !!s.registered;
    state.paused = !!s.paused;
    state.watcher = !!s.watcher;
    state.appHdr = !!s.appHdr;
    state.peak = s.peak || "auto";
    state.confirmUninstall = false;
    $("btn-uninstall").textContent = "Remove from TV";

    $("tv-meta").textContent = (s.model || "LG TV") + " · webOS " + (s.webos || "?") +
      " · GStreamer " + (s.gstVersion || "?");

    var bStatus = $("badge-status");
    if (s.registered && !s.paused) {
      bStatus.textContent = "HDR10+ → DV: ON";
      bStatus.className = "badge badge-on";
      $("state-detail").textContent = "Active (rank 134, runtime registry mounted)";
    } else if (s.registered && s.paused) {
      bStatus.textContent = "HDR10+ → DV: PAUSED";
      bStatus.className = "badge badge-warn";
      $("state-detail").textContent = "Plugin loaded, conversion paused (plays static HDR10)";
    } else {
      bStatus.textContent = "HDR10+ → DV: OFF";
      bStatus.className = "badge badge-muted";
      $("state-detail").textContent = "Not active (stock HDR10 playback)";
    }

    var bDts = $("badge-dts");
    if (s.dts25Active) {
      var parts = [];
      if (s.dtsDec) parts.push("DTS");
      if (s.trueHd) parts.push("TrueHD");
      if (s.doviFel) parts.push("FEL");
      bDts.textContent = "DTS Enabler: Coexisting" + (parts.length ? " (" + parts.join("+") + ")" : "");
      bDts.className = (s.dtsDec && s.trueHd) ? "badge badge-on" : "badge badge-warn";
      bDts.style.display = "";
    } else {
      bDts.style.display = "none";
    }

    $("btn-pause").textContent = state.paused ? "Resume Conversion" : "Pause Conversion";
    $("btn-watcher").textContent = state.watcher ? "On" : "Off";
    $("btn-watcher").className = state.watcher ? "btn btn-active focusable" : "btn focusable";
    $("btn-apphdr").textContent = state.appHdr ? "On" : "Off";
    $("btn-apphdr").className = state.appHdr ? "btn btn-active focusable" : "btn focusable";
    if (s.appHdrLast) {
      $("apphdr-desc").textContent = "Sets live webOS configd HDR10+ capability flags. Last: " + s.appHdrLast;
    }

    var segs = document.querySelectorAll("#peak-group .seg");
    for (var i = 0; i < segs.length; i++) {
      var isAct = segs[i].getAttribute("data-peak") === state.peak;
      segs[i].className = isAct ? "seg active focusable" : "seg focusable";
    }
  }

  function refreshAll() {
    callService("status", {}, function (res) {
      if (!res || res.returnValue === false) {
        setToast("Error: " + (res && res.errorText ? res.errorText : "Service call failed — make sure the service is elevated (root) or Homebrew Channel permission is granted"), true);
        return;
      }
      renderStatus(res);
      callService("logs", {}, function (logRes) {
        if (logRes && logRes.returnValue !== false) {
          $("log-box").textContent = logRes.log || "(no log output)";
        }
      });
    });
  }

  function runAction(label, method, params) {
    setBusy(true);
    setToast(label + "…", false);
    callService(method, params || {}, function (res) {
      setBusy(false);
      if (res && res.returnValue !== false) {
        var extra = "";
        if (method === "selftest") {
          extra = " (" + (res.rank || "registered") + ", " + (res.coexistence || "standalone") + ")";
        } else if (method === "sync") {
          var notes = [];
          if (res.dts25Active) notes.push("DTS Enabler merged");
          if (res.extraPlugins > 0) notes.push(res.extraPlugins + " extra plugin dir(s)");
          if (notes.length) extra = " (" + notes.join(", ") + ")";
        }
        setToast(label + " succeeded" + extra + ".", false);
      } else {
        setToast(label + " failed: " + (res && res.errorText ? res.errorText : "unknown error"), true);
      }
      refreshAll();
    });
  }

  function wireControls() {
    $("btn-enable").addEventListener("click", function () {
      runAction("Turn On / Apply", "enable", {});
    });
    $("btn-disable").addEventListener("click", function () {
      runAction("Turn Off", "disable", {});
    });
    $("btn-sync").addEventListener("click", function () {
      runAction("Resync Registry", "sync", {});
    });
    $("btn-selftest").addEventListener("click", function () {
      runAction("Self-Test", "selftest", {});
    });
    $("btn-pause").addEventListener("click", function () {
      runAction(state.paused ? "Resume" : "Pause", "setPaused", { paused: !state.paused });
    });
    $("btn-watcher").addEventListener("click", function () {
      runAction(state.watcher ? "Disable Auto-Resync Watcher" : "Enable Auto-Resync Watcher",
        "setWatcher", { enabled: !state.watcher });
    });
    $("btn-apphdr").addEventListener("click", function () {
      runAction(state.appHdr ? "Disable App HDR10+ flag" : "Enable App HDR10+ flag",
        "setAppHdr", { enabled: !state.appHdr });
    });
    $("btn-uninstall").addEventListener("click", function () {
      if (!state.confirmUninstall) {
        state.confirmUninstall = true;
        $("btn-uninstall").textContent = "Press again to Remove";
        setToast("Press Remove again to uninstall HDR10+ to DV and restore stock playback.", false);
        return;
      }
      runAction("Remove from TV", "uninstall", {});
    });
    $("btn-refresh").addEventListener("click", function () {
      setToast("Refreshed.", false);
      refreshAll();
    });

    var segs = document.querySelectorAll("#peak-group .seg");
    for (var i = 0; i < segs.length; i++) {
      (function (btn) {
        btn.addEventListener("click", function () {
          var mode = btn.getAttribute("data-peak");
          runAction("Peak source: " + mode, "setPeak", { mode: mode });
        });
      })(segs[i]);
    }

    /* D-pad keyboard navigation for LG Magic Remote */
    var focusables = Array.prototype.slice.call(document.querySelectorAll(".focusable"));
    var focusIdx = 0;
    function setFocus(idx) {
      if (!focusables.length) return;
      focusIdx = (idx + focusables.length) % focusables.length;
      focusables[focusIdx].focus();
    }
    document.addEventListener("keydown", function (e) {
      var k = e.keyCode;
      if (k === 39 || k === 40) { e.preventDefault(); setFocus(focusIdx + 1); }
      else if (k === 37 || k === 38) { e.preventDefault(); setFocus(focusIdx - 1); }
      else if (k === 13 && document.activeElement) { document.activeElement.click(); }
      else if (k === 461 && window.close) { window.close(); }
    });
    setFocus(0);
  }

  document.addEventListener("DOMContentLoaded", function () {
    wireControls();
    refreshAll();
  });
})();
