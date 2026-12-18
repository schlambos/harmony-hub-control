/* Add an Xbox: an Xbox One or Series console the hub wakes and checks over
   the network (the com.melodious.xbox plugin). One sheet, three steps:

     find   consoles the hub can see (the Xbox must be on), or an address
            typed in; notes on the Sleep power mode and on using IR for
            everything else
     wait   the hub asks the console who it is and remembers its Live ID
     name   name it and add it as a hub device (CommitXboxDevices)

   Closing before the device is added unpairs the console again, so the hub
   never keeps a pairing without a device for it. A pairing a hub device uses
   is never undone. */

import {
  cancelXboxPairing,
  discoverXboxConsoles,
  forgetXbox,
  getConfig,
  getXboxPairing,
  saveXboxDevices,
  startXboxPairing,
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
  xboxDeviceSet,
  xboxIdOf,
  xboxPairStateText,
  isXboxEntry,
} from "./xbox-model.js";

const POLL_MS = 600;
const SEARCH_TRIES = 10;

export function openXboxSheet({ onDone } = {}) {
  let step = "find";
  let found = [];
  let searching = false;
  let chosen = { host: "", name: "" };
  let consoleId = "";
  let added = null;
  let saving = null;     // the device save while it runs
  let committed = false; // the save went through: the hub has a device for consoleId
  let busy = false;
  let timer = null;
  let closed = false;
  const ids = { host: fieldId("xbHost"), name: fieldId("xbName") };

  const stopTimer = () => {
    clearTimeout(timer);
    timer = null;
  };
  const devicesByConsole = () => new Set(hub.devices().filter((d) => isXboxEntry(d.entry)).map((d) => xboxIdOf(d.entry)));
  // Undo a pairing this sheet made, unless a hub device uses it.
  const undoPairing = (id) => {
    const undo = pairingToUndo(id, { committed, devicesByTv: devicesByConsole() });
    if (undo) forgetXbox({ id: undo }).catch(() => {});
  };

  return openSheet({
    label: "Add an Xbox",
    onClose: () => {
      closed = true;
      stopTimer();
      if (step === "name") {
        // Closed while saving: decide once the save settles.
        if (saving) saving.catch(() => undoPairing(consoleId));
        else undoPairing(consoleId);
      } else if (step === "wait") {
        cancelXboxPairing().then((res) => undoPairing(res?.consoleId ?? ""), () => {});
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
        const list = foundList(found, devicesByConsole());
        const rows = list.map((c) => listRow({
          title: c.name,
          subtitle: c.added ? `${c.host} · already on the hub` : c.host,
          leading: iconTile("sports_esports", { size: 40 }),
          chevron: !c.added,
          attrs: c.added ? "disabled" : `data-host="${escapeHtml(c.host)}" data-name="${escapeHtml(c.name)}"`,
        })).join("");
        content.innerHTML = `<div class="m-form">
            <h2 class="sheet-title">Add an Xbox</h2>
            <p class="sheet-text">For Xbox One and Xbox Series consoles on this network. The hub turns the console <strong>on</strong> over the network and can tell whether it's awake, so activities don't send Power On to a console that's already on.</p>
            <p class="sheet-text">Turn the Xbox on first so the hub can find it. After adding it, set its power mode to <strong>Sleep</strong> (Settings → General → Power options; older consoles call it Instant-on) — in any other mode it cannot be turned on over the network.</p>
            <p class="sheet-text">Turning off over the network isn't available for an Xbox, and neither are the other buttons. Add the Xbox from the device catalog as well and use its IR commands for everything else; use this device for Power On.</p>
            ${searching ? `<p class="sheet-text">${spinner()} Looking for Xbox consoles on this network…</p>` : ""}
            ${rows ? `<h3 class="m-section">Your Xbox consoles</h3><div class="m-list">${rows}</div>` : ""}
            <form data-manual novalidate>
              ${textField({ id: ids.host, label: "Xbox address", placeholder: "192.168.1.40", attrs: 'inputmode="decimal"', hint: "Find it on the Xbox: Settings, General, Network settings." })}
              <button type="submit" class="btn btn-tonal btn-block">Connect</button>
            </form>
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          </div>`;
        content.querySelectorAll("[data-host]").forEach((row) => row.addEventListener("click", () => pair(row.dataset.host, row.dataset.name)));
        content.querySelector("[data-manual]").addEventListener("submit", (event) => {
          event.preventDefault();
          const host = normalizeHost(content.querySelector(`#${ids.host}`).value);
          if (!host) {
            setMessage(content.querySelector("[data-msg]"), "Type the Xbox's address as four numbers, such as 192.168.1.40.", "error");
            return;
          }
          pair(host, "");
        });
      }

      function drawWait(state = "connecting") {
        content.innerHTML = `<div class="m-form">
            <h2 class="sheet-title">Meeting ${escapeHtml(chosen.name || chosen.host)}</h2>
            <p class="sheet-text" data-wait>${spinner()} ${escapeHtml(xboxPairStateText(state, chosen.name))}</p>
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          </div>`;
      }

      function drawName() {
        content.innerHTML = `<form class="m-form" novalidate>
            <h2 class="sheet-title">Name the Xbox</h2>
            <p class="sheet-text">It's paired. Add it to the hub as a device, then put it in your activities like any other. Remember: set the console's power mode to <strong>Sleep</strong> so Power On works over the network, and keep the catalog's IR Xbox device for turning off and every other button.</p>
            ${textField({ id: ids.name, label: "Name", value: chosen.name || "Xbox", maxlength: 64 })}
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
            <button type="submit" class="btn btn-filled btn-block">Add Xbox</button>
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
          setMessage(msg, "Adding the Xbox to the hub…");
          try {
            // The hub's own copy of the device list decides what the set is.
            const config = await getConfig();
            saving = saveXboxDevices(xboxDeviceSet(config, { add: { entity: consoleId, name } }));
            await saving;
            committed = true;
            await hub.refreshConfig().catch(() => {});
            added = hub.devices().find((d) => isXboxEntry(d.entry) && xboxIdOf(d.entry) === consoleId) ?? null;
            const open = content.isConnected;
            close();
            snackbar(`Added ${name}`);
            if (open) onDone?.(added);
          } catch (err) {
            setMessage(msg, err.message || "Adding the Xbox failed.", "error");
            form.querySelector("[type=submit]").disabled = false;
          } finally {
            saving = null;
            busy = false;
          }
        });
      }

      async function loadFound(triesLeft = SEARCH_TRIES) {
        try {
          const res = await discoverXboxConsoles();
          searching = res.searching === true;
          found = res.found ?? [];
        } catch {
          searching = false;
          found = [];
        }
        if (closed || step !== "find") return;
        draw();
        if (searching && triesLeft > 1) {
          timer = setTimeout(() => loadFound(triesLeft - 1), POLL_MS);
        }
      }

      async function pair(host, name) {
        if (busy) return;
        stopTimer();
        chosen = { host, name };
        step = "wait";
        draw();
        try {
          const res = await startXboxPairing({ host, name });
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
          res = await getXboxPairing();
        } catch (err) {
          timer = setTimeout(poll, POLL_MS * 2);
          return;
        }
        if (closed) return;
        if (res.state === "paired") {
          consoleId = res.consoleId;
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
          if (line) line.innerHTML = `${spinner()} ${escapeHtml(xboxPairStateText(res.state, chosen.name))}`;
        }
        timer = setTimeout(poll, POLL_MS);
      }

      draw();
      loadFound();
    },
  });
}
