/* Pure data shaping and validation for the IR setup view.
   No DOM, no network — importable under node:test, mirroring the exact
   limits and parsers in payload/source/codex_webui.c so the client can
   pre-validate before the hub's byte-for-byte parsers get the request. */

import { BUTTON_KEY_BY_LABEL } from "../remote-layout.js";

/* Buffer sizes in codex_webui.c are declared one larger than the usable
   label length (form_value NUL-terminates), so the ceilings here are the
   declared size minus one. MAX_* constants are copied verbatim. */
export const LIMITS = Object.freeze({
  deviceId: 63, // char device_id[64]
  command: 127, // char command[128]
  name: 127, // char name[128]
  manufacturer: 127,
  model: 127,
  deviceType: 79, // char type[80]
  mode: 31, // char mode[32]
  protocol: 31, // char protocol[32]
  nec: 63, // char nec[64]
  keycode: 511, // char keycode[512]
  raw: 2047, // char raw[2048]
  runId: 96, // safe_run_id: 1..96
  rawImport: 4096, // safe_raw_import_value
  batchCommands: 1024, // MAX_IR_BATCH_COMMANDS
  storedCommands: 2048, // MAX_IR_STORED_COMMANDS
  devices: 32, // MAX_IR_DEVICES
  delayMin: 40, // render_ir_batch_send_json clamps
  delayMax: 10000,
});

/* harmony_device_type_id() recognises these (anything else falls back to the
   HomeAppliance id), so they are the honest options for a new device. */
export const DEVICE_TYPES = Object.freeze([
  "Television",
  "Amplifier",
  "Media Player",
  "Game Console",
  "Home Appliance",
]);

/* Options for the device form's type select. A stock device can carry a type
   outside DEVICE_TYPES (e.g. "GameConsoleWithDvd"); it leads the list so the
   select keeps it, instead of falling back to the first option and silently
   retyping the device on save. */
export function deviceTypeOptions(currentType) {
  const current = String(currentType ?? "");
  return current && !DEVICE_TYPES.includes(current)
    ? [current, ...DEVICE_TYPES]
    : [...DEVICE_TYPES];
}

/* Mirror of safe_label(): non-empty, no control chars (<32 / 127), no '"' and
   no backslash, bounded by the destination buffer. */
export function isSafeLabel(value, max = LIMITS.name) {
  const s = String(value ?? "");
  if (!s || s.length > max) return false;
  for (let i = 0; i < s.length; i += 1) {
    const c = s.charCodeAt(i);
    if (c < 32 || c === 127 || c === 0x22 || c === 0x5c) return false;
  }
  return true;
}

/* Mirror of safe_run_id(): 1..96 chars of [A-Za-z0-9_.-]. */
export function isSafeRunId(value) {
  const s = String(value ?? "");
  return s.length > 0 && s.length <= LIMITS.runId && /^[A-Za-z0-9_.-]+$/.test(s);
}

export function clampDelay(ms) {
  const n = Number.parseInt(ms, 10);
  if (!Number.isFinite(n)) return LIMITS.delayMin;
  return Math.min(LIMITS.delayMax, Math.max(LIMITS.delayMin, n));
}

/* run ids only ever contain safe_run_id characters. */
export function makeRunId(prefix = "webui") {
  const rand = Math.floor(Math.random() * 1e9).toString(36);
  return `${prefix}_${Date.now().toString(36)}_${rand}`;
}

/* The hub answers ir.cap with the full hbus envelope. When nothing was heard
   the envelope's "data" is an empty object (the emulator always returns this;
   a real hub with no frame in the window does too). */
export function hbusDataIsEmpty(text) {
  try {
    const j = JSON.parse(String(text ?? "").trim());
    if (j && typeof j === "object" && Object.prototype.hasOwnProperty.call(j, "data")) {
      const d = j.data;
      return d == null || (typeof d === "object" && Object.keys(d).length === 0);
    }
  } catch (_) { /* not a JSON envelope */ }
  return false;
}

/* Mirror of the shell's captureLooksEmpty() plus the empty-envelope case.
   A bare {"cmd":"ir.cap",...} status envelope carries no timing data: the
   websocket path drops hal's binary tail, so that envelope is all it ever
   delivers. It must read as empty, never as a raw signal. */
export function captureLooksEmpty(text) {
  const t = String(text ?? "").trim();
  if (!t || /no payload|returned no|timeout/i.test(t) || hbusDataIsEmpty(t)) return true;
  if (
    /"cmd"\s*:\s*"ir\.cap"/i.test(t) &&
    !/^F[0-9A-F]+(?:[PS][0-9A-F]+)+$/i.test(t) &&
    !t.includes("G:")
  ) {
    return true;
  }
  return false;
}

/* Normalise a /api/capture reply into the signal the learn forms consume.
   mode is "" when nothing usable arrived (no receiver / empty capture). */
export function analyzeCapture(capture) {
  const raw = String(capture?.raw ?? "").trim();
  const keycode = String(capture?.keycode ?? "").trim();
  const nec = String(capture?.nec ?? "").trim();
  const looksEmpty = captureLooksEmpty(raw);
  const mode = keycode ? "keycode" : nec ? "nec" : !looksEmpty && raw ? "raw" : "";
  const protocolId = Number.parseInt(capture?.protocolId, 10);
  return {
    empty: mode === "",
    mode,
    keycode,
    nec,
    raw,
    protocolId: Number.isFinite(protocolId) && protocolId > 0 ? protocolId : 2,
    analysis: String(capture?.analysis ?? "").trim(),
  };
}

/* Validate + normalise the signal fields shared by /ir/command,
   /ir/update-command and /api/ir-test-learned. Throws Error with the same
   wording the hub uses so a client rejection reads like a server one. */
export function normalizeSignal(input, { defaultMode = "auto" } = {}) {
  const mode = String(input?.mode ?? "").trim() || defaultMode;
  const protocol = String(input?.protocol ?? "").trim() || "2";
  const nec = String(input?.nec ?? "").trim();
  const keycode = String(input?.keycode ?? "").trim();
  const raw = String(input?.raw ?? "").trim();
  if (mode === "keycode" && !keycode) throw new Error("Harmony compact code is required.");
  if (mode === "nec") {
    if (!/^(0x)?[0-9a-fA-F]{1,8}$/.test(nec)) throw new Error("NEC value must be 1-8 hex digits.");
  }
  if (mode === "raw" && !raw) throw new Error("Raw command data is required.");
  if (mode === "auto" && !keycode && !nec && !raw) {
    throw new Error("Learn or enter a signal before testing");
  }
  if (raw.length > LIMITS.raw) throw new Error(`Raw data is longer than ${LIMITS.raw} characters.`);
  if (keycode.length > LIMITS.keycode) throw new Error(`KeyCode is longer than ${LIMITS.keycode} characters.`);
  return { mode, protocol, nec, keycode, raw };
}

/* Mirror of build_nec_keycode's accepted shape: optional 0x + 1..8 hex. */
export function isNecHex(value) {
  return /^(0x)?[0-9a-fA-F]{1,8}$/.test(String(value ?? "").trim());
}

/* Split command names into newline-joined chunks the hub will accept in one
   /api/ir-batch-send. Invalid labels are dropped up front (the hub would
   skip them anyway) and each chunk stays under MAX_IR_BATCH_COMMANDS. */
export function chunkCommands(names, chunkSize) {
  const clean = (Array.isArray(names) ? names : [])
    .map((n) => String(n ?? "").trim())
    .filter((n) => isSafeLabel(n, LIMITS.command));
  const requested = Number.parseInt(chunkSize, 10);
  const size = Number.isFinite(requested) && requested > 0
    ? Math.min(requested, LIMITS.batchCommands)
    : Math.max(1, Math.min(clean.length || 1, LIMITS.batchCommands));
  const chunks = [];
  for (let i = 0; i < clean.length; i += size) {
    chunks.push(clean.slice(i, i + size).join("\n"));
  }
  return { chunks, total: clean.length, dropped: (names?.length ?? 0) - clean.length };
}

/* Client preview of bulk_import_irdb_commands(): counts the rows the hub will
   stage from a pipe ("name|keycode" / "name|mode|code") or IRDB CSV payload.
   The hub re-validates everything; this only keeps the UI honest. */
export function parseIrdbLines(text) {
  const rows = [];
  let skipped = 0;
  for (const rawLine of String(text ?? "").split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line) continue;
    if (line.includes("|")) {
      const parts = line.split("|").map((p) => p.trim());
      const name = parts[0] ?? "";
      let mode = "keycode";
      let code = "";
      if (parts.length >= 3) {
        const m = (parts[1] ?? "").toLowerCase();
        if (m === "raw") { mode = "raw"; code = parts[2] ?? ""; }
        else if (m === "keycode") { mode = "keycode"; code = parts[2] ?? ""; }
        else { mode = "keycode"; code = parts[1] ?? ""; }
      } else if (parts.length >= 2) {
        code = parts[1] ?? "";
      }
      if (name && code && isSafeLabel(name, LIMITS.name)) rows.push({ name, mode, code });
      else skipped += 1;
    } else {
      const parts = line.split(",").map((p) => p.trim());
      if (parts.length >= 5 && (parts[0] ?? "").toLowerCase() !== "functionname") {
        rows.push({ name: parts[0], mode: "irdb", code: parts.slice(1, 5).join(",") });
      } else {
        skipped += 1;
      }
    }
  }
  return { rows, skipped };
}

/* --- RemoteCentral (outbound, offline by design) ----------------------- */

const NAMED_ENTITIES = {
  amp: "&", lt: "<", gt: ">", quot: '"', apos: "'", nbsp: " ", copy: "©",
  reg: "®", hellip: "…", mdash: "—", ndash: "–", rsquo: "’", lsquo: "‘",
  rdquo: "”", ldquo: "“", trade: "™",
};

export function decodeEntities(text) {
  return String(text ?? "").replace(/&(#x?[0-9a-fA-F]+|[a-zA-Z][a-zA-Z0-9]*);/g, (m, body) => {
    if (body[0] === "#") {
      const hex = body[1] === "x" || body[1] === "X";
      const code = Number.parseInt(body.slice(hex ? 2 : 1), hex ? 16 : 10);
      return Number.isFinite(code) && code > 0 && code < 0x110000 ? String.fromCodePoint(code) : m;
    }
    return NAMED_ENTITIES[body.toLowerCase()] ?? m;
  });
}

/* Mirror of harmonyRawFromTimings(): F<freqHex> then P/S<pulseHex> pairs. */
export function harmonyRawFromTimings(freq, vals) {
  const f = Math.max(10000, Math.min(60000, Math.round(Number(freq) || 38000)));
  const timed = (vals || [])
    .map((v) => Math.max(1, Math.min(0xfffff, Math.round(Math.abs(Number(v) || 0)))))
    .filter(Boolean);
  if (timed.length === 3) timed.push(100000);
  if (timed.length < 4) return "";
  let raw = "F" + f.toString(16).toUpperCase();
  timed.forEach((v, i) => { raw += (i % 2 ? "S" : "P") + v.toString(16).toUpperCase(); });
  return raw.length <= LIMITS.rawImport ? raw : "";
}

/* Only learned (0000) Pronto frames convert. The hub loops a whole Raw code
   while a key is held, so it takes one burst: the once burst, or the repeat
   burst when there is no once burst. Joining both would replay the once
   burst on every repeat. */
export function prontoToHarmonyRaw(hex) {
  const words = String(hex || "").trim().split(/\s+/).filter(Boolean).map((x) => Number.parseInt(x, 16));
  if (words.length < 8 || words.some((x) => !Number.isFinite(x))) return "";
  if (words[0] !== 0) return "";
  const unit = (words[1] || 1) * 0.241246;
  const frequency = Math.round(1000000 / unit);
  const pairs = words[2] || words[3] || 0;
  const vals = words.slice(4, 4 + pairs * 2).map((w) => Math.round(w * unit));
  return harmonyRawFromTimings(frequency, vals);
}

const PRONTO_RE = /((?:0000|0100|5000|6000|7000)(?:\s+[0-9a-fA-F]{4}){10,})/g;

function rcCleanName(s) {
  const t = decodeEntities(s)
    .replace(/\(\s*Copy\s+to\s+Clipboard\s*\)/gi, "")
    .replace(/[|"\\]/g, "")
    .replace(/\s+/g, " ")
    .trim();
  if (!t || /^(Image|Return|Remote Model|Infrared Hex|This model|Features|Hex Codes|Page:|Copyright|Home|News|Reviews|Files|Forums)$/i.test(t)) {
    return "";
  }
  return t.slice(0, 96);
}

function rcCommandName(lines, i, prefix) {
  const direct = rcCleanName(prefix);
  if (direct) return direct;
  for (let j = i - 1; j >= 0 && j >= i - 8; j -= 1) {
    const n = rcCleanName(lines[j]);
    if (n && !/^[0-9a-f]{4}\s/i.test(n)) return n;
  }
  return `Command ${i + 1}`;
}

/* Mirror of remoteCentralCommandEntries(): pull Pronto hex runs out of a
   RemoteCentral page and convert them to Harmony raw where possible. */
export function remoteCentralCommands(html) {
  const text = String(html ?? "")
    .replace(/<script[\s\S]*?<\/script>/gi, "")
    .replace(/<style[\s\S]*?<\/style>/gi, "")
    .replace(/<br\s*\/?\s*>/gi, "\n")
    .replace(/<\/(td|tr|p|div|li)>/gi, "\n")
    .replace(/<[^>]+>/g, " ");
  const lines = decodeEntities(text)
    .replace(/\(Copy to Clipboard\)/gi, "\n")
    .replace(/\r/g, "")
    .split("\n")
    .map((l) => l.replace(/\s+/g, " ").trim())
    .filter(Boolean);
  const rows = [];
  lines.forEach((line, i) => {
    let m;
    PRONTO_RE.lastIndex = 0;
    while ((m = PRONTO_RE.exec(line))) {
      const hex = m[1].replace(/\s+/g, " ").trim();
      const raw = prontoToHarmonyRaw(hex);
      rows.push({ name: rcCommandName(lines, i, line.slice(0, m.index)), hex, raw });
    }
  });
  return rows;
}

/* A RemoteCentral path must stay inside /cgi-bin/codes/ for the hub's
   safe_remotecentral_path(); normalise a pasted URL or relative link. */
export function normalizeRemoteCentralPath(input) {
  let path = String(input ?? "").trim();
  try {
    if (/^https?:/i.test(path)) path = new URL(path).pathname + new URL(input).search;
  } catch (_) { /* keep raw */ }
  path = path.replace(/^https?:\/\/(?:www\.)?remotecentral\.com/i, "");
  if (!path || path[0] === "#" || path[0] === "?") return "";
  if (path[0] !== "/") path = `/cgi-bin/codes/${path.replace(/^\.\//, "")}`;
  return path;
}

/* Inventory shaping for the overview panel. */
export function describeInventory(inv) {
  const devices = Array.isArray(inv?.devices) ? inv.devices : [];
  return {
    ok: Boolean(inv?.ok),
    deviceCount: Number(inv?.deviceCount ?? devices.length),
    totalCommandCount: Number(inv?.totalCommandCount ?? 0),
    displayDeviceLimit: Number(inv?.displayDeviceLimit ?? LIMITS.devices),
    displayCommandLimit: Number(inv?.displayCommandLimit ?? 160),
    storageCommandLimit: Number(inv?.storageCommandLimit ?? LIMITS.storedCommands),
    batchCommandLimit: Number(inv?.batchCommandLimit ?? LIMITS.batchCommands),
    devices: devices.map((d) => ({
      id: String(d?.id ?? ""),
      name: String(d?.name ?? ""),
      manufacturer: String(d?.manufacturer ?? ""),
      model: String(d?.model ?? ""),
      type: String(d?.type ?? ""),
      controlPort: Number(d?.controlPort ?? 7),
      transport: Number(d?.transport ?? 1),
      commands: Array.isArray(d?.commands) ? d.commands.map((c) => ({
        id: String(c?.id ?? ""),
        name: String(c?.name ?? ""),
        keycode: String(c?.keycode ?? ""),
        protocolId: Number(c?.protocolId ?? 0),
        learned: Boolean(c?.learned),
        raw: Boolean(c?.raw),
      })) : [],
    })),
  };
}

/* Where a device is still named in the activity resources. The hub refuses to
   delete a device while any "DeviceId-" points at it: codexactivity rejects
   every later activity save that names a missing device.
   References fall in two kinds (#469):
   - `uses`: a real use the user removes in an editor — a device role
     (power/input), a button (including a home-control button), a soft
     button on another device's screen. Each label says plainly where.
   - `cleanable`: a reference the editors do not show, or show but cannot
     always remove (a start/end steps list the wizard cannot represent is
     kept exactly as it is) — start/end steps, sequence steps in an
     activity or root map, and activity function-map entries. The delete
     strips these itself (withoutDeviceReferences) instead of trapping the
     user with a device nothing visible still uses.
   The device's own device-mode maps (DeviceButtonMap / DeviceFunctionMap)
   are neither: they go with the device, counted in `ownMaps`. */
function namesDevice(value, id) {
  if (Array.isArray(value)) return value.some((item) => namesDevice(item, id));
  if (!value || typeof value !== "object") return false;
  return Object.entries(value).some(([key, item]) =>
    key === "DeviceId-" ? item != null && String(item) === id : namesDevice(item, id));
}

function isOwnDeviceMap(map, id) {
  return map?.["DeviceId-"] != null && String(map["DeviceId-"]) === id && map["ActivityId-"] == null;
}

/* Companion and screen-remote home-control keys: a button with one of these
   names is a home-control button wherever it sits. */
const HOME_CONTROL_KEYS = new Set([
  "Ha1", "Ha2", "Ha3", "Ha4",
  "HomeControl1", "HomeControl2", "HomeControl3", "HomeControl4",
]);
const BUTTON_ACTION_FIELDS = ["ButtonAction", "ButtonLongPressAction", "ButtonDoublePressAction"];

function roleLabel(role) {
  const type = String(role?.__type ?? "");
  if (type.includes("Display")) return "display role";
  if (type.includes("Volume")) return "volume role";
  if (type.includes("ChannelChanging")) return "channel-changing role";
  return "a device role";
}

export function deviceUsage(config, deviceId) {
  const id = String(deviceId);
  const activities = config?.activityList?.Activities ?? [];
  const devices = config?.deviceList?.DevicesWithFeatures ?? [];
  const activityLabel = (activityId) => {
    const activity = activities.find((a) => String(a?.["Id-"]) === String(activityId));
    return `activity "${activity?.Name || activity?.ActivityDisplayName || activityId}"`;
  };
  const isRootMap = (map) => /Root$/.test(String(map?.ButtonMapIdentifier ?? ""));
  const mapLabel = (map) => {
    if (map?.["ActivityId-"] != null) return activityLabel(map["ActivityId-"]);
    if (isRootMap(map)) return "the remote's home screen";
    if (map?.["DeviceId-"] != null) {
      const owner = devices.find((d) => String(d?.Device?.["Id-"]) === String(map["DeviceId-"]));
      return `the device screen of "${owner?.Device?.Name || map["DeviceId-"]}"`;
    }
    return `button map ${map?.ButtonMapIdentifier ?? "(unnamed)"}`;
  };
  const buttonLabel = (map, button) => {
    const what = HOME_CONTROL_KEYS.has(String(button?.ButtonKey ?? ""))
      ? "a home-control button" : "a button";
    if (map?.["ActivityId-"] != null) return `${what} in ${activityLabel(map["ActivityId-"])}`;
    if (isRootMap(map)) return `${what} on the remote's home screen`;
    return `${what} on ${mapLabel(map)}`;
  };
  /* Where a sequence step lives, for the cleanable label: the activity or
     home screen it belongs to. */
  const sequenceLabel = (map) => {
    if (map?.["ActivityId-"] != null) return `sequence steps in ${activityLabel(map["ActivityId-"])}`;
    if (isRootMap(map)) return "sequence steps on the remote's home screen";
    return `sequence steps in ${mapLabel(map)}`;
  };
  const uses = new Set();
  const cleanable = new Set();
  let ownMaps = 0;
  for (const activity of activities) {
    const label = activityLabel(activity?.["Id-"]);
    for (const role of activity?.Roles ?? []) {
      if (namesDevice(role, id)) uses.add(`${label} (${roleLabel(role)})`);
    }
    if (namesDevice(activity?.EnterActions, id) || namesDevice(activity?.LeaveActions, id)) {
      cleanable.add(`start/end steps of ${label}`);
    }
    const { Roles, EnterActions, LeaveActions, ...rest } = activity ?? {};
    if (namesDevice(rest, id)) uses.add(label);
  }
  for (const map of config?.mapList?.ButtonMaps ?? []) {
    if (isOwnDeviceMap(map, id)) { ownMaps += 1; continue; }
    let counted = false;
    if (map?.["DeviceId-"] != null && String(map["DeviceId-"]) === id) {
      uses.add(mapLabel(map));
      counted = true;
    }
    for (const button of map?.Buttons ?? []) {
      if (BUTTON_ACTION_FIELDS.some((field) => namesDevice(button?.[field], id))) {
        uses.add(buttonLabel(map, button));
        counted = true;
      }
    }
    if ((map?.Sequences ?? []).some((s) => namesDevice(s?.Actions, id))) {
      /* Sequence steps are definitions inside a map: in an activity or root
         map they are removed with the device; on another device's screen
         they are that screen's use, named as such. */
      if (map?.["ActivityId-"] != null || isRootMap(map)) cleanable.add(sequenceLabel(map));
      else uses.add(mapLabel(map));
      counted = true;
    }
    if (!counted && namesDevice(map, id)) uses.add(mapLabel(map));
  }
  for (const map of config?.functionList?.FunctionMaps ?? []) {
    if (isOwnDeviceMap(map, id)) { ownMaps += 1; continue; }
    let counted = false;
    if ((map?.FunctionGroups ?? []).some((g) => namesDevice(g?.Functions, id))) {
      if (map?.["ActivityId-"] != null) {
        cleanable.add(`on-screen functions of ${activityLabel(map["ActivityId-"])}`);
      } else {
        uses.add(mapLabel(map));
      }
      counted = true;
    }
    if (map?.["DeviceId-"] != null && String(map["DeviceId-"]) === id) {
      uses.add(mapLabel(map));
      counted = true;
    }
    if (!counted && namesDevice(map, id)) uses.add(mapLabel(map));
  }
  return { uses: [...uses], ownMaps, cleanable: [...cleanable] };
}

/* The device's Touch screen (16417Device<id>), which the hub builds from its
   commands (POST /api/device-screen):
     "none"     the hub has a screen remote and the device has no screen yet
     "made"     made on this hub, so it can be rebuilt or removed
     "logitech" Logitech's own, never touched
     "managed"  a Home Assistant, network TV or hub Bluetooth keyboard
                device; its screen follows the device set
     "no-touch" no Touch map to copy and no screen remote known to be paired
   A hub set up offline has no Logitech 16417 map to copy, yet the hub
   builds the screen from nothing for a paired screen remote (#297), so
   `screenRemotePaired` (from rf.info, see hasPairedScreenRemote) counts too.
   Logitech issued every map ID at or below the floor (codexactivity.lua). */
const TOUCH_SCREEN_MAP_FLOOR = 52944089;

export function touchScreenState(config, deviceId, { screenRemotePaired = false } = {}) {
  const id = String(deviceId);
  const maps = config?.mapList?.ButtonMaps ?? [];
  const entry = (config?.deviceList?.DevicesWithFeatures ?? []).find((d) => String(d?.Device?.["Id-"]) === id);
  const screen = touchScreenMap(config, id);
  if (screen && !(Number(screen["ButtonMapId-"]) > TOUCH_SCREEN_MAP_FLOOR)) return "logitech";
  if (/^melodious-(ha|androidtv|switch2|webos|wol|bt)-/.test(String(entry?.Device?.AutoDetectedDevice?.Id ?? ""))) return "managed";
  if (screen) return "made";
  const hasTouch = maps.some((m) => /^16417/.test(String(m?.ButtonMapIdentifier ?? "")) &&
    m?.["SurfaceId-"] != null && m?.["RemoteId-"] != null);
  return hasTouch || screenRemotePaired ? "none" : "no-touch";
}

function touchScreenMap(config, deviceId) {
  return config?.mapList?.ButtonMaps?.find((m) => m?.ButtonMapIdentifier === `16417Device${deviceId}`);
}

// Device mode uses the 16417 set (including Home); digits are soft buttons.
const DEVICE_SCREEN_KEYS = Object.entries({ ...BUTTON_KEY_BY_LABEL, Home: "Home" })
  .filter(([, key]) => !key.startsWith("Number"))
  .map(([label, key]) => [label, key === "Dvr" ? "DVR" : key]);

export function touchScreenKeyRows(config, deviceId) {
  const map = touchScreenMap(config, deviceId);
  const commands = new Map((map?.Buttons ?? [])
    .filter((b) => b?.__type?.includes("HardRemoteButton") && String(b.ButtonAction?.["DeviceId-"]) === String(deviceId))
    .map((b) => [b.ButtonKey, b.ButtonAction.CommandName]));
  const overrides = map?.MelodiousDeviceKeyOverrides ?? {};
  return DEVICE_SCREEN_KEYS.map(([label, key]) => ({
    label,
    key,
    command: commands.get(key) ?? null,
    overridden: Object.hasOwn(overrides, key),
  }));
}

/* A device's screen rows as the row editor shows them (#310): every command
   on the screen in slot order, with the name, icon and hidden state it has
   now. FGT 2 pad digits and the 123 client row are not ordinary rows. A hidden
   row has no button on the screen; the hub keeps it in
   MelodiousDeviceHiddenRows, keyed by the lower case command name. */
export function deviceScreenRows(config, deviceId) {
  const id = String(deviceId);
  const map = touchScreenMap(config, id);
  const rows = (map?.Buttons ?? [])
    .filter((b) => b?.__type?.includes("SoftRemoteButton") && b?.FunctionGroupType !== 2 && b?.ButtonAction?.CommandName)
    .map((b) => ({
      commandName: String(b.ButtonAction.CommandName),
      text: String(b.TextOnRemote ?? b.ButtonAction.CommandName),
      functionId: Number(b.ButtonAction["FunctionId-"] ?? 0) || 0,
      index: Number(b.MenuItem?.IndexInMenu ?? 0) || 0,
      hidden: false,
    }))
    .sort((a, b) => a.index - b.index);
  const hidden = map?.MelodiousDeviceHiddenRows ?? {};
  if (!Object.keys(hidden).length) return rows;
  const entry = (config?.deviceList?.DevicesWithFeatures ?? []).find((d) => String(d?.Device?.["Id-"]) === id);
  const names = new Map((entry?.Commands ?? [])
    .filter((c) => c?.Name)
    .map((c) => [String(c.Name).toLowerCase(), String(c.Name)]));
  for (const [key, kept] of Object.entries(hidden)) {
    if (typeof kept?.pad === "number") continue;
    const name = names.get(String(key).toLowerCase());
    if (!name) continue; // a command the device no longer has
    rows.push({
      commandName: name,
      text: typeof kept?.text === "string" && kept.text ? kept.text : name,
      functionId: Number(kept?.functionId ?? 0) || 0,
      index: Number(kept?.index ?? rows.length) || 0,
      hidden: true,
    });
  }
  return rows;
}

/* What a row's name may be, as the hub accepts it: 1 to 64 printable
   characters. Returns the message to show, or null when every row is fine. */
export function deviceScreenRowError(rows) {
  for (const row of rows) {
    const text = String(row.text ?? "");
    if (!text) return `${row.commandName} needs a name.`;
    if (text.length > 64) return `“${row.commandName}” is longer than 64 characters.`;
    // eslint-disable-next-line no-control-regex
    if (/[\u0000-\u001f\u007f]/.test(text)) return `“${row.commandName}” has a character the remote can't show.`;
  }
  return null;
}

/* The rows as the hub's row edits: every row the editor shows, in the order
   it shows them, each visible row with its place. The hub keeps the rows it
   isn't told about and rebuilds the screen from them. */
export function deviceScreenRowEdits(rows) {
  let index = 0;
  return rows.map((row) => {
    const edit = {
      commandName: String(row.commandName),
      text: String(row.text ?? row.commandName),
      functionId: Math.max(0, Math.min(300, Math.floor(Number(row.functionId) || 0))),
      hidden: Boolean(row.hidden),
    };
    if (!edit.hidden) edit.index = index++;
    return edit;
  });
}

/* Whether hal's rf.info reply (GET /api/remotes `reply`: the raw text
   codex_hal_ltcp printed, or an object) lists a paired remote with a screen.
   Every screen skin sends EquadID 16417; slot 0 is the hub itself. False when
   it isn't an rf.info answer, e.g. while a pairing window is open. Same rule
   as hasPairedScreen in codexactivity.lua; kept here rather than importing
   remotes-model.js so the gateway's module list stays as it is. */
export function hasPairedScreenRemote(reply) {
  let json = reply && typeof reply === "object" ? reply : null;
  if (!json) {
    const text = String(reply ?? "");
    const start = text.indexOf("{");
    try {
      json = start === -1 ? null : JSON.parse(text.slice(start));
    } catch (_) {
      json = null;
    }
  }
  if (!json || Number(json.code) !== 200 || !Array.isArray(json.data?.Devices)) return false;
  return json.data.Devices.some((d) => String(d?.EquadID ?? "") === "16417" && Number(d?.DeviceIndex) > 0);
}

/* The map and function lists without the device's own device-mode maps, for
   the activity save that has to precede deleting a device that has them. */
export function withoutDeviceMaps(config, deviceId) {
  const id = String(deviceId);
  return {
    mapList: {
      ...config?.mapList,
      ButtonMaps: (config?.mapList?.ButtonMaps ?? []).filter((m) => !isOwnDeviceMap(m, id)),
    },
    functionList: {
      ...config?.functionList,
      FunctionMaps: (config?.functionList?.FunctionMaps ?? []).filter((m) => !isOwnDeviceMap(m, id)),
    },
  };
}

/* The three activity lists without the references a delete cleans up itself
   (#469): the device's own maps, start/end steps naming it, sequence steps
   naming it, and activity function-map entries naming it. Real uses (roles,
   buttons) are left in place — deviceUsage blocks the delete on those
   first, so this shapes only the invisible references. Steps keep their
   order, renumbered from 0 as the hub writes them. */
export function withoutDeviceReferences(config, deviceId) {
  const id = String(deviceId);
  const stripSteps = (steps) => (Array.isArray(steps)
    ? steps.filter((s) => !namesDevice(s, id))
      .map((s, i) => (s && typeof s === "object" && "ActionOrder" in s ? { ...s, ActionOrder: i } : s))
    : steps);
  const activities = (config?.activityList?.Activities ?? []).map((activity) => {
    if (!activity || typeof activity !== "object") return activity;
    const next = { ...activity };
    if (Array.isArray(activity.EnterActions)) next.EnterActions = stripSteps(activity.EnterActions);
    if (Array.isArray(activity.LeaveActions)) next.LeaveActions = stripSteps(activity.LeaveActions);
    return next;
  });
  const buttonMaps = (config?.mapList?.ButtonMaps ?? [])
    .filter((m) => !isOwnDeviceMap(m, id))
    .map((map) => {
      if (!map || typeof map !== "object" || !Array.isArray(map.Sequences)) return map;
      return {
        ...map,
        Sequences: map.Sequences.map((s) => (s && typeof s === "object" && Array.isArray(s.Actions)
          ? { ...s, Actions: s.Actions.filter((step) => !namesDevice(step, id)) }
          : s)),
      };
    });
  const functionMaps = (config?.functionList?.FunctionMaps ?? [])
    .filter((m) => !isOwnDeviceMap(m, id))
    .map((map) => {
      if (!map || typeof map !== "object" || map["ActivityId-"] == null ||
          !Array.isArray(map.FunctionGroups)) return map;
      return {
        ...map,
        FunctionGroups: map.FunctionGroups.map((g) => (g && typeof g === "object" && Array.isArray(g.Functions)
          ? { ...g, Functions: g.Functions.filter((f) => !namesDevice(f, id)) }
          : g)),
      };
    });
  return {
    activityList: { ...config?.activityList, Activities: activities },
    mapList: { ...config?.mapList, ButtonMaps: buttonMaps },
    functionList: { ...config?.functionList, FunctionMaps: functionMaps },
  };
}
