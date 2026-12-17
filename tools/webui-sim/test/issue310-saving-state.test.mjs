/*
 * #310 follow-up (@HGBaum): saving a screen-row change (POST
 * /api/device-screen, the engine reloading for about 20 s) gave no sign it was
 * busy. A save that reloads the engine now shows "Saving…" for as long as it
 * runs: on the sheet's button, on the controls, in a note, and in a status
 * that outlasts the 4 s snackbar when the save was started from a menu.
 */
import { describe, it, beforeEach, afterEach, mock } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { ENGINE_RELOAD_NOTE, beginSave, snackbar, snackbarBusy } from "../public/js/ui/shell.js";

/* The few members of an element the helpers use. */
function control(label) {
  return { label, disabled: false, innerHTML: label };
}

function sheet() {
  const done = control("Done");
  const back = control("Back");
  const name = control("name");
  const note = { hidden: true, textContent: "" };
  const attrs = new Map();
  const root = {
    attrs,
    note,
    done,
    back,
    name,
    querySelectorAll: () => [done, back, name],
    querySelector: (selector) => (selector === "[data-saving-note]" ? note : null),
    setAttribute: (k, v) => attrs.set(k, v),
    removeAttribute: (k) => attrs.delete(k),
  };
  return root;
}

describe("#310: a save that reloads the engine shows it is busy", () => {
  it("says Saving… on the button, turns the controls off and explains the wait", () => {
    const root = sheet();
    beginSave(root, { button: root.done });
    assert.match(root.done.innerHTML, /Saving…/);
    assert.match(root.done.innerHTML, /m-spinner/);
    assert.equal(root.done.disabled, true);
    assert.equal(root.back.disabled, true);
    assert.equal(root.name.disabled, true);
    assert.equal(root.attrs.get("aria-busy"), "true");
    assert.equal(root.note.hidden, false);
    assert.equal(root.note.textContent, ENGINE_RELOAD_NOTE);
    assert.match(ENGINE_RELOAD_NOTE, /20 seconds/);
  });

  it("stays busy until the save ends, then puts everything back", () => {
    const root = sheet();
    root.back.disabled = true; // a control that was already off stays off
    const end = beginSave(root, { button: root.done });
    assert.match(root.done.innerHTML, /Saving…/);
    end();
    assert.equal(root.done.innerHTML, "Done");
    assert.equal(root.done.disabled, false);
    assert.equal(root.back.disabled, true);
    assert.equal(root.name.disabled, false);
    assert.equal(root.attrs.has("aria-busy"), false);
    assert.equal(root.note.hidden, true);
    assert.equal(root.note.textContent, "");
  });

  it("takes a different label", () => {
    const root = sheet();
    beginSave(root, { button: root.done, label: "Resetting…" });
    assert.match(root.done.innerHTML, /Resetting…/);
  });
});

describe("#310: a save started from a menu stays visible past the snackbar's 4 s", () => {
  let host;
  beforeEach(() => {
    mock.timers.enable({ apis: ["setTimeout"] });
    host = { innerHTML: "" };
    globalThis.document = { getElementById: (id) => (id === "snackbars" ? host : null) };
  });
  afterEach(() => {
    mock.timers.reset();
    delete globalThis.document;
  });

  it("shows the busy status until it ends", () => {
    const end = snackbarBusy("Rebuilding the remote screen…");
    assert.match(host.innerHTML, /Rebuilding the remote screen…/);
    assert.match(host.innerHTML, /m-spinner/);
    mock.timers.tick(25_000); // the engine reload
    assert.match(host.innerHTML, /Rebuilding the remote screen…/, "still there after 25 s");
    end();
    assert.equal(host.innerHTML, "");
  });

  it("is replaced by the result and doesn't clear it later", () => {
    const end = snackbarBusy("Saving…");
    snackbar("Remote screen keys saved.");
    assert.match(host.innerHTML, /Remote screen keys saved\./);
    end();
    assert.match(host.innerHTML, /Remote screen keys saved\./, "the result stays");
    mock.timers.tick(4_000);
    assert.equal(host.innerHTML, "");
  });

  it("an ordinary snackbar still disappears after 4 s", () => {
    snackbar("Hello");
    assert.match(host.innerHTML, /Hello/);
    mock.timers.tick(4_000);
    assert.equal(host.innerHTML, "");
  });
});

describe("#310: every save that reloads the engine uses it", () => {
  const devices = readFileSync(new URL("../public/js/views/devices.js", import.meta.url), "utf8");

  it("the screen rows sheet shows Saving… while POST /api/device-screen runs", () => {
    const at = devices.indexOf("await saveDeviceScreenRows(");
    assert.ok(at > 0);
    const before = devices.slice(Math.max(0, at - 900), at);
    assert.match(before, /beginSave\(/, "the rows save starts the busy state before it posts");
  });

  it("the screen keys sheet, a reset and a rebuild show it too", () => {
    const keys = devices.slice(devices.indexOf("async function saveTouchKeys"), devices.indexOf("async function resetTouchKeys"));
    assert.match(keys, /snackbarBusy\(/, "keys and reset");
    const rebuild = devices.slice(devices.indexOf("async function saveTouchScreen"), devices.indexOf("async function saveTouchKeys"));
    assert.match(rebuild, /snackbarBusy\(/, "make, rebuild and remove");
  });

  it("the sheets have a place for the note", () => {
    const notes = devices.match(/data-saving-note/g) ?? [];
    assert.ok(notes.length >= 2, "rows and keys sheets");
  });
});
