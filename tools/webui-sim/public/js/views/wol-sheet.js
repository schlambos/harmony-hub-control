/* Add / Edit a Wake on LAN target.
   Follows the same CommitWolDevices device-set pattern as switch2-sheet.js. */

import { getConfig, saveWolDevices } from "../api.js";
import * as hub from "../state.js";
import { openSheet, snackbar } from "../ui/shell.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  isWolEntry,
  makeWolId,
  validateWolForm,
  wolConfigOf,
  wolDeviceSet,
  wolIdOf,
  wolSpecs,
} from "./wol-model.js";

export function openWolSheet({ device = null, onDone } = {}) {
  const editing = Boolean(device);
  const existing = editing ? wolConfigOf(device) : null;
  let busy = false;

  const ids = {
    name: fieldId("wolName"),
    mac: fieldId("wolMac"),
  };

  return openSheet({
    label: editing ? `Edit ${device.name}` : "Add Wake on LAN",
    render: (content, close) => {
      content.innerHTML = `<form class="m-form" novalidate>
          <h2 class="sheet-title">${editing ? "Edit Wake on LAN target" : "Wake on LAN"}</h2>
          <p class="sheet-text">Sends a wake signal over your network to one device. Add it to an activity's start or end steps, or put <strong>Wake</strong> on a button. There is no Off — the device sleeps on its own.</p>
          ${textField({
            id: ids.name,
            label: "Name",
            value: existing?.name || "",
            placeholder: "Living room PC",
            maxlength: 64,
          })}
          ${textField({
            id: ids.mac,
            label: "MAC address",
            value: existing?.mac || "",
            placeholder: "AA:BB:CC:11:22:33",
            maxlength: 24,
            hint: "The network address of the device to wake. You can usually find it in the device's network settings.",
          })}
          <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          <button type="submit" class="btn btn-filled btn-block">${editing ? "Save changes" : "Add Wake on LAN target"}</button>
        </form>`;

      const form = content.querySelector("form");
      const msg = content.querySelector("[data-msg]");
      const submit = form.querySelector("[type=submit]");

      form.addEventListener("submit", async (event) => {
        event.preventDefault();
        if (busy) return;
        const fields = {
          name: form.querySelector(`#${ids.name}`).value,
          mac: form.querySelector(`#${ids.mac}`).value,
        };
        const checked = validateWolForm(fields);
        if (checked.error) {
          setMessage(msg, checked.error, "error");
          const targetId = ids[checked.field];
          if (targetId) form.querySelector(`#${targetId}`)?.focus();
          return;
        }
        busy = true;
        submit.disabled = true;
        setMessage(msg, editing ? "Saving to the hub…" : "Adding to the hub…");
        try {
          const config = await getConfig();
          const existingIds = new Set(wolSpecs(config).map((d) => d.entity));
          const entity = existing?.entity || makeWolId(existingIds);
          const payload = wolDeviceSet(config, { add: { entity, ...checked.spec } });
          await saveWolDevices(payload);
          await hub.refreshConfig();
          const saved = hub.devices().find((d) => isWolEntry(d.entry) && wolIdOf(d.entry) === entity) ?? null;
          close();
          snackbar(editing ? `Saved ${checked.spec.name}` : `Added ${checked.spec.name}`);
          if (saved && onDone) onDone(saved);
        } catch (err) {
          setMessage(msg, err.message || "Could not save Wake on LAN target.", "error");
        } finally {
          busy = false;
          submit.disabled = false;
        }
      });
    },
  });
}
