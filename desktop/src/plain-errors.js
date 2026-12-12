"use strict";

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Matthew Gibbons (Melodious - LICENSE section 2)
//
// Plain-English explanations for the errors a user can hit while setting
// up or updating a hub. One entry per known failure: what happened in
// plain words, and one concrete next step. The technical text stays in
// the log or behind a details section. The same wording is used in the
// Setup Wizard (wizard/flow.js), install_webui.py and install_webui.ps1;
// desktop/test/plain-errors.test.mjs proves the copies agree.

const PLAIN_ERRORS = [
  {
    key: "tde_gate",
    pattern: /TDE gate|tdeenable|code=203|Firmware download in progress|stuck waiting on Logitech|harmony\.log\?put writer is not ready/i,
    what: "Your hub is stuck waiting on Logitech's servers and local setup did not finish in time.",
    next: "Nothing on the hub was changed. Wait a few minutes, then run setup again later. Keep the hub on its wall adapter while setup runs.",
  },
  {
    key: "rollback_capacity",
    pattern: /BLOCKED_ROLLBACK_CAPACITY|not enough free RAM|enough free memory for a safe update|rollback copies of the files/i,
    what: "The hub does not have enough free memory to make safe copies before updating.",
    next: "Restart the hub, keep it on its wall adapter, then run the installer again. Nothing was changed.",
  },
  {
    key: "capacity_flash",
    pattern: /BLOCKED_CAPACITY|not enough free flash|insufficient free flash/i,
    what: "The hub does not have enough free space on flash for Melodious.",
    next: "Free flash space on the hub, then run the installer again. The installer already removes dead data and keeps only the newest backup of each kind when space is short.",
  },
  {
    key: "config_uncertain",
    pattern: /BLOCKED_CONFIGURATION_UNCERTAINTY/i,
    what: "The hub has no clear Melodious setup to update, so the installer cannot tell what to keep.",
    next: "Pass the numeric Hub ID, or use a clean install, then run the installer again. Nothing was changed.",
  },
  {
    key: "validation",
    pattern: /BLOCKED_VALIDATION_FAILURE|Installer preflight blocked/i,
    what: "A safety check failed before anything was installed.",
    next: "Nothing was changed. Read the technical details in the log, fix the cause, then run the installer again.",
  },
  {
    key: "webui_unreachable",
    pattern: /did not become reachable|Web UI did not|unreachable on port 8080|did not answer[^\n]*8080|8080[^\n]*did not answer/i,
    what: "Melodious was installed, but the hub web app did not answer on port 8080 in time.",
    next: "Wait a minute for the hub to finish restarting on Wi-Fi, then open the web app, or run the installer again. Keep the hub on its wall adapter.",
  },
  {
    key: "ssh_upload_dropped",
    pattern: /link to the hub keeps dropping/i,
    what: "The connection to the hub kept dropping while files were being sent to it.",
    next: "Move the hub closer to the router or use a wired computer, then try again. Nothing changed on the hub.",
  },
  {
    key: "ssh_ended",
    pattern: /ssh exited with (null|\d+)|EPIPE|Broken pipe/i,
    what: "The connection to the hub over SSH ended before the update finished.",
    next: "Keep this computer and the hub on the same network and keep the hub plugged in, then try again. If it keeps happening, check the log and try the installer again.",
  },
  {
    key: "host_key_changed",
    pattern: /REMOTE HOST IDENTIFICATION|SSH host key changed|Host key verification failed/i,
    what: "The hub security key changed since the last connection.",
    next: "If you reset this hub yourself, trust the new key and try again. Otherwise, stop and check that you are connected to your own hub.",
  },
  {
    key: "ssh_key_refused",
    pattern: /Permission denied/i,
    what: "The hub refused the SSH key.",
    next: "Use the SSH key that the installer created for this hub, then try again. The key is in the .ssh folder on this computer.",
  },
  {
    key: "ssh_unreachable",
    pattern: /couldn't reach the hub over SSH|could not resolve|No route to host|Connection refused/i,
    what: "The hub could not be reached over SSH on port 22.",
    next: "Make sure the hub is powered on and on the same network as this computer, then try again.",
  },
  {
    key: "no_ssh_client",
    pattern: /no ssh program|OpenSSH client|ENOENT|ssh\.exe/i,
    what: "This computer has no SSH program.",
    next: "Add the OpenSSH client, then try again. On Windows, add it in Settings under Optional features.",
  },
  {
    key: "no_usb_hid",
    pattern: /No Harmony Hub USB HID|No Harmony Hub[^\n]*USB/i,
    what: "This computer cannot see a Harmony Hub over USB.",
    next: "Use a USB cable that carries data, not a charge-only cable. Plug the hub straight into this computer, not through a monitor or a USB hub. Try another USB port. On Windows, try running the app as administrator.",
  },
  {
    key: "invalid_ssid",
    pattern: /Invalid Wi-Fi SSID|invalid_ssid/i,
    what: "The Wi-Fi network name is not valid.",
    next: "Enter the Wi-Fi network name exactly as it appears on the router, then try again.",
  },
  {
    key: "hub_id",
    pattern: /Invalid Hub ID|Hub ID is required|Hub ID[^\n]*(missing|not found|required)|no Hub ID|hub_id[^\n]*(missing|required|not found)/i,
    what: "The hub has no valid Hub ID, so Melodious cannot address it.",
    next: "Run the root tool again so it writes the Hub ID, or pass the numeric Hub ID that the root tool printed. Do not guess the Hub ID.",
  },
  {
    key: "timeout",
    pattern: /timed out|timeout|didn't finish the update in|did not finish in time/i,
    what: "The update took too long and was stopped.",
    next: "Keep the hub plugged in and this computer on the same network, then try again. The full log for this run is saved on this computer.",
  },
];

/** The plain entry for a raw error or verdict text, or null when unknown. */
function explainPlainError(rawError) {
  const text = String(rawError ?? "");
  if (!text) return null;
  for (const entry of PLAIN_ERRORS) {
    if (entry.pattern.test(text)) return entry;
  }
  return null;
}

/** Plain text for a dialog detail: what happened, next step, then the technical text. */
function plainErrorDetail(rawError) {
  const text = String(rawError ?? "");
  const plain = explainPlainError(text);
  if (!plain) return text;
  return `${plain.what} ${plain.next}\n\nTechnical details: ${text}`;
}

module.exports = { PLAIN_ERRORS, explainPlainError, plainErrorDetail };
