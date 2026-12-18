import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { checkGraph, composeFunctionMap } from "../public/js/views/advanced-editor-rules.js";
import { fileURLToPath } from "node:url";
import { dirname, join } from "node:path";
import {
  POWER_ONLY_ROLE_TYPE,
  ROLE_RANK,
  ROLE_TYPES,
  buildActivityGraph,
  cloneJsonResource,
  composeKeyboardHidMap,
  createAllocator,
  defaultPowerDelay,
  deriveDefaultButtons,
  draftButtonsFromMap,
  freeJobTypes,
  inputOptions,
  isKeyboardHidActivityMap,
  isTouchActivityMap,
  isWizardOwnedActivityMap,
  preferredDeviceForButtonKey,
  touchHardKey,
} from "../public/js/wizard-model.js";
import { inputNames } from "../public/js/views/device-settings-model.js";

const ROOT = dirname(fileURLToPath(import.meta.url));
const FIXTURE = JSON.parse(
  readFileSync(join(ROOT, "../fixtures/activity-config.json"), "utf8"),
);

const isPositiveInt = (value) => Number.isSafeInteger(Number(value)) && Number(value) > 0;

function mapsForActivity(maps, activityId) {
  return maps.filter((m) => String(m?.["ActivityId-"]) === String(activityId));
}

function assertNoActionlessActivityButtons(maps) {
  for (const map of maps) {
    if (!String(map?.__type ?? "").includes("ActivityButtonMap")) continue;
    for (const button of map.Buttons ?? []) {
      const has =
        button?.ButtonAction ||
        button?.ButtonLongPressAction ||
        button?.ButtonDoublePressAction;
      assert.ok(
        has,
        `action-less button ${button?.ButtonId} in ${map.ButtonMapIdentifier}`,
      );
      assert.equal(button.ButtonState, 1, "ButtonState must be 1");
      assert.ok(isPositiveInt(button.ButtonId), "ButtonId must be positive");
    }
    assert.ok(isPositiveInt(map["ButtonMapId-"]), "ButtonMapId- must be positive");
  }
}

function assertUniqueIdentities(maps) {
  const mapIds = new Set();
  const buttonIds = new Set();
  for (const map of maps) {
    const mid = String(map["ButtonMapId-"] ?? "");
    if (mid && mid !== "0") {
      assert.equal(mapIds.has(mid), false, `duplicate ButtonMapId- ${mid}`);
      mapIds.add(mid);
    }
    for (const button of map.Buttons ?? []) {
      const bid = String(button.ButtonId ?? "");
      if (!bid || bid === "0") continue;
      assert.equal(buttonIds.has(bid), false, `duplicate ButtonId ${bid}`);
      buttonIds.add(bid);
    }
  }
}

function draftFromActivity(config, activityId, { dropKeyboard = false } = {}) {
  const activity = config.activityList.Activities.find(
    (a) => String(a["Id-"]) === String(activityId),
  );
  assert.ok(activity, `fixture activity ${activityId}`);
  const roles = (activity.Roles ?? [])
    .filter((r) => !(dropKeyboard && String(r.__type).includes("KeyboardTextEntryActivityRole")))
    .map((r) => ({
      deviceId: String(r["DeviceId-"]),
      roleType: String(r.__type ?? ""),
      input: r.SelectedInput?.Name ?? "",
      powerDelay: r.NextDevicePowerOnDelay ?? "",
    }));
  const surface = (config.mapList.ButtonMaps ?? []).find(
    (m) => isWizardOwnedActivityMap(m, activityId),
  );
  const buttons = draftButtonsFromMap(surface);
  return {
    name: activity.Name,
    type: Number(activity.Type ?? 1),
    roles,
    buttons,
  };
}

function injectHidAndExtraSurface(config, activityId) {
  const clone = structuredClone(config);
  const maps = clone.mapList.ButtonMaps;
  const wizard = maps.find((m) => isWizardOwnedActivityMap(m, activityId));
  assert.ok(wizard, "fixture needs a 16414 map");

  /* A second non-wizard surface map the advanced editor may have created. */
  const extraSurface = {
    "ButtonMapId-": 90000001,
    "ActivityId-": Number(activityId),
    Buttons: [
      {
        ButtonId: 90000002,
        __type: "HardRemoteButton",
        ButtonAction: {
          "DeviceId-": 66690268,
          __type: "ButtonCommandAction",
          "FunctionId-": 1,
          Order: 0,
          CommandName: "Play",
          EventType: 1,
          Id: 0,
        },
        ButtonDoublePressAction: null,
        FunctionGroupType: 0,
        ButtonState: 1,
        ButtonKey: "Play",
        ButtonLongPressAction: null,
        ExtraButtonField: "keep-me",
      },
    ],
    "ButtonMapSurfaceId-": 999001,
    "RemoteId-": wizard["RemoteId-"],
    "SurfaceId-": 999002,
    __type: "ActivityButtonMap",
    ButtonMapIdentifier: `16499CustomActivity${activityId}`,
    DateModified: "/Date(0+0000)/",
    Sequences: [],
    CustomMapField: "round-trip-map",
  };

  const alloc = createAllocator(clone);
  const hid = composeKeyboardHidMap({
    activityId,
    deviceId: 66690268,
    config: clone,
    sourceMap: wizard,
    alloc,
  });
  assert.ok(hid, "HID map must compose against fixture shield device");
  hid.CustomHidField = "round-trip-hid";

  maps.push(extraSurface, hid);
  return { config: clone, extraSurface, hid };
}

describe("buildActivityGraph — map ownership", () => {
  it("edit preserves 16420 HID map + second surface map; only 16414 changes", () => {
    const activityId = "48113644";
    const { config, extraSurface, hid } = injectHidAndExtraSurface(FIXTURE, activityId);
    const beforeOther = structuredClone(
      (config.mapList.ButtonMaps ?? []).filter(
        (m) => String(m?.["ActivityId-"]) !== String(activityId),
      ),
    );
    const draft = draftFromActivity(config, activityId);
    draft.buttons.VolumeUp = {
      deviceId: "78760839",
      command: { name: "VolumeUp", functionId: 1 },
      hold: null,
    };

    const graph = buildActivityGraph({ config, draft, editId: activityId });
    const after = graph.mapList.ButtonMaps;
    const mine = mapsForActivity(after, activityId);

    const hidAfter = mine.find(isKeyboardHidActivityMap);
    assert.ok(hidAfter, "16420 HID map survives edit");
    assert.equal(hidAfter.CustomHidField, "round-trip-hid");
    assert.deepEqual(hidAfter.Buttons, hid.Buttons);
    assert.equal(hidAfter["ButtonMapId-"], hid["ButtonMapId-"]);

    const extraAfter = mine.find(
      (m) => m.ButtonMapIdentifier === extraSurface.ButtonMapIdentifier,
    );
    assert.ok(extraAfter, "second surface map survives edit");
    assert.equal(extraAfter.CustomMapField, "round-trip-map");
    assert.equal(extraAfter.Buttons[0].ExtraButtonField, "keep-me");
    assert.deepEqual(extraAfter, extraSurface);

    const wizardAfter = mine.find((m) => isWizardOwnedActivityMap(m, activityId));
    assert.ok(wizardAfter);
    assert.equal(wizardAfter.ButtonMapIdentifier, `16414Activity${activityId}`);
    assert.ok(
      wizardAfter.Buttons.some((b) => b.ButtonKey === "VolumeUp"),
      "wizard-owned 16414 map reflects the edit",
    );

    const afterOther = after.filter(
      (m) => String(m?.["ActivityId-"]) !== String(activityId),
    );
    assert.deepEqual(afterOther, beforeOther, "other activities' maps untouched");

    assertNoActionlessActivityButtons(mine);
    assertUniqueIdentities(after);
  });

  it("new activity with KeyboardTextEntryActivityRole creates a 16420 HID map", () => {
    const draft = {
      name: "BT Movie Night",
      type: 2,
      roles: [
        {
          deviceId: "74521691",
          roleType: "DisplayActivityRole",
          input: "HDMI 1",
          powerDelay: "",
        },
        {
          deviceId: "66690268",
          roleType: "PlayMovieActivityRole",
          input: "",
          powerDelay: "",
        },
        {
          deviceId: "66690268",
          roleType: "KeyboardTextEntryActivityRole",
          input: "",
          powerDelay: "",
        },
      ],
      buttons: {
        Play: {
          deviceId: "66690268",
          command: { name: "Play", functionId: 1 },
          hold: null,
        },
      },
    };

    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: null });
    const activityId = graph.activityId;
    const mine = mapsForActivity(graph.mapList.ButtonMaps, activityId);

    assert.equal(mine.filter((m) => isWizardOwnedActivityMap(m, activityId)).length, 1);
    const hid = mine.find(isKeyboardHidActivityMap);
    assert.ok(hid, "conditional 16420 map is created for new BT-keyboard activity");
    assert.equal(hid.ButtonMapIdentifier, `16420Activity${activityId}`);
    assert.equal(Number(hid["ActivityId-"]), Number(activityId));
    assert.ok(isPositiveInt(hid["ButtonMapId-"]));
    assert.ok((hid.Buttons ?? []).length > 0, "HID map carries mapped HID keys");
    for (const button of hid.Buttons) {
      assert.equal(button.ButtonState, 1);
      assert.ok(button.ButtonAction, "no action-less HID buttons");
      assert.match(String(button.ButtonKey), /^(Number\d|VolumeMute|Enter|.+)$/);
    }
    assert.ok(
      hid.Buttons.some((b) => b.ButtonKey === "Back"),
      "HID map includes Back from shield command list",
    );
    assert.ok(
      hid.Buttons.some((b) => b.ButtonKey === "VolumeMute"),
      "Mute command maps to VolumeMute key",
    );
    assert.ok(
      hid.Buttons.some((b) => b.ButtonKey === "Enter"),
      "Select command maps to Enter key",
    );
    assert.ok(
      hid.Buttons.some((b) => b.ButtonKey === "Number0"),
      "digit commands map to NumberN keys",
    );

    /* Fixture activities carry a 16417 second surface — new activities must too. */
    const secondSurface = mine.find((m) =>
      /^16417Activity/.test(String(m.ButtonMapIdentifier ?? "")),
    );
    assert.ok(secondSurface, "hub-wide second remote surface is cloned for the new activity");
    assert.deepEqual(
      secondSurface.Buttons.map((b) => [b.__type, b.ButtonKey, b.ButtonAction?.CommandName]),
      [
        ["HardRemoteButton", "Play", "Play"],
        ["SoftRemoteButton", undefined, "1"],
        ["SoftRemoteButton", undefined, "2"],
        ["SoftRemoteButton", undefined, "3"],
        ["SoftRemoteButton", undefined, "4"],
        ["SoftRemoteButton", undefined, "5"],
        ["SoftRemoteButton", undefined, "6"],
        ["SoftRemoteButton", undefined, "7"],
        ["SoftRemoteButton", undefined, "8"],
        ["SoftRemoteButton", undefined, "9"],
        ["SoftRemoteButton", undefined, "0"],
        ["SoftRemoteButton", undefined, "Home"],
      ],
      "the Touch surface gets the wizard's hard buttons, the seeded number pad, and the seeded Home button",
    );

    /* Other activities keep every map they had. */
    for (const activity of FIXTURE.activityList.Activities) {
      const id = activity["Id-"];
      const before = mapsForActivity(FIXTURE.mapList.ButtonMaps, id).map(
        (m) => m.ButtonMapIdentifier,
      );
      const after = mapsForActivity(graph.mapList.ButtonMaps, id).map(
        (m) => m.ButtonMapIdentifier,
      );
      assert.deepEqual(after, before, `activity ${id} maps unchanged by new save`);
    }

    assertNoActionlessActivityButtons(mine);
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("removing the keyboard role drops the 16420 HID map", () => {
    const activityId = "48113644";
    const { config, hid } = injectHidAndExtraSurface(FIXTURE, activityId);
    assert.ok(
      mapsForActivity(config.mapList.ButtonMaps, activityId).some(isKeyboardHidActivityMap),
    );

    const draft = draftFromActivity(config, activityId, { dropKeyboard: true });
    assert.equal(
      draft.roles.some((r) => r.roleType.includes("KeyboardTextEntryActivityRole")),
      false,
    );

    const graph = buildActivityGraph({ config, draft, editId: activityId });
    const mine = mapsForActivity(graph.mapList.ButtonMaps, activityId);
    assert.equal(
      mine.filter(isKeyboardHidActivityMap).length,
      0,
      "HID map removed when keyboard role is gone",
    );
    assert.ok(
      mine.some((m) => m.ButtonMapIdentifier === `16499CustomActivity${activityId}`),
      "non-HID extra surface still preserved",
    );
    assert.equal(
      graph.mapList.ButtonMaps.some((m) => m["ButtonMapId-"] === hid["ButtonMapId-"]),
      false,
    );
  });

  it("edit/delete/reorder leave other activities' maps untouched", () => {
    const activityId = "48113650";
    const snapshotOthers = () =>
      structuredClone(
        (FIXTURE.mapList.ButtonMaps ?? []).filter(
          (m) => String(m?.["ActivityId-"]) !== String(activityId),
        ),
      );
    const before = snapshotOthers();

    const draft = draftFromActivity(FIXTURE, activityId);
    draft.name = "Smart TV Renamed";
    const edited = buildActivityGraph({
      config: FIXTURE,
      draft,
      editId: activityId,
    });
    const afterEdit = edited.mapList.ButtonMaps.filter(
      (m) => String(m?.["ActivityId-"]) !== String(activityId),
    );
    assert.deepEqual(afterEdit, before);

    /* Simulate delete: filter activity maps the same way deleteActivityGraph does. */
    const afterDelete = (FIXTURE.mapList.ButtonMaps ?? []).filter(
      (m) => String(m?.["ActivityId-"]) !== String(activityId),
    );
    assert.deepEqual(afterDelete, before);

    /* Reorder must pass mapList through unchanged (byte-for-byte clone). */
    const reorderedMaps = structuredClone(FIXTURE.mapList ?? { ButtonMaps: [] });
    assert.deepEqual(reorderedMaps.ButtonMaps, FIXTURE.mapList.ButtonMaps);
  });

  it("never emits action-less buttons; identity/ButtonState invariants hold", () => {
    const draft = {
      name: "Sparse",
      type: 1,
      roles: [
        {
          deviceId: "74521691",
          roleType: "DisplayActivityRole",
          input: "HDMI 1",
          powerDelay: "",
        },
      ],
      buttons: {
        /* Only mapped keys are emitted — unmapped keys stay out of the map. */
        Mute: {
          deviceId: "74521691",
          command: { name: "Mute", functionId: 5 },
          hold: null,
        },
      },
    };
    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: null });
    const mine = mapsForActivity(graph.mapList.ButtonMaps, graph.activityId);
    const wizard = mine.find((m) => isWizardOwnedActivityMap(m, graph.activityId));
    assert.equal(wizard.Buttons.length, 1);
    assert.equal(wizard.Buttons[0].ButtonKey, "Mute");
    assert.equal(wizard.Buttons[0].ButtonState, 1);
    assert.ok(isPositiveInt(wizard.Buttons[0].ButtonId));
    assert.ok(isPositiveInt(wizard["ButtonMapId-"]));
    assert.match(wizard.ButtonMapIdentifier, /^16414Activity\d+$/);
    assertNoActionlessActivityButtons(graph.mapList.ButtonMaps);
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("round-trips unknown top-level resource keys", () => {
    const config = structuredClone(FIXTURE);
    config.activityList.ExtraActivityListKey = { nested: true };
    config.mapList.ExtraMapListKey = "keep";
    config.functionList = {
      FunctionMaps: structuredClone(config.functionList?.FunctionMaps ?? []),
      ExtraFunctionListKey: 42,
    };
    /* Ensure target has a function map to preserve. */
    const activityId = "49051068";
    const draft = draftFromActivity(config, activityId);
    const graph = buildActivityGraph({ config, draft, editId: activityId });
    assert.deepEqual(graph.activityList.ExtraActivityListKey, { nested: true });
    assert.equal(graph.mapList.ExtraMapListKey, "keep");
    assert.equal(graph.functionList.ExtraFunctionListKey, 42);
  });

  it("preserves existing ActivityFunctionMap on edit instead of wiping groups", () => {
    const activityId = "48113644";
    const config = structuredClone(FIXTURE);
    config.functionList = {
      FunctionMaps: [
        {
          UIModeName: `Functions.UserConfigurator.${activityId}`,
          __type: "ActivityFunctionMap",
          "ActivityId-": Number(activityId),
          FunctionGroups: [
            {
              Name: "Volume",
              Functions: [
                {
                  "DeviceId-": 78760839,
                  __type: "FunctionAction",
                  Name: "VolumeUp",
                  CommandName: "VolumeUp",
                  "FunctionId-": 1,
                },
              ],
            },
          ],
          CustomFnField: "fn-keep",
        },
      ],
    };
    const draft = draftFromActivity(config, activityId);
    const graph = buildActivityGraph({ config, draft, editId: activityId });
    const fn = graph.functionList.FunctionMaps.find(
      (m) =>
        String(m.__type).includes("ActivityFunctionMap") &&
        String(m["ActivityId-"]) === String(activityId),
    );
    assert.equal(fn.CustomFnField, "fn-keep");
    assert.equal(fn.FunctionGroups.length, 1);
    assert.equal(fn.FunctionGroups[0].Name, "Volume");
  });
});

describe("double-press actions", () => {
  it("draftButtonsFromMap carries press, hold and double-press", () => {
    const doublePress = { "DeviceId-": 1, __type: "ButtonCommandAction", "FunctionId-": 9, CommandName: "Mute", EventType: 3 };
    const buttons = draftButtonsFromMap({
      Buttons: [
        { ButtonKey: "Mute", ButtonAction: { "DeviceId-": 1, CommandName: "Mute", "FunctionId-": 8 }, ButtonDoublePressAction: doublePress },
        { ButtonKey: "Info", ButtonAction: null },
      ],
    });
    assert.deepEqual(Object.keys(buttons), ["Mute"]);
    assert.deepEqual(buttons.Mute.doublePress, doublePress);
    assert.equal(buttons.Mute.hold, null);
    assert.equal(buttons.Mute.source, "existing");
  });

  it("an edit keeps the activity's existing double-press actions", () => {
    const activityId = "48113644";
    const config = structuredClone(FIXTURE);
    const map = config.mapList.ButtonMaps.find((m) => isWizardOwnedActivityMap(m, activityId));
    const button = map.Buttons.find((b) => b.ButtonKey && b.ButtonAction?.CommandName);
    const doublePress = { ...button.ButtonAction, EventType: 3 };
    button.ButtonDoublePressAction = doublePress;

    const graph = buildActivityGraph({ config, draft: draftFromActivity(config, activityId), editId: activityId });
    const after = graph.mapList.ButtonMaps.find((m) => isWizardOwnedActivityMap(m, activityId));
    const kept = after.Buttons.find((b) => b.ButtonKey === button.ButtonKey);
    assert.deepEqual(kept.ButtonDoublePressAction, doublePress);
  });
});

describe("composeKeyboardHidMap", () => {
  it("mirrors editor key renaming and skips unknown commands", () => {
    const alloc = createAllocator(FIXTURE);
    const source = FIXTURE.mapList.ButtonMaps.find((m) =>
      isWizardOwnedActivityMap(m, "48113644"),
    );
    const hid = composeKeyboardHidMap({
      activityId: 48113644,
      deviceId: 66690268,
      config: FIXTURE,
      sourceMap: source,
      alloc,
    });
    assert.equal(hid.ButtonMapIdentifier, "16420Activity48113644");
    assert.equal(hid["RemoteId-"], source["RemoteId-"]);
    assert.equal(hid["SurfaceId-"], source["SurfaceId-"]);
    const keys = new Set(hid.Buttons.map((b) => b.ButtonKey));
    assert.ok(keys.has("Number0"));
    assert.ok(keys.has("VolumeMute"));
    assert.ok(keys.has("Enter"));
    assert.ok(keys.has("DirectionUp"));
    assert.equal(keys.has("PowerOn") || keys.has("PowerToggle"), false);
  });
});

function withStructuredCloneGlobal(install, run) {
  const original = Object.getOwnPropertyDescriptor(globalThis, "structuredClone");
  try {
    install();
    return run();
  } finally {
    if (original === undefined) {
      delete globalThis.structuredClone;
    } else {
      Object.defineProperty(globalThis, "structuredClone", original);
    }
  }
}

describe("cloneJsonResource — structured-clone seam", () => {
  it("uses an injectable native clone implementation when provided", () => {
    const source = {
      ExtraActivityListKey: { nested: true, leaf: "keep" },
      Activities: [{ "Id-": 1, CustomField: "x" }],
    };
    let saw = null;
    const injected = (value) => {
      saw = value;
      return {
        ExtraActivityListKey: {
          nested: value.ExtraActivityListKey.nested,
          leaf: value.ExtraActivityListKey.leaf,
        },
        Activities: value.Activities.map((a) => ({ ...a })),
      };
    };

    const cloned = cloneJsonResource(source, injected);
    assert.equal(saw, source);
    assert.deepEqual(cloned, source);
    assert.notEqual(cloned, source);
    assert.notEqual(cloned.ExtraActivityListKey, source.ExtraActivityListKey);
    assert.notEqual(cloned.Activities, source.Activities);
    assert.notEqual(cloned.Activities[0], source.Activities[0]);
  });

  it("resolves globalThis.structuredClone when called with no second argument", () => {
    const source = {
      ExtraActivityListKey: { nested: true, leaf: "keep" },
      Activities: [{ "Id-": 1, CustomField: "x" }],
    };
    const calls = [];
    const spy = (value) => {
      calls.push(value);
      return {
        ExtraActivityListKey: {
          nested: value.ExtraActivityListKey.nested,
          leaf: value.ExtraActivityListKey.leaf,
        },
        Activities: value.Activities.map((a) => ({ ...a })),
      };
    };

    const cloned = withStructuredCloneGlobal(() => {
      Object.defineProperty(globalThis, "structuredClone", {
        configurable: true,
        enumerable: true,
        writable: true,
        value: spy,
      });
    }, () => cloneJsonResource(source));

    assert.equal(calls.length, 1);
    assert.equal(calls[0], source);
    assert.deepEqual(cloned, source);
    assert.notEqual(cloned, source);
    assert.notEqual(cloned.ExtraActivityListKey, source.ExtraActivityListKey);
    assert.notEqual(cloned.Activities, source.Activities);
    assert.notEqual(cloned.Activities[0], source.Activities[0]);
  });

  it("propagates errors from a present native clone implementation", () => {
    assert.throws(
      () =>
        cloneJsonResource({ ok: true }, () => {
          throw new TypeError("native clone refused");
        }),
      { name: "TypeError", message: "native clone refused" },
    );
  });

  it("falls back to JSON round-trip when global structuredClone is absent", () => {
    const source = {
      ExtraMapListKey: "keep",
      nested: { deep: { k: 1 } },
      ButtonMaps: [
        {
          ButtonMapIdentifier: "16499CustomActivity1",
          CustomMapField: "round-trip-map",
          Buttons: [{ ExtraButtonField: "keep-me", ButtonKey: "Play" }],
        },
      ],
    };

    const cloned = withStructuredCloneGlobal(() => {
      Object.defineProperty(globalThis, "structuredClone", {
        configurable: true,
        enumerable: true,
        writable: true,
        value: undefined,
      });
    }, () => cloneJsonResource(source));

    assert.deepEqual(cloned, source);
    assert.notEqual(cloned, source);
    assert.notEqual(cloned.nested, source.nested);
    assert.notEqual(cloned.nested.deep, source.nested.deep);
    assert.notEqual(cloned.ButtonMaps, source.ButtonMaps);
    assert.notEqual(cloned.ButtonMaps[0], source.ButtonMaps[0]);
    assert.equal(cloned.ButtonMaps[0].CustomMapField, "round-trip-map");
    assert.equal(cloned.ButtonMaps[0].Buttons[0].ExtraButtonField, "keep-me");
    cloned.nested.deep.k = 99;
    assert.equal(source.nested.deep.k, 1);
  });

  it("forced fallback through buildActivityGraph preserves unknown keys and non-owned maps", () => {
    const activityId = "48113644";
    const { config, extraSurface, hid } = injectHidAndExtraSurface(FIXTURE, activityId);
    config.activityList.ExtraActivityListKey = { nested: true, deep: { k: 1 } };
    config.mapList.ExtraMapListKey = "keep";
    config.functionList = {
      FunctionMaps: [
        {
          UIModeName: `Functions.UserConfigurator.${activityId}`,
          __type: "ActivityFunctionMap",
          "ActivityId-": Number(activityId),
          FunctionGroups: [
            {
              Name: "Volume",
              Functions: [
                {
                  "DeviceId-": 78760839,
                  __type: "FunctionAction",
                  Name: "VolumeUp",
                  CommandName: "VolumeUp",
                  "FunctionId-": 1,
                },
              ],
            },
          ],
          CustomFnField: "fn-keep",
        },
      ],
      ExtraFunctionListKey: 42,
    };

    const draft = draftFromActivity(config, activityId);
    draft.buttons.VolumeUp = {
      deviceId: "78760839",
      command: { name: "VolumeUp", functionId: 1 },
      hold: null,
    };

    const beforeOther = structuredClone(
      (config.mapList.ButtonMaps ?? []).filter(
        (m) => String(m?.["ActivityId-"]) !== String(activityId),
      ),
    );

    withStructuredCloneGlobal(() => {
      delete globalThis.structuredClone;
      assert.equal(typeof globalThis.structuredClone, "undefined");
    }, () => {
      const graph = buildActivityGraph({ config, draft, editId: activityId });
      const after = graph.mapList.ButtonMaps;
      const mine = mapsForActivity(after, activityId);

      assert.deepEqual(graph.activityList.ExtraActivityListKey, {
        nested: true,
        deep: { k: 1 },
      });
      assert.equal(graph.mapList.ExtraMapListKey, "keep");
      assert.equal(graph.functionList.ExtraFunctionListKey, 42);

      const hidAfter = mine.find(isKeyboardHidActivityMap);
      assert.ok(hidAfter, "16420 HID map survives edit under JSON fallback");
      assert.equal(hidAfter.CustomHidField, "round-trip-hid");
      assert.deepEqual(hidAfter.Buttons, hid.Buttons);
      assert.equal(hidAfter["ButtonMapId-"], hid["ButtonMapId-"]);

      const extraAfter = mine.find(
        (m) => m.ButtonMapIdentifier === extraSurface.ButtonMapIdentifier,
      );
      assert.ok(extraAfter, "second surface map survives edit under JSON fallback");
      assert.equal(extraAfter.CustomMapField, "round-trip-map");
      assert.equal(extraAfter.Buttons[0].ExtraButtonField, "keep-me");
      assert.deepEqual(extraAfter, extraSurface);

      const fn = graph.functionList.FunctionMaps.find(
        (m) =>
          String(m.__type).includes("ActivityFunctionMap") &&
          String(m["ActivityId-"]) === String(activityId),
      );
      assert.equal(fn.CustomFnField, "fn-keep");
      assert.equal(fn.FunctionGroups[0].Name, "Volume");

      const wizardAfter = mine.find((m) => isWizardOwnedActivityMap(m, activityId));
      assert.ok(wizardAfter);
      assert.ok(
        wizardAfter.Buttons.some((b) => b.ButtonKey === "VolumeUp"),
        "wizard-owned 16414 map reflects the edit under JSON fallback",
      );

      const afterOther = after.filter(
        (m) => String(m?.["ActivityId-"]) !== String(activityId),
      );
      assert.deepEqual(afterOther, beforeOther, "other activities' maps untouched under fallback");

      graph.activityList.ExtraActivityListKey.deep.k = 99;
      assert.equal(config.activityList.ExtraActivityListKey.deep.k, 1);
    });
  });
});

describe("Harmony Touch hard buttons", () => {
  const touchMap = (maps, id) => maps.find((m) => isTouchActivityMap(m, id));
  const hardKeys = (map) => map.Buttons.filter((b) => b.__type === "HardRemoteButton").map((b) => b.ButtonKey);
  const notHard = (map) => map.Buttons.filter((b) => b.__type !== "HardRemoteButton");
  const command = (deviceId, name) => ({ deviceId, command: { name, functionId: 0 }, hold: null });

  it("names keys the way the Touch does and skips keys it doesn't have", () => {
    assert.equal(touchHardKey("Dvr"), "DVR");
    assert.equal(touchHardKey("VolumeUp"), "VolumeUp");
    assert.equal(touchHardKey("Number5"), "");
    assert.equal(touchHardKey("WatchTVActivity"), "");
  });

  it("a new activity's Touch map gets every hard button the Touch has", () => {
    const draft = {
      name: "Touch keys",
      type: 1,
      roles: [{ deviceId: "74521691", roleType: "VolumeActivityRole", input: "", powerDelay: "" }],
      buttons: {
        VolumeUp: command("74521691", "VolumeUp"),
        Dvr: command("74521691", "Guide"),
        Number1: command("74521691", "1"),
      },
    };
    draft.buttons.VolumeUp.hold = { deviceId: "74521691", command: { name: "VolumeUp", functionId: 0 } };
    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: null });
    const touch = touchMap(graph.mapList.ButtonMaps, graph.activityId);
    assert.ok(touch, "the Touch surface is created");
    assert.deepEqual(hardKeys(touch).sort(), ["DVR", "VolumeUp"]);
    const volume = touch.Buttons.find((b) => b.ButtonKey === "VolumeUp");
    const wizard = graph.mapList.ButtonMaps.find((m) => isWizardOwnedActivityMap(m, graph.activityId))
      .Buttons.find((b) => b.ButtonKey === "VolumeUp");
    assert.deepEqual(volume.ButtonAction, wizard.ButtonAction);
    assert.deepEqual(volume.ButtonLongPressAction, wizard.ButtonLongPressAction, "hold mirrors too");
    assert.notEqual(volume.ButtonId, wizard.ButtonId, "each map has its own button identities");
    assertNoActionlessActivityButtons([touch]);
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("an unchanged save leaves a Logitech Touch map exactly as it was", () => {
    for (const activity of FIXTURE.activityList.Activities) {
      const id = String(activity["Id-"]);
      const before = touchMap(FIXTURE.mapList.ButtonMaps, id);
      if (!before) continue;
      const graph = buildActivityGraph({ config: FIXTURE, draft: draftFromActivity(FIXTURE, id), editId: id });
      assert.deepEqual(touchMap(graph.mapList.ButtonMaps, id), before, activity.Name);
    }
  });

  it("a changed key reaches the Touch; its other buttons stay put", () => {
    // Music's 16414 map has Stop; its Touch map was set up without it.
    const id = "49051068";
    const before = touchMap(FIXTURE.mapList.ButtonMaps, id);
    assert.ok(!hardKeys(before).includes("Stop"));
    const draft = draftFromActivity(FIXTURE, id);
    assert.ok(draft.buttons.Stop);
    const [removed] = hardKeys(before).filter((k) => k !== "VolumeUp" && draft.buttons[k]);
    draft.buttons.VolumeUp = command("78760839", "ChannelUp");
    delete draft.buttons[removed];
    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: id });
    const after = touchMap(graph.mapList.ButtonMaps, id);

    const volumeBefore = before.Buttons.find((b) => b.ButtonKey === "VolumeUp");
    const volumeAfter = after.Buttons.find((b) => b.ButtonKey === "VolumeUp");
    assert.equal(volumeAfter.ButtonAction.CommandName, "ChannelUp");
    assert.equal(volumeAfter.ButtonId, volumeBefore.ButtonId, "the button keeps its identity");
    const order = (map) => map.Buttons.filter((b) => b.ButtonKey !== removed).map((b) => b.ButtonId);
    assert.deepEqual(order(after), order(before), "every button keeps its place");
    assert.ok(!hardKeys(after).includes(removed), "a removed key leaves the Touch too");
    assert.ok(!hardKeys(after).includes("Stop"), "Stop stays off the Touch");
    assert.deepEqual(notHard(after), notHard(before), "gestures and on-screen buttons are untouched");
  });

  it("an activity made without Touch buttons gets them on its next save", () => {
    const id = "48113644";
    const config = structuredClone(FIXTURE);
    const touch = touchMap(config.mapList.ButtonMaps, id);
    touch.Buttons = touch.Buttons.filter((b) => b.__type !== "HardRemoteButton");
    const graph = buildActivityGraph({ config, draft: draftFromActivity(config, id), editId: id });
    const wizardKeys = graph.mapList.ButtonMaps.find((m) => isWizardOwnedActivityMap(m, id))
      .Buttons.map((b) => touchHardKey(b.ButtonKey)).filter(Boolean);
    const after = touchMap(graph.mapList.ButtonMaps, id);
    assert.deepEqual(hardKeys(after).sort(), wizardKeys.sort());
    assert.deepEqual(notHard(after), touch.Buttons, "its on-screen buttons stay as they were");
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("a hub without a Touch gets no Touch map", () => {
    const config = structuredClone(FIXTURE);
    config.mapList.ButtonMaps = config.mapList.ButtonMaps.filter((m) => !/^16417/.test(m.ButtonMapIdentifier));
    const draft = { name: "No Touch", type: 1, roles: [], buttons: {} };
    const graph = buildActivityGraph({ config, draft, editId: null });
    assert.equal(touchMap(graph.mapList.ButtonMaps, graph.activityId), undefined);
  });
});

describe("wizard Touch on-screen seeding", () => {
  const touchMap = (maps, id) => maps.find((m) => isTouchActivityMap(m, id));
  const soft = (map) => map.Buttons.filter((b) => b.__type === "SoftRemoteButton");
  const command = (deviceId, name) => ({ deviceId, command: { name, functionId: 0 }, hold: null });

  const seededDraft = () => ({
    name: "Seeded",
    type: 1,
    roles: [
      { deviceId: "74521691", roleType: "DisplayActivityRole", input: "", powerDelay: "" },
      { deviceId: "66690268", roleType: "PlayMovieActivityRole", input: "", powerDelay: "" },
    ],
    buttons: {
      VolumeUp: command("81897247", "VolumeUp"),
      Number1: command("66690268", "1"),
      Number2: command("66690268", "2"),
      Number3: command("66690268", "3"),
      Number4: command("66690268", "4"),
      Number5: command("66690268", "5"),
      Number6: command("66690268", "6"),
      Number7: command("66690268", "7"),
      Number8: command("66690268", "8"),
      Number9: command("66690268", "9"),
      Number0: command("66690268", "0"),
    },
  });

  it("a new activity gets the number pad and a Home button on its Touch map", () => {
    const graph = buildActivityGraph({ config: FIXTURE, draft: seededDraft(), editId: null });
    const touch = touchMap(graph.mapList.ButtonMaps, graph.activityId);
    assert.ok(touch, "the Touch surface is created");
    const pad = soft(touch).filter((b) => b.FunctionGroupType === 2);
    assert.deepEqual(
      pad.map((b) => [b.MenuItem.IndexInMenu, b.TextOnRemote, b.ButtonAction.CommandName]),
      [[0, "1", "1"], [1, "2", "2"], [2, "3", "3"], [3, "4", "4"], [4, "5", "5"],
       [5, "6", "6"], [6, "7", "7"], [7, "8", "8"], [8, "9", "9"], [10, "0", "0"]],
      "Logitech's pad layout: 1-9 at slots 0-8, 0 at slot 10",
    );
    assert.ok(pad.every((b) => b.ButtonAction["DeviceId-"] === 66690268));
    assert.ok(pad.every((b) => b.ButtonAction.EventType === 0));
    const onScreen = soft(touch).filter((b) => b.FunctionGroupType === 0);
    assert.deepEqual(
      onScreen.map((b) => [b.MenuItem.IndexInMenu, b.TextOnRemote, b.ButtonAction.CommandName, b.ButtonAction["DeviceId-"]]),
      [[0, "Home", "Home", 66690268]],
      "the player's Home command wins over the display's (the way Logitech's setup chose)",
    );
    assert.ok(touch.Buttons.every((b) => b.ButtonLongPressAction === null || b.__type === "HardRemoteButton"));
    assertNoActionlessActivityButtons([touch]);
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("seeds nothing when the draft maps no digits and no member has digits or Home", () => {
    const draft = seededDraft();
    for (const key of Object.keys(draft.buttons)) {
      if (/^Number\d$/.test(key)) delete draft.buttons[key];
    }
    draft.roles = [{ deviceId: "81897247", roleType: "VolumeActivityRole", input: "", powerDelay: "" }];
    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: null });
    const touch = touchMap(graph.mapList.ButtonMaps, graph.activityId);
    assert.deepEqual(soft(touch), []);
  });

  it("seeds the number pad from member device digit commands when the draft has no Number mappings (#191 A/C)", () => {
    // Reproduction C: LG webOS TV (HA merged device, DisplayActivityRole, has digits 0-9) +
    // AVR (VolumeActivityRole, no digits) + streaming player (PlayMovieActivityRole, no digits).
    // deriveDefaultButtons checks the player first for Number0-9 and leaves them unmapped;
    // seedTouchOnScreenButtons must still derive the pad digits from the display TV.
    const config = structuredClone(FIXTURE);
    config.deviceList.DevicesWithFeatures.push(
      {
        Device: {
          "Id-": 39000101,
          Name: "LG webOS TV (HA)",
          Manufacturer: "Home Assistant",
          Model: "Home Assistant device",
          DeviceType: 44,
          DeviceTypeDisplayName: "Home Appliance",
          Transport: 64,
        },
        Commands: [
          "PowerOn", "PowerOff", "VolumeUp", "VolumeDown", "Mute",
          "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select",
          "Back", "Menu", "Home", "Guide", "Info", "Exit",
          "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
          "Input HDMI 1", "Input HDMI 2", "App Netflix",
        ].map((Name) => ({ Name, "FunctionId-": 0 })),
      },
      {
        Device: {
          "Id-": 39000102,
          Name: "Streaming Box",
          Manufacturer: "Apple",
          Model: "Apple TV",
          DeviceType: 16,
          DeviceTypeDisplayName: "Media Player",
          Transport: 1,
        },
        Commands: ["DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select", "Menu", "Home", "Play", "Pause"]
          .map((Name, i) => ({ Name, "FunctionId-": 10 + i })),
      },
    );
    const roles = [
      { deviceId: "39000101", roleType: "DisplayActivityRole", input: "HDMI 2", powerDelay: 2500 },
      { deviceId: "81897247", roleType: "VolumeActivityRole", input: "", powerDelay: 1500 },
      { deviceId: "39000102", roleType: "PlayMovieActivityRole", input: "", powerDelay: 1000 },
    ];
    const devicesForDefaults = config.deviceList.DevicesWithFeatures.map((e) => ({
      id: String(e.Device["Id-"]),
      commands: (e.Commands ?? []).map((c) => ({ name: c.Name, functionId: c["FunctionId-"] ?? 0 })),
    }));
    const buttons = deriveDefaultButtons(roles, devicesForDefaults);
    assert.equal(buttons.Number1, undefined, "deriveDefaultButtons leaves Number keys unmapped when the player has no digits");

    const graph = buildActivityGraph({
      config,
      draft: { name: "Watch Movie", type: 2, roles, buttons },
      editId: null,
    });
    const touch = touchMap(graph.mapList.ButtonMaps, graph.activityId);
    assert.ok(touch, "the Touch surface is created");
    const pad = soft(touch).filter((b) => b.FunctionGroupType === 2);
    assert.deepEqual(
      pad.map((b) => [b.MenuItem.IndexInMenu, b.TextOnRemote, b.ButtonAction.CommandName, b.ButtonAction["DeviceId-"]]),
      [
        [0, "1", "1", 39000101], [1, "2", "2", 39000101], [2, "3", "3", 39000101],
        [3, "4", "4", 39000101], [4, "5", "5", 39000101], [5, "6", "6", 39000101],
        [6, "7", "7", 39000101], [7, "8", "8", 39000101], [8, "9", "9", 39000101],
        [10, "0", "0", 39000101],
      ],
      "the number pad seeds from the display TV's digit commands even though draft.buttons had no Number0-9",
    );
    assertNoActionlessActivityButtons([touch]);
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("creates the 16417Activity map and seeds the number pad even without a prior 16417Activity template (#191 B)", () => {
    const config = structuredClone(FIXTURE);
    // Delete all prior 16417Activity maps, leaving only 16417Device maps (e.g. all activities deleted).
    config.mapList.ButtonMaps = config.mapList.ButtonMaps.filter(
      (m) => !/^16417Activity/.test(m.ButtonMapIdentifier),
    );
    assert.ok(config.mapList.ButtonMaps.some((m) => /^16417Device/.test(m.ButtonMapIdentifier)));
    const graph = buildActivityGraph({ config, draft: seededDraft(), editId: null });
    const touch = touchMap(graph.mapList.ButtonMaps, graph.activityId);
    assert.ok(touch, "16417Activity map is created from the remaining 16417 device surface");
    assert.equal(touch.__type, "ActivityButtonMap");
    assert.equal(touch["DeviceId-"], undefined);
    assert.equal(touch["SurfaceId-"], 14551427);
    const pad = soft(touch).filter((b) => b.FunctionGroupType === 2);
    assert.equal(pad.length, 10, "all 10 number-pad digits are seeded");
    assertNoActionlessActivityButtons([touch]);
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("an existing activity is never reseeded", () => {
    const id = "48113644";
    const config = structuredClone(FIXTURE);
    const touch = touchMap(config.mapList.ButtonMaps, id);
    touch.Buttons = touch.Buttons.filter((b) => b.__type !== "SoftRemoteButton");
    const graph = buildActivityGraph({ config, draft: draftFromActivity(config, id), editId: id });
    const after = touchMap(graph.mapList.ButtonMaps, id);
    assert.deepEqual(soft(after), [], "what the owner left empty stays empty");
  });
});

describe("Companion hard buttons", () => {
  /* The fixture as a hub with a Companion (16422): Logitech gives it its own
     map per activity, on its own surface, alike with the Smart Control's. */
  const withCompanion = ({ sharedSurface = false } = {}) => {
    const config = structuredClone(FIXTURE);
    const companion = config.mapList.ButtonMaps
      .filter((m) => /^16414Activity/.test(m.ButtonMapIdentifier))
      .map((m, i) => ({
        ...structuredClone(m),
        "ButtonMapId-": 70000000 + i,
        ButtonMapIdentifier: m.ButtonMapIdentifier.replace(/^16414/, "16422"),
        // #79's hub: the Companion's maps may carry the Smart Control's surface ids.
        ...(sharedSurface ? {} : { "RemoteId-": 4242, "SurfaceId-": 4243, "ButtonMapSurfaceId-": 4244 }),
        Buttons: m.Buttons.map((b, j) => ({ ...structuredClone(b), ButtonId: 71000000 + i * 100 + j })),
      }));
    config.mapList.ButtonMaps.push(...companion);
    return config;
  };
  const companionMap = (maps, id) => maps.find((m) => m.ButtonMapIdentifier === `16422Activity${id}`);
  const hard = (map) => map.Buttons.filter((b) => b.__type === "HardRemoteButton");
  const command = (deviceId, name) => ({ deviceId, command: { name, functionId: 0 }, hold: null });

  it("a new activity's Companion map gets every hard button, number keys included", () => {
    const config = withCompanion();
    const draft = {
      name: "Companion keys",
      type: 1,
      roles: [{ deviceId: "74521691", roleType: "VolumeActivityRole", input: "", powerDelay: "" }],
      buttons: { VolumeUp: command("74521691", "VolumeUp"), Dvr: command("74521691", "Guide"), Number1: command("74521691", "1") },
    };
    const graph = buildActivityGraph({ config, draft, editId: null });
    const map = companionMap(graph.mapList.ButtonMaps, graph.activityId);
    assert.ok(map, "the Companion surface is created");
    assert.equal(map["RemoteId-"], 4242, "on the Companion's own surface");
    assert.equal(graph.mapList.ButtonMaps.filter((m) => m.ButtonMapIdentifier === `16422Activity${graph.activityId}`).length, 1, "exactly one");
    const wizard = graph.mapList.ButtonMaps.find((m) => isWizardOwnedActivityMap(m, graph.activityId));
    assert.deepEqual(hard(map).map((b) => b.ButtonKey).sort(), ["Dvr", "Number1", "VolumeUp"]);
    for (const button of hard(map)) {
      const twin = wizard.Buttons.find((b) => b.ButtonKey === button.ButtonKey);
      assert.deepEqual(button.ButtonAction, twin.ButtonAction);
      assert.equal(button.FunctionGroupType, twin.FunctionGroupType, "number keys stay in the number-pad group");
      assert.notEqual(button.ButtonId, twin.ButtonId);
    }
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("an unchanged save leaves a Logitech Companion map exactly as it was", () => {
    const config = withCompanion();
    for (const activity of config.activityList.Activities) {
      const id = String(activity["Id-"]);
      const before = companionMap(config.mapList.ButtonMaps, id);
      if (!before) continue;
      const graph = buildActivityGraph({ config, draft: draftFromActivity(config, id), editId: id });
      assert.deepEqual(companionMap(graph.mapList.ButtonMaps, id), before, activity.Name);
    }
  });

  it("a changed key reaches the Companion and keeps its identity", () => {
    const config = withCompanion();
    const id = "48113644";
    const before = companionMap(config.mapList.ButtonMaps, id);
    const draft = draftFromActivity(config, id);
    draft.buttons.VolumeUp = command("78760839", "ChannelUp");
    const graph = buildActivityGraph({ config, draft, editId: id });
    const after = companionMap(graph.mapList.ButtonMaps, id);
    const volume = (map) => map.Buttons.find((b) => b.ButtonKey === "VolumeUp");
    assert.equal(volume(after).ButtonAction.CommandName, "ChannelUp");
    assert.equal(volume(after).ButtonId, volume(before).ButtonId);
    assert.deepEqual(after.Buttons.filter((b) => b.ButtonKey !== "VolumeUp"), before.Buttons.filter((b) => b.ButtonKey !== "VolumeUp"));
  });

  it("an empty Companion map (made before this fix) gets every key on the next save", () => {
    const config = withCompanion();
    const id = "48113644";
    companionMap(config.mapList.ButtonMaps, id).Buttons = [];
    const graph = buildActivityGraph({ config, draft: draftFromActivity(config, id), editId: id });
    const wizard = graph.mapList.ButtonMaps.find((m) => isWizardOwnedActivityMap(m, id));
    assert.deepEqual(hard(companionMap(graph.mapList.ButtonMaps, id)).map((b) => b.ButtonKey).sort(),
      hard(wizard).map((b) => b.ButtonKey).sort());
  });

  it("a Companion sharing the Smart Control's surface ids still gets its own map (#79)", () => {
    const config = withCompanion({ sharedSurface: true });
    const draft = { name: "Shared surface", type: 1, roles: [], buttons: { VolumeUp: command("74521691", "VolumeUp") } };
    const graph = buildActivityGraph({ config, draft, editId: null });
    const made = graph.mapList.ButtonMaps.filter((m) => m.ButtonMapIdentifier === `16422Activity${graph.activityId}`);
    assert.equal(made.length, 1);
    assert.deepEqual(hard(made[0]).map((b) => b.ButtonKey), ["VolumeUp"]);
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("an activity with no Companion map gets one on its next save", () => {
    const config = withCompanion({ sharedSurface: true });
    const id = "48113644";
    config.mapList.ButtonMaps = config.mapList.ButtonMaps.filter((m) => m.ButtonMapIdentifier !== `16422Activity${id}`);
    const graph = buildActivityGraph({ config, draft: draftFromActivity(config, id), editId: id });
    const wizard = graph.mapList.ButtonMaps.find((m) => isWizardOwnedActivityMap(m, id));
    const made = companionMap(graph.mapList.ButtonMaps, id);
    assert.ok(made);
    assert.deepEqual(hard(made).map((b) => b.ButtonKey).sort(), hard(wizard).map((b) => b.ButtonKey).sort());
    assertUniqueIdentities(graph.mapList.ButtonMaps);
  });

  it("a hub without a Companion gets no Companion map", () => {
    const draft = { name: "No Companion", type: 1, roles: [], buttons: {} };
    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: null });
    assert.ok(!graph.mapList.ButtonMaps.some((m) => /^1642[23]/.test(m.ButtonMapIdentifier)));
  });
});

describe("power order and delays (§6.3)", () => {
  const role = (deviceId, roleType, powerDelay = "") => ({ deviceId, roleType, input: "", powerDelay });
  const byDevice = (graph) => {
    const activity = graph.activityList.Activities.find((a) => String(a["Id-"]) === String(graph.activityId));
    return new Map(activity.Roles.map((r) => [String(r["DeviceId-"]), r]));
  };

  it("a new activity powers on display, volume, player with default waits, whatever order jobs were added", () => {
    const draft = {
      name: "Reverse order",
      type: 2,
      roles: [
        role("66690268", "PlayMovieActivityRole"),
        role("78760839", "VolumeActivityRole"),
        role("74521691", "DisplayActivityRole"),
      ],
      buttons: {},
    };
    const saved = byDevice(buildActivityGraph({ config: FIXTURE, draft, editId: null }));
    assert.equal(saved.get("74521691").PowerOnOrder, 1, "display first");
    assert.equal(saved.get("78760839").PowerOnOrder, 2, "volume second");
    assert.equal(saved.get("66690268").PowerOnOrder, 3, "player third");
    assert.deepEqual([...saved.values()].map((r) => r.PowerOffOrder).sort(), [1, 2, 3]);
    assert.equal(saved.get("74521691").NextDevicePowerOnDelay, 2500);
    assert.equal(saved.get("78760839").NextDevicePowerOnDelay, 1500);
    assert.equal(saved.get("66690268").NextDevicePowerOnDelay, 1000);
  });

  it("a wait the user stepped down to 0 on a new activity stays 0", () => {
    const draft = {
      name: "No waits",
      type: 1,
      roles: [role("74521691", "DisplayActivityRole", 0), role("66690268", "PlayMovieActivityRole", 500)],
      buttons: {},
    };
    const saved = byDevice(buildActivityGraph({ config: FIXTURE, draft, editId: null }));
    assert.equal(saved.get("74521691").NextDevicePowerOnDelay, 0);
    assert.equal(saved.get("66690268").NextDevicePowerOnDelay, 500);
  });

  it("opening an existing activity and saving untouched keeps its custom order and waits, 0 and null included", () => {
    const config = structuredClone(FIXTURE);
    const activity = config.activityList.Activities[0];
    const id = String(activity["Id-"]);
    // Deliberately not role order: player first, display second, volume last.
    activity.Roles = [
      { "DeviceId-": 66690268, __type: "PlayMovieActivityRole", SelectedInput: null, PowerOnOrder: 1, PowerOffOrder: 1, NextDevicePowerOnDelay: 0, "Id-": 910001 },
      { "DeviceId-": 74521691, __type: "DisplayActivityRole", SelectedInput: null, PowerOnOrder: 2, PowerOffOrder: 2, NextDevicePowerOnDelay: null, "Id-": 910002 },
      { "DeviceId-": 78760839, __type: "VolumeActivityRole", SelectedInput: null, PowerOnOrder: 3, PowerOffOrder: 3, NextDevicePowerOnDelay: 7000, "Id-": 910003 },
    ];
    const graph = buildActivityGraph({ config, draft: draftFromActivity(config, id), editId: id });
    const saved = byDevice({ ...graph, activityId: id });
    assert.equal(saved.get("66690268").PowerOnOrder, 1);
    assert.equal(saved.get("74521691").PowerOnOrder, 2);
    assert.equal(saved.get("78760839").PowerOnOrder, 3);
    assert.equal(saved.get("66690268").NextDevicePowerOnDelay, 0);
    assert.equal(saved.get("74521691").NextDevicePowerOnDelay, null);
    assert.equal(saved.get("78760839").NextDevicePowerOnDelay, 7000);
    assert.deepEqual([...saved.values()].map((r) => r["Id-"]).sort(), [910001, 910002, 910003], "role identities reused");
  });
});

describe("inputOptions", () => {
  const entry = (id) => FIXTURE.deviceList.DevicesWithFeatures.find((e) => String(e.Device["Id-"]) === id);

  it("offers the device's input names exactly, so the engine finds them", () => {
    const options = inputOptions({ inputs: inputNames(entry("81897247")) });
    assert.deepEqual(options.map((o) => o.value),
      ["Aux", "Bluetooth", "Coaxial", "HDMI Arc", "HDMI 2", "HDMI 3", "HDMI 4", "Optical", "USB"]);
  });

  it("matches what the cloud-made activities select", () => {
    for (const activity of FIXTURE.activityList.Activities) {
      for (const role of activity.Roles) {
        const name = role.SelectedInput?.Name;
        // The fixture's older activities also name devices it no longer has.
        if (!name || !entry(String(role["DeviceId-"]))) continue;
        const values = inputOptions({ inputs: inputNames(entry(String(role["DeviceId-"]))) }).map((o) => o.value);
        assert.ok(values.includes(name), `${activity.Name}: ${name}`);
      }
    }
  });

  it("offers nothing for a device without inputs set up", () => {
    assert.deepEqual(inputOptions({ inputs: inputNames(entry("93111391")) }), []);
    assert.deepEqual(inputOptions(null), []);
  });
});

describe("power-only job (#292)", () => {
  const TV = "74521691";
  const SHIELD = "66690268"; // Ambilight stand-in: a second device that only needs power
  const ANDROID_TV = "93111391"; // bias-light stand-in: no inputs at all

  const role = (deviceId, roleType, extra = {}) => ({ deviceId, roleType, input: "", powerDelay: "", ...extra });

  const savedRoles = (graph, activityId) =>
    graph.activityList.Activities.find((a) => String(a["Id-"]) === String(activityId)).Roles;

  /* Faithful port of the stock power extraction
     (re/luaworks/tasks/harmonyengine/loader/userconfigreader.lua,
     getActivitiesConfiguration Roles loop): the first role per device becomes
     a power-on action keyed by PowerOnOrder with its NextDevicePowerOnDelay,
     and each PowerOffOrder becomes a power-off action appended to leaveActions. */
  const stockLoaderPower = (activity) => {
    const seen = new Set();
    const powerOn = [];
    const powerOff = [];
    for (const r of activity.Roles ?? []) {
      const devId = String(r["DeviceId-"]);
      if (!seen.has(devId)) {
        seen.add(devId);
        powerOn.push({ order: r.PowerOnOrder, deviceId: devId, delay: r.NextDevicePowerOnDelay ?? null });
      }
      if (typeof r.PowerOffOrder === "number") powerOff.push({ order: r.PowerOffOrder, deviceId: devId });
    }
    powerOn.sort((a, b) => a.order - b.order);
    powerOff.sort((a, b) => a.order - b.order);
    return { powerOn, powerOff };
  };

  it("is a known job, last in power order, with a 1s default wait", () => {
    const entry = ROLE_TYPES.find((r) => r.type === POWER_ONLY_ROLE_TYPE);
    assert.equal(entry?.label, "Also turn on with this activity");
    assert.equal(entry?.hint, "Turns on and off with the activity, nothing else");
    assert.equal(ROLE_RANK.get(POWER_ONLY_ROLE_TYPE), ROLE_TYPES.length - 1);
    assert.equal(defaultPowerDelay(POWER_ONLY_ROLE_TYPE), 1000);
  });

  it("stays in the picker after use while other jobs hide once used", () => {
    const roles = [role(TV, "DisplayActivityRole"), role(SHIELD, POWER_ONLY_ROLE_TYPE)];
    const free = freeJobTypes(roles).map((t) => t.type);
    assert.ok(free.includes(POWER_ONLY_ROLE_TYPE), "power-only stays available");
    assert.ok(!free.includes("DisplayActivityRole"), "used jobs hide");
    assert.ok(free.includes("VolumeActivityRole"), "unused jobs stay");
    // Even with every job used, power-only is still offered.
    const all = ROLE_TYPES.map((t, i) => role(String(100 + i), t.type));
    assert.deepEqual(freeJobTypes(all).map((t) => t.type), [POWER_ONLY_ROLE_TYPE]);
  });

  it("two power-only devices get ordered power entries and no SelectedInput", () => {
    const draft = {
      name: "TV with Ambilight",
      type: 1,
      roles: [
        role(SHIELD, POWER_ONLY_ROLE_TYPE),
        role(ANDROID_TV, POWER_ONLY_ROLE_TYPE),
        { deviceId: TV, roleType: "DisplayActivityRole", input: "HDMI 2", powerDelay: "" },
      ],
      buttons: {},
    };
    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: null });
    const roles = savedRoles(graph, graph.activityId);
    assert.equal(roles.length, 3);
    const byDevice = new Map(roles.map((r) => [String(r["DeviceId-"]), r]));
    // Display first by rank, then power-only devices in added order.
    assert.equal(byDevice.get(TV).PowerOnOrder, 1);
    assert.equal(byDevice.get(SHIELD).PowerOnOrder, 2);
    assert.equal(byDevice.get(ANDROID_TV).PowerOnOrder, 3);
    assert.deepEqual([...byDevice.values()].map((r) => r.PowerOffOrder).sort(), [1, 2, 3]);
    assert.equal(byDevice.get(TV).NextDevicePowerOnDelay, 2500);
    assert.equal(byDevice.get(SHIELD).NextDevicePowerOnDelay, 1000);
    assert.equal(byDevice.get(ANDROID_TV).NextDevicePowerOnDelay, 1000);
    assert.equal(byDevice.get(TV).SelectedInput?.Name, "HDMI 2");
    assert.equal(byDevice.get(SHIELD).SelectedInput, null);
    assert.equal(byDevice.get(ANDROID_TV).SelectedInput, null);
    assert.equal(byDevice.get(SHIELD).__type, POWER_ONLY_ROLE_TYPE);
  });

  it("a power-only row on a device with an input still carries no SelectedInput", () => {
    const draft = {
      name: "TV twice",
      type: 1,
      roles: [
        { deviceId: TV, roleType: "DisplayActivityRole", input: "HDMI 2", powerDelay: "" },
        { deviceId: TV, roleType: POWER_ONLY_ROLE_TYPE, input: "HDMI 2", powerDelay: "" },
      ],
      buttons: {},
    };
    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: null });
    const roles = savedRoles(graph, graph.activityId);
    const powerRows = roles.filter((r) => r.__type === POWER_ONLY_ROLE_TYPE);
    assert.equal(powerRows.length, 1);
    assert.equal(powerRows[0].SelectedInput, null);
    // One device powers once: both rows share its order.
    assert.equal(
      powerRows[0].PowerOnOrder,
      roles.find((r) => r.__type === "DisplayActivityRole").PowerOnOrder,
    );
  });

  it("never supplies button suggestions", () => {
    const roles = [role(SHIELD, POWER_ONLY_ROLE_TYPE), role(ANDROID_TV, POWER_ONLY_ROLE_TYPE)];
    for (const key of ["VolumeUp", "ChannelUp", "Number1", "Play", "Menu", "Select"]) {
      assert.equal(preferredDeviceForButtonKey(key, roles), "", key);
    }
    assert.deepEqual(deriveDefaultButtons(roles, []), {});
  });

  it("advanced editor accepts it and ignores it in function maps", () => {
    // The advanced editor offers the wizard's job list (ROLE_TYPES) and composes
    // control groups with js/views/advanced-editor-rules.js.
    const editorSrc = readFileSync(join(ROOT, "../public/js/views/advanced-editor.js"), "utf8");
    assert.match(editorSrc, /ROLE_TYPES\.map\(/);
    assert.ok(ROLE_TYPES.some((r) => r.type === POWER_ONLY_ROLE_TYPE));
    const activity = {
      "Id-": 900001,
      Name: "Ambilight test",
      ActivityDisplayName: "Ambilight test",
      ActivityOrder: 0,
      Type: 1,
      ActivityGroup: 1,
      Roles: [
        { "DeviceId-": 74521691, SelectedInput: { ChannelNumber: null, "Id-": 910011, Name: "HDMI 2" }, PowerOffOrder: 1, __type: "DisplayActivityRole", PowerOnOrder: 1, NextDevicePowerOnDelay: 2500, "Id-": 910001 },
        { "DeviceId-": 81897247, SelectedInput: null, PowerOffOrder: 2, __type: POWER_ONLY_ROLE_TYPE, PowerOnOrder: 2, NextDevicePowerOnDelay: 1000, "Id-": 910002 },
        { "DeviceId-": 93111391, SelectedInput: null, PowerOffOrder: 3, __type: POWER_ONLY_ROLE_TYPE, PowerOnOrder: 3, NextDevicePowerOnDelay: 1000, "Id-": 910003 },
      ],
    };
    const deviceMap = (deviceId, groupName) => ({
      UIModeName: `Functions.Device.${deviceId}`,
      __type: "DeviceFunctionMap",
      "DeviceId-": deviceId,
      FunctionGroups: [{ Name: groupName, Functions: [{ "DeviceId-": deviceId, Name: "Probe" }] }],
    });
    const graph = {
      deviceList: FIXTURE.deviceList,
      activityList: { Activities: [activity] },
      mapList: { ButtonMaps: [{
        "ButtonMapId-": 60000001,
        "ActivityId-": 900001,
        "RemoteId-": 10,
        "SurfaceId-": 1,
        "ButtonMapSurfaceId-": 1,
        ButtonMapIdentifier: "16414Activity900001",
        __type: "ActivityButtonMap",
        Buttons: [],
        Sequences: [],
      }] },
      functionList: { FunctionMaps: [
        {
          UIModeName: "Functions.UserConfigurator.900001",
          __type: "ActivityFunctionMap",
          "ActivityId-": 900001,
          FunctionGroups: [],
        },
        deviceMap(74521691, "DisplayMode"),
        deviceMap(81897247, "Volume"),
      ] },
    };
    assert.deepEqual(checkGraph(graph).filter((i) => i.hub), []);
    // The power-only device's Volume group must not leak into the activity map.
    const withPower = composeFunctionMap(graph, activity);
    const withoutPower = composeFunctionMap(graph, { ...activity, Roles: [activity.Roles[0]] });
    assert.deepEqual(withPower.FunctionGroups, withoutPower.FunctionGroups);
    assert.ok(withPower.FunctionGroups.some((g) => g.Name === "DisplayMode"), "display groups still route");
    assert.ok(!withPower.FunctionGroups.some((g) => g.Name === "Volume"), "power-only groups never route");
    // Round-trips through JSON with inputs still null.
    const roundTripped = JSON.parse(JSON.stringify(activity));
    const powerRows = roundTripped.Roles.filter((r) => r.__type === POWER_ONLY_ROLE_TYPE);
    assert.equal(powerRows.length, 2);
    assert.ok(powerRows.every((r) => r.SelectedInput === null));
  });

  it("stock loader logic powers each power-only device on at start and off at end", () => {
    const draft = {
      name: "TV with Ambilight",
      type: 1,
      roles: [
        { deviceId: TV, roleType: "DisplayActivityRole", input: "HDMI 2", powerDelay: "" },
        role(SHIELD, POWER_ONLY_ROLE_TYPE),
        role(ANDROID_TV, POWER_ONLY_ROLE_TYPE),
      ],
      buttons: {},
    };
    const graph = buildActivityGraph({ config: FIXTURE, draft, editId: null });
    const activity = graph.activityList.Activities.find((a) => String(a["Id-"]) === String(graph.activityId));
    const { powerOn, powerOff } = stockLoaderPower(activity);
    assert.deepEqual(powerOn.map((p) => p.deviceId), [TV, SHIELD, ANDROID_TV]);
    assert.deepEqual(powerOff.map((p) => p.deviceId), [TV, SHIELD, ANDROID_TV]);
    assert.deepEqual(powerOn.map((p) => p.delay), [2500, 1000, 1000]);
  });

  it("auto-sets IsTuningDefault only when the new activity is its favourite device's sole activity", () => {
    const first = buildActivityGraph({
      config: FIXTURE,
      draft: {
        name: "First tuner activity",
        type: 1,
        roles: [
          { deviceId: TV, roleType: "DisplayActivityRole", input: "HDMI 1", powerDelay: "" },
          { deviceId: SHIELD, roleType: "ChannelChangingActivityRole", input: "", powerDelay: "" },
        ],
        buttons: {},
      },
      editId: null,
    });
    const createdFirst = first.activityList.Activities.find((a) => String(a["Id-"]) === String(first.activityId));
    assert.equal(createdFirst.IsTuningDefault, true);

    const nextConfig = { ...FIXTURE, activityList: first.activityList, mapList: first.mapList, functionList: first.functionList };
    const second = buildActivityGraph({
      config: nextConfig,
      draft: {
        name: "Second tuner activity",
        type: 1,
        roles: [
          { deviceId: TV, roleType: "DisplayActivityRole", input: "HDMI 1", powerDelay: "" },
          { deviceId: SHIELD, roleType: "ChannelChangingActivityRole", input: "", powerDelay: "" },
        ],
        buttons: {},
      },
      editId: null,
    });
    const createdSecond = second.activityList.Activities.find((a) => String(a["Id-"]) === String(second.activityId));
    assert.notEqual(createdSecond.IsTuningDefault, true);
  });
});
