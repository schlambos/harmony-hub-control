/* Add a Denon / Marantz receiver or a HEOS player: a device the hub
   controls over the network (the com.melodious.denon plugin — telnet for
   receivers, the HEOS CLI for players), with no IR. One sheet, three
   steps:

     find   found on the network (SSDP probes classify each address as a
            receiver and/or a HEOS player), or an address typed in; for a
            receiver, a note to set Network Control to Always On
     wait   the hub contacts it, reads its inputs or favourites
     name   name it and add it as a hub device (CommitDenonDevices /
            CommitHeosDevices, with its renamed inputs / favourites)

   Closing before the device is added unpairs it again, so the hub never
   keeps a device record in the plugin without a hub device for it. */

import {
  cancelDenonPairing,
  discoverDenon,
  discoverDenonStatus,
  forgetDenon,
  getConfig,
  getDenonPairing,
  saveDenonDevices,
  saveHeosDevices,
  startDenonPairing,
} from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, iconTile, listRow, openSheet, snackbar, spinner } from "../ui/shell.js";
import {
  nameProblem,
  normalizeHost,
  pairingToUndo,
} from "./androidtv-model.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  denonAvrDeviceSet,
  denonFavouritesFromDevice,
  denonHeosDeviceSet,
  denonIdOf,
  denonPairStateText,
  isDenonDevice,
} from "./denon-model.js";

const POLL_MS = 600;

export function openDenonSheet({ onDone } = {}) {
  let step = "find";
  let kind = "avr";
  let found = [];
  let chosen = { host: "", name: "", pid: "" };
  let deviceId = "";
  let pairInfo = null;
  let added = null;
  let saving = null;
  let committed = false;
  let busy = false;
  let timer = null;
  let discTimer = null;
  let closed = false;
  const ids = { host: fieldId("denHost"), name: fieldId("denName") };

  const stopTimer = () => {
    clearTimeout(timer);
    timer = null;
  };
  const stopDiscTimer = () => {
    clearTimeout(discTimer);
    discTimer = null;
  };
  const devicesById = () => new Set(hub.devices().filter((d) => isDenonDevice(d)).map((d) => denonIdOf(d.entry)));
  const undoPairing = (id) => {
    const undo = pairingToUndo(id, { committed, devicesByTv: devicesById() });
    if (undo) forgetDenon({ id: undo }).catch(() => {});
  };

  return openSheet({
    label: "Add a Denon, Marantz or HEOS device",
    onClose: () => {
      closed = true;
      stopTimer();
      stopDiscTimer();
      if (step === "name") {
        if (saving) saving.catch(() => undoPairing(deviceId));
        else undoPairing(deviceId);
      } else if (step === "wait") {
        cancelDenonPairing().then((res) => undoPairing(res?.deviceId ?? ""), () => {});
      }
    },
    render: (content, close) => {

      function draw(message = "", kindOfMsg = "info") {
        if (closed) return;
        if (step === "find") drawFind();
        else if (step === "wait") drawWait();
        else drawName();
        setMessage(content.querySelector("[data-msg]"), message, kindOfMsg);
      }

      function drawFind() {
        const have = devicesById();
        const list = found
          .filter((d) => (d.typeId ?? "avr") === kind && d?.host)
          .map((d) => ({ ...d, added: Boolean(d.paired && have.has(d.paired)) }))
          .sort((a, b) => Number(a.added) - Number(b.added) || String(a.name).localeCompare(String(b.name)));
        const rows = list.map((d) => listRow({
          title: d.name,
          subtitle: d.added ? `${d.host} · already on the hub` : d.host,
          leading: iconTile("speaker", { size: 40 }),
          chevron: !d.added,
          attrs: d.added ? "disabled" : `data-host="${escapeHtml(d.host)}" data-name="${escapeHtml(d.name ?? "")}" data-pid="${escapeHtml(d.pid ?? "")}"`,
        })).join("");
        const isHeos = kind === "heos";
        content.innerHTML = `<div class="m-form">
            <h2 class="sheet-title">Add a Denon, Marantz or HEOS device</h2>
            <div class="m-chips" role="group" aria-label="Device kind">
              <button type="button" class="chip" data-kind="avr" aria-pressed="${kind === "avr"}">AV receiver</button>
              <button type="button" class="chip" data-kind="heos" aria-pressed="${kind === "heos"}">HEOS player</button>
            </div>
            ${isHeos
              ? `<p class="sheet-text">For HEOS speakers and HEOS built into a receiver, on this network. The hub sends transport, volume and mute, and one command per preset and favourite.</p>`
              : `<p class="sheet-text">For Denon and Marantz AV receivers on this network. The hub sends power, inputs, volume, mute, sound modes and Zone 2/3, with no IR.</p>
            <p class="sheet-text">So the receiver can be turned on from standby, set <strong>Network Control</strong> (or <strong>IP Control</strong>) to <strong>Always On</strong> in its network settings.</p>`}
            ${rows ? `<h3 class="m-section">Found on this network</h3><div class="m-list">${rows}</div>` : ""}
            <form data-manual novalidate>
              ${textField({ id: ids.host, label: isHeos ? "HEOS player address" : "Receiver address", placeholder: "192.168.1.40", attrs: 'inputmode="decimal"', hint: "Find it in the receiver's network settings, or your router's device list." })}
              <button type="submit" class="btn btn-tonal btn-block">Connect</button>
            </form>
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          </div>`;
        content.querySelectorAll("[data-kind]").forEach((chip) => chip.addEventListener("click", () => {
          kind = chip.dataset.kind;
          draw();
        }));
        content.querySelectorAll("[data-host]").forEach((row) => row.addEventListener("click", () => pair(row.dataset.host, row.dataset.name, row.dataset.pid)));
        content.querySelector("[data-manual]").addEventListener("submit", (event) => {
          event.preventDefault();
          const host = normalizeHost(content.querySelector(`#${ids.host}`).value);
          if (!host) {
            setMessage(content.querySelector("[data-msg]"), "Type the address as four numbers, such as 192.168.1.40.", "error");
            return;
          }
          pair(host, "", "");
        });
      }

      function drawWait(state = "preparing") {
        content.innerHTML = `<div class="m-form">
            <h2 class="sheet-title">Connecting to ${escapeHtml(chosen.name || chosen.host)}</h2>
            <p class="sheet-text" data-wait>${spinner()} ${escapeHtml(denonPairStateText(state, chosen.name))}</p>
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          </div>`;
      }

      function drawName() {
        const isHeos = kind === "heos";
        const extra = isHeos
          ? (pairInfo?.favourites?.length ? `${pairInfo.favourites.length} favourite${pairInfo.favourites.length === 1 ? "" : "s"} found. ` : "No favourites found (sign the player in to HEOS in the HEOS app to use them). ")
          : (pairInfo?.inputs?.length ? `${pairInfo.inputs.length} inputs found, with this receiver's own names. ` : "");
        content.innerHTML = `<form class="m-form" novalidate>
            <h2 class="sheet-title">Name the ${isHeos ? "HEOS player" : "receiver"}</h2>
            <p class="sheet-text">It's paired. ${escapeHtml(extra)}Add it to the hub as a device, then put it in your activities like any other.</p>
            ${textField({ id: ids.name, label: "Name", value: chosen.name || pairInfo?.name || (isHeos ? "HEOS player" : "Denon receiver"), maxlength: 64 })}
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
            <button type="submit" class="btn btn-filled btn-block">Add ${isHeos ? "HEOS player" : "receiver"}</button>
          </form>`;
        const form = content.querySelector("form");
        const nameInput = form.querySelector(`#${ids.name}`);
        nameInput.select();
        form.addEventListener("submit", async (event) => {
          event.preventDefault();
          if (busy) return;
          const msg = content.querySelector("[data-msg]");
          const name = nameInput.value.trim();
          const problem = nameProblem(name);
          if (problem) {
            setMessage(msg, problem, "error");
            return;
          }
          busy = true;
          form.querySelector("[type=submit]").disabled = true;
          setMessage(msg, "Adding it to the hub…");
          try {
            const config = await getConfig();
            const add = {
              entity: deviceId,
              name,
              ...(pairInfo?.vendor ? { manufacturer: pairInfo.vendor } : {}),
              ...(pairInfo?.model ? { model: pairInfo.model } : {}),
              ...(isHeos
                ? { favourites: denonFavouritesFromDevice(pairInfo) }
                : { inputs: (pairInfo?.inputs ?? []).filter((i) => i?.code && i?.name) }),
            };
            saving = isHeos
              ? saveHeosDevices(denonHeosDeviceSet(config, { add }))
              : saveDenonDevices(denonAvrDeviceSet(config, { add }));
            await saving;
            committed = true;
            await hub.refreshConfig().catch(() => {});
            added = hub.devices().find((d) => isDenonDevice(d) && denonIdOf(d.entry) === deviceId) ?? null;
            const open = content.isConnected;
            close();
            snackbar(`Added ${name}`);
            if (open) onDone?.(added);
          } catch (err) {
            setMessage(msg, err.message || "Adding it failed.", "error");
            form.querySelector("[type=submit]").disabled = false;
          } finally {
            saving = null;
            busy = false;
          }
        });
      }

      async function pollDiscover() {
        stopDiscTimer();
        if (closed || step !== "find") return;
        try {
          const res = await discoverDenonStatus();
          found = res.found ?? [];
          if (step === "find" && !closed) draw();
          if (res.searching) discTimer = setTimeout(pollDiscover, POLL_MS);
        } catch {
          discTimer = setTimeout(pollDiscover, POLL_MS * 3);
        }
      }

      async function loadFound() {
        try {
          const res = await discoverDenon();
          found = res.found ?? [];
          if (step === "find" && !closed) draw();
          if (res.searching) pollDiscover();
        } catch {
          found = [];
        }
      }

      async function pair(host, name, pid) {
        if (busy) return;
        stopTimer();
        chosen = { host, name, pid };
        step = "wait";
        draw();
        try {
          const res = await startDenonPairing({ typeId: kind, host, name, pid });
          if (res.state === "failed") throw new Error(res.error || "Pairing failed.");
          drawWait(res.state);
          poll();
        } catch (err) {
          step = "find";
          draw(err.message || "Pairing failed.", "error");
        }
      }

      async function poll() {
        stopTimer();
        if (closed) return;
        let res;
        try {
          res = await getDenonPairing();
        } catch {
          timer = setTimeout(poll, POLL_MS * 2);
          return;
        }
        if (closed) return;
        if (res.state === "paired") {
          deviceId = res.deviceId ?? "";
          pairInfo = res;
          if (res.name && !chosen.name) chosen.name = res.name;
          step = "name";
          draw();
          return;
        }
        if (res.state === "failed" || res.state === "idle") {
          step = "find";
          draw(res.error || "Pairing stopped. Try again.", "error");
          return;
        }
        if (step === "wait") {
          const line = content.querySelector("[data-wait]");
          if (line) line.innerHTML = `${spinner()} ${escapeHtml(denonPairStateText(res.state, chosen.name))}`;
        }
        timer = setTimeout(poll, POLL_MS);
      }

      draw();
      loadFound();
    },
  });
}
