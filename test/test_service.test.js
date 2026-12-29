/* SPDX-License-Identifier: LGPL-2.1-or-later
 * test_service.test.js -- Unit tests for app/service/service.js using Node's
 * built-in test runner with a mocked webos-service bus.
 */
"use strict";

const test = require("node:test");
const assert = require("node:assert/strict");
const Module = require("node:module");
const path = require("node:path");

function loadServiceWithMock(execHandler) {
  const registered = {};
  const calls = [];

  class FakeService {
    constructor(name) { this.name = name; }
    register(cmd, fn) { registered[cmd] = fn; }
    call(uri, payload, cb) {
      calls.push({ uri, payload });
      const res = execHandler(uri, payload, calls.length);
      setImmediate(() => cb({ payload: res }));
    }
  }

  const servicePath = path.resolve(__dirname, "../app/service/service.js");
  delete require.cache[servicePath];

  const origLoad = Module._load;
  Module._load = function (req, parent, isMain) {
    if (req === "webos-service") return FakeService;
    return origLoad.call(this, req, parent, isMain);
  };
  try {
    require(servicePath);
  } finally {
    Module._load = origLoad;
  }

  function invoke(cmd, payload = {}) {
    return new Promise((resolve) => {
      assert.ok(registered[cmd], `Command ${cmd} not registered`);
      registered[cmd]({ payload, respond: resolve });
    });
  }

  return { invoke, calls, registered };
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

test("enable, disable, uninstall, setPaused, setAppHdr, and logs work cleanly", async () => {
  const { invoke } = loadServiceWithMock((_uri, payload) => {
    const cmd = payload.command;
    if (cmd.includes("HDR_DISABLE=1")) return { returnValue: true, stdoutString: "DISABLED=1\n" };
    if (cmd.includes("HDR_UNINSTALL=1")) return { returnValue: true, stdoutString: "UNINSTALLED=1\n" };
    if (cmd.includes('HDR_PAUSE="on"')) return { returnValue: true, stdoutString: "PAUSED=1\n" };
    if (cmd.includes('HDR_APPHDR="on"')) return { returnValue: true, stdoutString: "APPHDR=on\n" };
    if (cmd.includes("plugin.log")) return { returnValue: true, stdout: "HDR10+ -> DV P8.1 active\n" };
    return { returnValue: true, stdoutString: "APPLIED=ok\nDTS25_ACTIVE=1\nDTS25_FEL=0\n" };
  });

  assert.equal((await invoke("enable")).applied, true);
  assert.equal((await invoke("disable")).disabled, true);
  assert.equal((await invoke("uninstall")).uninstalled, true);
  assert.equal((await invoke("setPaused", { paused: true })).paused, true);
  assert.equal((await invoke("setAppHdr", { enabled: true })).enabled, true);
  assert.match((await invoke("logs")).log, /HDR10\+ -> DV P8\.1 active/);
});
