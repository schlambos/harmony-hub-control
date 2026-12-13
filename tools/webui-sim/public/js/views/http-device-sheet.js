import { getHttpDevices, saveHttpDevices, testHttpCommand } from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, openSheet, snackbar } from "../ui/shell.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import { httpDeviceId, isHttpDevice, newHttpDevice, updatedHttpDevices } from "./http-device-model.js";

function commandFields(command) {
  const power = command.name === "PowerOn" || command.name === "PowerOff";
  const post = command.method === "POST";
  const field = (key, label, value, maxlength) => textField({
    id: fieldId(key), label, value, maxlength, attrs: `name="${key}"`,
  });
  return `<fieldset class="m-fieldset" data-command>
    <legend>${power ? escapeHtml(command.name) : "Additional command"}</legend>
    ${power ? `<input type="hidden" name="command" value="${command.name}">` : field("command", "Command name", command.name, 48)}
    <label class="m-field">Method
      <select name="method"><option>GET</option><option ${post ? "selected" : ""}>POST</option></select>
    </label>
    ${field("url", "HTTP URL", command.url, 1024)}
    <details ${post || command.headers ? "open" : ""}>
      <summary>Headers and request body</summary>
      ${field("accept", "Accept", command.headers?.Accept, 512)}
      ${field("contentType", "Content-Type", command.headers?.["Content-Type"], 512)}
      <label data-post ${post ? "" : "hidden"}>POST body
        <textarea name="body" maxlength="2048" rows="4" spellcheck="false">${escapeHtml(command.body ?? "")}</textarea>
      </label>
    </details>
    <button type="button" class="btn btn-outlined" data-test>Test ${power ? command.name : "command"}</button>
    ${power ? "" : '<button type="button" class="btn btn-text" data-remove>Remove</button>'}
    <p class="form-msg" role="status"></p>
  </fieldset>`;
}

function readCommand(row) {
  const fields = row.elements;
  const command = {
    name: fields.namedItem("command").value.trim(),
    method: fields.namedItem("method").value,
    url: fields.namedItem("url").value.trim(),
  };
  const accept = fields.namedItem("accept").value.trim();
  const contentType = fields.namedItem("contentType").value.trim();
  if (accept || contentType) {
    command.headers = {};
    if (accept) command.headers.Accept = accept;
    if (contentType) command.headers["Content-Type"] = contentType;
  }
  // Switching back to GET must never send a previously entered body.
  if (command.method === "POST") command.body = fields.namedItem("body").value;
  return command;
}

async function testCommand(row, button) {
  const message = row.querySelector(".form-msg");
  button.disabled = true;
  setMessage(message, "Sending from the hub…");
  try {
    const result = await testHttpCommand(readCommand(row));
    setMessage(message, `Request succeeded (HTTP ${result.status}).`);
  } catch (error) {
    const status = error.data?.status ? ` (HTTP ${error.data.status})` : "";
    setMessage(message, error.message + status, "error");
  } finally {
    button.disabled = false;
  }
}

export function openHttpDeviceSheet({ device, onDone } = {}) {
  const title = device ? "Edit HTTP device" : "Add HTTP device";
  return openSheet({
    label: title,
    render: async (content, close) => {
      content.textContent = "Loading HTTP devices…";
      let original;
      if (device) {
        try {
          const { devices } = await getHttpDevices();
          original = devices.find((item) => item.entity === httpDeviceId(device));
          if (!original) throw new Error("HTTP configuration missing. Restore the owner backup.");
        } catch (error) {
          content.textContent = error.message;
          return;
        }
      }
      const spec = original ?? newHttpDevice();
      const nameId = fieldId("httpName");
      content.innerHTML = `<form class="m-form">
        <h2 class="sheet-title">${title}</h2>
        <p class="sheet-text">Enter an HTTP URL with a private IPv4 address such as 192.168.1.100. Tests operate the real device immediately. URLs and bodies are visible in backups. Do not enter credentials.</p>
        ${textField({ id: nameId, label: "Device name", value: spec.name, maxlength: 64 })}
        <div data-commands>${spec.commands.map(commandFields).join("")}</div>
        <button type="button" class="btn btn-outlined" data-add>Add command</button>
        <p class="form-msg" data-msg role="status"></p>
        <button class="btn btn-filled btn-block" type="submit">Save device</button>
      </form>`;
      const form = content.querySelector("form");
      const rows = form.querySelector("[data-commands]");
      const message = form.querySelector("[data-msg]");
      const submit = form.querySelector("[type=submit]");
      form.addEventListener("change", ({ target }) => {
        if (target.name !== "method") return;
        const row = target.closest("[data-command]");
        row.querySelector("[data-post]").hidden = target.value !== "POST";
        if (target.value === "POST") row.querySelector("details").open = true;
      });
      form.addEventListener("click", ({ target }) => {
        const row = target.closest("[data-command]");
        if (target.matches("[data-remove]")) row.remove();
        if (target.matches("[data-add]")) rows.insertAdjacentHTML("beforeend", commandFields({}));
        if (target.matches("[data-test]")) testCommand(row, target);
      });
      form.addEventListener("submit", async (event) => {
        event.preventDefault();
        if (submit.disabled) return;
        submit.disabled = true;
        setMessage(message, "Saving to the hub…");
        try {
          const edited = {
            entity: spec.entity,
            name: form.querySelector("#" + nameId).value.trim(),
            commands: Array.from(rows.children, readCommand),
          };
          const { devices } = await getHttpDevices();
          await saveHttpDevices(updatedHttpDevices(devices, original, edited));
          await hub.refreshConfig();
          const saved = hub.devices().find((item) => isHttpDevice(item) && httpDeviceId(item) === spec.entity);
          close();
          snackbar(`Saved ${edited.name}`);
          if (saved && onDone) onDone(saved);
        } catch (error) {
          setMessage(message, error.message, "error");
        } finally {
          submit.disabled = false;
        }
      });
    },
  });
}
