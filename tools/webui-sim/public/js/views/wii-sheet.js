/* Add / Edit a Nintendo Wii power device (Bluetooth Classic remote
   emulation). Follows the same CommitWiiDevices device-set pattern as
   switch2-sheet.js, with two extra helpers that talk to the console
   itself: "Find console" (discover) fills the MAC field while the Wii's
   sync search is running, and "Pair with Wii" registers the hub in the
   console's paired-remote list — which is what makes a standby Wii listen
   for the hub's wake connection. */

import { getConfig, saveWiiDevices, wiiDiscover, wiiPair } from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, openSheet, snackbar } from "../ui/shell.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  isWiiEntry,
  makeWiiId,
  wiiConfigOf,
  wiiDeviceSet,
  wiiIdOf,
  wiiSpecs,
  validateWiiForm,
} from "./wii-model.js";

export function openWiiSheet({ device = null, onDone } = {}) {
  const editing = Boolean(device);
  const existing = editing ? wiiConfigOf(device) : null;
  let busy = false;

  const ids = {
    name: fieldId("wiiName"),
    wiiMac: fieldId("wiiMac"),
  };

  return openSheet({
    label: editing ? `Edit ${device.name}` : "Add Nintendo Wii (Bluetooth power)",
    render: (content, close) => {
      content.innerHTML = `<form class="m-form" novalidate>
          <h2 class="sheet-title">${editing ? "Edit Wii power device" : "Nintendo Wii (Bluetooth power)"}</h2>
          <p class="sheet-text">Powers a Wii on and off the way a paired Wii Remote does — the hub's Bluetooth radio opens a short connection to the console and drops it the same way a remote does when its power button is pressed. Works from standby (red or orange LED), as long as the console has mains.</p>
          ${textField({
            id: ids.name,
            label: "Device name",
            value: existing?.name || (editing ? device.name : "Nintendo Wii"),
            placeholder: "Nintendo Wii",
            maxlength: 64,
          })}
          ${textField({
            id: ids.wiiMac,
            label: "Wii Bluetooth MAC",
            value: existing?.wiiMac || "",
            placeholder: "AA:BB:CC:11:22:33",
            maxlength: 24,
            hint: "The console's own Bluetooth address. Easiest: power the Wii on, press its red SYNC button (inside the battery cover door), then tap “Find console”.",
          })}
          <div class="cmd-tools">
            <button type="button" class="btn btn-outlined" data-wii-find>Find console</button>
            <button type="button" class="btn btn-outlined" data-wii-pair>Pair with Wii</button>
          </div>
          <details class="s2-help">
            <summary>Finding the MAC and why pairing matters</summary>
            <p class="m-field-hint"><strong>Find console</strong> listens for the Wii's sync (red button) search and reads the console's Bluetooth address straight off the air — no typing.</p>
            <p class="m-field-hint"><strong>Pair with Wii</strong> makes the hub answer that same search as a “Nintendo RVL-CNT-01” remote, so the console adds the hub to its paired-remote list. A Wii in standby only accepts a wake connection from a paired remote — pair once, then power works from standby.</p>
            <p class="m-field-hint">Both need the Wii powered on and in its sync search — SYNC does nothing while the console is in standby: turn the console on, open the little door on the front (next to the SD slot) or the battery cover of the console model, and press the red <strong>SYNC</strong> button while the sheet is waiting; the blue player LEDs flash while it searches. Standby (red LED) is enough for power control — only discover and pair need the console on.</p>
            <p class="m-field-hint">Without pairing, power may still work while the Wii is already on, and Power Off can be used to verify the connection.</p>
            <p class="m-field-hint">The “Nintendo Wii (text input)” profile on the Bluetooth keyboard page is a different feature — it types into the Wii's text fields and has nothing to do with power.</p>
          </details>
          <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          <button type="submit" class="btn btn-filled btn-block">${editing ? "Save changes" : "Add Wii power device"}</button>
        </form>`;

      const form = content.querySelector("form");
      const msg = content.querySelector("[data-msg]");
      const submit = form.querySelector("[type=submit]");
      const findBtn = form.querySelector("[data-wii-find]");
      const pairBtn = form.querySelector("[data-wii-pair]");
      const macInput = form.querySelector(`#${ids.wiiMac}`);

      const setBusy = (on, note = "") => {
        busy = on;
        submit.disabled = on;
        findBtn.disabled = on;
        pairBtn.disabled = on;
        setMessage(msg, note);
      };

      const applyMac = (mac) => {
        if (!mac) return;
        macInput.value = mac;
        macInput.dispatchEvent(new Event("input", { bubbles: true }));
      };

      findBtn.addEventListener("click", async () => {
        if (busy) return;
        setBusy(true, "Listening for the Wii's sync search — power the console on and press its red SYNC button now…");
        try {
          const res = await wiiDiscover({ timeout: 60 });
          if (!res?.ok || !res.wiiMac) {
            setBusy(false);
            setMessage(msg, res?.error || "No Wii answered — is the console on and its red SYNC button still in its search?", "error");
            return;
          }
          setBusy(false);
          applyMac(res.wiiMac);
          setMessage(msg, `Found Wii at ${res.wiiMac} — now pair (or just add the device).`, "ok");
        } catch (err) {
          setBusy(false);
          setMessage(msg, err.message || "Discovery failed.", "error");
        }
      });

      pairBtn.addEventListener("click", async () => {
        if (busy) return;
        setBusy(true, "Pairing — power the console on and press the Wii's red SYNC button now so it searches for remotes…");
        try {
          const res = await wiiPair({ timeout: 90 });
          if (!res?.ok) {
            setBusy(false);
            setMessage(msg, res?.error || "Pairing failed — the console never finished its remote search.", "error");
            return;
          }
          setBusy(false);
          applyMac(res.wiiMac);
          setMessage(msg, `Paired with Wii ${res.wiiMac || ""} — the hub is now in its paired-remote list.`.trim(), "ok");
        } catch (err) {
          setBusy(false);
          setMessage(msg, err.message || "Pairing failed.", "error");
        }
      });

      form.addEventListener("submit", async (event) => {
        event.preventDefault();
        if (busy) return;
        const fields = {
          name: form.querySelector(`#${ids.name}`).value,
          wiiMac: form.querySelector(`#${ids.wiiMac}`).value,
        };
        const checked = validateWiiForm(fields);
        if (checked.error) {
          setMessage(msg, checked.error, "error");
          const targetId = ids[checked.field];
          if (targetId) form.querySelector(`#${targetId}`)?.focus();
          return;
        }
        setBusy(true, editing ? "Saving to the hub…" : "Adding to the hub…");
        try {
          const config = await getConfig();
          const existingIds = new Set(wiiSpecs(config).map((d) => d.entity));
          const entity = existing?.entity || makeWiiId(existingIds);
          const payload = wiiDeviceSet(config, { add: { entity, ...checked.spec } });
          await saveWiiDevices(payload);
          await hub.refreshConfig();
          const saved = hub.devices().find((d) => isWiiEntry(d.entry) && wiiIdOf(d.entry) === entity) ?? null;
          close();
          snackbar(editing ? `Saved ${checked.spec.name}` : `Added ${checked.spec.name}`);
          if (saved && onDone) onDone(saved);
        } catch (err) {
          setBusy(false);
          setMessage(msg, err.message || "Could not save Wii power device.", "error");
        }
      });
    },
  });
}
