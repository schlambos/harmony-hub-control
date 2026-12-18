/* The advanced editor's model and rules (js/views/advanced-editor-*.js):
   a regression test for each bug in docs/ADVANCED_EDITOR_REBUILD.md §5 and
   §9.1, and the save and rebase rules of the adversarial review (B2-B5, M3).
   The model is pure: a stub hub stands in for state.js and api.js. */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import {
  actionLabel, canonical, classifyError, createModel, moveRole, setAction, slicesOf,
} from "../public/js/views/advanced-editor-model.js";
import { applyFixes, checkGraph, planFixes } from "../public/js/views/advanced-editor-rules.js";
import { createJsonState, readPane } from "../public/js/views/advanced-editor-json.js";
import { parseActivityActions } from "../public/js/wizard-model.js";

const NULL = null;
const cmd = (dev, name, eventType = 1) => ({ __type: "ButtonCommandAction", "DeviceId-": dev, CommandName: name, "FunctionId-": 0, Order: 0, EventType: eventType, Id: 0 });
const hard = (id, key, action = cmd(10, key)) => ({ __type: "HardRemoteButton", ButtonId: id, ButtonKey: key, ButtonState: 1, FunctionGroupType: 0, ButtonAction: action, ButtonLongPressAction: NULL, ButtonDoublePressAction: NULL });
const surface = { "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001 };
const touchSurface = { "RemoteId-": 8001, "SurfaceId-": 7101, "ButtonMapSurfaceId-": 7101 };
const amap = (activity, mapId, buttons, prefix = "16414", extra = {}) => ({
  __type: "ActivityButtonMap", "ButtonMapId-": mapId, "ActivityId-": activity,
  ButtonMapIdentifier: `${prefix}Activity${activity}`, ...(prefix === "16417" ? touchSurface : surface), Sequences: [], Buttons: buttons, ...extra,
});
const role = (dev, type = "DisplayActivityRole", id = 9000 + dev, order = 0) => ({ __type: type, "DeviceId-": dev, "Id-": id, PowerOnOrder: order, PowerOffOrder: order, SelectedInput: NULL, NextDevicePowerOnDelay: NULL });
const fn = (activity) => ({ __type: "ActivityFunctionMap", "ActivityId-": activity, UIModeName: `Functions.UserConfigurator.${activity}`, FunctionGroups: [] });

function config() {
  return {
    revision: "r1",
    activityList: { Activities: [
      { "Id-": 301, Name: "Watch TV", ActivityDisplayName: "Watch TV", ActivityOrder: 0, Type: 1, ActivityGroup: 1, Roles: [role(10), role(11, "VolumeActivityRole", 9011, 1)], EnterActions: [], LeaveActions: [] },
      { "Id-": 302, Name: "Music", ActivityDisplayName: "Music", ActivityOrder: 1, Type: 4, ActivityGroup: 3, Roles: [role(11, "VolumeActivityRole", 9111)], EnterActions: [], LeaveActions: [] },
    ] },
    mapList: { ButtonMaps: [
      amap(301, 5301, [hard(2001, "VolumeUp", cmd(11, "VolumeUp")), hard(2002, "Menu")]),
      amap(301, 5311, [hard(2011, "Menu")], "16417"),
      amap(302, 5302, [hard(2101, "VolumeUp", cmd(11, "VolumeUp"))]),
      amap(302, 5312, [hard(2111, "VolumeUp", cmd(11, "VolumeUp"))], "16417"),
      { __type: "RootButtonMap", ButtonMapIdentifier: "16414Root", ...surface, Buttons: [
        { __type: "HardRemoteButton", ButtonId: 1, ButtonKey: "Music", ButtonState: 1, ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": 302 }, ButtonLongPressAction: NULL, ButtonDoublePressAction: NULL },
      ] },
    ] },
    functionList: { FunctionMaps: [fn(301), fn(302)] },
    deviceList: { DevicesWithFeatures: [
      { Device: { "Id-": 10, Name: "LG TV", Transport: 1 }, Commands: [{ Name: "Menu" }, { Name: "Info" }],
        DeviceFeatures: [{ __type: "InputFeature", Inputs: [{ InputName: "HDMI 1", InputOrder: 0 }] }] },
      { Device: { "Id-": 11, Name: "Amp", Transport: 1 }, Commands: [{ Name: "VolumeUp" }] },
      { Device: { "Id-": 12, Name: "Shield", Transport: 32 }, Commands: [{ Name: "Back" }, { Name: "Select" }] },
    ] },
  };
}

/* The hub: a server copy, the shell's copy, and every save it received.
   `answer(payload, hub)` decides each save's reply (default: accept). */
function stubHub({ answer = null, seed = config() } = {}) {
  const h = {
    server: structuredClone(seed),
    shell: structuredClone(seed),
    saves: [],
    reloads: 0,
    rev: 1,
  };
  h.accept = (payload) => {
    h.rev += 1;
    h.server = {
      ...h.server,
      activityList: structuredClone(payload.activityList ?? h.server.activityList),
      mapList: structuredClone(payload.mapList ?? h.server.mapList),
      functionList: structuredClone(payload.functionList ?? h.server.functionList),
      revision: `r${h.rev}`,
    };
  };
  h.other = (change) => {
    change(h.server);
    h.rev += 1;
    h.server.revision = `r${h.rev}`;
  };
  const hub = {
    config: () => h.shell,
    refresh: async () => { h.shell = structuredClone(h.server); },
    reload: async () => { h.reloads += 1; h.shell = structuredClone(h.server); },
  };
  const api = {
    saveActivity: async (payload) => {
      h.saves.push(structuredClone(payload));
      if (answer) return answer(payload, h);
      if (payload.baseRevision !== h.server.revision) throw Object.assign(new Error("activity resources changed since this editor loaded"), { status: 409 });
      h.accept(payload);
      return { ok: true, saved: true };
    },
  };
  h.model = createModel({ hub, api });
  return h;
}

const err = (status, message, extra = {}) => Object.assign(new Error(message), { status, ...extra });

describe("open changes nothing (review B3)", () => {
  it("the draft is the hub's data, clean, and an unchanged save sends nothing", async () => {
    const h = stubHub();
    assert.equal(h.model.open(301), true);
    assert.equal(h.model.dirty(), false);
    assert.equal(canonical(h.model.draft), canonical(slicesOf(h.server, 301)));
    const r = await h.model.save();
    assert.equal(r.kind, "saved");
    assert.equal(r.unchanged, true);
    assert.equal(r.message, "No changes to save.");
    assert.equal(h.saves.length, 0);
  });

  it("other activities pass through byte for byte when this one is edited", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    await h.model.save();
    const sent = h.saves[0];
    assert.equal("activityList" in sent, true);
    assert.equal("mapList" in sent, false);
    assert.equal("functionList" in sent, false);
    assert.equal(canonical(slicesOf(h.server, 302)), canonical(slicesOf(config(), 302)));
    assert.equal(canonical(h.server.mapList.ButtonMaps[4]), canonical(config().mapList.ButtonMaps[4]));
  });

  it("editing only buttons sends mapList alone", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d, alloc) => setAction(d, 0, 1, "ButtonAction", { kind: "command", deviceId: "10", command: { name: "Info" } }, alloc));
    const r = await h.model.save();
    assert.equal(r.kind, "saved");
    const sent = h.saves[0];
    assert.equal("mapList" in sent, true);
    assert.equal("activityList" in sent, false);
    assert.equal("functionList" in sent, false);
  });

  it("editing only control groups sends functionList alone", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.fn.FunctionGroups.push({ Name: "Volume", Functions: [] }); });
    const r = await h.model.save();
    assert.equal(r.kind, "saved");
    const sent = h.saves[0];
    assert.equal("functionList" in sent, true);
    assert.equal("activityList" in sent, false);
    assert.equal("mapList" in sent, false);
  });

  it("editing only activity settings on a non-contiguous Logitech MapList sends activityList alone", async () => {
    const seed = config();
    // Group by surface (16414Activity* before 16417Device* before 16417Activity*), as Logitech configs do.
    seed.mapList.ButtonMaps = [
      amap(301, 5301, [hard(2001, "VolumeUp", cmd(11, "VolumeUp")), hard(2002, "Menu")]),
      amap(302, 5302, [hard(2101, "VolumeUp", cmd(11, "VolumeUp"))]),
      { __type: "DeviceButtonMap", "ButtonMapId-": 5900, "DeviceId-": 10, ButtonMapIdentifier: "16417Device10", ...touchSurface, Buttons: [hard(2900, "Menu")] },
      amap(301, 5311, [hard(2011, "Menu")], "16417"),
      amap(302, 5312, [hard(2111, "VolumeUp", cmd(11, "VolumeUp"))], "16417"),
    ];
    const h = stubHub({ seed });
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "Watch TV 2"; });
    const r = await h.model.save();
    assert.equal(r.kind, "saved");
    const sent = h.saves[0];
    assert.equal("activityList" in sent, true);
    assert.equal("mapList" in sent, false);
    assert.equal("functionList" in sent, false);
  });

  it("issue #685 shape (~1,316 KB full resend): one-button edit sends mapList alone and succeeds", async () => {
    const seed = config();
    seed.activityList.Activities[1].Notes = "a".repeat(13 * 1024);
    seed.functionList.FunctionMaps[1].Notes = "f".repeat(275 * 1024);
    seed.mapList.ButtonMaps.push({
      __type: "DeviceButtonMap", "ButtonMapId-": 5901, "DeviceId-": 10, ButtonMapIdentifier: "16417Device10",
      ...touchSurface, Buttons: [hard(2901, "Menu")], Notes: "m".repeat(1027 * 1024),
    });
    const fullBytes = new TextEncoder().encode(JSON.stringify({
      baseRevision: seed.revision, activityList: seed.activityList, mapList: seed.mapList, functionList: seed.functionList, syncRemote: false,
    })).length;
    assert.ok(fullBytes > 1300 * 1024, `full resend is over 1,300 KB (${fullBytes} bytes)`);

    const h = stubHub({ seed });
    h.model.open(301);
    h.model.apply((d, alloc) => setAction(d, 0, 1, "ButtonAction", { kind: "command", deviceId: "10", command: { name: "Info" } }, alloc));
    const r = await h.model.save();
    assert.equal(r.kind, "saved", r.reason);
    const sent = h.saves[0];
    assert.equal("mapList" in sent, true);
    assert.equal("activityList" in sent, false);
    assert.equal("functionList" in sent, false);
    const sentBytes = new TextEncoder().encode(JSON.stringify(sent)).length;
    assert.ok(sentBytes < fullBytes - 280 * 1024);
  });
});

describe("#560: every Save ends with a typed result, never silently", () => {
  const cases = [
    ["saved", {}, (m) => m.apply((d) => { d.activity.Name = "TV"; })],
    ["blocked (rules)", {}, (m) => m.apply((d) => { d.activity.Name = ""; })],
    ["blocked (JSON)", {}, (m) => { m.jsonError = "Line 1, column 2: bad"; }],
    ["conflict", {}, (m, h) => h.other((c) => { c.activityList.Activities[0].Name = "Theirs"; })],
    ["busy", { answer: () => { throw err(503, "hub busy, try again", { retryAfter: 5 }); } }, (m) => m.apply((d) => { d.activity.Name = "TV"; })],
    ["unknown", { answer: () => { throw err(504, "the hub is still applying this save"); } }, (m) => m.apply((d) => { d.activity.Name = "TV"; })],
    ["error", { answer: () => { throw err(400, "body must contain activityList"); } }, (m) => m.apply((d) => { d.activity.Name = "TV"; })],
  ];
  for (const [name, opts, setup] of cases) {
    it(name, async () => {
      const h = stubHub(opts);
      h.model.open(301);
      setup(h.model, h);
      const r = await h.model.save();
      assert.equal(typeof r, "object");
      assert.equal(r.kind, name.split(" ")[0]);
      assert.ok(r.kind === "saved" || r.reason || r.message || r.changes, `a ${r.kind} result says why`);
    });
  }

  it("no model is open: an error, not nothing", async () => {
    const h = stubHub();
    assert.equal((await h.model.save()).kind, "error");
  });

  it("the hub can't be read before saving: an error that keeps the edits", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    const model = createModel({ hub: { config: () => h.shell, refresh: async () => { throw new Error("offline"); }, reload: async () => {} }, api: {} });
    model.open(301);
    model.apply((d) => { d.activity.Name = "TV"; });
    const r = await model.save();
    assert.equal(r.kind, "error");
    assert.match(r.message, /still here/);
    assert.equal(model.draft.activity.Name, "TV");
  });
});

describe("#560: a device the hub no longer has (list and confirm, #565)", () => {
  const missing = () => {
    const c = config();
    c.activityList.Activities[0].Roles.push(role(99, "PlayMovieActivityRole", 9099, 2));
    c.mapList.ButtonMaps[0].Buttons.push(hard(2003, "Play", cmd(99, "Play")));
    return c;
  };

  it("blocks Save with the full list and sends nothing", async () => {
    const h = stubHub({ seed: missing() });
    h.model.open(301);
    const r = await h.model.save();
    assert.equal(r.kind, "blocked");
    assert.equal(h.saves.length, 0);
    const plan = r.plans.find((p) => p.id === "missing-devices");
    assert.ok(plan.changes.some((c) => c.includes("device 99")));
    assert.equal(plan.changes.filter((c) => c.includes("99")).length, 2);
  });

  it("Fix and save removes exactly the listed references and keeps the rest", async () => {
    const h = stubHub({ seed: missing() });
    h.model.open(301);
    const r = await h.model.save();
    const done = await h.model.save({ fixes: r.plans.map((p) => p.id) });
    assert.equal(done.kind, "saved");
    const sent = h.saves[0];
    assert.equal(JSON.stringify(sent).includes('"DeviceId-":99'), false);
    const tv = sent.activityList.Activities[0];
    assert.deepEqual(tv.Roles.map((x) => x["DeviceId-"]), [10, 11]);
    assert.deepEqual(sent.mapList.ButtonMaps[0].Buttons.map((b) => b.ButtonKey), ["VolumeUp", "Menu"]);
  });
});

describe("activity names (review B4)", () => {
  it("an empty name blocks Save and offers Rename", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "  "; });
    const r = await h.model.save();
    assert.equal(r.kind, "blocked");
    assert.equal(r.issues[0].rule, "name");
    assert.match(r.reason, /needs a name/);
  });

  it("a name another activity has, in any case, blocks Save with both names", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "MUSIC"; });
    const r = await h.model.save();
    assert.equal(r.kind, "blocked");
    assert.match(r.reason, /“Music”/);
    assert.match(r.plans.find((p) => p.id === "name").changes[0], /“MUSIC (\(2\))?”|Music \(2\)/);
  });

  it("Duplicate names the copy “<name> (2)”, then (3)", async () => {
    const h = stubHub();
    h.model.open(302);
    h.model.duplicate();
    assert.equal(h.model.draft.activity.Name, "Music (2)");
    assert.equal((await h.model.save()).kind, "saved");
    h.model.open(302);
    h.model.duplicate();
    assert.equal(h.model.draft.activity.Name, "Music (3)");
  });
});

describe("save and rebase (review B2)", () => {
  it("a change to another activity: one reload, one retry, saved; no conflict shown", async () => {
    let first = true;
    const h = stubHub({
      answer: (payload, hub) => {
        if (first) {
          first = false;
          hub.other((c) => { c.activityList.Activities[1].Name = "Music 2"; });
          throw err(409, "activity resources changed since this editor loaded");
        }
        if (payload.baseRevision !== hub.server.revision) throw err(409, "changed");
        hub.accept(payload);
        return { ok: true };
      },
    });
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await h.model.save();
    assert.equal(r.kind, "saved");
    assert.equal(h.saves.length, 2);
    assert.ok(h.reloads >= 1, "reloadConfig after the 409");
    assert.equal(h.server.activityList.Activities[1].Name, "Music 2", "the other client's change survives");
    assert.equal(h.server.activityList.Activities[0].Name, "TV");
  });

  it("a change to this activity is a conflict, with its differences from the fresh config", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    h.other((c) => { c.mapList.ButtonMaps[0].Buttons[1].ButtonAction.CommandName = "Info"; });
    const r = await h.model.save();
    assert.equal(r.kind, "conflict");
    assert.deepEqual(r.changes, ["Map 16414Activity301 changed"]);
    assert.equal(h.saves.length, 0);
    assert.equal(h.model.draft.activity.Name, "TV", "the edits stay");
  });

  it("after a save the base is the saved copy: the second save is no conflict", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    assert.equal((await h.model.save()).kind, "saved");
    assert.equal(h.model.dirty(), false);
    assert.ok(h.reloads >= 1, "reloadConfig after the save");
    h.model.apply((d) => { d.activity.Name = "TV 2"; });
    assert.equal((await h.model.save()).kind, "saved");
    assert.equal(h.server.activityList.Activities[0].Name, "TV 2");
  });

  it("ids are issued against the config being saved onto, not the one opened", async () => {
    const h = stubHub();
    h.model.open(302);
    h.model.duplicate();
    const early = h.model.draft.activity["Id-"];
    // Another client takes that id (and the map ids after it) meanwhile.
    h.other((c) => {
      c.activityList.Activities.push({ ...structuredClone(c.activityList.Activities[1]), "Id-": early, Name: "Theirs" });
      c.mapList.ButtonMaps.push(amap(early, 52944090, [hard(1878029714, "VolumeUp", cmd(11, "VolumeUp"))]), amap(early, 52944091, [hard(1878029715, "VolumeUp", cmd(11, "VolumeUp"))], "16417"));
      c.functionList.FunctionMaps.push(fn(early));
    });
    const r = await h.model.save();
    assert.equal(r.kind, "saved", r.reason);
    const ids = h.saves[0].activityList.Activities.map((a) => String(a["Id-"]));
    assert.equal(new Set(ids).size, ids.length, "no two activities share an id");
    const mapIds = h.saves[0].mapList.ButtonMaps.map((m) => m["ButtonMapId-"]).filter(Boolean);
    assert.equal(new Set(mapIds).size, mapIds.length);
    const buttonIds = h.saves[0].mapList.ButtonMaps.flatMap((m) => m.Buttons).map((b) => b.ButtonId).filter((x) => x > 1);
    assert.equal(new Set(buttonIds).size, buttonIds.length);
  });

  it("a stale shell copy (no poll yet) still saves onto the hub's latest", async () => {
    const h = stubHub();
    h.model.open(301);
    h.other((c) => { c.activityList.Activities[1].Name = "Music 2"; });
    h.model.apply((d) => { d.activity.Name = "TV"; });
    assert.equal((await h.model.save()).kind, "saved");
    assert.equal(h.saves.length, 1, "no 409 at all: Save read the hub first");
  });
});

describe("busy and slow (review M3)", () => {
  it("sorts each busy answer as busy and honours Retry-After", () => {
    assert.deepEqual(classifyError(err(503, "hub busy, try again", { retryAfter: 5 })), { kind: "busy", retryAfter: 5 });
    assert.equal(classifyError(err(503, "another change is still being saved on the hub; try again", { data: { ok: false } })).kind, "busy");
    const reload = classifyError(err(500, "The hub is still loading its last change. Nothing was saved: try again in a minute.", { data: { rolledBack: true } }));
    assert.equal(reload.kind, "busy");
    assert.equal(reload.retryAfter, 60);
    assert.equal(classifyError(err(500, "the offline writer returned success, but its stored resources did not match")).kind, "error");
  });

  it("busy keeps the edits and says when to try again", async () => {
    const h = stubHub({ answer: () => { throw err(503, "hub busy, try again", { retryAfter: 7 }); } });
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await h.model.save();
    assert.equal(r.kind, "busy");
    assert.match(r.message, /The hub is busy; try again in 7 seconds/);
    assert.equal(h.model.dirty(), true);
  });

  it("no answer, and the hub has it: saved (the hub was slow); sent once", async () => {
    const h = stubHub({ answer: (p, hub) => { hub.accept(p); throw err(504, "timeout"); } });
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await h.model.save();
    assert.equal(r.kind, "saved");
    assert.equal(r.unknown, true);
    assert.match(r.message, /slow to answer/);
    assert.equal(h.saves.length, 1);
    assert.equal(h.model.dirty(), false);
  });

  it("no answer, and nothing landed: not saved, edits kept, not resent", async () => {
    const h = stubHub({ answer: () => { throw err(0, "Sim server not reachable"); } });
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await h.model.save();
    assert.deepEqual([r.kind, r.outcome], ["unknown", "unchanged"]);
    assert.match(r.message, /Not saved; your changes are still here/);
    assert.equal(h.saves.length, 1);
    assert.equal(h.model.draft.activity.Name, "TV");
  });

  it("no answer, and another client changed it: says so", async () => {
    const h = stubHub({ answer: (p, hub) => { hub.other((c) => { c.activityList.Activities[0].Name = "Theirs"; }); throw err(504, "x"); } });
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await h.model.save();
    assert.deepEqual([r.kind, r.outcome], ["unknown", "changed"]);
  });

  it("a changed save between 1 and 2 MiB is sent", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.activity.Notes = "x".repeat(1100 * 1024); });
    const r = await h.model.save();
    assert.equal(r.kind, "saved", r.reason);
    assert.equal(h.saves.length, 1);
  });

  it("no answer after a partial save still verifies against the full merged graph", async () => {
    const h = stubHub({ answer: (p, hub) => { hub.accept(p); throw err(504, "timeout"); } });
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await h.model.save();
    assert.equal(r.kind, "saved");
    assert.equal(r.unknown, true);
    assert.match(r.message, /slow to answer/);
  });

  it("a single oversized resource over 2 MiB is refused naming it and the real 2 MiB limit", async () => {
    for (const [label, edit] of [
      ["ActivityList", (d) => { d.activity.Notes = "x".repeat(2 * 1024 * 1024); }],
      ["MapList", (d) => { d.maps[0].Notes = "x".repeat(2 * 1024 * 1024); }],
      ["FunctionList", (d) => { d.fn.Notes = "x".repeat(2 * 1024 * 1024); }],
    ]) {
      const h = stubHub();
      h.model.open(301);
      h.model.apply(edit);
      const r = await h.model.save();
      assert.equal(r.kind, "blocked");
      assert.match(r.reason, new RegExp(`^${label} is 20\\d\\d KB, over the 2048 KB \\(2 MiB\\) the hub accepts\\. Nothing was sent\\.$`));
      assert.doesNotMatch(r.reason, /Remove unused maps/);
      assert.equal(h.saves.length, 0);
    }
  });
});

describe("graph-wide operations", () => {
  it("delete clears the shortcut to it in the root map and keeps the root button", async () => {
    const h = stubHub();
    h.model.open(302);
    assert.deepEqual(h.model.deletePlan(302), ["Music on 16414Root stops starting it"]);
    assert.equal((await h.model.deleteActivity(302)).kind, "saved");
    const root = h.server.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Root");
    assert.equal(root.Buttons.length, 1);
    assert.equal(root.Buttons[0].ButtonAction, null);
    assert.equal(h.server.activityList.Activities.length, 1);
    assert.deepEqual(checkGraph(h.server).filter((i) => i.hub), []);
  });

  it("reorder writes ActivityOrder only, onto the latest config", async () => {
    const h = stubHub();
    h.model.open(301);
    h.other((c) => { c.activityList.Activities[0].Name = "Watch"; });
    assert.equal((await h.model.move(302, -1)).kind, "saved");
    const order = Object.fromEntries(h.server.activityList.Activities.map((a) => [a.Name, a.ActivityOrder]));
    assert.deepEqual(order, { Watch: 1, Music: 0 });
  });

  it("reorder waits while there are unsaved edits", async () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "TV"; });
    assert.equal((await h.model.move(302, -1)).kind, "blocked");
  });
});

describe("remote-breaking data blocks Save with a fix (review B3)", () => {
  const broken = (mutate) => {
    const c = config();
    mutate(c);
    const h = stubHub({ seed: c });
    h.model.open(301);
    return h;
  };
  const cases = [
    ["#178/#193: a button without ButtonId on an activity map", "remote-ids", (c) => { c.mapList.ButtonMaps[0].Buttons[0].ButtonId = 0; }],
    ["a map without ButtonMapId-", "remote-ids", (c) => { delete c.mapList.ButtonMaps[0]["ButtonMapId-"]; }],
    ["#193: ButtonState 0", "button-state", (c) => { c.mapList.ButtonMaps[0].Buttons[0].ButtonState = 0; }],
    ["#86: a map that names another activity", "map-identity", (c) => { c.mapList.ButtonMaps[0].ButtonMapIdentifier = "16414Activity999"; }],
    ["#86: a null surface id", "map-identity", (c) => { c.mapList.ButtonMaps[0]["SurfaceId-"] = null; }],
    ["#86: a remote with no map for this activity", "surface-missing", (c) => { c.mapList.ButtonMaps.splice(1, 1); }],
    ["#250: a button with no action", "empty-button", (c) => { c.mapList.ButtonMaps[0].Buttons[1].ButtonAction = null; }],
    ["#201: a press of a sequence its map doesn't have", "missing-sequence", (c) => { c.mapList.ButtonMaps[0].Buttons[1].ButtonAction = { __type: "ButtonSequenceAction", SequenceId: 77, EventType: 1 }; }],
    ["a missing control-group map", "function-missing", (c) => { c.functionList.FunctionMaps.shift(); }],
    ["#114: a Bluetooth keyboard device without its keyboard job", "keyboard", (c) => { c.activityList.Activities[0].Roles.push(role(12, "PlayMovieActivityRole", 9012, 2)); }],
  ];
  for (const [name, rule, mutate] of cases) {
    it(`${name}: blocked, then Fix and save leaves the graph valid`, async () => {
      const h = broken(mutate);
      const r = await h.model.save();
      assert.equal(r.kind, "blocked", name);
      assert.ok(r.issues.some((i) => i.rule === rule), `${rule} in ${r.issues.map((i) => i.rule)}`);
      assert.ok(r.plans.length && r.plans.every((p) => p.changes.length), "each fix lists what it changes");
      const done = await h.model.save({ fixes: r.plans.map((p) => p.id) });
      assert.equal(done.kind, "saved", done.reason);
      const after = checkGraph(h.server, { activityId: "301" }).filter((i) => i.blocks);
      assert.deepEqual(after.map((i) => i.message), []);
    });
  }

  it("#178: a device map with ButtonId 0 is not an editor problem", () => {
    const c = config();
    c.mapList.ButtonMaps.push({ __type: "DeviceButtonMap", "DeviceId-": 10, ButtonMapIdentifier: "16417Device10", ...surface, Buttons: [{ ...hard(0, "VolumeUp"), ButtonState: 0 }] });
    assert.deepEqual(checkGraph(c, { activityId: "301" }).filter((i) => i.blocks), []);
  });

  it("#114: the keyboard fix adds the job and one 16420 map", () => {
    const c = config();
    c.activityList.Activities[0].Roles.push(role(12, "PlayMovieActivityRole", 9012, 2));
    const issues = checkGraph(c, { activityId: "301" });
    assert.deepEqual(planFixes(c, issues, "301").map((p) => p.id), ["keyboard"]);
    applyFixes(c, ["keyboard"], "301");
    const roles = c.activityList.Activities[0].Roles.filter((x) => x.__type === "KeyboardTextEntryActivityRole");
    assert.deepEqual(roles.map((x) => x["DeviceId-"]), [12]);
    const hid = c.mapList.ButtonMaps.filter((m) => m.ButtonMapIdentifier === "16420Activity301");
    assert.equal(hid.length, 1);
    assert.ok(hid[0].Buttons.length > 0 && hid[0].Buttons.every((b) => b.ButtonAction));
  });

  it("a fix that touches other activities says so (list and confirm)", () => {
    const c = config();
    c.mapList.ButtonMaps.push(amap(999, 5999, [hard(2999, "Menu")]));
    const plans = planFixes(c, checkGraph(c, { activityId: "301" }), "301");
    assert.equal(plans.find((p) => p.id === "orphans").other, true);
  });

  it("a role input the device doesn't list is a warning, not a block", () => {
    const c = config();
    c.activityList.Activities[0].Roles[0].SelectedInput = { Name: "D.IN", "Id-": 1 };
    const issues = checkGraph(c, { activityId: "301" });
    assert.deepEqual(issues.map((i) => [i.rule, i.blocks]), [["input", false]]);
  });
});

describe("JSON expert view (review B5, #189 #214 #248)", () => {
  const timers = { setTimeout: () => 1, clearTimeout: () => {} };

  it("Save sends JSON typed a moment ago: flush applies it before anything else", async () => {
    const h = stubHub();
    h.model.open(301);
    const json = createJsonState(h.model, { timers });
    const texts = json.load();
    json.input("activity", texts.activity.replace(/"Watch TV"/g, '"From JSON"'));
    json.flush();
    assert.equal((await h.model.save()).kind, "saved");
    assert.equal(h.server.activityList.Activities[0].Name, "From JSON");
  });

  it("invalid JSON blocks Save with line and column, and a render never overwrites it", async () => {
    const h = stubHub();
    h.model.open(301);
    const json = createJsonState(h.model, { timers });
    json.load();
    json.input("maps", "[{\n  \"ActivityId-\": 301,\n  oops\n}]");
    json.flush();
    assert.match(h.model.jsonError, /Its button maps: Line 3, column 3/);
    const r = await h.model.save();
    assert.equal(r.kind, "blocked");
    assert.match(r.reason, /Fix the JSON on the Expert tab first/);
    h.model.apply((d) => { d.activity.Name = "Edited elsewhere"; });
    const again = json.load();
    assert.match(again.maps, /oops/, "the invalid pane keeps the user's text");
    assert.match(again.activity, /Edited elsewhere/);
    assert.equal(h.model.dirty(), true);
  });

  it("a pane being typed in is not replaced by an edit on another tab", () => {
    const h = stubHub();
    h.model.open(301);
    const json = createJsonState(h.model, { timers });
    json.load();
    json.input("activity", "{ \"typing\"");
    h.model.apply((d) => { d.activity.Name = "Other tab"; });
    assert.equal(json.load({ keep: "activity" }).activity, "{ \"typing\"");
  });

  it("checks each pane belongs to the open activity", () => {
    assert.match(readPane("activity", '{"Id-": 9}', "301").error, /must stay 301/);
    assert.match(readPane("maps", '[{"ActivityId-": 9}]', "301").error, /ActivityId- 301/);
    assert.match(readPane("fn", '{"__type":"DeviceFunctionMap"}', "301").error, /ActivityFunctionMap/);
    assert.equal(readPane("fn", "null", "301").error, undefined);
  });

  it("round-trips start steps with a held command (#248) and keeps unknown steps (#189 #214)", async () => {
    const h = stubHub();
    h.model.open(301);
    const json = createJsonState(h.model, { timers });
    const steps = [
      { __type: "CommandActivityAction", ActionOrder: 0, "DeviceId-": 10, CommandName: "Menu", Duration: 1500 },
      { __type: "DelayActivityAction", ActionOrder: 1, Duration: 2000 },
      { __type: "ChannelActivityAction", ActionOrder: 2, Channel: "101" },
    ];
    const activity = JSON.parse(json.load().activity);
    activity.EnterActions = steps;
    json.input("activity", JSON.stringify(activity));
    json.flush();
    assert.equal((await h.model.save()).kind, "saved");
    const saved = h.server.activityList.Activities[0].EnterActions;
    assert.deepEqual(saved, steps);
    assert.equal(parseActivityActions(saved), null, "unknown kinds show as custom steps kept as they are");
    assert.equal(parseActivityActions(saved.slice(0, 2))[0].holdMs, 1500);
  });
});

describe("buttons (#547, #201) and power order (#293)", () => {
  it("#547: a sequence press shows the sequence by name, never as an unavailable device", () => {
    const map = { Sequences: [{ SequenceId: 77, Name: "Netflix", Actions: [{}, {}, {}] }] };
    assert.equal(actionLabel({ __type: "ButtonSequenceAction", SequenceId: 77 }, map, config()), "Sequence “Netflix” (3 steps)");
    assert.equal(actionLabel(cmd(10, "Menu"), map, config()), "LG TV: Menu");
    assert.equal(actionLabel({ __type: "ButtonActivityAction", "ActivityId-": -1 }, map, config()), "Power everything off");
    assert.equal(actionLabel(null, map, config()), "Nothing");
  });

  it("#201: choosing a sequence another map of the activity holds copies it in", async () => {
    const c = config();
    c.mapList.ButtonMaps[1].Sequences = [{ SequenceId: 77, Name: "Netflix", Actions: [{ __type: "ButtonDelayAction", Duration: 500 }] }];
    const h = stubHub({ seed: c });
    h.model.open(301);
    const i = h.model.draft.maps.findIndex((m) => m.ButtonMapIdentifier === "16414Activity301");
    const from = h.model.draft.maps.find((m) => m.ButtonMapIdentifier === "16417Activity301");
    h.model.apply((d, alloc) => setAction(d, i, 1, "ButtonLongPressAction", { kind: "sequence", sequenceId: 77 }, alloc, from));
    const r = await h.model.save();
    assert.equal(r.kind, "saved", r.reason);
    const map = h.server.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16414Activity301");
    const press = map.Buttons[1].ButtonLongPressAction;
    assert.equal(press.EventType, 2);
    assert.ok(map.Sequences.some((s) => String(s.SequenceId) === String(press.SequenceId)), "the sequence is in the press's own map");
  });

  it("a Smart Control hard-key edit reaches the Touch's map too", () => {
    const h = stubHub();
    h.model.open(301);
    h.model.apply((d, alloc) => setAction(d, 0, 1, "ButtonAction", { kind: "command", deviceId: "10", command: { name: "Info" } }, alloc));
    const touch = h.model.draft.maps.find((m) => m.ButtonMapIdentifier === "16417Activity301");
    assert.equal(touch.Buttons.find((b) => b.ButtonKey === "Menu").ButtonAction.CommandName, "Info");
  });

  it("#293: moving a device in the power order renumbers every role 0..n-1", () => {
    const roles = [role(1, "A", 1, 0), role(2, "B", 2, 1), role(3, "C", 3, 2)];
    moveRole(roles, 2, "PowerOnOrder", -1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [0, 2, 1]);
    moveRole(roles, 0, "PowerOnOrder", -1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [0, 2, 1], "the first can't move earlier");
    assert.deepEqual(roles.map((r) => r.PowerOffOrder), [0, 1, 2], "the other order is its own");
  });

  it("keeps real Logitech 16422Root MusicActivity (ButtonId 0, ButtonState 0) intact through checkGraph, planFixes, applyFixes, and save", async () => {
    const seed = config();
    seed.activityList.Activities.push({
      "Id-": 40131438, Name: "Listen to Music", ActivityDisplayName: "Listen to Music", ActivityOrder: 2, Type: 4, ActivityGroup: 3,
      Roles: [role(11, "VolumeActivityRole", 9211)], EnterActions: [], LeaveActions: [],
    });
    seed.mapList.ButtonMaps.push(
      amap(301, 5321, [hard(2200, "VolumeUp", cmd(11, "VolumeUp"))], "16422"),
      amap(40131438, 5401, [hard(2201, "VolumeUp", cmd(11, "VolumeUp"))]),
      {
        "ButtonMapId-": 16925349,
        "ButtonMapSurfaceId-": 6593520,
        __type: "RootButtonMap",
        "RemoteId-": 7087580,
        ButtonMapIdentifier: "16422Root",
        DateModified: "/Date(1793666242911+0000)/",
        Sequences: null,
        "SurfaceId-": 6593520,
        Buttons: [
          {
            ButtonLongPressAction: null,
            __type: "HardRemoteButton",
            ButtonKey: "WatchTVActivity",
            ButtonState: 1,
            FunctionGroupType: 0,
            ButtonDoublePressAction: null,
            ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": 301, Order: 0, EventType: 1, Id: 0 },
            ButtonId: 1305699933,
          },
          {
            ButtonLongPressAction: null,
            __type: "HardRemoteButton",
            ButtonKey: "MusicActivity",
            ButtonState: 0,
            FunctionGroupType: 0,
            ButtonDoublePressAction: null,
            ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": 40131438, Order: 0, EventType: 1, Id: 0 },
            ButtonId: 0,
          },
        ],
      },
    );
    seed.functionList.FunctionMaps.push(fn(40131438));

    // Also include a fixable button in the activity's own map so Fix-and-save plans run.
    seed.mapList.ButtonMaps.find((m) => m["ButtonMapId-"] === 5301).Buttons.push(
      { __type: "HardRemoteButton", ButtonId: 0, ButtonKey: "Guide", ButtonState: 0, FunctionGroupType: 0, ButtonAction: cmd(10, "Menu"), ButtonLongPressAction: NULL, ButtonDoublePressAction: NULL },
    );

    const issues = checkGraph(seed, { activityId: "301", oldMapList: seed.mapList });
    const plans = planFixes(seed, issues, "301");
    assert.ok(plans.length > 0);
    assert.ok(plans.every((p) => !p.changes.some((c) => c.includes("16422Root"))), "planFixes never claims to rewrite 16422Root");

    const h = stubHub({ seed });
    h.model.open(301);
    h.model.apply((d) => { d.activity.Name = "Watch TV Renamed"; });
    const blocked = await h.model.save();
    assert.equal(blocked.kind, "blocked");
    assert.ok(blocked.plans.every((p) => !p.changes.some((c) => c.includes("16422Root"))));
    const saved = await h.model.save({ fixes: blocked.plans.map((p) => p.id) });
    assert.equal(saved.kind, "saved", JSON.stringify(saved));
    const savedMusicBtn = h.server.mapList.ButtonMaps.find((m) => m.ButtonMapIdentifier === "16422Root")
      .Buttons.find((b) => b.ButtonKey === "MusicActivity");
    assert.equal(savedMusicBtn.ButtonId, 0);
    assert.equal(savedMusicBtn.ButtonState, 0);
    assert.equal(savedMusicBtn.ButtonAction["ActivityId-"], 40131438);
  });
});
