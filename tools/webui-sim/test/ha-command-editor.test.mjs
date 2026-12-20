// Home Assistant devices get no IR command editor (ha-melodious follow-up):
// the web app hides edit/delete/learn like the other writer-owned devices,
// and the hub (codex_webui + the sim mirror) refuses /ir/update-command
// for them so no client can rewrite an IP command as IR.
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import os from "node:os";
import { fileURLToPath } from "node:url";
import { isAndroidTvDevice } from "../public/js/views/androidtv-model.js";
import { isSwitch2Device } from "../public/js/views/switch2-model.js";
import { isWebOsDevice } from "../public/js/views/webos-model.js";
import { isHubBtEntry } from "../public/js/views/bluetooth-model.js";
import { isHaDevice } from "../public/js/views/remote-model.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.join(HERE, "..", "..", "..");
const SIM_DIR = path.join(ROOT, "tools/webui-sim");

const NOTE = "Commands for this device come from Home Assistant. Rename them there.";

function entry({ id, name, manufacturer, transport, autoId, commandName = "PowerOn" }) {
  return {
    Device: {
      "Id-": id,
      Name: name,
      Manufacturer: manufacturer,
      Model: "Test model",
      Transport: transport,
      AutoDetectedDevice: autoId ? { Id: autoId } : null,
    },
    Commands: [
      {
        "Id-": 39000001,
        Name: commandName,
        TransportType: transport === 64 ? 64 : 1,
        KeyCode: transport === 64 ? "" : "G:Toshiba 32 Bit:(0xE0E040BF)(Repeat)():3",
      },
    ],
    DeviceFeatures: [],
  };
}

function device(e, { isHa = false, isMelodiousBt = false } = {}) {
  const d = e.Device;
  return {
    id: String(d["Id-"]),
    name: d.Name,
    manufacturer: d.Manufacturer ?? "",
    model: d.Model ?? "",
    transport: d.Transport ?? 1,
    isHa,
    isMelodiousBt,
    entry: e,
    commands: e.Commands.map((c) => ({ name: c.Name })),
  };
}

const haEntry = entry({
  id: 39000100, name: "Kitchen", manufacturer: "Home Assistant",
  transport: 64, autoId: "melodious-ha-39000100",
});
const ha = device(haEntry, { isHa: true });
const ir = device(entry({
  id: 74521691, name: "LG TV", manufacturer: "LG", transport: 1, autoId: null,
}));
const androidTv = device(entry({
  id: 39000200, name: "Game Room TV", manufacturer: "Hisense", transport: 64,
  autoId: "melodious-androidtv-39000200",
}));
const switch2 = device(entry({
  id: 39000300, name: "Switch 2", manufacturer: "Nintendo", transport: 64,
  autoId: "melodious-switch2-39000300", commandName: "Wake",
}));
const webos = device(entry({
  id: 39000400, name: "Living Room LG", manufacturer: "LG", transport: 64,
  autoId: "melodious-webos-39000400",
}));
const hubBt = device(entry({
  id: 39000500, name: "Keyboard", manufacturer: "Melodious", transport: 64,
  autoId: "melodious-bt-39000500",
}), { isMelodiousBt: true });
// A stock IP device (a Sony TV upstream): Transport 64 but no HA tag or
// manufacturer, so it is not Home Assistant's (state.js isHa says the same).
const stockIp = device(entry({
  id: 39000600, name: "Sony TV", manufacturer: "Sony", transport: 64, autoId: null,
}));

describe("HA command editor (web app)", () => {
  it("recognises HA devices by their tag, not by transport", () => {
    assert.equal(isHaDevice(ha), true);
    assert.equal(isHaDevice(ir), false);
    assert.equal(isHaDevice(androidTv), false);
    assert.equal(isHaDevice(switch2), false);
    assert.equal(isHaDevice(webos), false);
    assert.equal(isHaDevice(hubBt), false);
    assert.equal(isHaDevice(stockIp), false, "Transport 64 alone is not Home Assistant");
  });

  it("hides edit, delete and learn controls for HA devices while keeping them for IR", () => {
    const src = fs.readFileSync(path.join(SIM_DIR, "public/js/views/devices.js"), "utf8");
    // commandRows(): no per-command ⋮ menu for HA, like the other writer-owned devices.
    assert.match(src, /import \{[^}]*isHaDevice[^}]*\} from "\.\/remote-model\.js"/);
    assert.match(src, /const editable =[^;]*!isHaDevice\(device\)/);
    // renderDevice(): the one-line note where Learn/Import would be.
    assert.ok(src.includes(NOTE), "devices.js shows the Home Assistant note");
    // The ⋮ click itself is guarded, so the menu can't open programmatically.
    assert.match(src, /if \(isAndroidTvDevice\(device\)[^\n]*isHaDevice\(device\)\) return;/);
    // ... while an IR device's gate stays open: with no HA flag its editable
    // expression (which the source now includes) is true.
    const editableFor = (d) => !isAndroidTvDevice(d) && !isSwitch2Device(d) && !isWebOsDevice(d) &&
      !isHubBtEntry(d.entry) && !isHaDevice(d);
    assert.equal(editableFor(ha), false);
    assert.equal(editableFor(ir), true);
    assert.equal(editableFor(androidTv), false);
  });

  it("hides Learn a button and Import codes on Android for HA devices", () => {
    const src = fs.readFileSync(
      path.join(ROOT, "Android/app/src/main/kotlin/app/melodious/ui/devices/DevicesScreen.kt"), "utf8");
    assert.ok(src.includes(NOTE), "CommandsList shows the Home Assistant note");
    assert.match(src, /else if \(device\.isHomeAssistant\) \{/);
    const model = fs.readFileSync(
      path.join(ROOT, "Android/core-protocol/src/main/kotlin/app/melodious/protocol/model/HubModels.kt"), "utf8");
    assert.match(model, /autoDetectedId\.startsWith\("melodious-ha-"\)/,
      "Android recognises HA by the same tag as the web app");
  });
});

describe("codex_webui /ir/update-command (C harness)", () => {
  it("refuses a Home Assistant device and still updates an IR device", () => {
    const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "codex-ha-update-test-"));
    const deviceList = path.join(tmpDir, "DeviceList.json");
    const harnessC = path.join(tmpDir, "harness.c");
    const harnessBin = path.join(tmpDir, "harness");

    const haDevice = {
      Device: {
        "Id-": 90000001, Name: "Kitchen", Manufacturer: "Home Assistant",
        Model: "Home Assistant device", Transport: 64,
        AutoDetectedDevice: { Id: "melodious-ha-90000001" },
      },
      Commands: [{
        "Id-": 99000001, Name: "PowerOn", TransportType: 64, KeyCode: "",
        Raw: null, ProtocolId: 2, Parameters: [{ Key: "{c}", Value: "light.kitchen:turn_on" }],
      }],
      DeviceFeatures: [],
    };
    const irDevice = {
      Device: {
        "Id-": 1001, Name: "Receiver", Manufacturer: "LG", Model: "AVR", Transport: 1,
      },
      Commands: [{
        "Id-": 39000001, Name: "PowerOn", TransportType: 1,
        KeyCode: "G:Toshiba 32 Bit:(0xE0E040BF)(Repeat)():3", ProtocolId: 2,
      }],
      DeviceFeatures: [],
    };
    fs.writeFileSync(deviceList, JSON.stringify({ DevicesWithFeatures: [haDevice, irDevice] }));
    fs.writeFileSync(path.join(tmpDir, "ProtocolList.json"),
      JSON.stringify({ Protocols: [{ "Id-": 2, Name: "Toshiba 32 Bit" }] }));
    for (const name of ["FunctionList.json", "ActivityList.json", "MapList.json", "AutomationConfig.json"]) {
      fs.writeFileSync(path.join(tmpDir, name), "{}");
    }
    fs.mkdirSync(path.join(tmpDir, "backups"));

    fs.writeFileSync(harnessC, `
#define DEVICE_LIST "${deviceList.replace(/\\/g, "\\\\")}"
#define PROTOCOL_LIST "${path.join(tmpDir, "ProtocolList.json").replace(/\\/g, "\\\\")}"
#define FUNCTION_LIST "${path.join(tmpDir, "FunctionList.json").replace(/\\/g, "\\\\")}"
#define ACTIVITY_LIST "${path.join(tmpDir, "ActivityList.json").replace(/\\/g, "\\\\")}"
#define MAP_LIST "${path.join(tmpDir, "MapList.json").replace(/\\/g, "\\\\")}"
#define AUTOMATION_CONFIG "${path.join(tmpDir, "AutomationConfig.json").replace(/\\/g, "\\\\")}"
#define RESOURCE_BACKUP_DIR "${path.join(tmpDir, "backups").replace(/\\/g, "\\\\")}"
#define RESOURCE_RELOAD_FLAG "${path.join(tmpDir, "reload").replace(/\\/g, "\\\\")}"
#define HUB_ID_FILE "${path.join(tmpDir, "hub_id").replace(/\\/g, "\\\\")}"
#define CODEX_WEBUI_NO_MAIN 1
#include "webui_test_unity.c"

static void run_update(const char *body, char *out, size_t outlen) {
    int sv[2];
    struct request req;
    ssize_t n = 0, got;
    pid_t pid;
    memset(&req, 0, sizeof(req));
    strcpy(req.method, "POST");
    strcpy(req.path, "/ir/update-command");
    req.body = (char *)body;
    req.body_len = strlen(body);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) _exit(2);
    /* The handler runs in a child (as on the hub), so a reply bigger than the
       socket buffer doesn't block it. */
    pid = fork();
    if (pid == 0) {
        close(sv[1]);
        handle_ir_update_command(sv[0], &req);
        close(sv[0]);
        _exit(0);
    }
    close(sv[0]);
    while ((got = read(sv[1], out + n, outlen - 1 - n)) > 0) n += got;
    out[n > 0 ? n : 0] = 0;
    close(sv[1]);
    waitpid(pid, NULL, 0);
}

int main(void) {
    static char resp[1 << 20];
    char *before;
    size_t before_len = 0;

    before = read_file_alloc(DEVICE_LIST, 1 << 20, &before_len);
    if (!before) return 10;

    /* HA device: refused with 400 and the file is untouched. */
    run_update("deviceId=90000001&oldName=PowerOn&name=PowerOnRenamed&mode=nec&protocol=2&nec=E0E040BF", resp, sizeof(resp));
    if (!strstr(resp, "400 Bad Request")) return 11;
    if (!strstr(resp, "come from Home Assistant")) return 12;
    {
        char *after = read_file_alloc(DEVICE_LIST, 1 << 20, NULL);
        int same = after && strcmp(before, after) == 0;
        free(after);
        if (!same) return 13;
    }
    /* IR device: still updated, 200, and the stored command changed. */
    run_update("deviceId=1001&oldName=PowerOn&name=PowerOnRenamed&mode=nec&protocol=2&nec=E0E040BF", resp, sizeof(resp));
    if (strstr(resp, "400 Bad Request")) return 14;
    if (!strstr(resp, "200 OK")) return 15;
    {
        char *after = read_file_alloc(DEVICE_LIST, 1 << 20, NULL);
        if (!after || !strstr(after, "PowerOnRenamed")) { free(after); return 16; }
        free(after);
    }
    free(before);
    return 0;
}
`);

    try {
      execFileSync(
        "cc",
        ["-std=gnu99", "-O0", "-w", "-I", path.join(ROOT, "payload/source"), "-I", path.join(ROOT, "payload/source/webui"), "-I", path.join(ROOT, "tools"), "-o", harnessBin, harnessC],
        { stdio: "pipe" },
      );
      execFileSync(harnessBin, [], { stdio: "pipe" });
    } finally {
      fs.rmSync(tmpDir, { recursive: true, force: true });
    }
  });
});

function startCopiedSim() {
  return new Promise((resolve, reject) => {
    const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "webui-sim-ha-test-"));
    const copyDir = path.join(tmpDir, "webui-sim");
    fs.cpSync(SIM_DIR, copyDir, { recursive: true });
    const fixturePath = path.join(copyDir, "fixtures/activity-config.json");
    const fixture = JSON.parse(fs.readFileSync(fixturePath, "utf8"));
    fixture.deviceList.DevicesWithFeatures.push({
      Device: {
        "Id-": 39000100, Name: "Kitchen", Manufacturer: "Home Assistant",
        Model: "Home Assistant device", Transport: 64,
        AutoDetectedDevice: { Id: "melodious-ha-39000100" },
      },
      Commands: [{
        "Id-": 99000100, Name: "PowerOn", TransportType: 64, KeyCode: "",
        Parameters: [{ Key: "{c}", Value: "light.kitchen:turn_on" }],
      }],
      DeviceFeatures: [],
    });
    fs.writeFileSync(fixturePath, JSON.stringify(fixture));
    const port = 19300 + Math.floor(Math.random() * 200);
    const child = spawn(process.execPath, [path.join(copyDir, "server.mjs")], {
      env: { ...process.env, PORT: String(port) },
      stdio: ["ignore", "pipe", "pipe"],
    });
    let out = "";
    const timer = setTimeout(() => {
      child.kill();
      reject(new Error(`sim did not start: ${out}`));
    }, 15000);
    child.stdout.on("data", (chunk) => {
      out += chunk.toString();
      if (out.includes("Listening")) {
        clearTimeout(timer);
        resolve({ child, tmpDir, base: `http://127.0.0.1:${port}` });
      }
    });
    child.stderr.on("data", (chunk) => { out += chunk.toString(); });
    child.on("exit", (code) => {
      clearTimeout(timer);
      reject(new Error(`sim exited (${code}): ${out}`));
    });
  });
}

async function postForm(base, p, fields) {
  const res = await fetch(`${base}${p}`, {
    method: "POST",
    headers: { "Content-Type": "application/x-www-form-urlencoded" },
    body: new URLSearchParams(fields).toString(),
  });
  return { status: res.status, text: await res.text() };
}

describe("simulator /ir/update-command", () => {
  it("refuses a Home Assistant device and still updates an IR device", async () => {
    const sim = await startCopiedSim();
    try {
      const refused = await postForm(sim.base, "/ir/update-command", {
        deviceId: "39000100", oldName: "PowerOn", name: "PowerOnRenamed",
        mode: "nec", protocol: "2", nec: "E0E040BF",
      });
      assert.equal(refused.status, 400);
      assert.match(refused.text, /come from Home Assistant/);

      const cfgAfterRefusal = await (await fetch(`${sim.base}/api/activity-config`)).json();
      const haCommands = cfgAfterRefusal.deviceList.DevicesWithFeatures
        .find((e) => String(e.Device["Id-"]) === "39000100").Commands.map((c) => c.Name);
      assert.ok(haCommands.includes("PowerOn"));
      assert.ok(!haCommands.includes("PowerOnRenamed"));

      const updated = await postForm(sim.base, "/ir/update-command", {
        deviceId: "74521691", oldName: "Home", name: "HomeRenamed",
        mode: "nec", protocol: "2", nec: "E0E040BF",
      });
      assert.equal(updated.status, 200);
      const cfgAfterUpdate = await (await fetch(`${sim.base}/api/activity-config`)).json();
      const irCommands = cfgAfterUpdate.deviceList.DevicesWithFeatures
        .find((e) => String(e.Device["Id-"]) === "74521691").Commands.map((c) => c.Name);
      assert.ok(irCommands.includes("HomeRenamed"));
      assert.ok(!irCommands.includes("Home"));
    } finally {
      sim.child.kill();
      fs.rmSync(sim.tmpDir, { recursive: true, force: true });
    }
  });
});
