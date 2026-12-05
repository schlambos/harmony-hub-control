// Protocols the account lacks arrive by briefly adding the device to the
// Logitech account, as stock Harmony did (#285). Mirrors
// tools/catalog/test_protocol_fetch.py against the real JsonClient allowlist.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const __dirname = path.dirname(fileURLToPath(import.meta.url));
const FIXTURE = JSON.parse(
  fs.readFileSync(path.join(__dirname, "..", "..", "tools", "catalog", "fixtures", "arcam-avr390-rc5.json"), "utf8")
);
const {
  DISCOVERY_URL,
  HARMONY_SIGNIN_URL,
  DEFAULT_CLIENT_ID,
  JsonClient,
  createCatalogService,
  tempDevice,
} = require("../src/catalog/client.js");

const RC5 = FIXTURE.protocol;
const ARCAM_COMMANDS = FIXTURE.commands.map(({ _rc5, ...c }) => c);
const SAMSUNG_686 = {
  __type: "IrProtocol",
  "Id-": 686,
  Name: "Samsung 16 and 20 Bit",
  CarrierFrequency: 38000,
  IRSegments: [{ Header: [{ Value: 4500, Type: 1 }], Payload: { NumberOfBits: 16, Encodings: [] }, Trailer: [], TotalLength: 0, Name: "Samsung 16 and 20 Bit" }],
  CodeSegments: [],
  KeyCode: { Start: null, Repeat: [{ SegmentType: 1, SegmentName: "Samsung 16 and 20 Bit" }], Finish: null },
};
const ACCOUNT = "acct-42";
const SVC = "https://svcs.myharmony.com";
const UAD_JSON = `${SVC}/UserAccountDirectorPlatform/UserAccountDirector.svc/json/Account/{accountId}/`;
const OPS = [
  { Identifier: "DeviceManager/SearchGlobalDevices", Address: `${SVC}/HarmonyPlatform/DeviceManager.svc/json/`, Name: "SearchGlobalDevices" },
  { Identifier: "DeviceManager/GetGlobalDevices", Address: `${SVC}/HarmonyPlatform/DeviceManager.svc/json/`, Name: "GetGlobalDevices" },
  { Identifier: "DeviceManager/GetCommands", Address: `${SVC}/HarmonyPlatform/DeviceManager.svc/json/`, Name: "GetCommands" },
  { Identifier: "UserAccountDirector/ProtocolList", Address: UAD_JSON, Name: "ProtocolList" },
  { Identifier: "UserAccountDirector/SimpleRestGetDeviceList", Address: UAD_JSON, Name: "SimpleRestGetDeviceList" },
  { Identifier: "UserAccountDirector/SimpleRestSaveDeviceAndFeatures", Address: UAD_JSON, Name: "SimpleRestSaveDeviceAndFeatures" },
  { Identifier: "DeletionManager/DeleteDevices", Address: `${SVC}/SyncPlatform/DeletionManager.svc/json/`, Name: "DeleteDevices" },
  { Identifier: "AccountManager/GetMyHousehold", Address: `${SVC}/HarmonyPlatform/AccountManager.svc/json/`, Name: "GetMyHousehold" },
];
const UAD = `https://lb-svcs.myharmony.com/UserAccountDirectorPlatform/UserAccountDirector.svc/json2/Account/${ACCOUNT}`;
const DELETE_URL = "https://lb-svcs.myharmony.com/SyncPlatform/DeletionManager.svc/json/DeleteDevices";
const HOUSEHOLD_URL = "https://lb-svcs.myharmony.com/HarmonyPlatform/AccountManager.svc/json2/GetMyHousehold";
const HUB_REMOTE = { "Id-": 15390924, SkinId: 106, IsActiveRemote: true };

/** Logitech as the live probe showed it: the account's ProtocolList holds the protocols of the account's devices. */
function fakeLogitech({ devices = [], protocolsByGlobal = { 337037: [RC5], 523365: [SAMSUNG_686] }, saveStatus = 200, deleteStatus = 200, lagReads = 0, remotes = [HUB_REMOTE], commands = ARCAM_COMMANDS, globalDevice = FIXTURE.global_device } = {}) {
  const state = { devices: new Map(devices.map((d) => [d["Id-"], d])), calls: [], nextId: 90000001, readsSinceSave: 0 };
  const reply = (status, body) => ({ status, headers: new Headers(), text: async () => (body === undefined ? "" : JSON.stringify(body)) });
  state.fetchImpl = async (url, init) => {
    const body = init.body ? JSON.parse(init.body) : init.body;
    state.calls.push({ url, method: init.method, body });
    if (url === HARMONY_SIGNIN_URL) return reply(200, { AccountId: ACCOUNT });
    if (url === DISCOVERY_URL) return reply(200, { GetJsonOperationsResult: OPS });
    if (url.endsWith("/json2/GetGlobalDevices")) return reply(200, { GetGlobalDevicesResult: [globalDevice] });
    if (url.endsWith("/json/GetGlobalLanguageCommands")) return reply(200, { GetGlobalLanguageCommandsResult: commands });
    if (url === HOUSEHOLD_URL) {
      return reply(200, { GetMyHouseholdResult: { Accounts: [{ "Id-": ACCOUNT, IsRemoved: false, ProductIdentifier: "97", Remotes: remotes }] } });
    }
    if (url === `${UAD}/ProtocolList`) {
      state.readsSinceSave += 1;
      const lagging = state.readsSinceSave <= lagReads;
      const out = [];
      for (const d of state.devices.values()) {
        if (d._new && lagging) continue;
        for (const p of protocolsByGlobal[d["ParentDevice-"]] || []) if (!out.includes(p)) out.push(p);
      }
      return reply(200, { Protocols: out });
    }
    if (url === `${UAD}/SimpleRestGetDeviceList`) {
      return reply(200, { DevicesWithFeatures: [...state.devices.values()].map((d) => ({ Device: d })) });
    }
    if (url === `${UAD}/SimpleRestSaveDeviceAndFeatures`) {
      if (saveStatus !== 200) return reply(saveStatus, { Message: "Device limit reached" });
      const device = { ...body.deviceList[0].Device, "Id-": state.nextId++, _new: true };
      state.devices.set(device["Id-"], device);
      state.readsSinceSave = 0;
      return reply(200, { DevicesWithFeatures: [...state.devices.values()].map((d) => ({ Device: d })) });
    }
    if (url === DELETE_URL) {
      if (deleteStatus !== 200) return reply(deleteStatus, { Message: "Internal Error" });
      for (const item of body.deviceIds) state.devices.delete(item.Value);
      return reply(200, { DeleteDevicesResult: true });
    }
    throw new Error(`Unexpected fetch ${url}`);
  };
  return state;
}

const writes = (state) => state.calls.filter((c) => /SimpleRestSave|DeleteDevices/.test(c.url));

async function download(state, { id = 337037, sleeps = [], allow = true, asked = [], manufacturer = "Arcam", model = "AVR390" } = {}) {
  const service = createCatalogService({
    client: new JsonClient({ fetchImpl: state.fetchImpl }),
    settingsStore: {
      getSettings: () => ({ effectiveClientId: DEFAULT_CLIENT_ID }),
      getLogitechTokens: () => ({ access_token: "tok", id_token: "id", refresh_token: "ref" }),
      setLogitechTokens: () => {},
      clearLogitechTokens: () => {},
    },
    sleep: async (ms) => { sleeps.push(ms); },
    confirmAccountWrite: async (question) => { asked.push(question); return allow; },
  });
  return service.download({ id, manufacturer, model });
}

test("Arcam AVR390's RC5 protocol arrives by adding the device, and the account is left as it was (#285)", async () => {
  const existing = { "Id-": 111, Name: "Living Room TV", "ParentDevice-": 523365 };
  const state = fakeLogitech({ devices: [existing] });
  const sleeps = [];
  const asked = [];
  const pkg = await download(state, { sleeps, asked });
  assert.deepEqual(asked, [{ deviceName: "Melodious temp Arcam AVR390", protocols: ["Philips RC5 13 Bit Toggle"] }]);
  const household = state.calls.filter((c) => c.url === HOUSEHOLD_URL);
  assert.deepEqual(household.map((c) => [c.method, c.body]), [["POST", ""]]);
  assert.deepEqual(pkg.resources.protocols.map((p) => p["Id-"]), [674]);
  const note = pkg.resources.protocol_fetch;
  assert.deepEqual(note.missing, []);
  assert.deepEqual(note.ids, { "Philips RC5 13 Bit Toggle": 674 });
  assert.match(note.sources["Philips RC5 13 Bit Toggle"], /SimpleRestSaveDeviceAndFeatures then UserAccountDirector\/ProtocolList/);
  assert.equal(note.account_add.status, "ok");
  assert.equal(note.account_add.removed, true);
  assert.equal(note.account_add.device_name, "Melodious temp Arcam AVR390");
  assert.deepEqual([...state.devices.keys()], [111]);
  assert.deepEqual(sleeps, []);
  const save = state.calls.find((c) => c.url.endsWith("SimpleRestSaveDeviceAndFeatures"));
  assert.equal(save.method, "POST");
  assert.equal(save.body.accountId, ACCOUNT);
  assert.equal(save.body.deviceList[0].Device["ParentDevice-"], 337037);
  const del = state.calls.find((c) => c.url === DELETE_URL);
  assert.deepEqual(del.body, { accountId: { Value: ACCOUNT }, deviceIds: [{ Value: 90000001 }] });
  assert.equal(JSON.stringify(pkg).includes(ACCOUNT), false);
});

test("a protocol already on the account needs no account write", async () => {
  const state = fakeLogitech({ devices: [{ "Id-": 5, "ParentDevice-": 337037 }] });
  const pkg = await download(state);
  assert.deepEqual(pkg.resources.protocols.map((p) => p["Id-"]), [674]);
  assert.equal(pkg.resources.protocol_fetch.account_add, undefined);
  assert.equal(state.calls.some((c) => /SimpleRestSave|DeleteDevices/.test(c.url)), false);
});

test("a slow ProtocolList is read again; nothing listed is said plainly and the device still goes", async () => {
  const slow = fakeLogitech({ lagReads: 1 });
  const sleeps = [];
  const pkg = await download(slow, { sleeps });
  assert.deepEqual(pkg.resources.protocols.map((p) => p["Id-"]), [674]);
  assert.deepEqual(sleeps, [2000]);
  assert.equal(slow.devices.size, 0);

  const none = fakeLogitech({ protocolsByGlobal: {} });
  const empty = await download(none);
  assert.deepEqual(empty.resources.protocol_fetch.missing, ["Philips RC5 13 Bit Toggle"]);
  assert.equal(empty.resources.protocol_fetch.account_add.removed, true);
  assert.equal(none.devices.size, 0);
});

test("a refused add deletes nothing; a failed removal is recorded", async () => {
  const refused = fakeLogitech({ saveStatus: 400 });
  const pkg = await download(refused);
  const add = pkg.resources.protocol_fetch.account_add;
  assert.equal(add.status, "failed");
  assert.match(add.detail, /Device limit reached/);
  assert.equal(refused.calls.some((c) => c.url === DELETE_URL), false);

  const stuck = fakeLogitech({ deleteStatus: 500 });
  const kept = await download(stuck);
  assert.deepEqual(kept.resources.protocols.map((p) => p["Id-"]), [674]);
  assert.equal(kept.resources.protocol_fetch.account_add.removed, false);
  assert.match(kept.resources.protocol_fetch.account_add.remove_error, /HTTP 500/);
});

test("devices already on the account are never removed, even with the same name", async () => {
  const twin = { "Id-": 7, Name: "Melodious temp Arcam AVR390", "ParentDevice-": 999 };
  const state = fakeLogitech({ devices: [twin] });
  await download(state);
  assert.deepEqual([...state.devices.keys()], [7]);
  const deletes = state.calls.filter((c) => c.url === DELETE_URL);
  assert.deepEqual(deletes.map((d) => d.body.deviceIds), [[{ Value: 90000001 }]]);
});

test("the account write endpoints are the only new ones the client allows", async () => {
  const client = new JsonClient({ fetchImpl: async () => assert.fail("must not fetch") });
  await assert.rejects(() => client.post(`${UAD}/SimpleRestSaveActivities`, {}), /unexpected catalog endpoint/);
  await assert.rejects(() => client.get(`${UAD}/SimpleRestGetDeviceList`), /unexpected catalog endpoint/);
  await assert.rejects(() => client.post("https://lb-svcs.myharmony.com/SyncPlatform/DeletionManager.svc/json/DeleteActivities", {}), /unexpected catalog endpoint/);
  const device = tempDevice(FIXTURE.match, FIXTURE.global_device);
  assert.equal(device.Transport, 1);
  assert.equal(device.ControlPort, 1);
  assert.equal(device["GlobalLanguageVersionId-"], 75811);
});

test("without consent nothing is written, and the note says the account step would fetch it", async () => {
  const state = fakeLogitech();
  const asked = [];
  const pkg = await download(state, { allow: false, asked });
  assert.equal(asked.length, 1);
  assert.deepEqual(writes(state), []);
  assert.equal(state.calls.some((c) => c.url.endsWith("SimpleRestGetDeviceList")), false);
  assert.equal(pkg.resources.protocol_fetch.account_add.status, "declined");
  assert.deepEqual(pkg.resources.protocol_fetch.missing, ["Philips RC5 13 Bit Toggle"]);
});

test("an account with no hub or remote is never asked or written to", async () => {
  for (const remotes of [[], [{ "Id-": 1, IsActiveRemote: false }]]) {
    const state = fakeLogitech({ remotes });
    const asked = [];
    const pkg = await download(state, { asked });
    assert.deepEqual(asked, []);
    assert.deepEqual(writes(state), []);
    assert.equal(state.devices.size, 0);
    assert.equal(pkg.resources.protocol_fetch.account_add.status, "no-hub");
    assert.match(pkg.resources.protocol_fetch.account_add.detail, /no Harmony hub or remote registered/);
  }
});

test("a protocol built into the hub (Samsung 686) needs no question and no write", async () => {
  const commands = [{ Name: "PowerToggle", KeyCode: "G:Samsung 16 and 20 Bit:()(0x0CF0_1x00EF1)():3", ProtocolId: 686 }];
  const state = fakeLogitech({ commands, globalDevice: { Id: 523365, DefaultGlobalLanguageVersionId: 251247 } });
  const asked = [];
  const pkg = await download(state, { id: 523365, asked, manufacturer: "Samsung", model: "HW-Q990D" });
  assert.deepEqual(asked, []);
  assert.deepEqual(writes(state), []);
  assert.deepEqual(pkg.resources.protocol_fetch.missing, []);
  assert.equal(pkg.resources.protocol_fetch.sources["Samsung 16 and 20 Bit"], "built into the Melodious hub, nothing to fetch");
});
