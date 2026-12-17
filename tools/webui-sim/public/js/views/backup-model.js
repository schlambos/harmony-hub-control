/* Backup page model: the /export/* surface of the hub plus a client-side
   preflight for POST /import. The validator mirrors the hub-side check
   (payload/source/codex_webui.c: validate_import_payload) closely enough
   that the browser rejects malformed payloads before they are uploaded;
   the hub remains the authority and its reply is always shown verbatim.
   Pure data logic — no DOM, no network — unit-testable under node:test. */

import { serializeForm } from "../setup-parsers.js";
import { MAX_ACTIVITIES, isRestrictableId, normalizeWindows } from "./restrictions-model.js";

/* Mirrors #define MAX_REQUEST_BODY (1024 * 1024) in codex_webui.c: the
   whole form-urlencoded body (target + URL-encoded payload) must fit.
   Larger bodies are truncated server-side and the import is rejected. The
   raw path (POST /api/import) sends the backup as it is, so it only has to
   fit MAX_IMPORT_BODY. */
export const MAX_REQUEST_BODY = 1024 * 1024;
export const MAX_IMPORT_BODY = 2 * 1024 * 1024;

/* The targets the raw path takes: every one but Wi-Fi and the cloud blocker,
   whose payloads are not JSON and stay on the form route. */
export function rawImportTarget(target) {
  return target !== "wifi" && target !== "cloud" && (target === "bundle" || RESOURCES.some((r) => r.target === target));
}

/* Start warning as the encoded request approaches the limit. */
export const REQUEST_WARN_BYTES = 900 * 1024;

/* The eleven resource/settings files the hub owns, in the order the legacy
   /import target select lists them. kind mirrors which automatic backup
   the hub takes on import (backup_resources vs backup_settings). */
export const RESOURCES = [
  { target: "devices", file: "DeviceList.json", kind: "resource", secret: false, desc: "Paired devices and learned buttons" },
  { target: "functions", file: "FunctionList.json", kind: "resource", secret: false, desc: "Command-to-function maps" },
  { target: "protocols", file: "ProtocolList.json", kind: "resource", secret: false, desc: "IR protocol definitions" },
  { target: "activities", file: "ActivityList.json", kind: "resource", secret: false, desc: "Activities and roles" },
  { target: "maps", file: "MapList.json", kind: "resource", secret: false, desc: "Remote button maps" },
  { target: "automation", file: "AutomationConfig.json", kind: "resource", secret: false, desc: "Automation settings" },
  { target: "mqtt", file: "mqtt-config.json", kind: "settings", secret: true, desc: "Broker settings, including password" },
  { target: "wifi", file: "wpa_supplicant.conf", kind: "settings", secret: true, desc: "Network credentials (PSK)" },
  { target: "cloud", file: "cloud-blocker.conf", kind: "settings", secret: false, desc: "Logitech cloud blocker flag" },
  { target: "bluetooth", file: "bt-devices.json", kind: "settings", secret: false, desc: "Paired Bluetooth devices" },
  { target: "restrictions", file: "activity-restrictions.json", kind: "settings", secret: false, desc: "When activities can't be started" },
];

/* File keys embedded by send_bundle_download(), in emission order. v3 adds
   the groups below the first eleven (they are one line each in the list). */
export const BUNDLE_FILES = [
  { name: "DeviceList.json", secret: false },
  { name: "FunctionList.json", secret: false },
  { name: "ProtocolList.json", secret: false },
  { name: "ActivityList.json", secret: false },
  { name: "MapList.json", secret: false },
  { name: "AutomationConfig.json", secret: false },
  { name: "mqtt-config.json", secret: true },
  { name: "wpa_supplicant.conf", secret: true },
  { name: "bt-devices.json", secret: false },
  { name: "activity-restrictions.json", secret: false },
  { name: "cloud-blocker.conf", secret: false },
  { name: "timezone.conf and ntp_servers.conf", secret: false },
  { name: "two_screen.conf and multi_remote.conf", secret: false },
  { name: "bthid_target and bthid_profile (Bluetooth keyboard target, same-hub only)", secret: false },
  { name: "usb_eth.conf (wired Ethernet settings, same-hub only)", secret: false },
  { name: "resources/ (remote settings, favourites, capabilities, backgrounds)", secret: false },
  { name: "androidtv/ (paired Android/Google TVs, same-hub only)", secret: true },
  { name: "webos/ (paired LG webOS TVs, same-hub only)", secret: true },
  { name: "account/ (Logitech-era account files)", secret: true },
];

/* Mirrors import_label_for_target() in codex_webui.c. */
export const IMPORT_LABELS = {
  bundle: "backup bundle",
  devices: "DeviceList.json",
  functions: "FunctionList.json",
  protocols: "ProtocolList.json",
  activities: "ActivityList.json",
  maps: "MapList.json",
  automation: "AutomationConfig.json",
  mqtt: "MQTT config",
  wifi: "Wi-Fi config",
  cloud: "cloud blocker setting",
  bluetooth: "Bluetooth devices",
  restrictions: "time restrictions",
};

/* The hub's cloud_value_known() also accepts disable values (0/off/false/
   disabled/allow/allowed), but this page deliberately only ever enables
   the blocker — a restore must never reopen cloud egress. */
export const CLOUD_ENABLE_VALUES = ["1", "on", "true", "enabled"];

/* The hub's cloud_value_known() accepts these disable tokens; a bundle
   embedding any of them would silently flip the blocker off via
   save_cloud_blocker(cloud_value_enabled(...)) -> "0". The client
   preflight rejects them so the upload never reaches the hub. */
export const CLOUD_DISABLE_VALUES = ["0", "off", "false", "disabled", "allow", "allowed"];

/* Targets that write /data/resources and need the engine to load them:
   the hub refuses them (503) until GET /api/config-ready says ready, because
   a resource file written before the hub's blank-hub check has no index entry
   and the engine then boots without an account (codex_webui.c:
   import_target_needs_ready_hub). The settings targets are always allowed. */
export const READY_TARGETS = new Set(["bundle", "devices", "functions", "protocols", "activities", "maps", "automation"]);

/* What the restore button should do for `target` given the last
   /api/config-ready answer (null while it is still unknown, or an Error when
   the probe failed) and whether the person chose to restore without waiting.
   locked: keep the restore disabled; message: why; canOverride: offer
   "Restore without waiting" (the hub answered and is not ready); force: send
   force=1, which the hub needs to take a restore before it is ready. */
export function importReadiness(target, state, { override = false } = {}) {
  const open = { locked: false, message: "", canOverride: false, force: false };
  if (!READY_TARGETS.has(target)) return open;
  if (state === null || state === undefined) {
    return { ...open, locked: true, message: "Checking whether the hub is ready to restore…" };
  }
  if (state instanceof Error || state.ready) return open;
  const base = String(state.message || "The hub is still starting up.");
  if (override) {
    return {
      locked: false,
      message: `${base} You chose to restore without waiting: do that only if the hub can't become ready.`,
      canOverride: true,
      force: true,
    };
  }
  return {
    locked: true,
    message: `${base} The restore unlocks by itself when the hub is ready.`,
    canOverride: true,
    force: false,
  };
}

/* Delay before the next readiness poll: every 3 s for the first minute, then
   every 10 s, so a hub that never becomes ready isn't asked forever at the
   fast rate (each request is a fork on a 30 MB hub). */
export const READY_POLL_FAST_MS = 3000;
export const READY_POLL_SLOW_MS = 10000;
export const READY_POLL_FAST_COUNT = 20;
export function readyPollDelay(attempt) {
  return attempt < READY_POLL_FAST_COUNT ? READY_POLL_FAST_MS : READY_POLL_SLOW_MS;
}

/* Said first in the restore guard when the person restores without waiting. */
export const FORCE_CONSEQUENCE =
  "The hub isn't ready to load a restore. Use this only when it can't become ready, for example " +
  "when its engine or activity plugin won't start. On a hub that is still preparing its first " +
  "start, a restore now can leave every device failing until the hub's resource files are cleared " +
  "and the backup is restored again.";

export function resourceByTarget(target) {
  return RESOURCES.find((r) => r.target === target) ?? null;
}

export function exportHref(target) {
  return `/export/${target}`;
}

const encoder = new TextEncoder();

export function utf8ByteLength(text) {
  return encoder.encode(String(text ?? "")).length;
}

export function formatBytes(bytes) {
  const n = Number(bytes) || 0;
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

/* Exact byte size of the body postHubForm("/import", { target, payload })
   sends — same URLSearchParams serializer as the transport layer. */
export function encodedImportSize(target, payload) {
  return utf8ByteLength(serializeForm({ target, payload: String(payload ?? "") }).toString());
}

/* Mirrors looks_like_json_object(): first non-space char is "{", last
   non-space char is "}". */
function looksLikeJsonObject(text) {
  const t = String(text).trim();
  return t.startsWith("{") && t.endsWith("}");
}

/* Mirrors cloud_value_enabled/cloud_value_known token handling: leading
   whitespace is skipped, the first token is lowercased, the rest ignored. */
function firstToken(text) {
  const match = String(text).trim().match(/^\S+/);
  return match ? match[0].toLowerCase() : "";
}

/* Mirrors json_string() in codex_webui.c: finds "key", skips to the first
   '"' after the ':', and copies until the closing '"' (handling \n, \t, and
   escaped quotes). Returns "" when the key is absent or the value is not a
   JSON string — exactly the hub's behavior, so the client preflight sees
   the same cloud-blocker.conf value the hub would extract and save. */
function bundleExtractString(bundle, key) {
  const needle = `"${key}"`;
  const start = String(bundle).indexOf(needle);
  if (start < 0) return "";
  let p = bundle.indexOf(":", start + needle.length);
  if (p < 0) return "";
  p += 1;
  while (p < bundle.length && /\s/.test(bundle[p])) p++;
  if (bundle[p] === "{" || bundle[p] === "[") {
    try {
      const parsed = JSON.parse(bundle);
      const files = parsed.files && typeof parsed.files === "object" ? parsed.files : parsed;
      const value = files[key];
      return value && typeof value === "object" ? JSON.stringify(value) : "";
    } catch {
      return "";
    }
  }
  if (bundle[p] !== '"') return "";
  p += 1;
  let out = "";
  while (p < bundle.length && bundle[p] !== '"') {
    if (bundle[p] === "\\" && p + 1 < bundle.length) {
      p += 1;
      if (bundle[p] === "n") out += "\n";
      else if (bundle[p] === "t") out += "\t";
      else out += bundle[p];
    } else {
      out += bundle[p];
    }
    p += 1;
  }
  return out;
}

/* A bundle embeds cloud-blocker.conf. The hub's handle_import_bundle only
   writes the blocker when the trimmed value is non-empty, and otherwise
   leaves the current state untouched — so an absent/empty cloud key is
   safe. But any non-empty value reaches cloud_value_known (which accepts
   disable tokens) and then save_cloud_blocker(cloud_value_enabled(...)),
   which writes "0" for a disable token. This guard rejects disable
   tokens up front so a bundle restore can never reopen cloud egress. */
function validateBundleCloudBlocker(text) {
  const cloud = bundleExtractString(text, "cloud-blocker.conf");
  const token = firstToken(cloud);
  if (!token) return { ok: true };
  if (CLOUD_ENABLE_VALUES.includes(token)) return { ok: true };
  if (CLOUD_DISABLE_VALUES.includes(token)) {
    return fail(
      "Bundle embeds a cloud-blocker.conf value that would disable the blocker " +
        `("${token}"). The cloud blocker cannot be disabled through a restore — ` +
        "remove the cloud-blocker.conf key or set it to 1, on, true, or enabled.",
    );
  }
  return fail(
    `Bundle embeds an unknown cloud-blocker.conf value ("${token}"). ` +
      "Use 1, on, true, or enabled, or omit cloud-blocker.conf to keep the current state.",
  );
}

const JSON_OBJECT_ONLY = new Set(["automation"]);
const REQUIRED_KEYS = {
  devices: ["\"DevicesWithFeatures\""],
  functions: ["\"FunctionMaps\""],
  protocols: ["\"Protocols\""],
  activities: ["\"Activities\""],
  maps: ["\"ButtonMaps\""],
  mqtt: ["\"broker\"", "\"baseTopic\""],
};

const KEY_MESSAGES = {
  devices: "DeviceList import must contain DevicesWithFeatures.",
  functions: "FunctionList import must contain FunctionMaps.",
  protocols: "ProtocolList import must contain Protocols.",
  activities: "ActivityList import must contain Activities.",
  maps: "MapList import must contain ButtonMaps.",
  mqtt: "MQTT import must contain broker and baseTopic.",
};

function fail(message) {
  return { ok: false, message };
}

/* Mirrors parse_restrictions(strict) in codex_webui.c: every activity id is
   digits and listed once, every time is valid, at most MAX_ACTIVITIES. */
function validateRestrictions(text) {
  let parsed;
  try {
    parsed = JSON.parse(text);
  } catch {
    return fail("Time restrictions import must be a JSON object.");
  }
  const activities = parsed && typeof parsed === "object" && !Array.isArray(parsed) ? parsed.activities : null;
  if (!activities || typeof activities !== "object" || Array.isArray(activities)) {
    return fail("Time restrictions import must contain an activities object.");
  }
  // JSON.parse keeps only the last of a repeated key; the hub refuses repeats.
  const ids = Object.keys(activities);
  if (ids.filter((id) => (activities[id] ?? []).length).length > MAX_ACTIVITIES) {
    return fail(`Up to ${MAX_ACTIVITIES} activities can have time restrictions.`);
  }
  for (const id of ids) {
    if (!isRestrictableId(id)) return fail("Time restrictions import has an activity id that isn't digits.");
    const { error } = normalizeWindows(activities[id]);
    if (error) return fail(`Activity ${id}: ${error}`);
  }
  return { ok: true };
}

/* A bundle's activity-restrictions.json, when it has one, as the hub reads it. */
function validateBundleRestrictions(text) {
  const restrictions = bundleExtractString(text, "activity-restrictions.json");
  return restrictions ? validateRestrictions(restrictions) : { ok: true };
}

/** Client mirror of validate_import_payload(target, payload) in
    codex_webui.c, with one deliberate tightening: cloud accepts only
    enable values. Returns { ok: true } or { ok: false, message }. */
export function validateImportPayload(target, payload) {
  const text = String(payload ?? "").trim();
  if (!text) return fail("Import payload is empty.");

  if (target === "bundle") {
    if (
      looksLikeJsonObject(text) &&
      (text.includes("harmony-owner-bundle-v1") || text.includes("harmony-owner-bundle-v2") ||
        text.includes("harmony-owner-bundle-v3")) &&
      text.includes("\"DeviceList.json\"")
    ) {
      const cloud = validateBundleCloudBlocker(text);
      return cloud.ok ? validateBundleRestrictions(text) : cloud;
    }
    return fail("Bundle import must be a harmony-owner-bundle-v1, v2 or v3 JSON export.");
  }

  if (target === "wifi") {
    if (text.includes("network={") && text.includes("ssid=")) return { ok: true };
    return fail("Wi-Fi import must look like a wpa_supplicant config with a network block and ssid.");
  }

  if (target === "cloud") {
    if (CLOUD_ENABLE_VALUES.includes(firstToken(text))) return { ok: true };
    return fail("This page only enables the cloud blocker: paste 1, on, true, or enabled. Disabling the blocker is not offered here.");
  }

  if (target === "bluetooth") {
    if (looksLikeJsonObject(text) && text.includes("\"devices\"")) return { ok: true };
    return fail("Bluetooth devices import must be a JSON object with a devices list.");
  }

  if (target === "restrictions") return validateRestrictions(text);

  if (!(target in IMPORT_LABELS)) return fail(`Unknown import target "${target}".`);

  if (!looksLikeJsonObject(text)) {
    return fail(`${IMPORT_LABELS[target]} import must be a JSON object.`);
  }
  if (JSON_OBJECT_ONLY.has(target)) return { ok: true };

  const required = REQUIRED_KEYS[target] ?? [];
  for (const key of required) {
    if (!text.includes(key)) return fail(KEY_MESSAGES[target]);
  }
  return { ok: true };
}

/* What a bundle restore will do on this hub, for the Restore screen. `bundleText`
   is the pasted bundle; `hubId` this hub's id ("" when it can't be read).
   relation: "same-hub" | "other-hub" | "unknown" (an older backup, or no hub
   id to compare). Mirrors bundle_restore() in codex_webui.c; the hub's answer
   after the restore is the record of what it really did. */
export function describeRestore(bundleText, hubId, { accounts = false, devicesOnly = false } = {}) {
  let parsed;
  try {
    parsed = JSON.parse(String(bundleText ?? ""));
  } catch {
    return null;
  }
  if (!parsed || typeof parsed !== "object") return null;
  const files = parsed.files && typeof parsed.files === "object" ? parsed.files : parsed;
  const has = (key) => {
    const value = files[key];
    return (typeof value === "string" && value.length > 0) || (value !== null && typeof value === "object");
  };
  const sourceId = String(parsed.source?.hubId ?? "");
  const relation = sourceId && hubId ? (sourceId === String(hubId) ? "same-hub" : "other-hub") : "unknown";
  const hasAccountFiles = ["account/Context.json", "account/preferences", "account/statedigest", "account/policymgr.json"].some(has);
  /* Exported with web sign-in off: the hub leaves the account files out and
     marks the bundle, so the restore can name them instead of lacking them
     silently. A bundle that carries the files anyway ignores the marker. */
  const accountFilesOmitted = !hasAccountFiles && parsed.accountFiles === "omitted-signin-off";
  const version = Number(parsed.formatVersion) || (/-v3$/.test(String(parsed.format)) ? 3 : /-v2$/.test(String(parsed.format)) ? 2 : 1);
  const restore = [];
  const skip = [];
  if (devicesOnly) {
    restore.push("Devices, functions and protocols");
    skip.push("Everything else: activities, button maps, settings, Wi-Fi, Bluetooth, account files");
    if (accountFilesOmitted) skip.push("Logitech account files (not in this backup)");
    return { relation, version, sourceId, hasAccountFiles, accountFilesOmitted, restore, skip };
  }
  restore.push("Devices, functions, protocols, activities, button maps, automation, MQTT");
  if (relation === "other-hub") {
    skip.push("Wi-Fi: this hub keeps its own network");
    if (has("bt-devices.json")) skip.push("Bluetooth devices: pairings do not transfer between hubs");
  } else {
    restore.push("Wi-Fi");
    if (has("bt-devices.json")) restore.push("Bluetooth devices");
  }
  const extras = [];
  if (has("timezone.conf")) extras.push("time zone");
  if (has("ntp_servers.conf")) extras.push("NTP servers");
  if (has("two_screen.conf") || has("multi_remote.conf")) extras.push("two-screen and multi-remote settings");
  if (Object.keys(files).some((k) => k.startsWith("resources/"))) extras.push("remote settings, favourites and backgrounds");
  if (extras.length) restore.push(extras.join(", ").replace(/^./, (c) => c.toUpperCase()));
  /* Same-hub-only settings: the Bluetooth keyboard target, the wired Ethernet
     settings and the paired network TVs belong to the hub the backup was
     taken on. Another hub skips each present one (the hub lists them); a
     backup that does not say which hub it came from skips them too, when it
     carries them at all. The hub stays the authority on each member's shape. */
  const sameHubOnly = [
    [has("bthid_target") || has("bthid_profile"), "Bluetooth keyboard target"],
    [has("usb_eth.conf"), "Wired Ethernet settings"],
    [Object.keys(files).some((k) => k.startsWith("androidtv/") && has(k)), "Android TV pairings"],
    [Object.keys(files).some((k) => k.startsWith("webos/") && has(k)), "webOS TV pairings"],
  ];
  for (const [present, label] of sameHubOnly) {
    if (!present) continue;
    if (relation === "same-hub") restore.push(label);
    else if (relation === "other-hub") skip.push(`${label} belongs to the other hub`);
    else skip.push(`${label} (only restored on the hub it was taken from)`);
  }
  /* Extra files the export left out (past the 128 cap, too large, symlinks),
     named at the top level so the drop is not silent here either. */
  if (Array.isArray(parsed.exportSkipped)) {
    for (const name of parsed.exportSkipped) {
      if (typeof name === "string" && name) skip.push(`${name} (left out of the backup when it was taken)`);
    }
  }
  if (hasAccountFiles) {
    if (relation === "same-hub") restore.push("Logitech account files");
    else if (accounts) restore.push("Logitech account files (this hub keeps its own id; policymgr.json comes with them)");
    else skip.push("Logitech account files (tick the box below to bring them)");
  } else if (accountFilesOmitted) {
    skip.push("Logitech account files (not in this backup)");
  }
  return { relation, version, sourceId, hasAccountFiles, accountFilesOmitted, restore, skip };
}

/** Full client preflight for a restore: shape + encoded request size.
    Returns { valid, level: "ok"|"warn"|"error", message, payloadBytes,
    requestBytes }. level drives the notice color in the view. */
export function preflightImport(target, payload, { raw: rawPath = false } = {}) {
  const raw = String(payload ?? "");
  const payloadBytes = utf8ByteLength(raw.trim());
  /* The raw path sends the payload as it is; the form path URL-encodes it. */
  const requestBytes = rawPath ? payloadBytes : encodedImportSize(target, raw);
  const limit = rawPath ? MAX_IMPORT_BODY : MAX_REQUEST_BODY;
  const limitName = rawPath ? "2 MiB" : "1 MiB";
  const sizeNote = `Request size ${formatBytes(requestBytes)} of the ${limitName} limit.`;

  const shape = validateImportPayload(target, raw);
  if (!shape.ok) {
    return { valid: false, level: "error", message: shape.message, payloadBytes, requestBytes };
  }
  if (requestBytes > limit) {
    return {
      valid: false,
      level: "error",
      message: `${rawPath ? "The backup" : "Encoded request"} would be ${formatBytes(requestBytes)} — over the hub's ${limitName} body limit, which rejects it outright. Import one resource at a time instead.`,
      payloadBytes,
      requestBytes,
    };
  }
  if (requestBytes >= (rawPath ? limit * 0.9 : REQUEST_WARN_BYTES)) {
    return {
      valid: true,
      level: "warn",
      message: `Shape looks right, but the ${rawPath ? "backup" : "encoded request"} is ${formatBytes(requestBytes)} — close to the ${limitName} limit the hub enforces. If it fails, import the resources one at a time.`,
      payloadBytes,
      requestBytes,
    };
  }
  return {
    valid: true,
    level: "ok",
    message: `${IMPORT_LABELS[target]} shape looks right. ${sizeNote}`,
    payloadBytes,
    requestBytes,
  };
}
