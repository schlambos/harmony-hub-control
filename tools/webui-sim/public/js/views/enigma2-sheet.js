/* Add an Enigma2 receiver: a Dreambox, VU+ or similar set-top box the hub
   controls over the network through OpenWebif (the com.melodious.enigma2
   plugin), with no IR and nothing installed on the box. One sheet, three
   steps:

     find   receivers the hub has paired before, or an address typed in with
            its port, HTTPS choice and optional OpenWebif login; a note that
            OpenWebif must be on
     wait   "Test connection": the hub reads the receiver's power state
     name   name it and add it as a hub device (CommitEnigma2Devices)

   Closing before the device is added unpairs a receiver this sheet paired,
   so the hub never keeps a pairing without a device for it. A pairing a hub
   device uses is never undone, and a receiver picked from the found list
   (paired earlier) is never undone either. */

import {
  cancelEnigma2Pairing,
  discoverEnigma2Receivers,
  forgetEnigma2Receiver,
  getConfig,
  getEnigma2Pairing,
  saveEnigma2Devices,
  startEnigma2Pairing,
} from "../api.js";
import * as hub from "../state.js";
import { escapeHtml, iconTile, listRow, openSheet, snackbar, spinner } from "../ui/shell.js";
import { nameProblem, pairingToUndo } from "./androidtv-model.js";
import { fieldId, setMessage, textField } from "./device-sheets.js";
import {
  enigma2DeviceSet,
  enigma2IdOf,
  enigma2PairStateText,
  enigma2PortFor,
  isEnigma2Entry,
  normalizeEnigma2Host,
} from "./enigma2-model.js";

const POLL_MS = 600;

export function openEnigma2Sheet({ onDone } = {}) {
  let step = "find";
  let found = [];
  let chosen = { host: "", port: 80, https: false, username: "", password: "", name: "" };
  let boxId = "";
  let madePairing = false;
  let added = null;
  let saving = null;     // the device save while it runs
  let committed = false; // the save went through: the hub has a device for boxId
  let busy = false;
  let timer = null;
  let closed = false;
  const ids = {
    host: fieldId("e2Host"), port: fieldId("e2Port"), https: fieldId("e2Https"),
    username: fieldId("e2User"), password: fieldId("e2Pass"), name: fieldId("e2Name"),
  };

  const stopTimer = () => {
    clearTimeout(timer);
    timer = null;
  };
  const devicesByBox = () => new Set(hub.devices().filter((d) => isEnigma2Entry(d.entry)).map((d) => enigma2IdOf(d.entry)));
  // Undo a pairing this sheet made, unless a hub device uses it.
  const undoPairing = (id) => {
    if (!madePairing) return;
    const undo = pairingToUndo(id, { committed, devicesByTv: devicesByBox() });
    if (undo) forgetEnigma2Receiver({ id: undo }).catch(() => {});
  };

  return openSheet({
    label: "Add an Enigma2 receiver",
    onClose: () => {
      closed = true;
      stopTimer();
      if (step === "name") {
        // Closed while saving: decide once the save settles.
        if (saving) saving.catch(() => undoPairing(boxId));
        else undoPairing(boxId);
      } else if (step === "wait") {
        // The hub may have finished the test since the last poll; the cancel
        // answer names the receiver then.
        cancelEnigma2Pairing().then((res) => undoPairing(res?.boxId ?? ""), () => {});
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
        const known = devicesByBox();
        const rows = found.filter((b) => b.host).map((b) => ({
          name: String(b.name || b.host),
          host: String(b.host),
          paired: b.paired ? String(b.paired) : "",
          added: Boolean(b.paired && known.has(String(b.paired))),
        })).sort((a, b) => Number(a.added) - Number(b.added) || a.name.localeCompare(b.name))
          .map((b) => listRow({
            title: b.name,
            subtitle: b.added ? `${b.host} · already on the hub` : b.host,
            leading: iconTile("tv", { size: 40 }),
            chevron: !b.added,
            attrs: b.added || !b.paired ? "disabled" : `data-box="${escapeHtml(b.paired)}" data-name="${escapeHtml(b.name)}" data-host="${escapeHtml(b.host)}"`,
          })).join("");
        content.innerHTML = `<div class="m-form">
            <h2 class="sheet-title">Add an Enigma2 receiver</h2>
            <p class="sheet-text">For Dreambox, VU+ and other receivers running Enigma2 on this network. The hub turns it on and off and sends every remote key over the network, with no IR.</p>
            <p class="sheet-text">First make sure <strong>OpenWebif</strong> is on on the receiver (usually under Plugins). The hub only talks to the receiver's own web interface; nothing is installed on it.</p>
            ${rows ? `<h3 class="m-section">Your receivers</h3><div class="m-list">${rows}</div>` : ""}
            <form data-manual novalidate>
              ${textField({ id: ids.host, label: "Receiver address or hostname", placeholder: "192.168.1.40", hint: "Find it in the receiver's network settings, or use its hostname." })}
              ${textField({ id: ids.port, label: "Port", placeholder: "80", attrs: 'inputmode="numeric"' })}
              <div class="m-field">
                <label for="${ids.https}">Use HTTPS</label>
                <input id="${ids.https}" type="checkbox" role="switch" class="m-switch">
                <p class="m-field-hint">Usually off, port 80. Turn it on only if the receiver's web interface uses HTTPS (port 443); its self-signed certificate is accepted.</p>
              </div>
              ${textField({ id: ids.username, label: "Username (only if the receiver asks for one)", placeholder: "root" })}
              ${textField({ id: ids.password, label: "Password", attrs: 'type="password" autocomplete="off"' })}
              <button type="submit" class="btn btn-tonal btn-block">Test connection</button>
            </form>
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          </div>`;
        content.querySelectorAll("[data-box]").forEach((row) => row.addEventListener("click", () => {
          // Already paired and tested earlier: go straight to naming it.
          boxId = row.dataset.box;
          madePairing = false;
          chosen = { name: row.dataset.name, host: row.dataset.host };
          step = "name";
          draw();
        }));
        content.querySelector("[data-manual]").addEventListener("submit", (event) => {
          event.preventDefault();
          const host = normalizeEnigma2Host(content.querySelector(`#${ids.host}`).value);
          if (!host) {
            setMessage(content.querySelector("[data-msg]"), "Type the receiver's address or hostname, such as 192.168.1.40 or dreambox.lan.", "error");
            return;
          }
          const https = content.querySelector(`#${ids.https}`).checked;
          const port = enigma2PortFor(https, content.querySelector(`#${ids.port}`).value);
          if (port === null) {
            setMessage(content.querySelector("[data-msg]"), "The port must be a number between 1 and 65535.", "error");
            return;
          }
          pair({
            host, port, https,
            username: content.querySelector(`#${ids.username}`).value.trim(),
            password: content.querySelector(`#${ids.password}`).value,
            name: "",
          });
        });
      }

      function drawWait(state = "connecting") {
        content.innerHTML = `<div class="m-form">
            <h2 class="sheet-title">Testing the connection to ${escapeHtml(chosen.name || chosen.host)}</h2>
            <p class="sheet-text" data-wait>${spinner()} ${escapeHtml(enigma2PairStateText(state, chosen.name))}</p>
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
          </div>`;
      }

      function drawName() {
        content.innerHTML = `<form class="m-form" novalidate>
            <h2 class="sheet-title">Name the receiver</h2>
            <p class="sheet-text">It answered. Add it to the hub as a device, then put it in your activities like any other.</p>
            ${textField({ id: ids.name, label: "Name", value: chosen.name || "Enigma2 receiver", maxlength: 64 })}
            <p class="form-msg" data-msg role="status" aria-live="polite"></p>
            <button type="submit" class="btn btn-filled btn-block">Add receiver</button>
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
          setMessage(msg, "Adding the receiver to the hub…");
          try {
            // The hub's own copy of the device list decides what the set is.
            const config = await getConfig();
            saving = saveEnigma2Devices(enigma2DeviceSet(config, { add: { entity: boxId, name } }));
            await saving;
            committed = true;
            await hub.refreshConfig().catch(() => {});
            added = hub.devices().find((d) => isEnigma2Entry(d.entry) && enigma2IdOf(d.entry) === boxId) ?? null;
            const open = content.isConnected;
            close();
            snackbar(`Added ${name}`);
            if (open) onDone?.(added);
          } catch (err) {
            setMessage(msg, err.message || "Adding the receiver failed.", "error");
            form.querySelector("[type=submit]").disabled = false;
          } finally {
            saving = null;
            busy = false;
          }
        });
      }

      async function loadFound() {
        try {
          const res = await discoverEnigma2Receivers();
          found = res.found ?? [];
        } catch {
          found = [];
        }
        if (step === "find" && !closed) draw();
      }

      async function pair(settings) {
        if (busy) return;
        stopTimer();
        chosen = settings;
        madePairing = true;
        step = "wait";
        draw();
        try {
          const res = await startEnigma2Pairing(settings);
          if (res.state === "failed") throw new Error(res.error || "The connection test failed.");
          drawWait(res.state);
          poll();
        } catch (err) {
          step = "find";
          draw(err.message || "The connection test failed.", "error");
        }
      }

      async function poll() {
        stopTimer();
        if (closed) return;
        let res;
        try {
          res = await getEnigma2Pairing();
        } catch (err) {
          timer = setTimeout(poll, POLL_MS * 2);
          return;
        }
        if (closed) return;
        if (res.state === "paired") {
          boxId = res.boxId;
          step = "name";
          draw();
          return;
        }
        if (res.state === "failed" || res.state === "idle") {
          step = "find";
          draw(res.error || "The connection test stopped. Try again.", "error");
          return;
        }
        if (step === "wait") {
          const line = content.querySelector("[data-wait]");
          if (line) line.innerHTML = `${spinner()} ${escapeHtml(enigma2PairStateText(res.state, chosen.name))}`;
        }
        timer = setTimeout(poll, POLL_MS);
      }

      draw();
      loadFound();
    },
  });
}
