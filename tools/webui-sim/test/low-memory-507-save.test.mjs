/* 32 MB stage 1 (§4): a 507 from /api/activity-save — refused before
   anything is written because the hub hasn't the free memory to save
   safely — must say what to do (try again in a moment; restart the hub
   if it keeps happening) and must keep the user's edits, in both save
   paths: map-save.js (activity buttons, Home Control buttons,
   favourites — every saveMapList caller) and the advanced editor. The
   wording is canonicalised in api.js, so a hub build that sends a
   shorter message still shows the guidance. */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { LOW_MEMORY_MESSAGE, saveActivity } from "../public/js/api.js";
import { classifyError, createModel } from "../public/js/views/advanced-editor-model.js";

const SHORT_507 = "not enough free memory on this hub right now";

function assert507Guidance(text) {
  assert.match(text, /Not enough free memory on this hub right now/);
  assert.match(text, /Nothing was changed/);
  assert.match(text, /try again in a moment/);
  assert.match(text, /restart the hub if it keeps happening/);
}

const reply = (status, body) => ({
  ok: status >= 200 && status < 300,
  status,
  text: async () => JSON.stringify(body),
});

function stubFetch({ onSave, getFailsAfterSave = false }) {
  let saved = false;
  return async (path, opts) => {
    if (path === "/api/activity-config") {
      if (saved && getFailsAfterSave) return reply(500, { ok: false, error: "hub busy" });
      return reply(200, {
        ok: true,
        revision: "rev-1",
        activityList: { Activities: [] },
        mapList: { ButtonMaps: [{ ButtonMapIdentifier: "16422Root", Buttons: [] }] },
        functionList: { FunctionMaps: [] },
        deviceList: { DevicesWithFeatures: [] },
      });
    }
    if (path === "/api/activity-save") {
      saved = true;
      return onSave(JSON.parse(opts.body));
    }
    throw new Error(`unexpected fetch ${path}`);
  };
}

describe("32 MB stage 1: a 507 from /api/activity-save", () => {
  it("api.js shows the canonical guidance whatever the hub sent", async () => {
    const prevFetch = globalThis.fetch;
    globalThis.fetch = stubFetch({
      onSave: () => reply(507, { ok: false, saved: false, error: SHORT_507 }),
    });
    try {
      await assert.rejects(
        saveActivity({ baseRevision: "rev-1", activityList: {}, mapList: {}, functionList: {} }),
        (err) => {
          assert.equal(err.status, 507);
          assert.equal(err.message, LOW_MEMORY_MESSAGE);
          return true;
        },
      );
    } finally {
      globalThis.fetch = prevFetch;
    }
  });

  it("map-save: shows the guidance and keeps the draft (short hub wording)", async () => {
    const posts = [];
    const prevFetch = globalThis.fetch;
    const prevDoc = globalThis.document;
    const host = { innerHTML: "" };
    globalThis.document = { getElementById: (id) => (id === "snackbars" ? host : null) };
    globalThis.fetch = stubFetch({
      onSave: (body) => {
        posts.push(body);
        return reply(507, { ok: false, saved: false, error: SHORT_507 });
      },
    });
    try {
      const hub = await import("../public/js/state.js");
      const { saveMapList } = await import("../public/js/views/map-save.js");
      await hub.reloadConfig();
      const result = await saveMapList(
        { ButtonMaps: [{ ButtonMapIdentifier: "16422Root", Buttons: [{ ButtonKey: "Ha1" }] }] },
        { done: "Saved.", check: () => "unchanged" },
      );
      assert.equal(result, "kept", "the caller keeps its draft edits");
      assert.equal(posts.length, 1, "a refusal is not retried behind the user's back");
      assert507Guidance(host.innerHTML);
      assert.match(host.innerHTML, /Your changes are still here/);
    } finally {
      globalThis.fetch = prevFetch;
      globalThis.document = prevDoc;
    }
  });

  it("map-save: still keeps the draft when the reload after the 507 can't be read", async () => {
    const prevFetch = globalThis.fetch;
    const prevDoc = globalThis.document;
    const host = { innerHTML: "" };
    globalThis.document = { getElementById: (id) => (id === "snackbars" ? host : null) };
    globalThis.fetch = stubFetch({
      getFailsAfterSave: true,
      onSave: () => reply(507, { ok: false, saved: false, error: SHORT_507 }),
    });
    try {
      const hub = await import("../public/js/state.js");
      const { saveMapList } = await import("../public/js/views/map-save.js");
      await hub.reloadConfig();
      const result = await saveMapList(
        { ButtonMaps: [{ ButtonMapIdentifier: "16422Root", Buttons: [{ ButtonKey: "Ha1" }] }] },
        { done: "Saved.", check: () => "unchanged" },
      );
      assert.equal(result, "kept", "a 507 changed nothing on the hub, so the draft is never dropped for it");
      assert507Guidance(host.innerHTML);
      assert.match(host.innerHTML, /Your changes are still here/);
    } finally {
      globalThis.fetch = prevFetch;
      globalThis.document = prevDoc;
    }
  });

  /* -- advanced editor -------------------------------------------------- */

  const cmd = (dev, name) => ({ __type: "ButtonCommandAction", "DeviceId-": dev, CommandName: name, "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 });
  const hard = (id, key, action = cmd(10, key)) => ({ __type: "HardRemoteButton", ButtonId: id, ButtonKey: key, ButtonState: 1, FunctionGroupType: 0, ButtonAction: action, ButtonLongPressAction: null, ButtonDoublePressAction: null });
  const surface = { "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001 };
  const touchSurface = { "RemoteId-": 8001, "SurfaceId-": 7101, "ButtonMapSurfaceId-": 7101 };
  const role = (dev, type = "DisplayActivityRole", id = 9000 + dev, order = 0) => ({ __type: type, "DeviceId-": dev, "Id-": id, PowerOnOrder: order, PowerOffOrder: order, SelectedInput: null, NextDevicePowerOnDelay: null });
  const fn = (activity) => ({ __type: "ActivityFunctionMap", "ActivityId-": activity, UIModeName: `Functions.UserConfigurator.${activity}`, FunctionGroups: [] });
  const amap = (activity, mapId, buttons, prefix = "16414") => ({
    __type: "ActivityButtonMap", "ButtonMapId-": mapId, "ActivityId-": activity,
    ButtonMapIdentifier: `${prefix}Activity${activity}`, ...(prefix === "16417" ? touchSurface : surface), Sequences: [], Buttons: buttons,
  });

  function advConfig() {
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
          { __type: "HardRemoteButton", ButtonId: 1, ButtonKey: "Music", ButtonState: 1, ButtonAction: { __type: "ButtonActivityAction", "ActivityId-": 302 }, ButtonLongPressAction: null, ButtonDoublePressAction: null },
        ] },
      ] },
      functionList: { FunctionMaps: [fn(301), fn(302)] },
      deviceList: { DevicesWithFeatures: [
        { Device: { "Id-": 10, Name: "LG TV", Transport: 1 }, Commands: [{ Name: "Menu" }, { Name: "Info" }], DeviceFeatures: [{ __type: "InputFeature", Inputs: [{ InputName: "HDMI 1", InputOrder: 0 }] }] },
        { Device: { "Id-": 11, Name: "Amp", Transport: 1 }, Commands: [{ Name: "VolumeUp" }] },
      ] },
    };
  }

  it("advanced editor: classifyError(507) is the canonical guidance", () => {
    const sorted = classifyError(Object.assign(new Error(SHORT_507), { status: 507 }));
    assert.equal(sorted.kind, "error");
    assert.equal(sorted.message, LOW_MEMORY_MESSAGE);
  });

  it("advanced editor: a 507 keeps the edits and says what to do", async () => {
    const server = advConfig();
    let shell = structuredClone(server);
    let saves = 0;
    const model = createModel({
      hub: {
        config: () => shell,
        refresh: async () => { shell = structuredClone(server); },
        reload: async () => { shell = structuredClone(server); },
      },
      api: {
        saveActivity: async () => {
          saves += 1;
          throw Object.assign(new Error(SHORT_507), { status: 507 });
        },
      },
    });
    assert.equal(model.open(301), true);
    model.apply((d) => { d.activity.Name = "TV"; });
    const r = await model.save();
    assert.equal(r.kind, "error");
    assert507Guidance(r.message);
    assert.match(r.message, /Your changes are still here/);
    assert.equal(saves, 1, "a refusal is not retried");
    assert.equal(model.draft.activity.Name, "TV", "the edit is still in the draft");
    assert.equal(model.dirty(), true);
    assert.equal(server.activityList.Activities[0].Name, "Watch TV", "nothing landed on the hub");
  });

  it("advanced editor: the refusal renders in the save bar next to Save", () => {
    const src = readFileSync(new URL("../public/js/views/advanced-editor.js", import.meta.url), "utf8");
    const bar = src.slice(src.indexOf('class="ae-bar"'), src.indexOf('data-act="savesync"'));
    assert.ok(bar.includes("data-status"), "the save bar has the status slot the message renders into");
    assert.match(src, /s\.kind === "busy" \|\| s\.kind === "unknown" \|\| s\.kind === "error"\) line = esc\(s\.message\)/);
  });

  it("the hub's C refusal carries the same guidance, detail or not", () => {
    const http = readFileSync(new URL("../../../payload/source/webui/http.c", import.meta.url), "utf8");
    assert.match(http, /try again in a moment, and restart the hub if it keeps happening/);
    assert.match(http, /strstr\(what, "restart the hub"\)/, "a caller's own detail still gets the guidance appended");
  });
});
