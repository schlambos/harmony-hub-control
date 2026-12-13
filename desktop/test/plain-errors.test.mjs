import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const { PLAIN_ERRORS, explainPlainError, plainErrorDetail } = require("../src/plain-errors.js");
const wizardFlow = require("../src/wizard/flow.js");

const repoRoot = path.join(path.dirname(fileURLToPath(import.meta.url)), "..", "..");

// Every raw string a user could meet today, and the plain key it must map to.
const KNOWN = [
  ["TDE gate stayed closed after marker write attempts", "tde_gate"],
  ["write /etc/tdeenable failed: code=203 error=Firmware download in progress", "tde_gate"],
  ["Mode-3 harmony.log?put writer is not ready over USB (code=203)", "tde_gate"],
  ["BLOCKED_ROLLBACK_CAPACITY - not enough free RAM to hold rollback copies", "rollback_capacity"],
  ["This hub cannot hold the files this update needs to stage, in RAM or on /cache flash, even one file at a time.", "rollback_capacity"],
  ["This hub can't hold this update: it needs about 4200 kB of free memory (1000 kB free) or an unknown amount of /cache flash, even one file at a time.", "rollback_capacity"],
  ["/data/codex/bin/codex_webui alone needs 900000 bytes of RAM (700000 staged + 200000 rollback)", "rollback_capacity"],
  ["this update needs 4200000 bytes of RAM (3000000 staged + 1000000 rollback + 262144 handoff + 4194304 margin; 1048576 usable) or 5000000 bytes of /cache flash", "rollback_capacity"],
  ["The hub doesn't have enough free memory for a safe update (1000 kB free, 5000 kB needed).", "rollback_capacity"],
  ["Not enough free RAM for the staged files and their rollback copies (5000 bytes needed, 1000 usable), so they are staged on /cache flash instead.", "ram_short_staging"],
  ["Neither RAM nor /cache flash can hold all 4 changed files at once, so the install runs in 2 batches.", "batch_install"],
  ["Sending batch 1 of 2 (3 files) to the hub", "batch_install"],
  ["a Logitech firmware update is staged there (/cache/tempOta4.15.600.zip)", "cache_firmware_guard"],
  ["the /cache update check didn't answer (exit 1)", "cache_firmware_guard"],
  ["only 500000 bytes are free there; at least 1048576 are left for the hub's own logs and firmware updates", "cache_space"],
  ["BLOCKED_CAPACITY - not enough free flash: about 900 KB needed, 100 KB free", "capacity_flash"],
  ["The hub doesn't have enough free flash for this update: it is about 44 KB short (97 KB free), even with older backup generations removed.", "capacity_flash"],
  ["BLOCKED_CONFIGURATION_UNCERTAINTY - required configuration state is missing", "config_uncertain"],
  ["BLOCKED_VALIDATION_FAILURE - staging validation failed", "validation"],
  ["Web UI did not become reachable on port 8080 within 60 seconds", "webui_unreachable"],
  ["ssh exited with null", "ssh_ended"],
  ["ssh exited with 255", "ssh_ended"],
  ["write EPIPE", "ssh_ended"],
  ["REMOTE HOST IDENTIFICATION HAS CHANGED", "host_key_changed"],
  ["Permission denied (publickey)", "ssh_key_refused"],
  ["SSH private key path for root login is required", "ssh_key_missing"],
  ["Couldn't reach the hub over SSH (port 22).", "ssh_unreachable"],
  ["spawn ssh ENOENT", "no_ssh_client"],
  ["No Harmony Hub USB HID device (046D:C129) found.", "no_usb_hid"],
  ['{"ok": false, "code": "invalid_ssid", "error": "Invalid Wi-Fi SSID."}', "invalid_ssid"],
  ["Invalid Hub ID 'abc'. Re-run the root tool.", "hub_id"],
  ["Hub ID is required. Re-run the root tool so it writes the handoff file.", "hub_id"],
  ["Couldn't download the Dropbear SSH server from the Melodious release.", "dropbear_download"],
  ["The Dropbear SSH server that was downloaded is not the build Melodious ships (SHA-256 mismatch).", "dropbear_checksum"],
  ["wizard_bridge timed out after 120000 ms", "timeout"],
];

test("every known raw error maps to its plain explanation", () => {
  for (const [raw, key] of KNOWN) {
    const plain = explainPlainError(raw);
    assert.ok(plain, `no plain explanation for: ${raw}`);
    assert.equal(plain.key, key, raw);
    assert.ok(plain.what.length > 0, raw);
    assert.ok(plain.next.length > 0, raw);
  }
});

test("unknown errors stay technical and unchanged", () => {
  assert.equal(explainPlainError("some brand new failure"), null);
  assert.equal(plainErrorDetail("some brand new failure"), "some brand new failure");
  assert.equal(explainPlainError(""), null);
});

test("plain wording has no exclamation marks, em or en dashes, or arrows", () => {
  for (const entry of PLAIN_ERRORS) {
    for (const text of [entry.what, entry.next]) {
      assert.doesNotMatch(text, /!/, `${entry.key}: ${text}`);
      assert.doesNotMatch(text, /[\u2013\u2014]/, `${entry.key}: ${text}`);
      assert.doesNotMatch(text, /\u2192/, `${entry.key}: ${text}`);
    }
  }
});

test("plainErrorDetail leads with the plain text and keeps the technical text after it", () => {
  const raw = "BLOCKED_CAPACITY - not enough free flash: about 900 KB needed";
  const detail = plainErrorDetail(raw);
  const plain = explainPlainError(raw);
  assert.ok(detail.startsWith(plain.what));
  assert.match(detail, /Technical details: BLOCKED_CAPACITY/);
});

// The wizard renderer carries its own copy of the catalog (it is bundled
// as text, not required). Both copies and both installers must keep the
// same what and next wording, or a user sees different words per surface.
test("the wizard, Python installer and PowerShell installer carry the same plain wording", () => {
  const flow = fs.readFileSync(path.join(repoRoot, "desktop/src/wizard/flow.js"), "utf8");
  const python = fs.readFileSync(path.join(repoRoot, "install_webui.py"), "utf8");
  const powershell = fs.readFileSync(path.join(repoRoot, "install_webui.ps1"), "utf8");
  for (const entry of PLAIN_ERRORS) {
    assert.ok(flow.includes(entry.what), `flow.js is missing: ${entry.key} what`);
    assert.ok(flow.includes(entry.next), `flow.js is missing: ${entry.key} next`);
    assert.ok(python.includes(entry.what), `install_webui.py is missing: ${entry.key} what`);
    assert.ok(python.includes(entry.next), `install_webui.py is missing: ${entry.key} next`);
    assert.ok(powershell.includes(entry.what), `install_webui.ps1 is missing: ${entry.key} what`);
    assert.ok(powershell.includes(entry.next), `install_webui.ps1 is missing: ${entry.key} next`);
  }
});

test("the wizard hint shows the plain text and keeps the raw error in technical details", () => {
  const st = wizardFlow.createInitialWizardState();
  st.step = 3;
  st.installChecklistFailedStep = 3;
  st.error = "TDE gate stayed closed after marker write attempts (code=203)";
  const hint = wizardFlow.getInstallErrorHint(st);
  assert.match(hint, /stuck waiting on Logitech's servers/);
  assert.match(hint, /run setup again later/);
  assert.doesNotMatch(hint, /TDE|code=203|harmony\.log/);

  st.error = "No Harmony Hub USB HID device (046D:C129) found.";
  const usbHint = wizardFlow.getInstallErrorHint(st);
  assert.match(usbHint, /charge-only cable/);
  assert.match(usbHint, /straight into this computer/);
  assert.match(usbHint, /as administrator/);

  st.error = "Invalid Wi-Fi SSID.";
  assert.match(wizardFlow.getInstallErrorHint(st), /Wi-Fi network name is not valid/);

  st.error = "SSH private key path for root login is required";
  const keyHint = wizardFlow.getInstallErrorHint(st);
  assert.match(keyHint, /no SSH key for signing in to your hub/);
  assert.match(keyHint, /root step again/);
  assert.doesNotMatch(keyHint, /SSH private key path for root login is required/);

  st.error = "Hub ID is required. Re-run the root tool.";
  assert.match(wizardFlow.getInstallErrorHint(st), /Do not guess the Hub ID/);

  // The raw text still reaches the details panel, just not the headline.
  st.showTechDetails = true;
  st.error = "TDE gate stayed closed after marker write attempts (code=203)";
  const html = wizardFlow.renderWizardPage(st);
  assert.match(html, /TDE gate stayed closed/);
  assert.match(html, /Show technical details|Hide technical details/);
});

test("the wizard keeps step-specific timeout guidance on the USB steps", () => {
  const st = wizardFlow.createInitialWizardState();
  st.step = 3;
  st.flowPath = "fresh";
  st.installChecklistFailedStep = 2;
  st.error = "wizard_bridge timed out after 120000 ms with no progress";
  const hint = wizardFlow.getInstallErrorHint(st);
  assert.match(hint, /finish in time/);
  assert.match(hint, /full log/);
  assert.doesNotMatch(hint, /firmly connected/);
});

test("screen 1 detection errors use the plain explanation when one is known", () => {
  assert.match(
    wizardFlow.screen1ErrorText({ error: "No Harmony Hub USB HID device (046D:C129) found." }),
    /cannot see a Harmony Hub over USB/
  );
  assert.match(
    wizardFlow.screen1ErrorText({ error: "something else" }),
    /Couldn't check your hub right now/
  );
});
