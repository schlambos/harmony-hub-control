import { describe, it, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { resolveSkinPowerAction } from "../public/js/views/control-power.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const SIM_DIR = path.join(HERE, "..");

const TARGET_MAC = "AA:BB:CC:11:22:33";

function startSim() {
  const port = 19100 + Math.floor(Math.random() * 200);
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

async function reqJson(base, p, { method = "GET", body } = {}) {
  const res = await fetch(`${base}${p}`, {
    method,
    headers: body !== undefined ? { "Content-Type": "application/json" } : {},
    body: body !== undefined ? JSON.stringify(body) : undefined,
  });
  return { status: res.status, json: await res.json() };
}

describe("Wake on LAN simulator end-to-end", () => {
  let sim;

  before(async () => {
    sim = await startSim();
  });

  after(() => {
    sim?.child?.kill();
  });

  it("creates, validates, edits, runs in an activity power-on sequence, and deletes a Wake on LAN target", async () => {
    // Version advertises wol-devices
    const ver = await reqJson(sim.base, "/api/version");
    assert.equal(ver.status, 200);
    assert.ok(ver.json.features.includes("wol-devices"));

    // Invalid MAC rejected before storage
    const bad = await reqJson(sim.base, "/api/wol/devices", {
      method: "POST",
      body: {
        devices: [
          {
            entity: "woldeadbeef",
            name: "Bad Target",
            mac: "not-a-mac",
          },
        ],
      },
    });
    assert.equal(bad.status, 422);
    assert.equal(bad.json.ok, false);

    // Add valid Wake on LAN target
    const add = await reqJson(sim.base, "/api/wol/devices", {
      method: "POST",
      body: {
        devices: [
          {
            entity: "woldeadbeef",
            name: "Living Room PC",
            mac: TARGET_MAC,
          },
        ],
      },
    });
    assert.equal(add.status, 200);
    assert.equal(add.json.ok, true);
    assert.deepEqual(add.json.added, ["Living Room PC"]);
    const deviceId = add.json.devices[0].deviceId;
    assert.ok(deviceId);

    // Verify stored DeviceList entry
    const cfg = await reqJson(sim.base, "/api/activity-config");
    const entry = cfg.json.deviceList.DevicesWithFeatures.find((e) => String(e.Device["Id-"]) === deviceId);
    assert.ok(entry);
    assert.equal(entry.Device.Transport, 64);
    assert.equal(entry.Device.AutoDetectedDevice.Id, `melodious-wol-${deviceId}`);
    assert.deepEqual(entry.Commands.map((c) => c.Name), ["Wake"]);
    const pf = entry.DeviceFeatures.find((f) => f.__type === "PowerFeature");
    assert.equal(pf.PowerTypeId, 1);
    assert.equal(pf.PowerOnActions[0].IRCommandName, "Wake");
    assert.deepEqual(pf.PowerOffActions, []);

    // Device-page header power button resolves Wake from PowerFeature.PowerOnActions
    const headerPower = resolveSkinPowerAction({
      mode: "devices",
      currentActivityId: "-1",
      selectedDeviceId: deviceId,
      deviceCommands: entry.Commands.map((c) => ({ name: c.Name, functionId: c["FunctionId-"] ?? 0 })),
      deviceEntry: entry,
    });
    assert.equal(headerPower.kind, "device-power");
    assert.equal(headerPower.deviceId, deviceId);
    assert.equal(headerPower.command, "Wake");

    // Edit in place preserves DeviceId
    const edit = await reqJson(sim.base, "/api/wol/devices", {
      method: "POST",
      body: {
        devices: [
          {
            entity: "woldeadbeef",
            name: "Desk PC",
            mac: TARGET_MAC,
          },
        ],
      },
    });
    assert.equal(edit.status, 200);
    assert.equal(edit.json.devices[0].deviceId, deviceId);

    // Direct /api/wol/cmd wakes the target; a bad MAC is refused
    const cmd = await reqJson(sim.base, "/api/wol/cmd", {
      method: "POST",
      body: {
        device: "woldeadbeef",
        command: "Wake",
        mac: TARGET_MAC,
      },
    });
    assert.equal(cmd.status, 200);
    assert.equal(cmd.json.ok, true);

    const badCmd = await reqJson(sim.base, "/api/wol/cmd", {
      method: "POST",
      body: {
        device: "woldeadbeef",
        command: "Wake",
        mac: "00:00:00:00:00:00",
      },
    });
    assert.equal(badCmd.status, 400);

    // Add device to an activity and run the activity -> fires the wake
    const cfgAfterEdit = await reqJson(sim.base, "/api/activity-config");
    const nextActs = structuredClone(cfgAfterEdit.json.activityList);
    nextActs.Activities.push({
      "Id-": 99911133,
      Name: "Use PC",
      Type: 3,
      Roles: [
        {
          "Id-": 99911134,
          "DeviceId-": Number(deviceId),
          __type: "PowerOnlyActivityRole",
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
        baseRevision: cfgAfterEdit.json.revision,
        activityList: nextActs,
        mapList: cfgAfterEdit.json.mapList,
        functionList: cfgAfterEdit.json.functionList,
      },
    });
    assert.equal(saved.status, 200);

    const run = await reqJson(sim.base, "/api/activity-run", {
      method: "POST",
      body: { activityId: "99911133" },
    });
    assert.equal(run.status, 200);

    const events = await reqJson(sim.base, "/api/sim/events");
    const wakeEv = events.json.events.find((e) => e.type === "wol-wake" && e.source === "activity-start");
    assert.ok(wakeEv, "expected activity-start wol-wake event");
    assert.equal(wakeEv.mac, TARGET_MAC);
    assert.equal(wakeEv.deviceId, deviceId);

    // Deleting while referenced by activity is refused
    const delBlocked = await reqJson(sim.base, "/api/wol/devices", {
      method: "POST",
      body: { devices: [] },
    });
    assert.equal(delBlocked.status, 422);

    // Remove activity then delete device cleanly
    const cfg2 = await reqJson(sim.base, "/api/activity-config");
    const prunedActs = {
      ...cfg2.json.activityList,
      Activities: cfg2.json.activityList.Activities.filter((a) => String(a["Id-"]) !== "99911133"),
    };
    const saved2 = await reqJson(sim.base, "/api/activity-save", {
      method: "POST",
      body: {
        baseRevision: cfg2.json.revision,
        activityList: prunedActs,
        mapList: cfg2.json.mapList,
        functionList: cfg2.json.functionList,
      },
    });
    assert.equal(saved2.status, 200);

    const delOk = await reqJson(sim.base, "/api/wol/devices", {
      method: "POST",
      body: { devices: [] },
    });
    assert.equal(delOk.status, 200);
    assert.deepEqual(delOk.json.removed, ["Desk PC"]);
  });
});
