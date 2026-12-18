/* The busy state after a reload has a hard end (codexactivity.lua
   engineReload: 90 s of waiting, then 180 s for the engine to come back).
   Until then a save is answered 500 "The hub is still loading its last
   change. Nothing was saved: try again in a minute." and the editors count
   down to another try. After it the hub gives one answer for as long as it
   is up: 500 with {"restartNeeded":true} (routes_activities.c passes the
   plugin's key on) and "The hub has not finished loading its last change
   and is not going to. Nothing was saved. Restart the hub ...". The editors
   show that sentence next to Save as it is: no countdown, and the user's
   edits stay. */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { classifyError, createModel } from "../public/js/views/advanced-editor-model.js";

const BUSY = "The hub is still loading its last change. Nothing was saved: try again in a minute.";
const STUCK =
  "The hub has not finished loading its last change and is not going to. Nothing was saved. " +
  "Restart the hub (unplug it for ten seconds), wait two minutes and try again.";
const STUCK_BODY = { ok: false, saved: false, localOnly: true, rolledBack: true, restartNeeded: true, error: STUCK };

const err = (status, message, extra = {}) => Object.assign(new Error(message), { status }, extra);
const stuckError = (body = STUCK_BODY) => err(500, body.error, { data: body });

describe("a save after the hub gave up on its last reload for good (500 + restartNeeded)", () => {
  it("is not busy: no countdown to another try, the hub's sentence says what to do", () => {
    const stuck = classifyError(stuckError());
    assert.equal(stuck.kind, "error");
    assert.equal(stuck.retryAfter, undefined);
    assert.match(stuck.message, /^The hub has not finished loading its last change and is not going to\./);
    assert.match(stuck.message, /Restart the hub \(unplug it for ten seconds\), wait two minutes and try again$/);
  });

  it("the sentence alone is never taken for busy, with or without the key", () => {
    const { restartNeeded, ...withoutKey } = STUCK_BODY;
    assert.equal(classifyError(stuckError(withoutKey)).kind, "error");
    assert.equal(classifyError(err(500, STUCK)).kind, "error");
  });

  it("until the limit the answer is still busy, with or without the key", () => {
    assert.deepEqual(classifyError(err(500, BUSY, { data: { rolledBack: true } })), { kind: "busy", retryAfter: 60 });
    assert.equal(classifyError(err(500, BUSY, { data: { restartNeeded: false, rolledBack: true } })).kind, "busy");
  });

  const role = (dev, type = "DisplayActivityRole", id = 9000 + dev, order = 0) => ({ __type: type, "DeviceId-": dev, "Id-": id, PowerOnOrder: order, PowerOffOrder: order, SelectedInput: null, NextDevicePowerOnDelay: null });
  const cmd = (dev, name) => ({ __type: "ButtonCommandAction", "DeviceId-": dev, CommandName: name, "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 });
  const hard = (id, key, action = cmd(10, key)) => ({ __type: "HardRemoteButton", ButtonId: id, ButtonKey: key, ButtonState: 1, FunctionGroupType: 0, ButtonAction: action, ButtonLongPressAction: null, ButtonDoublePressAction: null });
  const surface = { "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001 };
  const advConfig = () => ({
    revision: "r1",
    activityList: { Activities: [
      { "Id-": 301, Name: "Watch TV", ActivityDisplayName: "Watch TV", ActivityOrder: 0, Type: 1, ActivityGroup: 1, Roles: [role(10)], EnterActions: [], LeaveActions: [] },
    ] },
    mapList: { ButtonMaps: [
      { __type: "ActivityButtonMap", "ButtonMapId-": 5301, "ActivityId-": 301, ButtonMapIdentifier: "16414Activity301", ...surface, Sequences: [], Buttons: [hard(2002, "Menu")] },
    ] },
    functionList: { FunctionMaps: [{ __type: "ActivityFunctionMap", "ActivityId-": 301, UIModeName: "Functions.UserConfigurator.301", FunctionGroups: [] }] },
    deviceList: { DevicesWithFeatures: [
      { Device: { "Id-": 10, Name: "LG TV", Transport: 1 }, Commands: [{ Name: "Menu" }], DeviceFeatures: [] },
    ] },
  });

  function editor(saveError) {
    const server = advConfig();
    let shell = structuredClone(server);
    const state = { saves: 0, server };
    state.model = createModel({
      hub: {
        config: () => shell,
        refresh: async () => { shell = structuredClone(server); },
        reload: async () => { shell = structuredClone(server); },
      },
      api: { saveActivity: async () => { state.saves += 1; throw saveError(); } },
    });
    return state;
  }

  it("advanced editor: keeps the edits and shows the hub's answer next to Save", async () => {
    const e = editor(() => stuckError());
    assert.equal(e.model.open(301), true);
    e.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await e.model.save();
    assert.equal(r.kind, "error");
    assert.match(r.message, /^Not saved: The hub has not finished loading its last change and is not going to\./);
    assert.match(r.message, /Restart the hub \(unplug it for ten seconds\), wait two minutes and try again\. Your changes are still here\.$/);
    assert.doesNotMatch(r.message, /\.\./, "no doubled full stop");
    assert.equal(e.saves, 1, "the save is not repeated behind the user's back");
    assert.equal(e.model.draft.activity.Name, "TV", "the edit is still in the draft");
    assert.equal(e.model.dirty(), true);
    assert.equal(e.server.activityList.Activities[0].Name, "Watch TV", "nothing landed on the hub");
  });

  const reply = (status, body) => ({ ok: status >= 200 && status < 300, status, headers: { get: () => null }, text: async () => JSON.stringify(body) });
  function stubFetch(onSave) {
    let saved = false;
    return async (path) => {
      if (path === "/api/activity-config") {
        return reply(200, { ok: true, revision: "rev-1", activityList: { Activities: [] },
          mapList: { ButtonMaps: [{ ButtonMapIdentifier: "16422Root", Buttons: [] }] },
          functionList: { FunctionMaps: [] }, deviceList: { DevicesWithFeatures: [] } });
      }
      saved = true;
      return onSave();
    };
  }

  it("map-save (activity buttons, Home Control buttons, favourites): the hub's answer, the draft kept, not sent again", async () => {
    const prevFetch = globalThis.fetch;
    const prevDoc = globalThis.document;
    const host = { innerHTML: "" };
    let posts = 0;
    globalThis.document = { getElementById: (id) => (id === "snackbars" ? host : null) };
    globalThis.fetch = stubFetch(() => { posts += 1; return reply(500, STUCK_BODY); });
    try {
      const hub = await import("../public/js/state.js");
      const { saveMapList } = await import("../public/js/views/map-save.js");
      await hub.reloadConfig();
      const result = await saveMapList(
        { ButtonMaps: [{ ButtonMapIdentifier: "16422Root", Buttons: [{ ButtonKey: "Ha1" }] }] },
        { done: "Saved.", check: () => "unchanged" },
      );
      assert.equal(result, "kept", "the caller keeps its draft edits");
      assert.equal(posts, 1, "the save is not repeated behind the user's back");
      assert.match(host.innerHTML, /Restart the hub \(unplug it for ten seconds\), wait two minutes and try again/);
      assert.match(host.innerHTML, / Nothing changed on the hub; your changes are still here\./);
      assert.doesNotMatch(host.innerHTML, /\.\./, "no doubled full stop");
    } finally {
      globalThis.fetch = prevFetch;
      globalThis.document = prevDoc;
    }
  });

  it("the line renders in the save bar next to Save, and only a busy answer counts down", () => {
    const src = readFileSync(new URL("../public/js/views/advanced-editor.js", import.meta.url), "utf8");
    const bar = src.slice(src.indexOf('class="ae-bar"'), src.indexOf('data-act="savesync"'));
    assert.ok(bar.includes("data-status"), "the save bar has the status slot the message renders into");
    assert.match(src, /s\.kind === "busy" \|\| s\.kind === "unknown" \|\| s\.kind === "error"\) line = esc\(s\.message\)/);
    assert.match(src, /result\.kind === "busy"\) \{\s*clearTimeout\(busyTimer\);/, "only a busy answer starts the countdown");
  });

  it("the hub's own pieces carry the same sentence and the key", () => {
    const lua = readFileSync(new URL("../../../payload/activity/codexactivity.lua", import.meta.url), "utf8");
    const c = readFileSync(new URL("../../../payload/source/webui/routes_activities.c", import.meta.url), "utf8");
    assert.match(lua, /restartError = "The hub has not finished loading its last change and is not going to\. " \.\.\s*"Nothing was saved\. Restart the hub \(unplug it for ten seconds\), wait two minutes and try again\."/);
    assert.match(lua, /response\.restartNeeded = true/);
    assert.match(c, /json_bool\(reply, "restartNeeded", 0\)/);
    const fputs = "fputs(\"," + "\\" + "\"restartNeeded" + "\\" + "\":true\", f)";
    assert.ok(c.includes(fputs), "the 500 carries restartNeeded:true: " + fputs);
  });
});
