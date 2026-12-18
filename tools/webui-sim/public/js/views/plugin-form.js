/* Finite manifest fields, rendered as DOM controls; plugin data is never HTML. */
import { pluginPairing } from "./plugin-pairing.js";
import { RADIO_NOTICE, usesRadio } from "./plugin-pairing-model.js";

function element(tag, text) {
  const node = document.createElement(tag);
  if (text != null) node.textContent = text;
  return node;
}

function makeButton(label, click) {
  const button = element("button", label);
  button.type = "button";
  button.className = "btn btn-text";
  button.addEventListener("click", click);
  return button;
}

function scalar(field, value) {
  const current = value ?? field.default;
  const label = element("label", field.label);
  label.className = "m-field";
  const input = element(field.kind === "enum" ? "select" : "input");
  if (field.kind === "enum") {
    input.add(new Option("Choose…", ""));
    for (const choice of field.choices ?? []) input.add(new Option(choice.label, choice.id));
  } else {
    input.type = { boolean: "checkbox", number: "number", secret: "password" }[field.kind] ?? "text";
  }
  if (field.kind === "ip") {
    input.inputMode = "decimal";
    input.placeholder = "192.168.1.20";
  } else if (field.kind === "mac") {
    input.placeholder = "AA:BB:CC:DD:EE:FF";
    input.pattern = "(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}";
  } else if (field.kind === "number") {
    if (field.min != null) input.min = field.min;
    if (field.max != null) input.max = field.max;
    input.step = field.step ?? "any";
  }
  if (field.maxLength != null) input.maxLength = field.maxLength;
  input.required = Boolean(field.required) && field.kind !== "boolean" &&
    !(field.kind === "secret" && value?.configured);
  if (field.kind === "secret") {
    input.autocomplete = "new-password";
    if (value?.configured) input.placeholder = "Configured";
  } else if (field.kind === "boolean") {
    input.checked = current === true;
  } else if (current != null) {
    input.value = current;
  }
  label.append(input);
  return {
    node: label,
    read: () => field.kind === "boolean" ? input.checked :
      input.value === "" ? undefined : field.kind === "number" ? input.valueAsNumber : input.value,
    write: (value) => {
      if (field.kind === "boolean") input.checked = value === true;
      else if (value != null && !value.configured) input.value = value;
    },
  };
}

function repeatable(field, values) {
  const group = element("fieldset");
  group.append(element("legend", field.label));
  const entries = [];
  const add = makeButton("Add row", () => append({}));
  function append(value) {
    if (entries.length >= field.maxRows) return;
    const control = fields(field.fields, value);
    const node = element("details");
    node.className = "m-field";
    node.append(element("summary", `Row ${entries.length + 1}`), control.node);
    // Saved rows start collapsed so a 30-row command table stays navigable;
    // a newly added empty row opens ready for editing.
    node.open = !value || Object.keys(value).length === 0;
    const entry = { node, read: control.read };
    entries.push(entry);
    entry.node.append(makeButton("Remove row", () => {
      entries.splice(entries.indexOf(entry), 1);
      entry.node.remove();
      add.disabled = false;
      add.focus();
    }));
    group.insertBefore(entry.node, add);
    add.disabled = entries.length >= field.maxRows;
  }
  group.append(add);
  for (const value of values ?? []) append(value);
  return { node: group, read: () => entries.map((entry) => entry.read()) };
}

function fields(schema, values) {
  const group = element("div");
  const supported = new Set(["text", "ip", "mac", "number", "boolean", "enum", "secret", "rows"]);
  const controls = new Map();
  for (const field of schema ?? []) {
    if (!supported.has(field.kind)) continue;
    const value = values?.[field.id];
    const control = field.kind === "rows" ? repeatable(field, value) : scalar(field, value);
    const wrapper = element("fieldset");
    wrapper.className = "m-field";
    wrapper.append(control.node);
    group.append(wrapper);
    controls.set(field.id, { ...control, field, wrapper });
  }
  function visibility() {
    for (const { field, wrapper } of controls.values()) {
      const rule = field.visibleWhen;
      wrapper.disabled = wrapper.hidden = Boolean(rule && controls.get(rule.fieldId)?.read() !== rule.equals);
    }
  }
  group.addEventListener("input", visibility);
  visibility();
  return {
    node: group,
    read() {
      const entries = [];
      for (const [id, { read, wrapper }] of controls) {
        const value = read();
        if (!wrapper.hidden && value !== undefined) entries.push([id, value]);
      }
      return Object.fromEntries(entries);
    },
    write(values) {
      for (const [id, control] of controls) {
        if (values?.[id] !== undefined) control.write?.(values[id]);
      }
    },
  };
}

export function pluginForm(type, device, save, cancel, manifest = null) {
  const form = element("form");
  const name = scalar({ id: "name", label: "Device name", kind: "text", required: true, maxLength: 64 }, device?.name);
  const inputs = fields(type.settings, device?.values);
  const id = device?.deviceId ?? Array.from(crypto.getRandomValues(new Uint8Array(12)),
    (b) => b.toString(16).padStart(2, "0")).join("");
  const submit = element("button", device ? "Save settings" : "Add device");
  submit.className = "btn btn-filled";
  submit.type = "submit";
  let pairing = null;
  let pairingBusy = false;
  if (manifest?.id && type.pairing && type.pairing.mode !== "none") {
    pairing = pluginPairing({
      pluginId: manifest.id,
      type,
      deviceId: id,
      getParams: () => ({ name: name.read(), values: inputs.read() }),
      onPaired: (values) => inputs.write(values),
      onBusy: (busy) => { pairingBusy = busy; submit.disabled = busy; },
    });
  }
  const children = [name.node];
  if (usesRadio(manifest)) {
    const notice = element("p", RADIO_NOTICE);
    notice.className = "list-note";
    children.push(notice);
  }
  children.push(inputs.node);
  if (pairing) children.push(pairing.node);
  children.push(submit, makeButton("Cancel", () => { pairing?.cancel(); cancel(); }));
  form.append(...children);
  form.addEventListener("submit", async (event) => {
    event.preventDefault();
    if (pairingBusy) return;
    submit.disabled = true;
    try {
      await save({
        typeId: type.id,
        deviceId: id,
        revision: device?.revision,
        name: name.read(),
        values: inputs.read(),
      });
    } finally {
      submit.disabled = pairingBusy;
    }
  });
  return form;
}
