/* Add / Edit a Sony Bravia TV (com.melodious.sony + CommitSonyDevices).
 *
 * Pairing is the pre-shared key the user sets on the TV itself: "checking"
 * an address asks the TV who it is, then learns its button codes and its
 * inputs. The key is typed here, sent to the hub worker once, and kept in
 * the hub's plugin vault; it is never shown back. The two TV settings the
 * flow depends on are surfaced up front: IP control authentication set to
 * "Normal and Pre-Shared Key" with that key, and "Remote start" on, so
 * Power On can wake the TV from standby. */

import {
  cancelSonyPairing,
  discoverSonys,
  getConfig,
  getSonyPairStatus,
  getSonyStatus,
  refreshSonyTv,
  saveSonyDevices,
  startSonyPairing,
} from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, openSheet, snackbar } from "../ui/shell.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  isSonyEntry,
  sonyConfigOf,
  sonyDeviceSet,
  sonyIdOf,
  sonyPairStateText,
  validateSonyForm,
} from "./sony-model.js";

const PAIR_POLL_MS = 500;
const DISCOVER_POLLS = 7;

export function openSonySheet({ device = null, onDone } = {}) {
  const editing = Boolean(device);
  const existing = editing ? sonyConfigOf(device) : null;
  let sonyId = existing?.entity || "";
  let found = Boolean(sonyId);
  let checkedAddr = "";   // host|mac the last successful check covered
  let pskDirty = false;   // a new key was typed after that check
  let busy = false;
  let pairing = false;
  let discovering = false;
  let pollTimer = 0;
  let closed = false;

  const ids = {
    name: fieldId("sonyName"),
    host: fieldId("sonyHost"),
    psk: fieldId("sonyPsk"),
    mac: fieldId("sonyMac"),
  };

  const stopPolling = () => {
    clearTimeout(pollTimer);
    pollTimer = 0;
  };

  return openSheet({
    label: editing ? `Edit ${device.name}` : "Add Sony Bravia TV",
    onClose: () => {
      closed = true;
      stopPolling();
      if (pairing) {
        pairing = false;
        cancelSonyPairing().catch(() => {});
      }
    },
    render: (content, close) => {
      content.innerHTML = `<form class="m-form" novalidate>
          <h2 class="sheet-title">${editing ? "Edit Sony Bravia TV" : "Sony Bravia TV (native LAN)"}</h2>
          <p class="sheet-text">Controls a Sony Bravia TV directly over your LAN — discrete power, volume and mute, one command per HDMI input and the tuner, and every remote button. No Home Assistant, no IR.</p>
          <p class="list-note">Two settings on the TV itself: under <strong>Settings → Network → IP control</strong>, set Authentication to <strong>Normal and Pre-Shared Key</strong> and enter a pre-shared key, then type that same key below. Also turn on <strong>Remote start</strong> in the network settings, so Power On can wake the TV from standby.</p>
          ${textField({
            id: ids.name,
            label: "TV name",
            value: existing?.name || (editing ? device.name : "Sony Bravia TV"),
            placeholder: "Living Room TV",
            maxlength: 64,
          })}
          ${textField({
            id: ids.host,
            label: "TV IPv4 address",
            value: "",
            placeholder: "192.168.1.40",
            maxlength: 15,
            hint: "Use a static IP or DHCP reservation on your router so the hub can always reach it.",
          })}
          <div class="sony-discover-box">
            <div class="sony-discover-row">
              <span class="m-field-hint" data-sony-discover-hint>Or find Bravia TVs on your network:</span>
              <button type="button" class="btn btn-text" data-act="sony-discover">Find TVs</button>
            </div>
            <div data-sony-discovered></div>
          </div>
          ${textField({
            id: ids.psk,
            label: "Pre-shared key (set on the TV)",
            value: "",
            placeholder: editing ? "Leave blank to keep the current key" : "The key from IP control on the TV",
            maxlength: 64,
            attrs: 'type="password"',
            hint: "The hub keeps it in its plugin vault and never shows it again.",
          })}
          ${textField({
            id: ids.mac,
            label: "MAC address (for waking the TV, optional)",
            value: "",
            placeholder: "AA:BB:CC:11:22:33",
            maxlength: 24,
            hint: "The hub usually learns the MAC address from the TV itself; Power On also uses it to wake a TV that is fully off.",
          })}
          <div class="sony-pair-box">
            <div class="sony-pair-row">
              <span class="badge ${found ? "badge-network" : ""}" data-sony-badge>${found ? "Found" : "Not checked yet"}</span>
              <div class="sony-pair-actions">
                <button type="button" class="btn btn-outlined" data-act="sony-pair">${pairing ? "Cancel" : "Check TV address"}</button>
                <button type="button" class="btn btn-text" data-act="sony-refresh"${found ? "" : " disabled"}>Refresh buttons &amp; inputs</button>
              </div>
            </div>
            <p class="m-field-hint" data-sony-meta></p>
          </div>
          <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          <button type="submit" class="btn btn-filled btn-block">${editing ? "Save changes" : "Add Sony Bravia TV"}</button>
        </form>`;

      const form = content.querySelector("form");
      const msg = content.querySelector("[data-msg]");
      const badge = content.querySelector("[data-sony-badge]");
      const meta = content.querySelector("[data-sony-meta]");
      const pairBtn = content.querySelector("[data-act='sony-pair']");
      const refreshBtn = content.querySelector("[data-act='sony-refresh']");
      const discoverBtn = content.querySelector("[data-act='sony-discover']");
      const discoveredBox = content.querySelector("[data-sony-discovered]");
      const submit = form.querySelector("[type=submit]");
      const hostEl = form.querySelector(`#${ids.host}`);
      const macEl = form.querySelector(`#${ids.mac}`);
      const pskEl = form.querySelector(`#${ids.psk}`);
      pskEl.addEventListener("input", () => { pskDirty = true; });

      const updatePairUi = () => {
        badge.textContent = found ? "Found" : "Not checked yet";
        badge.className = `badge ${found ? "badge-network" : ""}`;
        pairBtn.textContent = pairing ? "Cancel" : "Check TV address";
        refreshBtn.disabled = !found || pairing || busy;
      };

      const updateMetaFromTv = (tv, addrKey) => {
        if (!tv) return;
        const parts = [];
        if (tv.model) parts.push(tv.model);
        if (tv.mac) parts.push(`MAC ${tv.mac}`);
        const inputs = Array.isArray(tv.inputs) ? tv.inputs : [];
        if (inputs.length) {
          parts.push(`${inputs.length} input${inputs.length === 1 ? "" : "s"}`);
        } else if (typeof tv.inputCount === "number" && tv.inputCount) {
          parts.push(`${tv.inputCount} inputs`);
        }
        if (parts.length) meta.textContent = `Found: ${parts.join(", ")}.`;
        if (addrKey) checkedAddr = addrKey;
      };

      const readChecked = () => {
        const checked = validateSonyForm({
          name: form.querySelector(`#${ids.name}`).value,
          host: hostEl.value,
          mac: macEl.value,
          psk: pskEl.value,
          editing,
        });
        if (checked.error) {
          setMessage(msg, checked.error, "error");
          const targetId = ids[checked.field];
          if (targetId) form.querySelector(`#${targetId}`)?.focus();
          return null;
        }
        return checked.spec;
      };

      const fetchStatusIntoUi = () => getSonyStatus().then((st) => {
        if (closed) return;
        const list = st?.tvs ?? [];
        const tv = list.find((t) => t.id === sonyId) ?? null;
        if (tv) {
          found = true;
          updatePairUi();
          updateMetaFromTv(tv);
          if (hostEl && !hostEl.value && tv.host) hostEl.value = tv.host;
          if (macEl && !macEl.value && tv.mac) macEl.value = tv.mac;
          checkedAddr = `${hostEl.value}|${macEl.value}`;
          pskDirty = false;
        }
      }).catch(() => {});

      // Load live state if editing an existing TV.
      if (sonyId) fetchStatusIntoUi();

      const pollPair = async (name, addrKey) => {
        if (closed || !pairing) return;
        try {
          const ps = await getSonyPairStatus();
          if (closed || !pairing) return;
          if (ps.state === "paired") {
            pairing = false;
            found = true;
            if (ps.tvId) sonyId = ps.tvId;
            pskDirty = false;
            updatePairUi();
            setMessage(msg, sonyPairStateText("paired", name), "ok");
            fetchStatusIntoUi();
            if (addrKey) checkedAddr = addrKey;
            return;
          }
          if (ps.state === "failed") {
            pairing = false;
            updatePairUi();
            setMessage(msg, ps.error || sonyPairStateText("failed", name), "error");
            return;
          }
          setMessage(msg, sonyPairStateText(ps.state, name));
          pollTimer = setTimeout(() => pollPair(name, addrKey), PAIR_POLL_MS);
        } catch (err) {
          pairing = false;
          updatePairUi();
          setMessage(msg, err.message || "Lost contact with the hub while checking the TV.", "error");
        }
      };

      pairBtn.addEventListener("click", async () => {
        if (pairing) {
          stopPolling();
          pairing = false;
          updatePairUi();
          await cancelSonyPairing().catch(() => {});
          setMessage(msg, "Check cancelled.");
          return;
        }
        const spec = readChecked();
        if (!spec) return;
        pairing = true;
        updatePairUi();
        setMessage(msg, sonyPairStateText("connecting", spec.name));
        try {
          const started = await startSonyPairing(spec);
          if (!started?.ok) throw new Error(started?.error || "Could not check that address.");
          pollTimer = setTimeout(() => pollPair(spec.name, `${spec.host}|${spec.mac}`), PAIR_POLL_MS);
        } catch (err) {
          pairing = false;
          updatePairUi();
          setMessage(msg, err.message || "Could not check that address.", "error");
        }
      });

      refreshBtn.addEventListener("click", async () => {
        if (!sonyId || busy || pairing) return;
        refreshBtn.disabled = true;
        setMessage(msg, "Refreshing the buttons and inputs from the TV…");
        try {
          const res = await refreshSonyTv({ id: sonyId });
          if (!res?.ok) throw new Error(res?.error || "Could not refresh the TV.");
          if (res.sony) updateMetaFromTv(res.sony);
          setMessage(msg, "Buttons and inputs refreshed.", "ok");
        } catch (err) {
          setMessage(msg, err.message || "Could not refresh the TV.", "error");
        } finally {
          updatePairUi();
        }
      });

      const renderDiscovered = (rows) => {
        if (!rows.length) {
          discoveredBox.innerHTML = `<p class="list-note">No Sony Bravia answered yet.</p>`;
          return;
        }
        discoveredBox.innerHTML = rows.map((f, i) => `
          <div class="sony-found-row">
            <span>${escapeHtml(f.name || "Sony Bravia")} · ${escapeHtml(f.host || "")}${f.paired ? " · already added" : ""}</span>
            <button type="button" class="btn btn-text" data-sony-use="${i}">Use</button>
          </div>`).join("");
        discoveredBox.querySelectorAll("[data-sony-use]").forEach((btn) => {
          btn.addEventListener("click", () => {
            const row = rows[Number(btn.dataset.sonyUse)];
            if (!row) return;
            if (hostEl && row.host) hostEl.value = row.host;
            if (row.paired) {
              sonyId = row.paired;
              found = true;
              updatePairUi();
              fetchStatusIntoUi();
              setMessage(msg, "That TV is already added.", "ok");
            } else {
              setMessage(msg, "Address filled in — enter the TV's pre-shared key, then tap Check TV address.");
            }
            hostEl?.focus();
          });
        });
      };

      discoverBtn.addEventListener("click", async () => {
        if (discovering || closed) return;
        discovering = true;
        discoverBtn.disabled = true;
        let polls = 0;
        const poll = async () => {
          if (closed || !discovering) return;
          polls += 1;
          try {
            const st = await discoverSonys();
            const rows = st?.found ?? [];
            renderDiscovered(rows);
            if (rows.length && !st?.searching) { discovering = false; discoverBtn.disabled = false; return; }
          } catch { /* keep polling until the window passes */ }
          if (polls >= DISCOVER_POLLS) {
            discovering = false;
            discoverBtn.disabled = false;
            discoveredBox.innerHTML = `<p class="list-note">No Sony Bravia answered. Check the TV is on and on the same network as the hub, or type its address above.</p>`;
            return;
          }
          pollTimer = setTimeout(poll, 900);
        };
        poll();
      });

      form.addEventListener("submit", async (event) => {
        event.preventDefault();
        if (busy) return;
        const spec = readChecked();
        if (!spec) return;
        if (!sonyId) {
          setMessage(msg, "Tap “Check TV address” first so the hub can verify the pre-shared key and learn the TV's buttons and inputs.", "error");
          return;
        }
        const addrKey = `${spec.host}|${spec.mac}`;
        if ((checkedAddr && addrKey !== checkedAddr) || pskDirty) {
          setMessage(msg, "The address, MAC or key changed — tap “Check TV address” again before saving.", "error");
          return;
        }
        busy = true;
        submit.disabled = true;
        updatePairUi();
        setMessage(msg, editing ? "Saving to the hub…" : "Adding to the hub…");
        try {
          const config = await getConfig();
          const payload = sonyDeviceSet(config, {
            add: {
              entity: sonyId,
              name: spec.name,
            },
          });
          await saveSonyDevices(payload);
          await hub.refreshConfig();
          const saved = hub.devices().find((d) => isSonyEntry(d.entry) && sonyIdOf(d.entry) === sonyId) ?? null;
          close();
          snackbar(editing ? `Saved ${spec.name}` : `Added ${spec.name}`);
          if (saved && onDone) onDone(saved);
        } catch (err) {
          setMessage(msg, err.message || "Could not save the TV.", "error");
        } finally {
          busy = false;
          submit.disabled = false;
          updatePairUi();
        }
      });
    },
  });
}
