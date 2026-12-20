// #307: the hub remembers each device's input across reboots, and the app can
// correct that record without sending anything. These check what the web app
// posts (the hub's own parser is checked by tools/device-state-test), and what
// the Fix it sheet offers: a relative-input device has no `Input<Name>` command
// to resend, so the send-nothing row is the only input fix it gets.
import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { getDeviceState, setDeviceState } from "../public/js/api.js";
import { fixItDevices } from "../public/js/views/remote-model.js";

const ROOT = join(dirname(fileURLToPath(import.meta.url)), "../../..");
const SERVER = readFileSync(join(ROOT, "payload/source/webui/routes_activities.c"), "utf8");

/* A device whose inputs are walked (InputFeature.InputType 2), like the TV in
   issue #307: Input, then Up or Down, then OK. It has no Input<Name> command,
   so inputCommandFor() finds nothing to resend. */
function cycleTv({ id = "12345678", name = "Denver TV" } = {}) {
  const entry = {
    Device: { "Id-": Number(id), Name: name, Manufacturer: "Denver", Transport: 1 },
    Commands: [
      { "Id-": 1, Name: "PowerOn", TransportType: 1 },
      { "Id-": 2, Name: "PowerOff", TransportType: 1 },
      { "Id-": 3, Name: "Input", TransportType: 1 },
      { "Id-": 4, Name: "DirectionUp", TransportType: 1 },
      { "Id-": 5, Name: "DirectionDown", TransportType: 1 },
      { "Id-": 6, Name: "Select", TransportType: 1 },
    ],
    DeviceFeatures: [
      {
        __type: "PowerFeature",
        PowerTypeId: 1,
        PowerOnActions: [{ __type: "IRDevAction", IRCommandName: "PowerOn" }],
        PowerOffActions: [{ __type: "IRDevAction", IRCommandName: "PowerOff" }],
      },
      {
        __type: "InputFeature",
        InputType: 2,
        Inputs: [
          { InputName: "TV", InputOrder: 1, IsActiveInput: true },
          { InputName: "HDMI 1", InputOrder: 2, IsActiveInput: true },
          { InputName: "HDMI 2", InputOrder: 3, IsActiveInput: true },
          { InputName: "HDMI 3", InputOrder: 4, IsActiveInput: true },
        ],
      },
    ],
  };
  return {
    id: String(id),
    name,
    manufacturer: "Denver",
    transport: 1,
    entry,
    inputs: ["TV", "HDMI 1", "HDMI 2", "HDMI 3"],
    commands: entry.Commands.map((c) => ({ name: c.Name, functionId: c["Id-"] })),
  };
}

const activity = {
  "Id-": 5,
  Name: "Watch TV",
  Roles: [{ __type: "DisplayActivityRole", "DeviceId-": 12345678, SelectedInput: { Name: "HDMI 2" } }],
};

const origFetch = globalThis.fetch;
let calls = [];
let answer = () => [200, { ok: true }];

function useFakeHub() {
  calls = [];
  globalThis.fetch = async (url, options = {}) => {
    calls.push({ url: String(url), method: options.method ?? "GET", body: options.body, headers: options.headers });
    const [status, json] = answer(String(url), options);
    return { ok: status < 400, status, text: async () => JSON.stringify(json) };
  };
}

describe("api device state", () => {
  beforeEach(useFakeHub);
  afterEach(() => { globalThis.fetch = origFetch; });

  it("posts exactly the three fields the hub parses", async () => {
    answer = () => [200, { ok: true, localOnly: true, deviceId: "12345678", state: "Input", value: "HDMI 2", sent: false }];
    const reply = await setDeviceState({ deviceId: 12345678, value: "HDMI 2" });
    assert.equal(reply.sent, false);
    assert.equal(calls.length, 1);
    assert.equal(calls[0].url, "/api/device-state");
    assert.equal(calls[0].method, "POST");
    assert.equal(calls[0].headers["Content-Type"], "application/json");
    assert.deepEqual(JSON.parse(calls[0].body), {
      deviceId: "12345678",
      state: "Input",
      value: "HDMI 2",
    });
  });

  it("reads what the hub believes with a GET", async () => {
    answer = () => [200, { ok: true, localOnly: true, trackedInputs: { "12345678": "HDMI 2", "87654321": null } }];
    const reply = await getDeviceState();
    assert.equal(calls[0].url, "/api/device-state");
    assert.equal(calls[0].method, "GET");
    assert.deepEqual(reply.trackedInputs, { "12345678": "HDMI 2", "87654321": null });
  });

  it("rejects with the hub's reason when it refuses", async () => {
    answer = () => [422, { ok: false, error: "device 12345678 has no input called SCART" }];
    await assert.rejects(setDeviceState({ deviceId: "12345678", value: "SCART" }), /SCART/);
  });

  it("the GET route asks for the tracked state on its own, in a heap reply", () => {
    /* #307: the route used to mine trackedInputs out of the whole Status
       reply in a 16 KB stack buffer, so a reply that did not fit (or a
       member past the cut) came back as an empty map. It now sends the
       dedicated TrackedState op and reads with the sized writer call. */
    const handler = SERVER.slice(SERVER.indexOf("void render_device_state_get_json"));
    const body = handler.slice(0, handler.indexOf("\n}\n") + 3);
    assert.ok(body.includes('op\\":\\"TrackedState\\"'), "the route sends the TrackedState op");
    assert.ok(!body.includes('op\\":\\"Status\\"'), "the route no longer sends Status");
    assert.ok(body.includes("offline_writer_request_sized"), "the route reads the sized reply");
    assert.ok(/malloc\(MAX_TRACKED_STATE_REPLY/.test(body), "the reply buffer is heap sized, not a fixed stack array");
    assert.ok(!/char reply\[\d+\]/.test(body), "no fixed-size stack reply buffer");
  });

  it("the hub reads the same three field names", () => {
    const handler = SERVER.slice(
      SERVER.indexOf("void render_device_state_json"),
      SERVER.indexOf("void render_device_state_get_json"),
    );
    for (const key of ["deviceId", "state", "value"]) {
      assert.ok(handler.includes(`json_top_string(req->body, "${key}"`), `the hub reads ${key}`);
    }
    assert.ok(handler.includes('strcmp(state_name, "Input")'), "the hub takes the Input state only");
  });
});

describe("fixItDevices with the hub's tracked inputs", () => {
  it("offers the send-nothing correction for a device that walks its inputs", () => {
    const [fix] = fixItDevices(activity, [cycleTv()], null, { "12345678": "HDMI 2" });
    assert.equal(fix.tracked, true);
    assert.equal(fix.trackedInput, "HDMI 2");
    assert.deepEqual(fix.inputs, ["TV", "HDMI 1", "HDMI 2", "HDMI 3"]);
    // Nothing to resend for the input: this device has no Input<Name> command.
    assert.equal(fix.inputCommand, null);
    assert.equal(fix.powerOn?.name, "PowerOn");
  });

  it("offers it when the hub has no input for the device yet", () => {
    const [fix] = fixItDevices(activity, [cycleTv()], null, { "12345678": null });
    assert.equal(fix.tracked, true);
    assert.equal(fix.trackedInput, null);
  });

  it("leaves a device the hub does not track alone", () => {
    const [fix] = fixItDevices(activity, [cycleTv()], null, {});
    assert.equal(fix.tracked, false);
    assert.equal(fix.trackedInput, null);
  });

  it("is unchanged when the hub was never asked (an older hub)", () => {
    const [fix] = fixItDevices(activity, [cycleTv()], null);
    assert.equal(fix.tracked, false);
    assert.ok(!("trackedInput" in fix) || fix.trackedInput === null);
  });

  it("keeps a device whose only fix is the correction", () => {
    const tv = cycleTv();
    tv.commands = tv.commands.filter((c) => !/^Power/.test(c.name));
    tv.entry.DeviceFeatures = tv.entry.DeviceFeatures.filter((f) => f.__type !== "PowerFeature");
    const fixes = fixItDevices(activity, [tv], null, { "12345678": "HDMI 1" });
    assert.equal(fixes.length, 1);
    assert.equal(fixes[0].powerOn, null);
    assert.equal(fixes[0].powerToggle, null);
    assert.equal(fixes[0].tracked, true);
  });
});
