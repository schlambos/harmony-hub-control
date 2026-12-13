/* Add / Edit a Sonos speaker (com.melodious.sonos + CommitSonosDevices).
 *
 * There is no pairing secret and nothing to confirm on the speaker:
 * "checking" an address asks the speaker who it is, which group it is in
 * and which Favourites it has. Everything stays on the LAN - the plugin
 * never talks to Sonos cloud services. */

import {
  cancelSonosPairing,
  discoverSonosSpeakers,
  getConfig,
  getSonosPairStatus,
  getSonosStatus,
  refreshSonosFavourites,
  saveSonosDevices,
  startSonosPairing,
} from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, openSheet, snackbar } from "../ui/shell.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  isSonosEntry,
  sonosConfigOf,
  sonosDeviceSet,
  sonosFavouritesFromSpeaker,
  sonosIdOf,
  sonosInputsText,
  sonosPairStateText,
  validateSonosForm,
} from "./sonos-model.js";

const PAIR_POLL_MS = 500;
const DISCOVER_POLLS = 7;

export function openSonosSheet({ device = null, onDone } = {}) {
  const editing = Boolean(device);
  const existing = editing ? sonosConfigOf(device) : null;
  let sonosId = existing?.entity || "";
  let found = Boolean(sonosId);
  let discoveredFavourites = null;
  let busy = false;
  let pairing = false;
  let discovering = false;
  let pollTimer = 0;
  let closed = false;

  const ids = {
    name: fieldId("sonosName"),
    host: fieldId("sonosHost"),
  };

  const stopPolling = () => {
    clearTimeout(pollTimer);
    pollTimer = 0;
  };

  return openSheet({
    label: editing ? `Edit ${device.name}` : "Add Sonos speaker",
    onClose: () => {
      closed = true;
      stopPolling();
      if (pairing) {
        pairing = false;
        cancelSonosPairing().catch(() => {});
      }
    },
    render: (content, close) => {
      content.innerHTML = `<form class="m-form" novalidate>
          <h2 class="sheet-title">${editing ? "Edit Sonos speaker" : "Sonos speaker (direct LAN)"}</h2>
          <p class="sheet-text">Controls a Sonos speaker directly over your network — play, pause, stop, next and previous, volume and mute, one command per Sonos Favourite, and Line-In or TV input where the speaker has it. No Home Assistant, no IR, and nothing goes to Sonos cloud services.</p>
          <p class="list-note">If the speaker is grouped with others, transport commands go to the group's coordinator (the hub works this out itself and never changes your groups). Volume acts on this speaker.</p>
          ${textField({
            id: ids.name,
            label: "Speaker name",
            value: existing?.name || (editing ? device.name : "Sonos speaker"),
            placeholder: "Kitchen Sonos",
            maxlength: 64,
          })}
          ${textField({
            id: ids.host,
            label: "Sonos IPv4 address",
            value: "",
            placeholder: "192.168.1.40",
            maxlength: 15,
            hint: "Use a static IP or DHCP reservation on your router so the hub can always reach it.",
          })}
          <div class="sonos-discover-box">
            <div class="sonos-discover-row">
              <span class="m-field-hint" data-sonos-discover-hint>Or find Sonos speakers on your network:</span>
              <button type="button" class="btn btn-text" data-act="sonos-discover">Find speakers</button>
            </div>
            <div data-sonos-discovered></div>
          </div>
          <div class="sonos-pair-box">
            <div class="sonos-pair-row">
              <span class="badge ${found ? "badge-network" : ""}" data-sonos-badge>${found ? "Found" : "Not checked yet"}</span>
              <div class="sonos-pair-actions">
                <button type="button" class="btn btn-outlined" data-act="sonos-pair">${pairing ? "Cancel" : "Check speaker address"}</button>
                <button type="button" class="btn btn-text" data-act="sonos-refresh"${found ? "" : " disabled"}>Refresh favourites</button>
              </div>
            </div>
            <p class="m-field-hint" data-sonos-meta></p>
          </div>
          <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          <button type="submit" class="btn btn-filled btn-block">${editing ? "Save changes" : "Add speaker"}</button>
        </form>`;

      const form = content.querySelector("form");
      const msg = content.querySelector("[data-msg]");
      const badge = content.querySelector("[data-sonos-badge]");
      const meta = content.querySelector("[data-sonos-meta]");
      const pairBtn = content.querySelector("[data-act='sonos-pair']");
      const refreshBtn = content.querySelector("[data-act='sonos-refresh']");
      const discoverBtn = content.querySelector("[data-act='sonos-discover']");
      const discoveredBox = content.querySelector("[data-sonos-discovered]");
      const submit = form.querySelector("[type=submit]");

      const updatePairUi = () => {
        badge.textContent = found ? "Found" : "Not checked yet";
        badge.className = `badge ${found ? "badge-network" : ""}`;
        pairBtn.textContent = pairing ? "Cancel" : "Check speaker address";
        refreshBtn.disabled = !found || pairing || busy;
      };

      const updateMetaFromSonos = (sn) => {
        if (!sn) return;
        const favs = sonosFavouritesFromSpeaker(sn);
        if (favs.length) discoveredFavourites = favs;
        const parts = [];
        if (sn.model) parts.push(sn.model);
        if (sn.grouped) parts.push("grouped with another speaker");
        const inputs = sonosInputsText(sn);
        if (inputs) parts.push(`inputs ${inputs}`);
        if (favs.length) parts.push(`${favs.length} Favourite${favs.length === 1 ? "" : "s"}`);
        meta.textContent = parts.length ? `Found: ${parts.join(", ")}.` : "";
      };

      const readChecked = () => {
        const checked = validateSonosForm({
          name: form.querySelector(`#${ids.name}`).value,
          host: form.querySelector(`#${ids.host}`).value,
        });
        if (checked.error) {
          setMessage(msg, checked.error, "error");
          const targetId = ids[checked.field];
          if (targetId) form.querySelector(`#${targetId}`)?.focus();
          return null;
        }
        return checked.spec;
      };

      const fetchStatusIntoUi = () => getSonosStatus().then((st) => {
        if (closed) return;
        const list = st?.sonos ?? [];
        const sn = list.find((t) => t.id === sonosId) ?? null;
        if (sn) {
          found = true;
          updatePairUi();
          updateMetaFromSonos(sn);
          const hostEl = form.querySelector(`#${ids.host}`);
          if (hostEl && !hostEl.value && sn.host) hostEl.value = sn.host;
        }
      }).catch(() => {});

      // Load live state if editing an existing speaker.
      if (sonosId) fetchStatusIntoUi();

      const pollPair = async (name) => {
        if (closed || !pairing) return;
        try {
          const ps = await getSonosPairStatus();
          if (closed || !pairing) return;
          if (ps.state === "paired") {
            pairing = false;
            found = true;
            if (ps.tvId) sonosId = ps.tvId;
            updatePairUi();
            setMessage(msg, sonosPairStateText("paired", name), "ok");
            fetchStatusIntoUi();
            return;
          }
          if (ps.state === "failed") {
            pairing = false;
            updatePairUi();
            setMessage(msg, ps.error || sonosPairStateText("failed", name), "error");
            return;
          }
          setMessage(msg, sonosPairStateText(ps.state, name));
          pollTimer = setTimeout(() => pollPair(name), PAIR_POLL_MS);
        } catch (err) {
          pairing = false;
          updatePairUi();
          setMessage(msg, err.message || "Lost contact with the hub while checking the speaker.", "error");
        }
      };

      pairBtn.addEventListener("click", async () => {
        if (pairing) {
          stopPolling();
          pairing = false;
          updatePairUi();
          await cancelSonosPairing().catch(() => {});
          setMessage(msg, "Check cancelled.");
          return;
        }
        const spec = readChecked();
        if (!spec) return;
        pairing = true;
        updatePairUi();
        setMessage(msg, sonosPairStateText("connecting", spec.name));
        try {
          const started = await startSonosPairing(spec);
          if (!started?.ok) throw new Error(started?.error || "Could not check that address.");
          pollTimer = setTimeout(() => pollPair(spec.name), PAIR_POLL_MS);
        } catch (err) {
          pairing = false;
          updatePairUi();
          setMessage(msg, err.message || "Could not check that address.", "error");
        }
      });

      refreshBtn.addEventListener("click", async () => {
        if (!sonosId || busy || pairing) return;
        refreshBtn.disabled = true;
        setMessage(msg, "Refreshing the Favourites list from the speaker…");
        try {
          const res = await refreshSonosFavourites({ id: sonosId });
          if (!res?.ok) throw new Error(res?.error || "Could not refresh the Favourites list.");
          if (res.sonos) updateMetaFromSonos(res.sonos);
          setMessage(msg, "Favourites list refreshed.", "ok");
        } catch (err) {
          setMessage(msg, err.message || "Could not refresh the Favourites list.", "error");
        } finally {
          updatePairUi();
        }
      });

      const renderDiscovered = (rows) => {
        if (!rows.length) {
          discoveredBox.innerHTML = `<p class="list-note">No speaker answered yet.</p>`;
          return;
        }
        discoveredBox.innerHTML = rows.map((f, i) => `
          <div class="sonos-found-row">
            <span>${escapeHtml(f.name || "Sonos speaker")} · ${escapeHtml(f.host || "")}${f.paired ? " · already added" : ""}</span>
            <button type="button" class="btn btn-text" data-sonos-use="${i}">Use</button>
          </div>`).join("");
        discoveredBox.querySelectorAll("[data-sonos-use]").forEach((btn) => {
          btn.addEventListener("click", () => {
            const row = rows[Number(btn.dataset.sonosUse)];
            if (!row) return;
            const hostEl = form.querySelector(`#${ids.host}`);
            if (hostEl && row.host) hostEl.value = row.host;
            if (row.paired) {
              sonosId = row.paired;
              found = true;
              updatePairUi();
              fetchStatusIntoUi();
              setMessage(msg, "That speaker is already added.", "ok");
            } else {
              setMessage(msg, "Address filled in — tap Check speaker address to finish.");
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
            const st = await discoverSonosSpeakers();
            const rows = st?.found ?? [];
            renderDiscovered(rows);
            if (rows.length && !st?.searching) { discovering = false; discoverBtn.disabled = false; return; }
          } catch { /* keep polling until the window passes */ }
          if (polls >= DISCOVER_POLLS) {
            discovering = false;
            discoverBtn.disabled = false;
            discoveredBox.innerHTML = `<p class="list-note">No speaker answered. Check the speaker is on and on the same network as the hub, or type its address above.</p>`;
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
        if (!sonosId) {
          setMessage(msg, "Tap “Check speaker address” first so the hub can find the speaker and learn its Favourites.", "error");
          return;
        }
        busy = true;
        submit.disabled = true;
        updatePairUi();
        setMessage(msg, editing ? "Saving to the hub…" : "Adding to the hub…");
        try {
          const config = await getConfig();
          const payload = sonosDeviceSet(config, {
            add: {
              entity: sonosId,
              ...spec,
              ...(discoveredFavourites ? { favourites: discoveredFavourites } : {}),
            },
          });
          await saveSonosDevices(payload);
          await hub.refreshConfig();
          const saved = hub.devices().find((d) => isSonosEntry(d.entry) && sonosIdOf(d.entry) === sonosId) ?? null;
          close();
          snackbar(editing ? `Saved ${spec.name}` : `Added ${spec.name}`);
          if (saved && onDone) onDone(saved);
        } catch (err) {
          setMessage(msg, err.message || "Could not save the speaker.", "error");
        } finally {
          busy = false;
          submit.disabled = false;
          updatePairUi();
        }
      });
    },
  });
}
