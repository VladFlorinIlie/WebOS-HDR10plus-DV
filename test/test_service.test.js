/* SPDX-License-Identifier: LGPL-2.1-or-later
 * test_service.test.js -- Unit tests for app/service/service.js using Node's
 * built-in test runner with a mocked webos-service bus.
 */
"use strict";

const test = require("node:test");
const assert = require("node:assert/strict");
const Module = require("node:module");
const path = require("node:path");

function loadServiceWithMock(execHandler, opts) {
  opts = opts || {};
  const registered = {};
  const calls = [];
  const directExecCalls = [];
  let capturedKeepAlive = null;

  class FakeService {
    constructor(name, activityManager) {
      this.name = name;
      capturedKeepAlive = activityManager;
    }
    register(cmd, fn) { registered[cmd] = fn; }
    call(uri, payload, cb) {
      calls.push({ uri, payload });
      const res = execHandler(uri, payload, calls.length);
      setImmediate(() => cb({ payload: res }));
    }
  }

  const fakeChildProcess = {
    execFile(file, args, execOpts, cb) {
      directExecCalls.push({ file, args, execOpts });
      const res = opts.directExecHandler
        ? opts.directExecHandler(file, args, execOpts)
        : { err: null, stdout: "", stderr: "" };
      setImmediate(() => cb(res.err || null, res.stdout || "", res.stderr || ""));
    }
  };

  const servicePath = path.resolve(__dirname, "../app/service/service.js");
  delete require.cache[servicePath];

  const origLoad = Module._load;
  const origGetuid = process.getuid;
  if (typeof opts.uid === "number") {
    process.getuid = () => opts.uid;
  }
  Module._load = function (req, parent, isMain) {
    if (req === "webos-service") return FakeService;
    if (req === "child_process" && opts.directExecHandler) return fakeChildProcess;
    return origLoad.call(this, req, parent, isMain);
  };
  try {
    require(servicePath);
  } finally {
    Module._load = origLoad;
    process.getuid = origGetuid;
  }

  // Production service must keep its KeepAlive timer ref'd so webOS Node does
  // not exit immediately before handling Luna calls; unref it only in tests.
  const timerWasRefed = !!(capturedKeepAlive && capturedKeepAlive.timer &&
    (typeof capturedKeepAlive.timer.hasRef !== "function" || capturedKeepAlive.timer.hasRef()));
  if (capturedKeepAlive && capturedKeepAlive.timer && capturedKeepAlive.timer.unref) {
    capturedKeepAlive.timer.unref();
  }

  function invoke(cmd, payload = {}) {
    return new Promise((resolve) => {
      assert.ok(registered[cmd], `Command ${cmd} not registered`);
      const prevUid = process.getuid;
      if (typeof opts.uid === "number") process.getuid = () => opts.uid;
      try {
        registered[cmd]({
          payload,
          respond: (out) => {
            process.getuid = prevUid;
            if (capturedKeepAlive && capturedKeepAlive.timer && capturedKeepAlive.timer.unref) {
              capturedKeepAlive.timer.unref();
            }
            resolve(out);
          }
        });
      } catch (e) {
        process.getuid = prevUid;
        throw e;
      }
    });
  }

  return { invoke, calls, directExecCalls, registered, keepAlive: capturedKeepAlive, timerWasRefed };
}

test("status parses TV identity, plugin state, and DTS Enabler coexistence", async () => {
  const { invoke, calls } = loadServiceWithMock(() => ({
    returnValue: true,
    stdoutString: [
      "MODEL=OLED65C5PUA",
      "WEBOS=11.2.0",
      "GST_VERSION=1.24.10",
      "LOADER=/lib/ld-linux.so.3",
      "PAYLOAD_OK=1",
      "PLUGIN_STAGED=1",
      "HOOK=1",
      "REGBIND=1",
      "OUR_REG=1",
      "REGISTERED=1",
      "PAUSED=0",
      "PEAK=histogram",
      "WATCHER_FLAG=1",
      "WATCHER_RUNNING=1",
      "APPHDR_FLAG=1",
      "APPHDR_LAST=1700000000 on configd HDR10+ flags enabled",
      "DTS25_ACTIVE=1",
      "DTS25_FEL=1",
      "DTSDEC=1",
      "TRUEHD=1",
      "DOVIFEL=1"
    ].join("\n"),
    stderrString: ""
  }));

  const res = await invoke("status");
  assert.equal(res.returnValue, true);
  assert.equal(res.model, "OLED65C5PUA");
  assert.equal(res.webos, "11.2.0");
  assert.equal(res.registered, true);
  assert.equal(res.peak, "histogram");
  assert.equal(res.watcher, true);
  assert.equal(res.watcherRunning, true);
  assert.equal(res.appHdr, true);
  assert.equal(res.dts25Active, true);
  assert.equal(res.dtsDec, true);
  assert.equal(res.trueHd, true);
  assert.equal(res.doviFel, true);
  assert.ok(calls[0].payload.command.startsWith("unset LD_PRELOAD\n"));
});

test("rootExec automatically retries once on 'Message not processed'", async () => {
  const { invoke, calls } = loadServiceWithMock((_uri, _payload, n) => {
    if (n === 1) {
      return { returnValue: false, errorText: "Message not processed" };
    }
    return { returnValue: true, stdoutString: "SELFTEST=ok\nRANK=secondary + 6 (134)\nCOEXISTENCE=dts25(dtsdec=1,truehd=1,fel=1)\n" };
  });

  const res = await invoke("selftest");
  assert.equal(calls.length, 2);
  assert.equal(res.returnValue, true);
  assert.match(res.rank, /134/);
  assert.match(res.coexistence, /dtsdec=1/);
});

test("setPeak validates allowed modes and blocks shell injection", async () => {
  const { invoke, calls } = loadServiceWithMock(() => ({
    returnValue: true,
    stdoutString: "PEAK=maxscl\n"
  }));

  const ok = await invoke("setPeak", { mode: "maxscl" });
  assert.equal(ok.returnValue, true);
  assert.equal(ok.mode, "maxscl");
  assert.equal(calls.length, 1);

  const bad = await invoke("setPeak", { mode: "auto; rm -rf /" });
  assert.equal(bad.returnValue, false);
  assert.match(bad.errorText, /Invalid peak mode/);
  assert.equal(calls.length, 1); // never executed shell!
});

test("enable, sync, disable, uninstall, setWatcher, setPaused, setAppHdr, and logs work cleanly", async () => {
  const { invoke } = loadServiceWithMock((_uri, payload) => {
    const cmd = payload.command;
    if (cmd.includes("HDR_SYNC=1")) return { returnValue: true, stdoutString: "SYNCED=ok\nDTS25_ACTIVE=1\nDTS25_FEL=0\nEXTRA_PLUGINS=2\n" };
    if (cmd.includes("HDR_DISABLE=1")) return { returnValue: true, stdoutString: "DISABLED=1\n" };
    if (cmd.includes("HDR_UNINSTALL=1")) return { returnValue: true, stdoutString: "UNINSTALLED=1\n" };
    if (cmd.includes('HDR_WATCHER="on"')) return { returnValue: true, stdoutString: "WATCHER=on\n" };
    if (cmd.includes('HDR_WATCHER="off"')) return { returnValue: true, stdoutString: "WATCHER=off\n" };
    if (cmd.includes('HDR_PAUSE="on"')) return { returnValue: true, stdoutString: "PAUSED=1\n" };
    if (cmd.includes('HDR_APPHDR="on"')) return { returnValue: true, stdoutString: "APPHDR=on\n" };
    if (cmd.includes("plugin.log")) return { returnValue: true, stdout: "HDR10+ -> DV P8.1 active\n" };
    return { returnValue: true, stdoutString: "APPLIED=ok\nDTS25_ACTIVE=1\nDTS25_FEL=0\nEXTRA_PLUGINS=1\n" };
  });

  const en = await invoke("enable");
  assert.equal(en.applied, true);
  assert.equal(en.extraPlugins, 1);

  const sy = await invoke("sync");
  assert.equal(sy.returnValue, true);
  assert.equal(sy.synced, true);
  assert.equal(sy.extraPlugins, 2);

  assert.equal((await invoke("disable")).disabled, true);
  assert.equal((await invoke("uninstall")).uninstalled, true);
  assert.equal((await invoke("setWatcher", { enabled: true })).enabled, true);
  assert.equal((await invoke("setWatcher", { enabled: false })).enabled, false);
  assert.equal((await invoke("setPaused", { paused: true })).paused, true);
  assert.equal((await invoke("setAppHdr", { enabled: true })).enabled, true);
  assert.match((await invoke("logs")).log, /HDR10\+ -> DV P8\.1 active/);
});

test("disable, uninstall, sync, setPeak, setWatcher, and setPaused propagate script failures", async () => {
  const { invoke } = loadServiceWithMock(() => ({
    returnValue: false,
    stdoutString: "",
    stderrString: "permission denied"
  }));

  for (const [cmd, payload] of [
    ["disable", {}],
    ["uninstall", {}],
    ["sync", {}],
    ["setPeak", { mode: "auto" }],
    ["setWatcher", { enabled: true }],
    ["setPaused", { paused: true }]
  ]) {
    const res = await invoke(cmd, payload);
    assert.equal(res.returnValue, false, `${cmd} must fail when script fails`);
    assert.match(res.errorText, /permission denied/);
  }
});

test("sync and enable surface structured REASON errors cleanly", async () => {
  const { invoke } = loadServiceWithMock((_uri, payload) => {
    if (payload.command.includes("HDR_SYNC=1")) {
      return {
        returnValue: false,
        stdoutString: "SYNCED=fail\nREASON=Plugin not installed yet\n",
        stderrString: ""
      };
    }
    return {
      returnValue: false,
      stdoutString: "REFUSED=payload\nREASON=Bundled libgsthdr10plusdv.so not found\n",
      stderrString: ""
    };
  });

  const syncRes = await invoke("sync");
  assert.equal(syncRes.returnValue, false);
  assert.match(syncRes.errorText, /Plugin not installed yet/);

  const enRes = await invoke("enable");
  assert.equal(enRes.returnValue, false);
  assert.match(enRes.errorText, /Bundled libgsthdr10plusdv\.so not found/);
});

test("service passes local KeepAlive activity manager with ref'd timer to webos-service", () => {
  const { keepAlive, timerWasRefed } = loadServiceWithMock(() => ({ returnValue: true, stdoutString: "" }));
  assert.equal(timerWasRefed, true, "KeepAlive idle timer must stay ref'd on webOS");
  assert.ok(keepAlive && typeof keepAlive.create === "function");
  assert.equal(typeof keepAlive.adopt, "function");
  assert.equal(typeof keepAlive.complete, "function");
  let created = null;
  keepAlive.create({}, (res) => { created = res; });
  assert.deepEqual(created, { returnValue: true });
  let adopted = null;
  keepAlive.adopt({}, (res) => { adopted = res; });
  assert.deepEqual(adopted, { payload: { returnValue: true } });
  let completed = null;
  keepAlive.complete({}, (res) => { completed = res; });
  keepAlive.complete({}, (res) => { completed = res; });
  assert.deepEqual(completed, { returnValue: true });
  if (keepAlive.timer && keepAlive.timer.unref) keepAlive.timer.unref();
});

test("elevated service (uid 0) executes /bin/sh directly without calling hbchannel", async () => {
  const { invoke, calls, directExecCalls } = loadServiceWithMock(
    () => { throw new Error("should not call hbchannel when uid === 0"); },
    {
      uid: 0,
      directExecHandler: () => ({
        err: null,
        stdout: "MODEL=OLED65C5PUA\nWEBOS=11.2.0\nREGISTERED=1\n",
        stderr: ""
      })
    }
  );

  const res = await invoke("status");
  assert.equal(res.returnValue, true);
  assert.equal(res.model, "OLED65C5PUA");
  assert.equal(res.registered, true);
  assert.equal(calls.length, 0);
  assert.equal(directExecCalls.length, 1);
  assert.equal(directExecCalls[0].file, "/bin/sh");
  assert.equal(directExecCalls[0].args[0], "-c");
});
