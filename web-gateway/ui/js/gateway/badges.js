/* The Devices list badge of a stock network device.

   Device.Transport is a bitmask (1 IR, 32 Bluetooth, 64 IP; upstream PR
   #286). The hub version of devices.js labels a device by its Melodious
   tag, Home Assistant or Bluetooth, and everything else "IR", so a stock
   IP device (a Sony TV's 65, a Roku's 64) reads as IR there. PR #286 gives
   such a device the web app's existing "Network" badge (badge-network).
   This module does the same to the rows devices.js drew, in the same task
   (a MutationObserver runs before the browser paints), looking only at the
   rows in (or around) what was added; every other badge stays as
   devices.js made it. */

import { deviceById } from "../state.js";

const ROW = '#deviceRows a.m-row[href^="#devices/"]';

function fixBadge(row) {
  const badge = row.querySelector(":scope > .badge");
  if (!badge) return;
  const id = decodeURIComponent(row.getAttribute("href").slice("#devices/".length));
  if (!deviceById(id)?.isNetwork || badge.classList.contains("badge-network")) return;
  badge.className = "badge badge-network";
  badge.textContent = "Network";
}

/** The rows a mutation added: rows inside the added nodes, or around them. */
function fixAdded(nodes) {
  const rows = new Set();
  for (const node of nodes) {
    if (node.nodeType !== Node.ELEMENT_NODE || !node.isConnected) continue;
    const around = node.closest(ROW);
    if (around) rows.add(around);
    for (const row of node.querySelectorAll(ROW)) rows.add(row);
  }
  rows.forEach(fixBadge);
}

export function installNetworkBadges() {
  const added = new Set();
  new MutationObserver((records) => {
    const first = added.size === 0;
    for (const record of records) for (const node of record.addedNodes) added.add(node);
    if (!first || added.size === 0) return;
    queueMicrotask(() => {
      const nodes = [...added];
      added.clear();
      fixAdded(nodes);
    });
  }).observe(document.body, { childList: true, subtree: true });
  document.querySelectorAll(ROW).forEach(fixBadge);
}
