// Regression tests for Item 2 (Sprint 5): IsTuningDefault UI controls on
// Favorites (#favorites/<id>) and Advanced Editor Setup tab (#advanced-editor),
// pre-save warning notice, clearing sibling defaults on the same device while
// keeping other tuning devices' defaults, and updating the Favorites hint.
import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";
import { createDomEnv } from "./helpers/dom-shim.mjs";
import { makeActivity, makeConfigSnapshot, makeDevice, withMockedSim } from "./helpers/sim-fixture.mjs";

const installDom = () => createDomEnv().install();

function makeSeed() {
  const surface = { "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001 };
  const amap = (activity, mapId) => ({
    __type: "ActivityButtonMap", "ButtonMapId-": mapId, "ActivityId-": activity,
    ButtonMapIdentifier: `16414Activity${activity}`, ...surface, Sequences: [],
    Buttons: [{
      __type: "HardRemoteButton", ButtonId: 2000 + activity, ButtonKey: "VolumeUp", ButtonState: 1, FunctionGroupType: 0,
      ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: "VolumeUp", "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 },
      ButtonLongPressAction: null, ButtonDoublePressAction: null,
    }],
  });
  const role = (type, deviceId, id, order) => ({ __type: type, "DeviceId-": deviceId, "Id-": id, PowerOnOrder: order, PowerOffOrder: order, SelectedInput: null, NextDevicePowerOnDelay: null });
  return makeConfigSnapshot({
    ok: true,
    revision: "rev1",
    activities: [
      makeActivity(101, "Watch Cable", 0, [role("DisplayActivityRole", 10, 9001, 0), role("ChannelChangingActivityRole", 20, 9002, 1)], { IsTuningDefault: true }),
      makeActivity(102, "Guest Cable", 1, [role("DisplayActivityRole", 10, 9003, 0), role("ChannelChangingActivityRole", 20, 9004, 1)], { IsTuningDefault: false }),
      makeActivity(103, "Watch Roku", 2, [role("ControlsRokuActivityRole", 30, 9005, 0)], { IsTuningDefault: true }),
    ],
    maps: [
      amap(101, 5101),
      amap(102, 5102),
      amap(103, 5103),
      { __type: "RootButtonMap", "ButtonMapId-": 5000, ButtonMapIdentifier: "16414Root", ...surface, Buttons: [] },
    ],
    devices: [
      makeDevice(10, "LG TV", ["VolumeUp"], { transport: 1 }),
      makeDevice(20, "Cable box", ["1"], { transport: 1 }),
      makeDevice(30, "Roku", ["Home"], { transport: 4 }),
    ],
  });
}

function wireFetch(seed, hub) {
  const favSaves = [];
  let favReply = {
    ok: true, exists: true, canCreate: true, actionTiles: true, etag: "\"f1\"", max: 64,
    positions: [{ number: "2", name: "News", station: "s1" }],
  };
  const { getServer, saves } = withMockedSim(seed, {
    hub,
    routes: (u, init, reply) => {
      if (u.pathname === "/api/favorites" && (!init.method || init.method === "GET")) return reply(200, favReply);
      if (u.pathname === "/api/favorites" && init.method === "POST") {
        const body = JSON.parse(init.body);
        favSaves.push(body);
        favReply = { ...favReply, etag: `"f${favSaves.length + 1}"`, positions: body.positions };
        return reply(200, favReply);
      }
      return null;
    },
  });
  return { getServer, saves, favSaves };
}

describe("Item 2: IsTuningDefault control, warning, save payload, and hint update", () => {
  let env;
  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("Favorites screen warns before save, clears same device's other default, preserves other device's default, and updates hint on Save (even alongside list edits)", async () => {
    const hub = await import("../public/js/state.js");
    const { createFavoritesView } = await import("../public/js/views/favorites.js");
    const { getServer, saves, favSaves } = wireFetch(makeSeed(), hub);

    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createFavoritesView(section);
    await view.onShow({ args: ["102"] });

    assert.match(section.textContent, /The remote won't show these favorites in “Guest Cable” because it isn't the default activity for Cable box\./);
    const sw = section.querySelector("[data-tuning-default]");
    assert.ok(sw);
    assert.equal(sw.checked, false);
    assert.equal(section.querySelector("[data-tuning-notice]"), null);

    // Also move/delete so BOTH listDirty() and tuningDirty() are true at Save.
    section.querySelector('[data-delete]').click();
    const toggleBefore = section.querySelector("[data-tuning-default]");
    toggleBefore.checked = true;
    toggleBefore.dispatchEvent({ type: "change", target: toggleBefore });

    const notice = section.querySelector("[data-tuning-notice]");
    assert.ok(notice, "warning must appear before Save");
    assert.match(notice.textContent, /Saving turns this off on “Watch Cable”, so Cable box shows its favourites here instead\./);

    section.querySelector('[data-act="save"]').click();
    await new Promise((r) => setTimeout(r, 30));

    assert.equal(favSaves.length, 1);
    assert.equal(saves.length, 1);
    const acts = getServer().activityList.Activities;
    assert.equal(acts.find((a) => a["Id-"] === 102).IsTuningDefault, true);
    assert.equal(acts.find((a) => a["Id-"] === 101).IsTuningDefault, false, "same tuning device cleared");
    assert.equal(acts.find((a) => a["Id-"] === 103).IsTuningDefault, true, "other tuning device keeps its default");
    assert.match(section.textContent, /The remote shows these favorites in this activity because it is the default activity for Cable box\./);
    assert.doesNotMatch(section.textContent, /won't show these favorites/);
    assert.equal(section.querySelector("[data-tuning-notice]"), null, "conflict notice clears once saved");
  });

  it("Advanced Editor Setup tab offers the switch, warns before Save, and clears sibling defaults on Save", async () => {
    const hub = await import("../public/js/state.js");
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const { getServer, saves } = wireFetch(makeSeed(), hub);

    const section = env.doc.createElement("section");
    env.doc.body.querySelector("#main").appendChild(section);
    const view = createAdvancedEditorView(section);
    await view.onShow();
    // Pick Guest Cable (102), which shares Cable box with Watch Cable (101).
    section.querySelector('[data-select="102"]').click();
    await new Promise((r) => setTimeout(r, 15));

    const sw = section.querySelector('[data-field="tuningDefault"]');
    assert.ok(sw);
    assert.equal(sw.checked, false);
    assert.equal(section.querySelector("[data-tuning-notice]"), null);

    sw.checked = true;
    sw.dispatchEvent({ type: "change", target: sw });

    const notice = section.querySelector("[data-tuning-notice]");
    assert.ok(notice);
    assert.match(notice.textContent, /Saving turns this off on “Watch Cable”, so Cable box shows its favourites here instead\./);

    section.querySelector('[data-act="save"]').click();
    await new Promise((r) => setTimeout(r, 30));

    assert.equal(saves.length, 1);
    const acts = getServer().activityList.Activities;
    assert.equal(acts.find((a) => a["Id-"] === 102).IsTuningDefault, true);
    assert.equal(acts.find((a) => a["Id-"] === 101).IsTuningDefault, false);
    assert.equal(acts.find((a) => a["Id-"] === 103).IsTuningDefault, true);
  });
});
