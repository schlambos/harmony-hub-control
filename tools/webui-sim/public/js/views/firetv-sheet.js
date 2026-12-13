/* Add a Fire TV: an Amazon Fire TV the hub controls over the network (the
   com.melodious.firetv plugin, over ADB with an on-device helper), with no IR.
   One sheet, three steps:

     find   Fire TVs the hub has paired before, or an address typed in; a note
            to turn on ADB debugging in the TV's developer options
     wait   the hub connects and the person accepts the “Allow USB debugging?”
            prompt on the TV
     name   name it and add it as a hub device (CommitFireTvDevices)

   Closing before the device is added unpairs the TV again, so the hub never
   keeps a pairing without a device for it. A pairing a hub device uses is
   never undone. */

import {
  cancelFireTvPairing,
  discoverFireTvs,
  forgetFireTv,
  getConfig,
  getFireTvPairing,
  saveFireTvDevices,
  startFireTvPairing,
} from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, iconTile, listRow, openSheet, snackbar, spinner } from "../ui/shell.js";
import {
  foundList,
  nameProblem,
  normalizeHost,
  pairingToUndo,
} from "./androidtv-model.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  fireTvDeviceSet,
  fireTvIdOf,
  fireTvPairStateText,
  isFireTvEntry,
} from "./firetv-model.js";

const POLL_MS = 600;

export function openFireTvSheet({ onDone } = {}) {
  let step = "find";
  let found = [];
  let chosen = { host: "", name: "" };
  let tvId = "";
  let added = null;
  let saving = null;     // the device save while it runs
  let committed = false; // the save went through: the hub has a device for tvId
  let busy = false;
  let timer = null;
  let closed = false;
  const ids = { host: fieldId("ftvHost"), name: fieldId("ftvName") };

  const stopTimer = () => {
    clearTimeout(timer);
    timer = null;
  };
  const devicesByTv = () => new Set(hub.devices().filter((d) => isFireTvEntry(d.entry)).map((d) => fireTvIdOf(d.entry)));
  // Undo a pairing this sheet made, unless a hub device uses it.
  const undoPairing = (id) => {
    const undo = pairingToUndo(id, { committed, devicesByTv: devicesByTv() });
    if (undo) forgetFireTv({ id: undo }).catch(() => {});
  };

  return openSheet({
    label: "Add a Fire TV",
    onClose: () => {
      closed = true;
      stopTimer();
      if (step === "name") {
        // Closed while saving: decide once the save settles.
        if (saving) saving.catch(() => undoPairing(tvId));
        else undoPairing(tvId);
      } else if (step === "wait") {
        // The hub may have finished pairing since the last poll; the cancel
        // answer names the TV then.
        cancelFireTvPairing().then((res) => undoPairing(res?.tvId ?? ""), () => {});
      }
    },
    render: (content, close) => {

      function draw(message = "", kind = "info") {
        if (closed) return;
        if (step === "find") drawFind();
        else if (step === "wait") drawWait();
        else drawName();
        setMessage(content.querySelector("[data-msg]"), message, kind);
      }

      function drawFind() {
        const list = foundList(found, devicesByTv());
        const rows = list.map((tv) => listRow({
          title: tv.name,
          subtitle: tv.added ? `${tv.host} · already on the hub` : tv.host,
          leading: iconTile("tv", { size: 40 }),
          chevron: !tv.added,
          attrs: tv.added ? "disabled" : `data-host="${escapeHtml(tv.host)}" data-name="${escapeHtml(tv.name)}"`,
        })).join("");
        content.innerHTML = `<div class="m-form">
            <h2 class="sheet-title">Add a Fire TV</h2>
            <p class="sheet-text">For Amazon Fire TVs on this network. The hub turns it on and off and sends every remote key over the network, with no IR.</p>
            <p class="sheet-text">First turn on ADB debugging on the TV: <strong>Settings → My Fire TV → Developer Options → ADB debugging</strong>.</p>
            ${rows ? `<h3 class="m-section">Your Fire TVs</h3><div class="m-list">${rows}</div>` : ""}
            <form data-manual novalidate>
              ${textField({ id: ids.host, label: "Fire TV address", placeholder: "192.168.1.40", attrs: 'inputmode="decimal"', hint: "Find it on the TV: Settings, My Fire TV, About, Network." })}
              <button type="submit" class="btn btn-tonal btn-block">Connect</button>
            </form>
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          </div>`;
        content.querySelectorAll("[data-host]").forEach((row) => row.addEventListener("click", () => pair(row.dataset.host, row.dataset.name)));
        content.querySelector("[data-manual]").addEventListener("submit", (event) => {
          event.preventDefault();
          const host = normalizeHost(content.querySelector(`#${ids.host}`).value);
          if (!host) {
            setMessage(content.querySelector("[data-msg]"), "Type the TV's address as four numbers, such as 192.168.1.40.", "error");
            return;
          }
          pair(host, "");
        });
      }

      function drawWait(state = "connecting") {
        content.innerHTML = `<div class="m-form">
            <h2 class="sheet-title">Pairing with ${escapeHtml(chosen.name || chosen.host)}</h2>
            <p class="sheet-text" data-wait>${spinner()} ${escapeHtml(fireTvPairStateText(state, chosen.name))}</p>
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          </div>`;
      }

      function drawName() {
        content.innerHTML = `<form class="m-form" novalidate>
            <h2 class="sheet-title">Name the Fire TV</h2>
            <p class="sheet-text">It's paired. Add it to the hub as a device, then put it in your activities like any other.</p>
            ${textField({ id: ids.name, label: "Name", value: chosen.name || "Fire TV", maxlength: 64 })}
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
            <button type="submit" class="btn btn-filled btn-block">Add Fire TV</button>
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
          setMessage(msg, "Adding the Fire TV to the hub…");
          try {
            // The hub's own copy of the device list decides what the set is.
            const config = await getConfig();
            saving = saveFireTvDevices(fireTvDeviceSet(config, { add: { entity: tvId, name } }));
            await saving;
            committed = true;
            await hub.refreshConfig().catch(() => {});
            added = hub.devices().find((d) => isFireTvEntry(d.entry) && fireTvIdOf(d.entry) === tvId) ?? null;
            const open = content.isConnected;
            close();
            snackbar(`Added ${name}`);
            if (open) onDone?.(added);
          } catch (err) {
            setMessage(msg, err.message || "Adding the Fire TV failed.", "error");
            form.querySelector("[type=submit]").disabled = false;
          } finally {
            saving = null;
            busy = false;
          }
        });
      }

      async function loadFound() {
        try {
          const res = await discoverFireTvs();
          found = res.found ?? [];
        } catch {
          found = [];
        }
        if (step === "find" && !closed) draw();
      }

      async function pair(host, name) {
        if (busy) return;
        stopTimer();
        chosen = { host, name };
        step = "wait";
        draw();
        try {
          const res = await startFireTvPairing({ host, name });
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
          res = await getFireTvPairing();
        } catch (err) {
          timer = setTimeout(poll, POLL_MS * 2);
          return;
        }
        if (closed) return;
        if (res.state === "paired") {
          tvId = res.tvId;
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
          if (line) line.innerHTML = `${spinner()} ${escapeHtml(fireTvPairStateText(res.state, chosen.name))}`;
        }
        timer = setTimeout(poll, POLL_MS);
      }

      draw();
      loadFound();
    },
  });
}
