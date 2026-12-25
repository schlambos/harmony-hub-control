/* #560 (@Gazoonky, Elite, 2.6.0-rc4): in the advanced editor a stock
   activity's devices showed "Turns on step 2" for the first one, where the
   guided editor shows step 1. Logitech's configs and the guided editor count
   power order from 1; the advanced editor read the raw number as if it
   counted from 0, and its own reorder and add wrote numbers from 0, so a
   saved stock activity changed its way of counting. The view shows each
   device's place in the order, and writes numbers in the base the activity
   already uses. Also here: a hub message that ends with a full stop gets no
   second one in the save failure line. */
import { describe, it, beforeEach, afterEach } from "node:test";
import assert from "node:assert/strict";
import * as model from "../public/js/views/advanced-editor-model.js";
import { createDomEnv } from "./helpers/dom-shim.mjs";
import { makeActivity, makeConfigSnapshot, makeDevice, withMockedSim } from "./helpers/sim-fixture.mjs";

const installDom = () => createDomEnv().install();

/* -- A stock hub: activities whose power order counts from 1 ------------------ */

const hard = (id, key) => ({ __type: "HardRemoteButton", ButtonId: id, ButtonKey: key, ButtonState: 1, FunctionGroupType: 0,
  ButtonAction: { __type: "ButtonCommandAction", "DeviceId-": 10, CommandName: key, "FunctionId-": 0, Order: 0, EventType: 1, Id: 0 }, ButtonLongPressAction: null, ButtonDoublePressAction: null });

const role = (dev, on, off = on) => ({ __type: "DisplayActivityRole", "DeviceId-": dev, "Id-": 1000 + dev, PowerOnOrder: on, PowerOffOrder: off, SelectedInput: null, NextDevicePowerOnDelay: null });

function seed() {
  const act = (id, name, order, roles) => makeActivity(id, name, order, roles);
  return makeConfigSnapshot({
    revision: "rev0",
    activities: [
      act(301, "Watch TV", 0, [role(10, 1), role(11, 2), role(12, 3)]),
      act(302, "Music", 1, [role(11, 0), role(12, 1)]),
    ],
    // One Smart Control map per activity, as a stock hub has: the editor only saves a graph the hub accepts.
    maps: [301, 302].map((id) => ({ __type: "ActivityButtonMap", "ButtonMapId-": 5000 + id, "ActivityId-": id, ButtonMapIdentifier: `16414Activity${id}`,
      "RemoteId-": 8001, "SurfaceId-": 7001, "ButtonMapSurfaceId-": 7001, Sequences: [], Buttons: [hard(2000 + id, "Menu")] })),
    devices: [
      makeDevice(10, "LG TV", ["Menu"], { transport: 1 }),
      makeDevice(11, "Amp", ["VolumeUp"], { transport: 1 }),
      makeDevice(12, "Blu-ray", ["Play"], { transport: 1 }),
    ],
  });
}

const settle = (ms = 30) => new Promise((r) => setTimeout(r, ms));

/** What each role's row says about its place, in list order: [["1", "1"], ...]. */
function places(section) {
  return section.querySelectorAll("[data-role]").map((row) => [
    row.querySelector('[data-order="PowerOnOrder"][data-dir="-1"]').parentNode.textContent.match(/Turns on step (\d+)/)?.[1],
    row.querySelector('[data-order="PowerOffOrder"][data-dir="-1"]').parentNode.textContent.match(/Turns off step (\d+)/)?.[1],
  ]);
}

const orders = (activity) => activity.Roles.map((r) => [r.PowerOnOrder, r.PowerOffOrder]);

describe("#560: the power order is shown as each device's place, from 1", () => {
  it("rolePositions: the place in the sorted order, whatever numbers the config holds", () => {
    const stock = [role(10, 1), role(11, 2), role(12, 3)];
    assert.deepEqual(model.rolePositions(stock, "PowerOnOrder"), [1, 2, 3]);
    assert.deepEqual(model.rolePositions([role(10, 0), role(11, 1)], "PowerOnOrder"), [1, 2], "an activity that counts from 0 shows the same places");
    assert.deepEqual(model.rolePositions([role(10, 1), role(11, 3), role(12, 2)], "PowerOnOrder"), [1, 3, 2], "the numbers, not the list, give the order");
    assert.deepEqual(model.rolePositions([role(10, 2), role(11, 5)], "PowerOnOrder"), [1, 2], "gaps in the numbers change nothing");
  });

  it("rolePositions: equal numbers keep their order in the list, and each order is its own", () => {
    const tied = [role(10, 1, 2), role(11, 1, 1), role(12, 1, 2)];
    assert.deepEqual(model.rolePositions(tied, "PowerOnOrder"), [1, 2, 3]);
    assert.deepEqual(model.rolePositions(tied, "PowerOffOrder"), [2, 1, 3]);
    assert.deepEqual(model.rolePositions([role(10), role(11)], "PowerOnOrder"), [1, 2], "missing numbers count as 0");
  });
});

describe("#560: reordering keeps the base the activity counts from", () => {
  const stock = () => [role(10, 1), role(11, 2), role(12, 3)];

  it("a 1-based stock activity stays 1-based after a move", () => {
    const roles = stock();
    model.moveRole(roles, 2, "PowerOnOrder", -1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [1, 3, 2]);
    assert.deepEqual(roles.map((r) => r.PowerOffOrder), [1, 2, 3], "the other order is not written");
    model.moveRole(roles, 0, "PowerOnOrder", 1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [2, 3, 1]);
  });

  it("a 0-based activity stays 0-based", () => {
    const roles = [role(10, 0), role(11, 1), role(12, 2)];
    model.moveRole(roles, 2, "PowerOnOrder", -1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [0, 2, 1]);
  });

  it("a new role goes one past the last, in the same base", () => {
    assert.equal(model.nextOrder(stock(), "PowerOnOrder"), 4);
    assert.equal(model.nextOrder([role(10, 0), role(11, 1)], "PowerOnOrder"), 2);
    assert.equal(model.nextOrder([], "PowerOnOrder"), 1, "the first device of an activity with none counts from 1, as the guided editor's does");
  });

  it("a config that mixes the two counts from 0, as it already did", () => {
    const roles = [role(10, 0), role(11, 1), role(12, 2)];
    model.moveRole(roles, 0, "PowerOnOrder", 1);
    assert.deepEqual(roles.map((r) => r.PowerOnOrder), [1, 0, 2]);
    assert.equal(model.nextOrder(roles, "PowerOnOrder"), 3);
  });
});

describe("#560: the advanced editor's Setup tab", () => {
  let env;
  let hub;
  let section;
  let wire;

  async function open(id) {
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    hub = await import("../public/js/state.js");
    wire = withMockedSim(seed());
    hub.state.config = structuredClone(wire.getServer());
    hub.state.configLoaded = true;
    hub.state.configError = null;
    section = env.doc.createElement("section");
    env.doc.body.appendChild(section);
    await createAdvancedEditorView(section).onShow();
    section.querySelector(`[data-select="${id}"]`)?.click();
    await settle();
  }

  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("shows a stock activity's first device as step 1, as the guided editor does", async () => {
    await open("301");
    assert.deepEqual(places(section), [["1", "1"], ["2", "2"], ["3", "3"]]);
  });

  it("an activity that counts from 0 shows the same places", async () => {
    await open("302");
    assert.deepEqual(places(section), [["1", "1"], ["2", "2"]]);
  });

  it("moving a device keeps a stock activity counting from 1, and the places follow", async () => {
    await open("301");
    section.querySelector('[data-role="2"] [data-order="PowerOnOrder"][data-dir="-1"]').click();
    assert.deepEqual(places(section), [["1", "1"], ["3", "2"], ["2", "3"]]);
    section.querySelector('[data-act="save"]').click();
    await settle();
    const [tv, music] = wire.getServer().activityList.Activities;
    assert.deepEqual(orders(tv), [[1, 1], [3, 2], [2, 3]]);
    assert.deepEqual(orders(music), [[0, 0], [1, 1]], "an activity that wasn't edited is sent as it was");
  });

  it("a device added to a stock activity gets the next number from 1", async () => {
    await open("301");
    section.querySelector('[data-act="addrole"]').click();
    assert.deepEqual(places(section), [["1", "1"], ["2", "2"], ["3", "3"], ["4", "4"]]);
    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.deepEqual(orders(wire.getServer().activityList.Activities[0]), [[1, 1], [2, 2], [3, 3], [4, 4]]);
  });

  it("a 0-based activity stays 0-based after a move and an added device", async () => {
    await open("302");
    section.querySelector('[data-role="1"] [data-order="PowerOffOrder"][data-dir="-1"]').click();
    section.querySelector('[data-act="addrole"]').click();
    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.deepEqual(orders(wire.getServer().activityList.Activities[1]), [[0, 1], [1, 0], [2, 2]]);
  });
});

describe("#560: the save failure line", () => {
  const err = (status, message) => Object.assign(new Error(message), { status });
  const refused = async (message) => {
    const config = { ...seed(), revision: "r1" };
    const m = model.createModel({
      hub: { config: () => config, refresh: async () => {}, reload: async () => {} },
      api: { saveActivity: async () => { throw err(400, message); } },
    });
    m.open(301);
    m.apply((d) => { d.activity.Name = "TV"; });
    return m.save();
  };

  it("a hub message that ends with a full stop gets no second one", async () => {
    const r = await refused("The hub refused the save.");
    assert.equal(r.message, "Not saved: The hub refused the save. Your changes are still here.");
  });

  it("a hub message without one still gets its stop", async () => {
    const r = await refused("body must contain activityList");
    assert.equal(r.message, "Not saved: body must contain activityList. Your changes are still here.");
  });
});

describe("Advanced Editor unchanged save", () => {
  let env;
  let wire;
  let section;

  beforeEach(() => { env = installDom(); });
  afterEach(() => { env?.restore(); });

  it("says there is nothing to save and sends no POST", async () => {
    const { createAdvancedEditorView } = await import("../public/js/views/advanced-editor.js");
    const hub = await import("../public/js/state.js");
    wire = withMockedSim(seed());
    hub.state.config = structuredClone(wire.getServer());
    hub.state.configLoaded = true;
    hub.state.configError = null;
    section = env.doc.createElement("section");
    env.doc.body.appendChild(section);
    await createAdvancedEditorView(section).onShow();
    section.querySelector('[data-select="301"]').click();
    await settle();
    section.querySelector('[data-act="save"]').click();
    await settle();
    assert.equal(wire.saves.length, 0);
    assert.equal(section.querySelector("[data-status]").textContent, "No changes to save.");
    assert.match(env.doc.querySelector("#snackbars").textContent, /No changes to save\./);
  });
});
