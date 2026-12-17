/* Add / Edit a Roku player or Roku TV (com.melodious.roku + CommitRokuDevices).
 *
 * There is no pairing secret and nothing to confirm on the Roku: "checking"
 * an address asks the device who it is and which apps it has installed. The
 * one device setting that matters is surfaced here: Roku OS's "Control by
 * mobile apps", without which key commands are rejected. */

import {
  cancelRokuPairing,
  discoverRokus,
  getConfig,
  getRokuPairStatus,
  getRokuStatus,
  refreshRokuApps,
  saveRokuDevices,
  startRokuPairing,
} from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, openSheet, snackbar } from "../ui/shell.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  isRokuEntry,
  rokuAppsFromRoku,
  rokuConfigOf,
  rokuDeviceSet,
  rokuIdOf,
  rokuPairStateText,
  validateRokuForm,
} from "./roku-model.js";

const PAIR_POLL_MS = 500;
const DISCOVER_POLLS = 7;

export function openRokuSheet({ device = null, onDone } = {}) {
  const editing = Boolean(device);
  const existing = editing ? rokuConfigOf(device) : null;
  let rokuId = existing?.entity || "";
  let found = Boolean(rokuId);
  let discoveredApps = null;
  let busy = false;
  let pairing = false;
  let discovering = false;
  let pollTimer = 0;
  let closed = false;

  const ids = {
    name: fieldId("rokuName"),
    host: fieldId("rokuHost"),
    mac: fieldId("rokuMac"),
  };

  const stopPolling = () => {
    clearTimeout(pollTimer);
    pollTimer = 0;
  };

  return openSheet({
    label: editing ? `Edit ${device.name}` : "Add Roku",
    onClose: () => {
      closed = true;
      stopPolling();
      if (pairing) {
        pairing = false;
        cancelRokuPairing().catch(() => {});
      }
    },
    render: (content, close) => {
      content.innerHTML = `<form class="m-form" novalidate>
          <h2 class="sheet-title">${editing ? "Edit Roku" : "Roku (native LAN)"}</h2>
          <p class="sheet-text">Controls a Roku player or Roku TV directly over your LAN — navigation, media keys, volume and power on TVs, inputs, and one command per installed app. No Home Assistant, no IR.</p>
          <p class="list-note">One Roku setting matters: on the Roku itself, turn on <strong>Settings &gt; System &gt; Advanced system settings &gt; Control by mobile apps</strong>. Without it the Roku rejects remote keys (it still answers questions, so the hub can find it, but no key will work) and the hub will tell you.</p>
          ${textField({
            id: ids.name,
            label: "Roku name",
            value: existing?.name || (editing ? device.name : "Roku"),
            placeholder: "Living Room Roku",
            maxlength: 64,
          })}
          ${textField({
            id: ids.host,
            label: "Roku IPv4 address",
            value: "",
            placeholder: "192.168.1.40",
            maxlength: 15,
            hint: "Use a static IP or DHCP reservation on your router so the hub can always reach it.",
          })}
          <div class="roku-discover-box">
            <div class="roku-discover-row">
              <span class="m-field-hint" data-roku-discover-hint>Or find Rokus on your network:</span>
              <button type="button" class="btn btn-text" data-act="roku-discover">Find Rokus</button>
            </div>
            <div data-roku-discovered></div>
          </div>
          ${textField({
            id: ids.mac,
            label: "MAC address (for waking a Roku TV, optional)",
            value: "",
            placeholder: "AA:BB:CC:11:22:33",
            maxlength: 24,
            hint: "Roku TVs that are fully off need Wake-on-LAN. The hub usually learns the MAC address itself; add it here only if Power On doesn't wake the TV.",
          })}
          <div class="roku-pair-box">
            <div class="roku-pair-row">
              <span class="badge ${found ? "badge-network" : ""}" data-roku-badge>${found ? "Found" : "Not checked yet"}</span>
              <div class="roku-pair-actions">
                <button type="button" class="btn btn-outlined" data-act="roku-pair">${pairing ? "Cancel" : "Check Roku address"}</button>
                <button type="button" class="btn btn-text" data-act="roku-refresh"${found ? "" : " disabled"}>Refresh apps</button>
              </div>
            </div>
            <p class="m-field-hint" data-roku-meta></p>
          </div>
          <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          <button type="submit" class="btn btn-filled btn-block">${editing ? "Save changes" : "Add Roku"}</button>
        </form>`;

      const form = content.querySelector("form");
      const msg = content.querySelector("[data-msg]");
      const badge = content.querySelector("[data-roku-badge]");
      const meta = content.querySelector("[data-roku-meta]");
      const pairBtn = content.querySelector("[data-act='roku-pair']");
      const refreshBtn = content.querySelector("[data-act='roku-refresh']");
      const discoverBtn = content.querySelector("[data-act='roku-discover']");
      const discoveredBox = content.querySelector("[data-roku-discovered]");
      const submit = form.querySelector("[type=submit]");

      const updatePairUi = () => {
        badge.textContent = found ? "Found" : "Not checked yet";
        badge.className = `badge ${found ? "badge-network" : ""}`;
        pairBtn.textContent = pairing ? "Cancel" : "Check Roku address";
        refreshBtn.disabled = !found || pairing || busy;
      };

      const updateMetaFromRoku = (rk) => {
        if (!rk) return;
        const apps = rokuAppsFromRoku(rk);
        if (apps.length) discoveredApps = apps;
        const parts = [];
        parts.push(rk.isTv ? "Roku TV" : "Roku player");
        if (rk.mac) parts.push(`MAC ${rk.mac}`);
        if (apps.length) parts.push(`${apps.length} app${apps.length === 1 ? "" : "s"}`);
        meta.textContent = `Found: ${parts.join(", ")}.`;
      };

      const readChecked = () => {
        const checked = validateRokuForm({
          name: form.querySelector(`#${ids.name}`).value,
          host: form.querySelector(`#${ids.host}`).value,
          mac: form.querySelector(`#${ids.mac}`).value,
        });
        if (checked.error) {
          setMessage(msg, checked.error, "error");
          const targetId = ids[checked.field];
          if (targetId) form.querySelector(`#${targetId}`)?.focus();
          return null;
        }
        return checked.spec;
      };

      const fetchStatusIntoUi = () => getRokuStatus().then((st) => {
        if (closed) return;
        const list = st?.roks ?? [];
        const rk = list.find((t) => t.id === rokuId) ?? null;
        if (rk) {
          found = true;
          updatePairUi();
          updateMetaFromRoku(rk);
          const hostEl = form.querySelector(`#${ids.host}`);
          const macEl = form.querySelector(`#${ids.mac}`);
          if (hostEl && !hostEl.value && rk.host) hostEl.value = rk.host;
          if (macEl && !macEl.value && rk.mac) macEl.value = rk.mac;
        }
      }).catch(() => {});

      // Load live state if editing an existing Roku.
      if (rokuId) fetchStatusIntoUi();

      const pollPair = async (name) => {
        if (closed || !pairing) return;
        try {
          const ps = await getRokuPairStatus();
          if (closed || !pairing) return;
          if (ps.state === "paired") {
            pairing = false;
            found = true;
            if (ps.tvId) rokuId = ps.tvId;
            updatePairUi();
            setMessage(msg, rokuPairStateText("paired", name), "ok");
            fetchStatusIntoUi();
            return;
          }
          if (ps.state === "failed") {
            pairing = false;
            updatePairUi();
            setMessage(msg, ps.error || rokuPairStateText("failed", name), "error");
            return;
          }
          setMessage(msg, rokuPairStateText(ps.state, name));
          pollTimer = setTimeout(() => pollPair(name), PAIR_POLL_MS);
        } catch (err) {
          pairing = false;
          updatePairUi();
          setMessage(msg, err.message || "Lost contact with the hub while checking the Roku.", "error");
        }
      };

      pairBtn.addEventListener("click", async () => {
        if (pairing) {
          stopPolling();
          pairing = false;
          updatePairUi();
          await cancelRokuPairing().catch(() => {});
          setMessage(msg, "Check cancelled.");
          return;
        }
        const spec = readChecked();
        if (!spec) return;
        pairing = true;
        updatePairUi();
        setMessage(msg, rokuPairStateText("connecting", spec.name));
        try {
          const started = await startRokuPairing(spec);
          if (!started?.ok) throw new Error(started?.error || "Could not check that address.");
          pollTimer = setTimeout(() => pollPair(spec.name), PAIR_POLL_MS);
        } catch (err) {
          pairing = false;
          updatePairUi();
          setMessage(msg, err.message || "Could not check that address.", "error");
        }
      });

      refreshBtn.addEventListener("click", async () => {
        if (!rokuId || busy || pairing) return;
        refreshBtn.disabled = true;
        setMessage(msg, "Refreshing the app list from the Roku…");
        try {
          const res = await refreshRokuApps({ id: rokuId });
          if (!res?.ok) throw new Error(res?.error || "Could not refresh the app list.");
          if (res.roku) updateMetaFromRoku(res.roku);
          setMessage(msg, "App list refreshed.", "ok");
        } catch (err) {
          setMessage(msg, err.message || "Could not refresh the app list.", "error");
        } finally {
          updatePairUi();
        }
      });

      const renderDiscovered = (rows) => {
        if (!rows.length) {
          discoveredBox.innerHTML = `<p class="list-note">No Roku answered yet.</p>`;
          return;
        }
        discoveredBox.innerHTML = rows.map((f, i) => `
          <div class="roku-found-row">
            <span>${escapeHtml(f.name || "Roku")} · ${escapeHtml(f.host || "")}${f.paired ? " · already added" : ""}</span>
            <button type="button" class="btn btn-text" data-roku-use="${i}">Use</button>
          </div>`).join("");
        discoveredBox.querySelectorAll("[data-roku-use]").forEach((btn) => {
          btn.addEventListener("click", () => {
            const row = rows[Number(btn.dataset.rokuUse)];
            if (!row) return;
            const hostEl = form.querySelector(`#${ids.host}`);
            if (hostEl && row.host) hostEl.value = row.host;
            if (row.paired) {
              rokuId = row.paired;
              found = true;
              updatePairUi();
              fetchStatusIntoUi();
              setMessage(msg, "That Roku is already added.", "ok");
            } else {
              setMessage(msg, "Address filled in — tap Check Roku address to finish.");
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
            const st = await discoverRokus();
            const rows = st?.found ?? [];
            renderDiscovered(rows);
            if (rows.length && !st?.searching) { discovering = false; discoverBtn.disabled = false; return; }
          } catch { /* keep polling until the window passes */ }
          if (polls >= DISCOVER_POLLS) {
            discovering = false;
            discoverBtn.disabled = false;
            discoveredBox.innerHTML = `<p class="list-note">No Roku answered. Check the Roku is on and on the same network as the hub, or type its address above.</p>`;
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
        if (!rokuId) {
          setMessage(msg, "Tap “Check Roku address” first so the hub can find the Roku and learn its apps.", "error");
          return;
        }
        busy = true;
        submit.disabled = true;
        updatePairUi();
        setMessage(msg, editing ? "Saving to the hub…" : "Adding to the hub…");
        try {
          const config = await getConfig();
          const payload = rokuDeviceSet(config, {
            add: {
              entity: rokuId,
              ...spec,
              ...(discoveredApps ? { apps: discoveredApps } : {}),
            },
          });
          await saveRokuDevices(payload);
          await hub.refreshConfig();
          const saved = hub.devices().find((d) => isRokuEntry(d.entry) && rokuIdOf(d.entry) === rokuId) ?? null;
          close();
          snackbar(editing ? `Saved ${spec.name}` : `Added ${spec.name}`);
          if (saved && onDone) onDone(saved);
        } catch (err) {
          setMessage(msg, err.message || "Could not save the Roku.", "error");
        } finally {
          busy = false;
          submit.disabled = false;
          updatePairUi();
        }
      });
    },
  });
}
