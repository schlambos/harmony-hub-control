// External USB Wi-Fi (/api/usb-wifi) simulator tests: the toggle, the
// active radio, and the stock-kernel gate (shown disabled, never saved).
import { describe, it, before, after, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 18990 + Math.floor(Math.random() * 90);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

const post = (path, body) => fetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json" },
  body: JSON.stringify(body),
});
const postRaw = (path, raw, headers = { "Content-Type": "application/json" }) =>
  fetch(`${BASE}${path}`, { method: "POST", headers, body: raw });

before(async () => {
  proc = spawn(process.execPath, [SERVER], { env: { ...process.env, PORT: String(PORT) }, stdio: ["ignore", "pipe", "pipe"] });
  await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error("simulator didn't start")), 10000);
    proc.stdout.on("data", (chunk) => {
      if (String(chunk).includes("Listening")) { clearTimeout(timer); resolve(); }
    });
    proc.on("exit", (code) => reject(new Error(`simulator exited (${code})`)));
  });
});
after(() => proc?.kill());
beforeEach(() => post("/api/sim/reset", {}));

describe("simulator /api/usb-wifi", () => {
  it("starts off on the built-in radio and toggles on 6.18", async () => {
    const initial = await (await fetch(`${BASE}/api/usb-wifi`)).json();
    assert.deepEqual(
      { supported: initial.supported, enabled: initial.enabled, radio: initial.radio },
      { supported: true, enabled: false, radio: "builtin" });
    const on = await (await post("/api/usb-wifi", { enabled: true })).json();
    assert.equal(on.enabled, true);
    assert.equal(on.radio, "usb");
    assert.equal(on.chip, "MT7610U");
    const overview = await (await fetch(`${BASE}/api/network-overview`)).json();
    assert.equal(overview.wifi.radio, "usb");
    assert.equal(overview.usbWifi.enabled, true);
    assert.equal(overview.usbWifi.supported, true);
    const off = await (await post("/api/usb-wifi", { enabled: false })).json();
    assert.equal(off.enabled, false);
    assert.equal(off.radio, "builtin");
  });

  it("on a stock hub: supported:false, POST refused, setting never saved", async () => {
    await post("/api/sim/usb-wifi", { supported: false });
    const st = await (await fetch(`${BASE}/api/usb-wifi`)).json();
    assert.equal(st.supported, false);
    assert.equal(st.enabled, false);
    const res = await post("/api/usb-wifi", { enabled: true });
    assert.equal(res.status, 409);
    const after = await (await fetch(`${BASE}/api/usb-wifi`)).json();
    assert.equal(after.enabled, false);
    const overview = await (await fetch(`${BASE}/api/network-overview`)).json();
    assert.equal(overview.usbWifi.supported, false);
  });

  it("rejects malformed and cross-site posts like the hub", async () => {
    assert.equal((await postRaw("/api/usb-wifi", '{"enabled":1}')).status, 400);
    assert.equal((await postRaw("/api/usb-wifi", '{"enabled":true}', { "Content-Type": "application/x-www-form-urlencoded" })).status, 403);
    const st = await (await fetch(`${BASE}/api/usb-wifi`)).json();
    assert.equal(st.enabled, false);
  });
});
