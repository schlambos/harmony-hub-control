/* A save right after the hub boots: the web page answers about a minute
   before the hub's save service does. Until then /api/activity-save answers
   503 with Retry-After and {"starting":true,"retryAfter":N,"error":"The hub
   is still starting. Try again in N seconds."} (engine.c,
   offline_writer_unavailable). Both save paths must show that sentence and
   keep the user's edits: map-save.js (activity buttons, Home Control
   buttons, favourites) and the advanced editor, next to Save. A save
   service that never came up ("starting":false) says what to do instead of
   counting down. */
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { saveActivity } from "../public/js/api.js";
import { classifyError, createModel, waitMessage } from "../public/js/views/advanced-editor-model.js";

const STARTING = "The hub is still starting. Try again in 45 seconds.";
const STOPPED =
  "The hub's save service is not running, so nothing was saved. Restart the hub " +
  "(unplug it for ten seconds), wait two minutes and try again.";

const reply = (status, body, headers = {}) => ({
  ok: status >= 200 && status < 300,
  status,
  headers: { get: (name) => headers[name] ?? null },
  text: async () => JSON.stringify(body),
});

const starting503 = () =>
  reply(503, { ok: false, saved: false, localOnly: true, starting: true, retryAfter: 45, error: STARTING }, { "Retry-After": "45" });
const stopped503 = () =>
  reply(503, { ok: false, saved: false, localOnly: true, starting: false, retryAfter: 60, error: STOPPED }, { "Retry-After": "60" });

function stubFetch({ onSave, getFailsAfterSave = false }) {
  let saved = false;
  return async (path, opts) => {
    if (path === "/api/activity-config") {
      if (saved && getFailsAfterSave) return reply(503, { ok: false, error: "hub busy, try again" }, { "Retry-After": "5" });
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

async function withSnackbars(fetchStub, run) {
  const prevFetch = globalThis.fetch;
  const prevDoc = globalThis.document;
  const host = { innerHTML: "" };
  globalThis.document = { getElementById: (id) => (id === "snackbars" ? host : null) };
  globalThis.fetch = fetchStub;
  try {
    return await run(host);
  } finally {
    globalThis.fetch = prevFetch;
    globalThis.document = prevDoc;
  }
}

describe("a save while the hub is still starting (503 + Retry-After)", () => {
  it("api.js carries the hub's sentence, its Retry-After and its body", async () => {
    const prevFetch = globalThis.fetch;
    globalThis.fetch = stubFetch({ onSave: starting503 });
    try {
      await assert.rejects(
        saveActivity({ baseRevision: "rev-1", activityList: {}, mapList: {}, functionList: {} }),
        (err) => {
          assert.equal(err.status, 503);
          assert.equal(err.message, STARTING);
          assert.equal(err.retryAfter, 45);
          assert.equal(err.data.starting, true);
          return true;
        },
      );
    } finally {
      globalThis.fetch = prevFetch;
    }
  });

  it("map-save: shows the sentence and keeps the draft, without sending it again", async () => {
    const posts = [];
    await withSnackbars(stubFetch({ onSave: (body) => { posts.push(body); return starting503(); } }), async (host) => {
      const hub = await import("../public/js/state.js");
      const { saveMapList } = await import("../public/js/views/map-save.js");
      await hub.reloadConfig();
      const result = await saveMapList(
        { ButtonMaps: [{ ButtonMapIdentifier: "16422Root", Buttons: [{ ButtonKey: "Ha1" }] }] },
        { done: "Saved.", check: () => "unchanged" },
      );
      assert.equal(result, "kept", "the caller keeps its draft edits");
      assert.equal(posts.length, 1, "the save is not repeated behind the user's back");
      assert.match(host.innerHTML, /The hub is still starting\. Try again in 45 seconds\./);
      assert.match(host.innerHTML, /Your changes are still here/);
    });
  });

  it("map-save: keeps the draft even when the hub can't be read back during the boot", async () => {
    await withSnackbars(stubFetch({ getFailsAfterSave: true, onSave: starting503 }), async (host) => {
      const hub = await import("../public/js/state.js");
      const { saveMapList } = await import("../public/js/views/map-save.js");
      await hub.reloadConfig();
      const result = await saveMapList(
        { ButtonMaps: [{ ButtonMapIdentifier: "16422Root", Buttons: [{ ButtonKey: "Ha1" }] }] },
        { done: "Saved.", check: () => "unchanged" },
      );
      assert.equal(result, "kept", "nothing was staged on the hub, so the draft is never dropped for it");
      assert.match(host.innerHTML, /The hub is still starting\. Try again in 45 seconds\./);
      assert.match(host.innerHTML, /Your changes are still here/);
    });
  });

  it("map-save: a save service that never came up says what to do, draft kept", async () => {
    await withSnackbars(stubFetch({ onSave: stopped503 }), async (host) => {
      const hub = await import("../public/js/state.js");
      const { saveMapList } = await import("../public/js/views/map-save.js");
      await hub.reloadConfig();
      const result = await saveMapList(
        { ButtonMaps: [{ ButtonMapIdentifier: "16422Root", Buttons: [{ ButtonKey: "Ha1" }] }] },
        { done: "Saved.", check: () => "unchanged" },
      );
      assert.equal(result, "kept");
      assert.match(host.innerHTML, /Restart the hub/);
      assert.match(host.innerHTML, /Your changes are still here/);
    });
  });

  /* -- advanced editor -------------------------------------------------- */

  const err = (status, message, extra = {}) => Object.assign(new Error(message), { status }, extra);

  it("advanced editor: classifyError sorts starting, stopped and plain busy apart", () => {
    assert.deepEqual(
      classifyError(err(503, STARTING, { retryAfter: 45, data: { starting: true, retryAfter: 45 } })),
      { kind: "busy", retryAfter: 45, starting: true },
    );
    // No Retry-After header reached the page (a proxy dropped it): the body's count is used.
    assert.deepEqual(
      classifyError(err(503, STARTING, { data: { starting: true, retryAfter: 30 } })),
      { kind: "busy", retryAfter: 30, starting: true },
    );
    const stopped = classifyError(err(503, STOPPED, { retryAfter: 60, data: { starting: false, retryAfter: 60 } }));
    assert.equal(stopped.kind, "error", "waiting won't help: no countdown");
    assert.match(stopped.message, /Restart the hub/);
    assert.deepEqual(classifyError(err(503, "hub busy, try again", { retryAfter: 5 })), { kind: "busy", retryAfter: 5 });
  });

  it("advanced editor: the line under Save says still starting, not busy", () => {
    assert.equal(waitMessage(45, true), "The hub is still starting. Try again in 45 seconds. Nothing was saved; your changes are still here.");
    assert.equal(waitMessage(5, false), "The hub is busy; try again in 5 seconds. Nothing was saved; your changes are still here.");
  });

  const cmd = (dev, name) => ({ __type: "ButtonCommandAction", "DeviceId-": dev, CommandName: name, "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 });
  const hard = (id, key, action = cmd(10, key)) => ({ __type: "HardRemoteButton", ButtonId: id, ButtonKey: key, ButtonState: 1, FunctionGroupType: 0, ButtonAction: action, ButtonLongPressAction: null, ButtonDoublePressAction: null });
  const surface = { "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001 };
  const role = (dev, type = "DisplayActivityRole", id = 9000 + dev, order = 0) => ({ __type: type, "DeviceId-": dev, "Id-": id, PowerOnOrder: order, PowerOffOrder: order, SelectedInput: null, NextDevicePowerOnDelay: null });

  function advConfig() {
    return {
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
    };
  }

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

  it("advanced editor: a still-starting 503 keeps the edits and says when to try again", async () => {
    const e = editor(() => err(503, STARTING, { retryAfter: 45, data: { ok: false, starting: true, retryAfter: 45 } }));
    assert.equal(e.model.open(301), true);
    e.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await e.model.save();
    assert.equal(r.kind, "busy");
    assert.equal(r.starting, true);
    assert.equal(r.retryAfter, 45);
    assert.equal(r.message, "The hub is still starting. Try again in 45 seconds. Nothing was saved; your changes are still here.");
    assert.equal(e.saves, 1, "the save is not repeated behind the user's back");
    assert.equal(e.model.draft.activity.Name, "TV", "the edit is still in the draft");
    assert.equal(e.model.dirty(), true);
    assert.equal(e.server.activityList.Activities[0].Name, "Watch TV", "nothing landed on the hub");
  });

  it("advanced editor: a save service that never came up keeps the edits and says what to do", async () => {
    const e = editor(() => err(503, STOPPED, { retryAfter: 60, data: { ok: false, starting: false, retryAfter: 60 } }));
    assert.equal(e.model.open(301), true);
    e.model.apply((d) => { d.activity.Name = "TV"; });
    const r = await e.model.save();
    assert.equal(r.kind, "error");
    assert.match(r.message, /^Not saved: The hub's save service is not running/);
    assert.match(r.message, /Restart the hub/);
    assert.match(r.message, /Your changes are still here\.$/);
    assert.doesNotMatch(r.message, /\.\./, "no doubled full stop");
    assert.equal(e.model.draft.activity.Name, "TV");
  });

  it("advanced editor: the message renders in the save bar next to Save and counts down in the same words", () => {
    const src = readFileSync(new URL("../public/js/views/advanced-editor.js", import.meta.url), "utf8");
    const bar = src.slice(src.indexOf('class="ae-bar"'), src.indexOf('data-act="savesync"'));
    assert.ok(bar.includes("data-status"), "the save bar has the status slot the message renders into");
    assert.match(src, /s\.kind === "busy" \|\| s\.kind === "unknown" \|\| s\.kind === "error"\) line = esc\(s\.message\)/);
    assert.match(src, /status\.message = waitMessage\(left, status\.starting\)/, "the countdown keeps saying still starting");
  });

  it("the hub's C answer is the sentence the page shows, with a matching Retry-After", () => {
    const engineH = readFileSync(new URL("../../../payload/source/webui/engine.h", import.meta.url), "utf8");
    const engineC = readFileSync(new URL("../../../payload/source/webui/engine.c", import.meta.url), "utf8");
    assert.match(engineH, /"The hub is still starting\. Try again in %d seconds\."/);
    assert.match(engineC, /http_set_retry_after\(retry_after_s\)/, "the header carries the same number as the sentence");
    assert.match(engineC, /\\"starting\\":%s,\\"retryAfter\\":%d/);
  });
});
