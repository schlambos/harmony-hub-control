import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const { basicAuthHeader, createSettingsStore } = require("../src/settings.js");
const { createSchemeHandler } = require("../src/scheme.js");
const { discoverHubs } = require("../src/discovery.js");

function makeFakeSafeStorage(available = true) {
  return {
    isEncryptionAvailable: () => available,
    encryptString: (str) =>
      Buffer.from(`ENC:${Buffer.from(str, "utf8").toString("base64")}`, "utf8"),
    decryptString: (buf) => {
      const text = Buffer.from(buf).toString("utf8");
      assert.ok(text.startsWith("ENC:"));
      return Buffer.from(text.slice(4), "base64").toString("utf8");
    },
  };
}

function makeTempShellDir() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-switch-shell-"));
  const inline = "window.HARMONY_SIM=false;window.HARMONY_PRODUCTION=true;";
  fs.writeFileSync(
    path.join(dir, "index.html"),
    `<!doctype html><html><head><script>${inline}</script><script src="/assets/harmony-shell.js" defer></script></head><body>ok</body></html>`
  );
  fs.writeFileSync(path.join(dir, "harmony-shell.js"), "console.log('shell');");
  fs.writeFileSync(path.join(dir, "harmony-shell.css"), "body{background:#0e1014}");
  fs.writeFileSync(path.join(dir, "activity-ui.js"), "console.log('editor');");
  fs.writeFileSync(path.join(dir, "activity-ui.css"), ".editor{}");
  return dir;
}

// A fake hub on 127.0.0.1 with its own sign-in and its own config.
function startFakeHub({ user = null, pass = "", config }) {
  const seenAuth = [];
  const expected = user ? `Basic ${Buffer.from(`${user}:${pass}`, "utf8").toString("base64")}` : null;
  const server = http.createServer((req, res) => {
    seenAuth.push(req.headers.authorization ?? null);
    if (expected && req.headers.authorization !== expected) {
      res.writeHead(401, {
        "Content-Type": "application/json; charset=utf-8",
        "WWW-Authenticate": 'Basic realm="Harmony Hub Control"',
      });
      res.end(JSON.stringify({ ok: false, error: "authentication required" }));
      return;
    }
    if (req.url === "/api/system-status") {
      res.writeHead(200, { "Content-Type": "application/json; charset=utf-8" });
      res.end(JSON.stringify({ ok: true, firmware: "9.9.9-test", uname: "TestHub" }));
    } else if (req.url === "/api/activity-config") {
      res.writeHead(200, { "Content-Type": "application/json; charset=utf-8" });
      res.end(JSON.stringify(config));
    } else {
      res.writeHead(404, { "Content-Type": "application/json; charset=utf-8" });
      res.end(JSON.stringify({ ok: false, error: "not found" }));
    }
  });
  return new Promise((resolve) => {
    server.listen(0, "127.0.0.1", () => resolve({ server, port: server.address().port, seenAuth }));
  });
}

function stopFakeHub(hub) {
  return new Promise((resolve) => hub.server.close(resolve));
}

test("two hubs: connect A, switch to B, back to A; each lands on its own config and sign-in", async () => {
  const hubA = await startFakeHub({
    user: "owner",
    pass: "apass",
    config: { ok: true, hub: "A", activities: [{ id: "1", name: "Watch TV" }] },
  });
  const hubB = await startFakeHub({
    config: { ok: true, hub: "B", activities: [{ id: "2", name: "Listen to Music" }] },
  });
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-switch-test-"));
  const shellDir = makeTempShellDir();
  try {
    const store = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    const a = store.setHub({ host: "127.0.0.1", port: hubA.port, hubId: "HUB-A", name: "amber_bear" });
    const b = store.setHub({ host: "127.0.0.1", port: hubB.port, hubId: "HUB-B", name: "brave_fox" });
    assert.equal(a.added, true);
    assert.equal(b.added, true);
    store.setHubAuth({ username: "owner", password: "apass", id: a.hub.id });

    const handler = createSchemeHandler({
      shellDir,
      getHub: () => store.getHub(),
      getSavedAuthHeader: (hub) => store.getHubAuthHeader(hub),
    });
    const getConfig = async () => {
      const res = await handler.handle(new Request("melodious://app/api/activity-config"));
      return { status: res.status, body: JSON.parse(await res.text()) };
    };

    store.setActiveHub(a.hub.id);
    let res = await getConfig();
    assert.equal(res.status, 200);
    assert.equal(res.body.hub, "A");
    assert.equal(res.body.activities[0].name, "Watch TV");

    store.setActiveHub(b.hub.id);
    res = await getConfig();
    assert.equal(res.status, 200);
    assert.equal(res.body.hub, "B");
    assert.equal(res.body.activities[0].name, "Listen to Music");

    store.setActiveHub(a.hub.id);
    res = await getConfig();
    assert.equal(res.status, 200);
    assert.equal(res.body.hub, "A");

    const expectedA = basicAuthHeader("owner", "apass");
    assert.ok(hubA.seenAuth.length > 0);
    assert.ok(hubA.seenAuth.every((h) => h === expectedA), "hub A sees only its own sign-in");
    assert.ok(hubB.seenAuth.length > 0);
    assert.ok(hubB.seenAuth.every((h) => h === null), "hub B never sees hub A's sign-in");
  } finally {
    await stopFakeHub(hubA);
    await stopFakeHub(hubB);
    fs.rmSync(dir, { recursive: true, force: true });
    fs.rmSync(shellDir, { recursive: true, force: true });
  }
});

test("discovery with two stored hubs sends each probe only its own header", async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-switch-disc-"));
  try {
    const store = createSettingsStore({ dir, safeStorage: makeFakeSafeStorage(true), env: {} });
    const a = store.setHub({ host: "10.0.0.21", port: 8080, name: "amber_bear" });
    const b = store.setHub({ host: "10.0.0.22", port: 8080, name: "brave_fox" });
    store.setHubAuth({ username: "a", password: "pa", id: a.hub.id });
    store.setHubAuth({ username: "b", password: "pb", id: b.hub.id });

    function createFakeSocket(hosts) {
      const emitter = new EventEmitter();
      emitter.bind = (_port, cb) => setImmediate(cb);
      emitter.setBroadcast = () => {};
      emitter.send = (_buf, _offset, _len, _port, _addr, cb) => {
        cb?.(null);
        setImmediate(() => {
          const pkt = "HTTP/1.1 200 OK\r\nST: urn:myharmony-com:device:harmony:1\r\n\r\n";
          for (const host of hosts) emitter.emit("message", Buffer.from(pkt), { address: host });
        });
      };
      emitter.close = () => {};
      return emitter;
    }

    const seen = {};
    const requestImpl = (opts, cb) => {
      const req = new EventEmitter();
      req.end = () => {
        setImmediate(() => {
          seen[opts.host] = opts.headers.Authorization ?? null;
          const res = new EventEmitter();
          res.statusCode = 200;
          res.resume = () => {};
          cb(res);
          res.emit("data", Buffer.from(JSON.stringify({ firmware: "9.9.9-test" })));
          res.emit("end");
        });
      };
      req.destroy = () => {};
      return req;
    };

    await discoverHubs({
      timeoutMs: 40,
      createSocket: () => createFakeSocket(["10.0.0.21", "10.0.0.22", "10.0.0.23"]),
      requestImpl,
      authHeaderFor: (candidate) => store.getHubAuthHeader(candidate),
    });

    assert.deepEqual(seen, {
      "10.0.0.21": basicAuthHeader("a", "pa"),
      "10.0.0.22": basicAuthHeader("b", "pb"),
      "10.0.0.23": null,
    });
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
