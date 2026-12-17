import { describe, it } from "node:test";
import assert from "node:assert/strict";

class FakeElement {
  constructor(tag, text) {
    this.tagName = tag.toUpperCase();
    this.textContent = text ?? "";
    this.children = [];
    this.parentNode = null;
    this.listeners = new Map();
    this.value = "";
    this.disabled = false;
    this.hidden = false;
  }
  get valueAsNumber() {
    return Number(this.value);
  }
  append(...nodes) {
    for (const node of nodes) {
      node.parentNode = this;
      this.children.push(node);
    }
  }
  add(option) {
    option.parentNode = this;
    this.children.push(option);
  }
  addEventListener(type, listener) {
    const listeners = this.listeners.get(type) ?? [];
    listeners.push(listener);
    this.listeners.set(type, listeners);
  }
  async dispatch(type) {
    const event = { target: this, preventDefault() {} };
    for (const listener of this.listeners.get(type) ?? []) await listener.call(this, event);
  }
  insertBefore(node, before) {
    node.parentNode = this;
    const index = this.children.indexOf(before);
    this.children.splice(index < 0 ? this.children.length : index, 0, node);
  }
  remove() {
    if (!this.parentNode) return;
    const index = this.parentNode.children.indexOf(this);
    if (index >= 0) this.parentNode.children.splice(index, 1);
    this.parentNode = null;
  }
  focus() {
    this.focused = true;
  }
}

class FakeOption extends FakeElement {
  constructor(label, value) {
    super("option", label);
    this.value = value;
  }
}

globalThis.document = { createElement: (tag, text) => new FakeElement(tag, text) };
globalThis.Option = FakeOption;

const { pluginForm } = await import("../public/js/views/plugin-form.js");

function descendants(node, predicate, found = []) {
  if (predicate(node)) found.push(node);
  for (const child of node.children) descendants(child, predicate, found);
  return found;
}

const choices = Array.from({ length: 32 }, (_, index) => ({
  id: `cmd${index + 1}`, label: `Command ${index + 1}`,
}));
const type = {
  id: "rowfixture",
  label: "Row fixture",
  settings: [{
    id: "commands", label: "Commands", kind: "rows", maxRows: 32,
    fields: [
      { id: "label", label: "Label", kind: "text", maxLength: 48 },
      { id: "slot", label: "Slot", kind: "enum", choices },
      { id: "value", label: "Value", kind: "text", maxLength: 2048 },
    ],
  }, {
    id: "port", label: "Port", kind: "number", default: 80, min: 1, max: 65535,
  }],
};

function device() {
  return {
    deviceId: "dev1", revision: "r1", name: "Row device",
    values: { commands: Array.from({ length: 31 }, (_, index) => ({
      label: `Row ${index + 1}`, slot: `cmd${index + 1}`, value: index === 0 ? "old" : "",
    })) },
  };
}

describe("generic plugin rows form", () => {
  it("renders and saves 32 rows and 2048-byte values without a new screen", async () => {
    let saved;
    const form = pluginForm(type, device(), async (body) => { saved = body; }, () => {});
    const details = descendants(form, (node) => node.tagName === "DETAILS");
    assert.equal(details.length, 31);
    assert.ok(details.every((node) => !node.open), "saved rows start collapsed");
    const port = descendants(form, (node) => node.type === "number")[0];
    assert.equal(String(port.value), "80", "a manifest default populates a new form");
    const buttons = descendants(form, (node) => node.tagName === "BUTTON");
    const add = buttons.find((node) => node.textContent === "Add row");
    assert.equal(add.disabled, false);
    assert.equal(buttons.filter((node) => node.textContent === "Remove row").length, 31);

    await add.dispatch("click");
    assert.equal(add.disabled, true);
    assert.equal(descendants(form, (node) => node.textContent === "Remove row").length, 32);
    assert.equal(descendants(form, (node) => node.tagName === "DETAILS")[31].open, true,
      "a newly added row opens for editing");
    await add.dispatch("click");
    assert.equal(descendants(form, (node) => node.textContent === "Remove row").length, 32,
      "the 33rd row is not added");

    const slots = descendants(form, (node) => node.tagName === "SELECT");
    slots[31].value = "cmd32";
    const labels = descendants(form, (node) => node.tagName === "INPUT" && node.maxLength === 48);
    labels[31].value = "Row 32";
    const values = descendants(form, (node) => node.tagName === "INPUT" && node.maxLength === 2048);
    assert.equal(values.length, 32);
    values[0].value = "x".repeat(2048);
    await form.dispatch("submit");
    assert.equal(saved.values.commands.length, 32);
    assert.equal(saved.values.port, 80);
    assert.equal(saved.values.commands[0].value, "x".repeat(2048));
    assert.deepEqual(saved.values.commands.map((row) => row.slot),
      Array.from({ length: 32 }, (_, index) => `cmd${index + 1}`));

    labels[0].value = "";
    await form.dispatch("submit");
    assert.equal(saved.values.commands[0].label, undefined,
      "a cleared label reaches the hub so it can omit the unused slot");

    const remove = descendants(form, (node) => node.textContent === "Remove row")[0];
    await remove.dispatch("click");
    assert.equal(add.disabled, false);
    assert.equal(descendants(form, (node) => node.textContent === "Remove row").length, 31);
  });
});
