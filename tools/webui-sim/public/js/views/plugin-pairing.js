/* Minimal generic pair control used beside plugin-form.js. Manifest copy is
 * always inserted as text, never HTML. */
import * as api from "../api.js";
import { pairingInstruction, pairingView } from "./plugin-pairing-model.js";

function element(tag, text) {
  const node = document.createElement(tag);
  if (text != null) node.textContent = text;
  return node;
}

export function pluginPairing({ pluginId, type, deviceId, getParams, onPaired, onBusy }) {
  const group = element("fieldset");
  group.className = "m-field";
  group.append(element("legend", "Pairing"));
  group.append(element("p", pairingInstruction(type)));
  const status = element("p", "");
  status.className = "list-note";
  status.setAttribute("role", "status");
  const find = element("button", type.pairing?.actionLabel || "Find device");
  find.type = "button";
  find.className = "btn btn-outlined";
  const cancel = element("button", "Cancel pairing");
  cancel.type = "button";
  cancel.className = "btn btn-text";
  cancel.hidden = true;
  group.append(status, find, cancel);

  let timer = null;
  let sessionId = "";
  let busy = false;
  let appliedSession = "";

  function busyChanged() {
    find.disabled = busy;
    cancel.hidden = !busy;
    onBusy?.(busy);
  }

  function stopTimer() {
    if (timer !== null) clearTimeout(timer);
    timer = null;
  }

  function apply(reply) {
    const view = pairingView(reply);
    status.textContent = view.message;
    if (view.ok && view.sessionId && appliedSession !== view.sessionId) {
      appliedSession = view.sessionId;
      onPaired?.(view.values, view);
    }
    if (view.done) {
      busy = false;
      stopTimer();
      busyChanged();
      return false;
    }
    return true;
  }

  async function poll() {
    if (!busy || !sessionId) return;
    try {
      const reply = await api.getPluginPairing(pluginId, sessionId);
      if (apply(reply) && busy) timer = setTimeout(poll, 250);
    } catch (error) {
      status.textContent = error.message || "Pairing failed. Try again.";
      busy = false;
      stopTimer();
      busyChanged();
    }
  }

  find.addEventListener("click", async () => {
    if (busy) return;
    busy = true;
    appliedSession = "";
    status.textContent = "Starting pairing…";
    busyChanged();
    try {
      const params = { typeId: type.id, deviceId, ...getParams() };
      const reply = await api.startPluginPairing(pluginId, params);
      sessionId = reply?.result?.sessionId || "";
      if (!sessionId) throw new Error("The hub did not start a pairing session.");
      if (!apply(reply)) return;
      timer = setTimeout(poll, 250);
    } catch (error) {
      status.textContent = error.message || "Pairing could not start. Try again.";
      busy = false;
      busyChanged();
    }
  });

  cancel.addEventListener("click", async () => {
    stopTimer();
    const current = sessionId;
    sessionId = "";
    busy = false;
    busyChanged();
    status.textContent = "Pairing cancelled.";
    if (current) {
      try {
        await api.cancelPluginPairing(pluginId, current);
      } catch (error) {
        status.textContent = error.message || "Pairing could not be cancelled.";
      }
    }
  });

  busyChanged();
  return {
    node: group,
    isBusy: () => busy,
    cancel: () => cancel.click(),
  };
}
