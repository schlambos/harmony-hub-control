import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { resolveSkinPowerAction } from "../public/js/views/control-power.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const SIM_DIR = path.join(HERE, "..");

const WII_MAC = "00:22:4C:D5:E8:01";

function startSim() {
  const port = 18900 + Math.floor(Math.random() * 200);
  return new Promise((resolve, reject) => {
    const child = spawn(process.execPath, [path.join(SIM_DIR, "server.mjs")], {
      env: { ...process.env, PORT: String(port) },
      stdio: ["ignore", "pipe", "pipe"],
    });
    let out = "";
    const timer = setTimeout(() => {
      child.kill();
      reject(new Error(`sim did not start: ${out}`));
    }, 8000);
    child.stdout.on("data", (chunk) => {
      out += chunk.toString();
      if (out.includes("Listening")) {
        clearTimeout(timer);
        resolve({ child, base: `http://127.0.0.1:${port}` });
      }
    });
    child.stderr.on("data", (chunk) => {
      out += chunk.toString();
    });
    child.on("exit", (code) => {
      clearTimeout(timer);
      reject(new Error(`sim exited (${code}): ${out}`));
    });
  });
}

async function reqJson(base, p, { method = "GET", body, form } = {}) {
  const headers = {};
  let payload;
  if (body !== undefined) {
    headers["Content-Type"] = "application/json";
    payload = JSON.stringify(body);
  } else if (form !== undefined) {
    headers["Content-Type"] = "application/x-www-form-urlencoded";
    payload = new URLSearchParams(form).toString();
  }
  const res = await fetch(`${base}${p}`, { method, headers, body: payload });
  return { status: res.status, json: await res.json() };
}

describe("Wii power simulator end-to-end", () => {
  let sim;

  before(async () => {
    sim = await startSim();
  });

  after(() => {
    sim?.child?.kill();
  });

  it("creates, validates, edits, pairs, powers, runs in an activity sequence, and deletes a Wii device", async () => {
    // Version advertises wii-power
    const ver = await reqJson(sim.base, "/api/version");
    assert.equal(ver.status, 200);
    assert.ok(ver.json.features.includes("wii-power"));

    // Same-origin gate: a form post is refused before validation
    const formPost = await reqJson(sim.base, "/api/wii/devices", {
      method: "POST",
      form: { devices: "[]" },
    });
    assert.equal(formPost.status, 403);

    // Invalid MAC rejected before storage
    const bad = await reqJson(sim.base, "/api/wii/devices", {
      method: "POST",
      body: { devices: [{ entity: "wiideadbeef", name: "Bad Wii", wiiMac: "not-a-mac" }] },
    });
    assert.equal(bad.status, 422);
    assert.equal(bad.json.ok, false);

    // Invalid entity id rejected
    const badId = await reqJson(sim.base, "/api/wii/devices", {
      method: "POST",
      body: { devices: [{ entity: "wii;id", name: "Bad Wii", wiiMac: WII_MAC }] },
    });
    assert.equal(badId.status, 422);

    // Add valid Wii power device
    const add = await reqJson(sim.base, "/api/wii/devices", {
      method: "POST",
      body: { devices: [{ entity: "wiideadbeef", name: "Nintendo Wii", wiiMac: "00-22-4c-d5-e8-01" }] },
    });
    assert.equal(add.status, 200);
    assert.equal(add.json.ok, true);
    assert.deepEqual(add.json.added, ["Nintendo Wii"]);
    const deviceId = add.json.devices[0].deviceId;
    assert.ok(deviceId);

    // Verify stored DeviceList entry
    const cfg = await reqJson(sim.base, "/api/activity-config");
    const entry = cfg.json.deviceList.DevicesWithFeatures.find((e) => String(e.Device["Id-"]) === deviceId);
    assert.ok(entry);
    assert.equal(entry.Device.Transport, 64);
    assert.equal(entry.Device.AutoDetectedDevice.Id, `melodious-wii-${deviceId}`);
    assert.deepEqual(entry.Commands.map((c) => c.Name), ["PowerOn", "PowerOff", "PowerToggle"]);
    const tokens = Object.fromEntries(entry.Device.Tokens.Parameters.map((p) => [p.Key, p.Value]));
    assert.equal(tokens["{d}"], "wiideadbeef");
    assert.equal(tokens["{wmac}"], WII_MAC);
    const pf = entry.DeviceFeatures.find((f) => f.__type === "PowerFeature");
    assert.equal(pf.PowerTypeId, 1);
    assert.equal(pf.PowerOnActions[0].IRCommandName, "PowerOn");
    assert.equal(pf.PowerOffActions[0].IRCommandName, "PowerOff");
    assert.deepEqual(pf.PowerToggleActions, []);

    // Header power button resolves PowerOn
    const headerPower = resolveSkinPowerAction({
      mode: "devices",
      currentActivityId: "-1",
      selectedDeviceId: deviceId,
      deviceCommands: entry.Commands.map((c) => ({ name: c.Name, functionId: c["FunctionId-"] ?? 0 })),
      deviceEntry: entry,
    });
    assert.equal(headerPower.kind, "device-power");
    assert.equal(headerPower.command, "PowerOff"); // the power key prefers the off direction

    // Edit in place preserves DeviceId
    const edit = await reqJson(sim.base, "/api/wii/devices", {
      method: "POST",
      body: { devices: [{ entity: "wiideadbeef", name: "Basement Wii", wiiMac: WII_MAC }] },
    });
    assert.equal(edit.status, 200);
    assert.equal(edit.json.devices[0].deviceId, deviceId);

    // Discover answers with the console the sync search found
    const disc = await reqJson(sim.base, "/api/wii/discover", {
      method: "POST",
      body: { timeout: 30 },
    });
    assert.equal(disc.status, 200);
    assert.equal(disc.json.ok, true);
    assert.match(disc.json.wiiMac, /^([0-9A-F]{2}:){5}[0-9A-F]{2}$/);

    // Unpaired standby Wii ignores the wake connection
    const offProbe = await reqJson(sim.base, "/api/wii/cmd", {
      method: "POST",
      body: { device: "wiideadbeef", command: "State", wiiMac: WII_MAC },
    });
    assert.equal(offProbe.status, 200);
    assert.equal(offProbe.json.state, "off");

    const unpaired = await reqJson(sim.base, "/api/wii/cmd", {
      method: "POST",
      body: { device: "wiideadbeef", command: "PowerOn", wiiMac: WII_MAC },
    });
    assert.equal(unpaired.status, 422);
    assert.equal(unpaired.json.state, "unreachable");

    // Pair, then power works
    const pair = await reqJson(sim.base, "/api/wii/pair", {
      method: "POST",
      body: { timeout: 90 },
    });
    assert.equal(pair.status, 200);
    assert.equal(pair.json.paired, true);

    const on = await reqJson(sim.base, "/api/wii/cmd", {
      method: "POST",
      body: { device: "wiideadbeef", command: "PowerOn", wiiMac: WII_MAC },
    });
    assert.equal(on.status, 200);
    assert.equal(on.json.state, "on");

    const toggle = await reqJson(sim.base, "/api/wii/cmd", {
      method: "POST",
      body: { device: "wiideadbeef", command: "PowerToggle", wiiMac: WII_MAC },
    });
    assert.equal(toggle.json.state, "off");

    // Bad command and bad MAC rejected
    const badCmd = await reqJson(sim.base, "/api/wii/cmd", {
      method: "POST",
      body: { device: "wiideadbeef", command: "Eject", wiiMac: WII_MAC },
    });
    assert.equal(badCmd.status, 400);
    const injMac = await reqJson(sim.base, "/api/wii/cmd", {
      method: "POST",
      body: { device: "wiideadbeef", command: "PowerOn", wiiMac: "$(id)" },
    });
    assert.equal(injMac.status, 400);

    // Add to an activity: start fires PowerOn, "all off" fires PowerOff
    const cfg2 = await reqJson(sim.base, "/api/activity-config");
    const nextActs = structuredClone(cfg2.json.activityList);
    nextActs.Activities.push({
      "Id-": 99912233,
      Name: "Play Wii",
      Type: 3,
      Roles: [
        {
          "Id-": 99912234,
          "DeviceId-": Number(deviceId),
          __type: "PlayGameActivityRole",
          PowerOnOrder: 1,
          PowerOffOrder: 1,
          SelectedInput: null,
          NextDevicePowerOnDelay: null,
        },
      ],
    });
    const saved = await reqJson(sim.base, "/api/activity-save", {
      method: "POST",
      body: {
        baseRevision: cfg2.json.revision,
        activityList: nextActs,
        mapList: cfg2.json.mapList,
        functionList: cfg2.json.functionList,
      },
    });
    assert.equal(saved.status, 200);

    const run = await reqJson(sim.base, "/api/activity-run", {
      method: "POST",
      body: { activityId: "99912233" },
    });
    assert.equal(run.status, 200);

    let events = await reqJson(sim.base, "/api/sim/events");
    const onEv = events.json.events.find((e) => e.type === "wii-power" && e.source === "activity-start");
    assert.ok(onEv, "expected activity-start wii-power event");
    assert.equal(onEv.command, "PowerOn");
    assert.equal(onEv.wiiMac, WII_MAC);

    const stop = await reqJson(sim.base, "/api/activity-run", {
      method: "POST",
      body: { activityId: "-1" },
    });
    assert.equal(stop.status, 200);
    events = await reqJson(sim.base, "/api/sim/events");
    const offEv = events.json.events.find((e) => e.type === "wii-power" && e.source === "activity-stop");
    assert.ok(offEv, "expected activity-stop wii-power event");
    assert.equal(offEv.command, "PowerOff");

    // Deleting while referenced by the activity is refused
    const delBlocked = await reqJson(sim.base, "/api/wii/devices", {
      method: "POST",
      body: { devices: [] },
    });
    assert.equal(delBlocked.status, 422);

    // Remove the activity, then delete the device cleanly
    const cfg3 = await reqJson(sim.base, "/api/activity-config");
    const prunedActs = {
      ...cfg3.json.activityList,
      Activities: cfg3.json.activityList.Activities.filter((a) => String(a["Id-"]) !== "99912233"),
    };
    const saved2 = await reqJson(sim.base, "/api/activity-save", {
      method: "POST",
      body: {
        baseRevision: cfg3.json.revision,
        activityList: prunedActs,
        mapList: cfg3.json.mapList,
        functionList: cfg3.json.functionList,
      },
    });
    assert.equal(saved2.status, 200);

    const delOk = await reqJson(sim.base, "/api/wii/devices", {
      method: "POST",
      body: { devices: [] },
    });
    assert.equal(delOk.status, 200);
    assert.deepEqual(delOk.json.removed, ["Basement Wii"]);
  });
});
