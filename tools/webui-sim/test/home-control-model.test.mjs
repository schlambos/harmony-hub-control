import { describe, it } from "node:test";
import assert from "node:assert/strict";

import {
  HOME_CONTROL_GROUP_LABEL,
  homeControlConfirmText,
  homeControlDevices,
  homeControlGroupNote,
  homeControlRemovesBridge,
  homeControlSubtitle,
} from "../public/js/views/home-control-model.js";

// Hub 1's real answer shape: a lamp on a Hue bridge with one Ha binding, one
// activity start step and its LIGHTS group.
const LAMP = {
  id: "hue-00:17:88:01:0d:67:e5:c8-0b",
  name: "Living Room Lamp",
  type: "lamp",
  manufacturer: "Philips",
  model: "LCA007",
  gatewayId: "2f402f80-da50-11e1-9b23-0017884d56a3",
  gatewayName: "Philips hue (192.168.0.247:80)",
  gatewayLastDevice: false,
  alsoClears: [
    "Ha2 on the Elite",
    "the Watch TV start step that turns on Living Room Lamp",
    "the LIGHTS group",
  ],
};

describe("home-control device list", () => {
  it("keeps the hub's order and drops anything without an id", () => {
    const devices = homeControlDevices({
      devices: [LAMP, { name: "no id" }, { id: "", name: "empty id" }, { id: "hue-b", name: "B" }],
    });
    assert.deepEqual(devices.map((d) => d.id), [LAMP.id, "hue-b"]);
  });

  it("is empty for a hub that answers an older shape or nothing", () => {
    assert.deepEqual(homeControlDevices(null), []);
    assert.deepEqual(homeControlDevices({}), []);
    assert.deepEqual(homeControlDevices({ devices: "none" }), []);
    assert.deepEqual(homeControlDevices({ ok: false, error: "nope" }), []);
  });

  it("names the group the Devices page uses", () => {
    assert.equal(HOME_CONTROL_GROUP_LABEL, "Home control (added in the Logitech app)");
  });
});

describe("home-control subtitle", () => {
  it("says what it is and which bridge it is on", () => {
    assert.equal(
      homeControlSubtitle(LAMP),
      "Light · Philips LCA007 · on Philips hue (192.168.0.247:80)",
    );
  });

  it("names a scene and a plug", () => {
    assert.equal(homeControlSubtitle({ type: "extScene", name: "Movie Time" }), "Scene");
    assert.equal(homeControlSubtitle({ type: "plug", name: "Desk" }), "Plug");
  });

  it("leaves out what the hub did not send", () => {
    assert.equal(homeControlSubtitle({ id: "x" }), "Device");
    assert.equal(homeControlSubtitle({ id: "x", type: "lamp", manufacturer: "Philips" }), "Light · Philips");
  });
});

describe("home-control confirm sheet", () => {
  it("names what else goes", () => {
    assert.equal(
      homeControlConfirmText(LAMP),
      "Remove Living Room Lamp from this hub? This cannot be undone. " +
        "Also clears: Ha2 on the Elite, " +
        "the Watch TV start step that turns on Living Room Lamp, the LIGHTS group.",
    );
  });

  it("says plainly when nothing else refers to the device", () => {
    assert.equal(
      homeControlConfirmText({ id: "x", name: "Kitchen Lamp", alsoClears: [] }),
      "Remove Kitchen Lamp from this hub? This cannot be undone. Nothing else refers to it.",
    );
  });

  it("falls back to the id when the hub sent no name", () => {
    assert.match(homeControlConfirmText({ id: "hue-x" }), /^Remove hue-x from this hub\?/);
  });

  it("ignores blank or non-string entries in alsoClears", () => {
    assert.equal(
      homeControlConfirmText({ id: "x", name: "N", alsoClears: ["", null, 3, "the LIGHTS group"] }),
      "Remove N from this hub? This cannot be undone. Also clears: the LIGHTS group.",
    );
  });
});

describe("home-control group note", () => {
  it("says a bridge that still reports a device adds it back", () => {
    assert.equal(homeControlRemovesBridge(LAMP), false);
    const note = homeControlGroupNote([LAMP]);
    assert.match(note, /clears every reference to it/);
    assert.match(note, /adds it back the next time the hub restarts that bridge's plugin/);
  });

  it("leaves the re-import warning out when a removal takes the bridge too", () => {
    const last = { ...LAMP, id: "hue-only", gatewayLastDevice: true };
    assert.equal(homeControlRemovesBridge(last), true);
    const note = homeControlGroupNote([last]);
    assert.match(note, /clears every reference to it/);
    assert.doesNotMatch(note, /adds it back/);
  });

  it("is empty when there is nothing to show", () => {
    assert.equal(homeControlGroupNote([]), "");
  });
});
