/* Marks the views' setup controls unavailable through the gateway, in
   the web app's own disabled style (.btn:disabled, .icon-btn:disabled,
   .seg-tab:disabled, .m-menu-item:disabled), with a title that says why.

   The views are served unchanged, so their setup buttons (add a device,
   learn a button, import codes, a device's or command's ⋮ menu, the
   keyboard tab, the setup entries of an activity's ⋮ menu) are still
   drawn; this disables them as they appear (in the same task, before the
   browser paints; only what was added is looked at). A click that still reaches
   one is stopped here, and the transport (js/api.js) refuses every setup
   call as well, so no control silently does nothing. */

import { UNAVAILABLE } from "../api.js";

/** Selectors of controls that need the hub's setup API. */
export const UNAVAILABLE_SELECTORS = [
  '#view-remote .seg-tab[data-mode="keyboard"]',
  '#view-devices [data-act="add-device"]',
  '#view-devices [data-act="learn"]',
  '#view-devices [data-act="import"]',
  '#view-devices [data-act="webos-edit"]',
  '#view-devices [data-act="webos-refresh"]',
  "#view-devices [data-unpair-tv]",
  "#view-devices [data-cmd-menu]",
  // Pairing (upstream #315): "Pair again…" on a device, "Pair…" in the
  // list's "needs pairing" section, "Pair now" in a remote's or device's banner.
  '#view-devices [data-act="pair-again"]',
  "#view-devices [data-pair-device]",
  "#view-remote [data-pairing-pair]",
  "#view-devices [data-pairing-pair]",
  '#appbar [data-act="device-menu"]',
  // Activity ⋮ menu: everything but "Try the buttons" edits the setup.
  '.m-menu [data-menu-item]:not([data-menu-item="try"])',
];

const MARK = "data-gw-unavailable";

const ANY_UNAVAILABLE = UNAVAILABLE_SELECTORS.join(", ");

function disable(el) {
  if (el.hasAttribute(MARK)) return;
  el.setAttribute(MARK, "");
  el.disabled = true;
  el.setAttribute("aria-disabled", "true");
  el.title = UNAVAILABLE;
}

/** Every setup control in root (the document at start, or an added element and what it contains). */
function mark(root) {
  if (root.nodeType === Node.ELEMENT_NODE && root.matches(ANY_UNAVAILABLE)) disable(root);
  root.querySelectorAll(ANY_UNAVAILABLE).forEach(disable);
}

export function installGuard(doc = document) {
  mark(doc);
  // The selectors are matched in the whole document's context, so a control
  // added on its own still matches by its view (#view-devices ...).
  const observer = new MutationObserver((records) => {
    for (const record of records) {
      for (const node of record.addedNodes) {
        if (node.nodeType === Node.ELEMENT_NODE && node.isConnected) mark(node);
      }
    }
  });
  observer.observe(doc.body, { childList: true, subtree: true });
  doc.addEventListener("click", (event) => {
    if (event.target.closest?.(`[${MARK}]`)) {
      event.preventDefault();
      event.stopImmediatePropagation();
    }
  }, true);
  return observer;
}
