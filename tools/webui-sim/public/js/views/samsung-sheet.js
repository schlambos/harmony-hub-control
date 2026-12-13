/* Add / Edit / Pair a Samsung Tizen TV (com.melodious.samsung plugin).
 *
 * Flow: enter the TV's IPv4 address, check the three TV settings, then Pair:
 * the TV shows an "Allow" prompt for IP Control (direct inputs/volume) and
 * another for the remote (keys); either can be skipped, and the device is
 * created with the plugin's full command set once the settings are saved. */

import {
  cancelSamsungPairing,
  forgetSamsungTv,
  getSamsungPairStatus,
  getSamsungStatus,
  refreshSamsungTv,
  savePluginDevice,
  saveSamsungTv,
  startSamsungPairing,
  submitSamsungPairing,
} from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, openSheet, snackbar } from "../ui/shell.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  SAMSUNG_PLUGIN_ID,
  isSamsungEntry,
  samsungIdOf,
  samsungPairStateText,
  validateSamsungForm,
} from "./samsung-model.js";

const PAIR_POLL_MS = 600;

export function openSamsungSheet({ device = null, onDone } = {}) {
  const editing = Boolean(device);
  let tvId = editing ? samsungIdOf(device) : "";
  let paired = false;
  let ipPaired = false;
  let busy = false;
  let pairing = false;
  let pollTimer = 0;
  let closed = false;

  const ids = {
    name: fieldId("samsungName"),
    host: fieldId("samsungHost"),
    mac: fieldId("samsungMac"),
  };

  const stopPolling = () => {
    clearTimeout(pollTimer);
    pollTimer = 0;
  };

  return openSheet({
    label: editing ? `Edit ${device.name}` : "Add Samsung Tizen TV",
    onClose: () => {
      closed = true;
      stopPolling();
      if (pairing) {
        pairing = false;
        cancelSamsungPairing().catch(() => {});
      }
    },
    render: (content, close) => {
      content.innerHTML = `<form class="m-form" novalidate>
          <h2 class="sheet-title">${editing ? "Edit Samsung Tizen TV" : "Samsung Tizen TV (native LAN)"}</h2>
          <p class="sheet-text">Controls a Samsung Tizen TV directly over your LAN — no cloud account and nothing installed on the TV. Power, volume, remote keys and each HDMI input are sent over the TV's own local network services; Power On uses Wake-on-LAN.</p>
          <div class="webos-pair-box">
            <p class="sheet-text"><strong>On the TV, first check:</strong></p>
            <ul class="sheet-text">
              <li>Settings → General → External Device Manager → <strong>IP Remote: On</strong></li>
              <li>Settings → General → Network → <strong>Power On with Mobile: On</strong></li>
              <li>Settings → General → External Device Manager → <strong>Access Notification: First Time Only</strong></li>
            </ul>
            <p class="list-note">A wired Ethernet connection makes Wake-on-LAN reliable. The TV must be on the same network as the hub.</p>
          </div>
          ${textField({
            id: ids.name,
            label: "TV name",
            value: editing ? device.name : "Samsung TV",
            placeholder: "Living Room TV",
            maxlength: 64,
          })}
          ${textField({
            id: ids.host,
            label: "TV IPv4 address",
            value: "",
            placeholder: "192.168.1.40",
            maxlength: 15,
            hint: "Use a static IP or DHCP reservation on your router so the hub can always reach the TV.",
          })}
          ${textField({
            id: ids.mac,
            label: "TV MAC address (for Wake-on-LAN Power On, optional)",
            value: "",
            placeholder: "AA:BB:CC:11:22:33",
            maxlength: 24,
            hint: "Filled in automatically when the TV pairs. Wired Ethernet gives the most reliable wake.",
          })}
          <div class="webos-pair-box">
            <div class="webos-pair-row">
              <span class="badge" data-samsung-badge>Not paired</span>
              <div class="webos-pair-actions">
                <button type="button" class="btn btn-outlined" data-act="samsung-pair">Pair with TV</button>
                <button type="button" class="btn btn-text" data-act="samsung-refresh" disabled>Refresh state</button>
              </div>
            </div>
            <p class="m-field-hint" data-samsung-meta></p>
            <button type="button" class="btn btn-text" data-act="samsung-skip-ip" hidden>Continue without IP Control</button>
            <button type="button" class="btn btn-text" data-act="samsung-forget" hidden>Forget TV on this hub</button>
          </div>
          <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          <button type="submit" class="btn btn-filled btn-block">${editing ? "Save changes" : "Add Samsung TV"}</button>
        </form>`;

      const form = content.querySelector("form");
      const msg = content.querySelector("[data-msg]");
      const badge = content.querySelector("[data-samsung-badge]");
      const meta = content.querySelector("[data-samsung-meta]");
      const pairBtn = content.querySelector("[data-act='samsung-pair']");
      const refreshBtn = content.querySelector("[data-act='samsung-refresh']");
      const skipIpBtn = content.querySelector("[data-act='samsung-skip-ip']");
      const forgetBtn = content.querySelector("[data-act='samsung-forget']");
      const submit = form.querySelector("[type=submit]");
      const nameInput = form.querySelector(`#${ids.name}`);
      const hostInput = form.querySelector(`#${ids.host}`);
      const macInput = form.querySelector(`#${ids.mac}`);

      const updatePairUi = () => {
        badge.textContent = paired ? (ipPaired ? "Paired" : "Paired (no IP Control)") : "Not paired";
        badge.className = `badge ${paired ? "badge-network" : ""}`;
        pairBtn.textContent = pairing ? "Cancel pairing" : paired ? "Re-pair" : "Pair with TV";
        refreshBtn.disabled = !paired || pairing || busy;
        forgetBtn.hidden = !paired || pairing || busy;
      };

      const readChecked = () => {
        const checked = validateSamsungForm({
          name: nameInput.value,
          host: hostInput.value,
          mac: macInput.value,
        });
        if (checked.error) {
          setMessage(msg, checked.error, "error");
          const targetId = ids[checked.field];
          if (targetId) form.querySelector(`#${targetId}`)?.focus();
          return null;
        }
        return checked.spec;
      };

      const applyTv = (tv) => {
        if (!tv) return;
        paired = Boolean(tv.paired);
        ipPaired = Boolean(tv.ipPaired);
        if (tv.id) tvId = tv.id;
        if (tv.host && !hostInput.value) hostInput.value = tv.host;
        if (tv.mac && !macInput.value) macInput.value = tv.mac;
        const parts = [];
        if (tv.power) parts.push(`Power: ${tv.power}`);
        if (Number(tv.volume) >= 0) parts.push(`Volume ${tv.volume}${tv.muted ? " (muted)" : ""}`);
        if (tv.activeInput) parts.push(`Input: ${tv.activeInput}`);
        meta.textContent = parts.join(" · ");
        updatePairUi();
      };

      // Load live pairing/config state if editing an existing TV.
      if (tvId) {
        getSamsungStatus().then((st) => {
          if (closed) return;
          const found = (st?.tvs ?? []).find((t) => t.id === tvId);
          if (found) applyTv(found);
        }).catch(() => {});
      }

      const pollPair = async (name) => {
        if (closed || !pairing) return;
        try {
          const ps = await getSamsungPairStatus();
          if (closed || !pairing) return;
          if (ps.state === "paired") {
            pairing = false;
            paired = true;
            ipPaired = Boolean(ps.ipPaired);
            if (ps.tvId) tvId = ps.tvId;
            if (ps.mac && !macInput.value) macInput.value = ps.mac;
            skipIpBtn.hidden = true;
            updatePairUi();
            setMessage(msg, samsungPairStateText("paired", name), "ok");
            return;
          }
          if (ps.state === "denied" || ps.state === "failed") {
            pairing = false;
            skipIpBtn.hidden = true;
            updatePairUi();
            setMessage(msg, ps.error || samsungPairStateText(ps.state, name), "error");
            return;
          }
          skipIpBtn.hidden = ps.state !== "prompt_ip";
          setMessage(msg, samsungPairStateText(ps.state, name));
          pollTimer = setTimeout(() => pollPair(name), PAIR_POLL_MS);
        } catch (err) {
          pairing = false;
          skipIpBtn.hidden = true;
          updatePairUi();
          setMessage(msg, err.message || "Lost contact with the hub while pairing.", "error");
        }
      };

      pairBtn.addEventListener("click", async () => {
        if (pairing) {
          stopPolling();
          pairing = false;
          skipIpBtn.hidden = true;
          updatePairUi();
          await cancelSamsungPairing().catch(() => {});
          setMessage(msg, "Pairing cancelled.");
          return;
        }
        const spec = readChecked();
        if (!spec) return;
        pairing = true;
        skipIpBtn.hidden = true;
        updatePairUi();
        setMessage(msg, samsungPairStateText("connecting", spec.name));
        try {
          const saved = await saveSamsungTv({ ...(tvId ? { id: tvId } : {}), ...spec });
          if (saved?.tv?.id) tvId = saved.tv.id;
          if (saved?.tv) applyTv(saved.tv);
          const started = await startSamsungPairing({ id: tvId, ...spec });
          if (!started?.ok) throw new Error(started?.error || "Could not start pairing.");
          setMessage(msg, samsungPairStateText(started.state || "prompt_ip", spec.name));
          pollTimer = setTimeout(() => pollPair(spec.name), PAIR_POLL_MS);
        } catch (err) {
          pairing = false;
          updatePairUi();
          setMessage(msg, err.message || "Could not start pairing with the TV.", "error");
        }
      });

      skipIpBtn.addEventListener("click", async () => {
        try {
          const res = await submitSamsungPairing({ skipIpControl: true });
          if (!res?.ok) throw new Error(res?.error || "Could not continue without IP Control.");
          skipIpBtn.hidden = true;
          setMessage(msg, samsungPairStateText(res.state || "prompt_ws", nameInput.value.trim()));
        } catch (err) {
          setMessage(msg, err.message || "Could not continue without IP Control.", "error");
        }
      });

      forgetBtn.addEventListener("click", async () => {
        if (!tvId || busy || pairing) return;
        busy = true;
        updatePairUi();
        try {
          const res = await forgetSamsungTv({ id: tvId });
          if (!res?.ok) throw new Error(res?.error || "Could not forget the TV.");
          paired = false;
          ipPaired = false;
          meta.textContent = "";
          updatePairUi();
          setMessage(msg, "Forgotten. Pair again to reconnect this TV.", "ok");
        } catch (err) {
          setMessage(msg, err.message || "Could not forget the TV.", "error");
        } finally {
          busy = false;
          updatePairUi();
        }
      });

      refreshBtn.addEventListener("click", async () => {
        if (!tvId || busy || pairing) return;
        refreshBtn.disabled = true;
        setMessage(msg, "Refreshing from the TV…");
        try {
          const res = await refreshSamsungTv({ id: tvId });
          if (!res?.ok) throw new Error(res?.error || "Could not refresh from the TV.");
          if (res.tv) applyTv(res.tv);
          setMessage(msg, "Refreshed from the TV.", "ok");
        } catch (err) {
          setMessage(msg, err.message || "Could not refresh from the TV.", "error");
        } finally {
          updatePairUi();
        }
      });

      form.addEventListener("submit", async (event) => {
        event.preventDefault();
        if (busy) return;
        const spec = readChecked();
        if (!spec) return;
        busy = true;
        submit.disabled = true;
        updatePairUi();
        setMessage(msg, editing ? "Saving to the hub…" : "Adding to the hub…");
        try {
          const saved = await saveSamsungTv({ ...(tvId ? { id: tvId } : {}), ...spec });
          if (saved?.tv?.id) tvId = saved.tv.id;
          if (saved?.tv) applyTv(saved.tv);
          if (!tvId) throw new Error("The hub did not return a TV id. Is the Samsung TV plugin installed?");
          await savePluginDevice({
            pluginId: SAMSUNG_PLUGIN_ID,
            typeId: "tv",
            deviceId: tvId,
            name: spec.name,
            values: {
              host: spec.host,
              ...(spec.mac ? { mac: spec.mac } : {}),
            },
          });
          await hub.refreshConfig();
          const savedDevice = hub.devices().find((d) => isSamsungEntry(d.entry) && samsungIdOf(d.entry) === tvId) ?? null;
          close();
          snackbar(editing ? `Saved ${spec.name}` : `Added ${spec.name}`);
          if (savedDevice && onDone) onDone(savedDevice);
        } catch (err) {
          setMessage(msg, err.message || "Could not save Samsung TV.", "error");
        } finally {
          busy = false;
          submit.disabled = false;
          updatePairUi();
        }
      });
    },
  });
}
