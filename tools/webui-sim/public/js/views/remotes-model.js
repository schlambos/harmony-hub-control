/* Remotes page model (#remotes): the hub's RF remotes, pairing one more, and
   the activity buttons of remotes without a screen. Pure functions;
   views/remotes.js renders and saves.

   hal pairs Harmony RF remotes on the hub itself, with no cloud: rf.info
   lists the radio's 6 pairing slots, and after a pair stock hal unpairs any
   older remote of the same kind (one per EquadID). So a Smart Control joins a
   Touch, but replaces an older Smart Control. With multi-remote on
   (docs/MULTI_REMOTE.md; /api/remotes says `multiRemote`) only a remote with
   a screen or a keyboard replaces an older one: a second Smart Control joins the first.
   Remotes of one model send the same EquadID, so they share its maps and
   always do the same thing.

   A remote without a screen (hal's "Sprite" remotes: the Smart Control,
   EquadID 16414, and the Companion, 16422 or 16423) keeps no setup and never
   syncs. It sends key names from one shared table, tagged with its own
   EquadID, and the hub answers them from that remote's maps in MapList:
   <EquadID>Activity<id> while that activity runs (without one the remote
   does nothing in that activity) and <EquadID>Root for the three activity
   buttons and while everything is off. The engine adds Off to the root map
   itself. */

import { cloneJsonResource, createAllocator, sameButton } from "../wizard-model.js";
import { KEY_REMOTES, NO_SCREEN_REMOTES, keyOn } from "./touch-model.js";

export const SMART_CONTROL_EQUAD = "16414";
export const TOUCH_EQUAD = "16417";

/** Pairing slots on the hub's radio (remotes, the keyboard and dongles share them). */
export const RF_SLOTS = 6;

/** The root map a remote answers from while nothing runs. */
export function rootMapId(remote = SMART_CONTROL_EQUAD) {
  return `${remote}Root`;
}

/** Whether a remote has the three activity buttons (a remote without a screen). */
export function hasActivityButtons(remote) {
  return NO_SCREEN_REMOTES.includes(String(remote));
}

/* hal accepts only these EquadIDs (others are unpaired at once). 16417 is
   every remote with a screen (Touch, Elite, Ultimate…); its skin tells them
   apart, and only the Touch's skin is known. `role` decides what the
   Remotes page offers for that remote: "screen", "no-screen" (keys and
   activity buttons) or "other". */
const KINDS = {
  16414: { name: "Harmony Smart Control remote", short: "Smart Control", role: "no-screen" },
  16417: { name: "Harmony remote with a screen", short: "screen remote", role: "screen" },
  16420: { name: "Harmony keyboard", short: "keyboard", role: "other" },
  16422: { name: "Harmony Companion remote", short: "Companion", role: "no-screen" },
  16423: { name: "Harmony Companion remote", short: "Companion", role: "no-screen" },
  34830: { name: "Harmony USB dongle", short: "dongle", role: "other" },
};
/* `tested`: the screen-remote editor has been proven on this model. The
   Elite and the 950 are the Touch with six home control buttons more.
   Skins 100/102/105/108 are the Ultimate family (stock Description.xml of
   the shared screen-remote firmware lists 99, 100, 102, 105, 108, 111,
   112); they run the Touch's UI tree, so the editor behaves like a Touch. */
const SKINS = {
  99: { name: "Harmony Touch", short: "Touch", tested: true },
  100: { name: "Harmony Ultimate", short: "Ultimate" },
  102: { name: "Harmony Ultimate One", short: "Ultimate One" },
  105: { name: "Harmony Ultimate Home", short: "Ultimate Home" },
  108: { name: "Harmony Ultimate Home (Pro)", short: "Ultimate Home" },
  111: { name: "Harmony Elite", short: "Elite" },
  112: { name: "Harmony 950", short: "950" },
};

/* How to put a remote in pairing mode, for the kinds proven on hardware.
   Menu + Mute opens the pairing screen on every remote with a screen too
   (button combo 384 in the remote's own UI, both the Touch/Ultimate and the
   Elite/950 families). */
export const PAIRING_STEPS = {
  16414: "hold Menu and Mute together for about 5 seconds",
  16417: "hold Menu and Mute together for about 5 seconds",
};

/* What a remote with a screen needs after it pairs, with no cloud: it shows
   the myharmony.com screen while it is not provisioned, and it only asks the
   hub for its setup once it goes onto its charger while paired (about five
   seconds after power arrives). A remote that keeps the setup of another
   hub, or of other firmware, must be reset first. */
export const SCREEN_PROVISIONING_STEPS = [
  "It shows Set up remote using Harmony app. Without Logitech's cloud that screen is normal after pairing: the remote takes its setup from this hub.",
  "Put it on its charging cradle or wall charger, close to the hub, and leave it awake. About five seconds after it goes on power it asks the hub for its setup and syncs. Pairing while it is already on the charger is not enough: lift it off, then set it back so it sees power arrive.",
  "If nothing happens after a few minutes, hold Off for about 15 seconds to restart the remote, then set it back on the charger. Power-cycling the hub first also helps the radio link settle.",
  "If it still stays on the setup screen, typically a remote set up with another hub or flashed with other firmware and reverted, factory-reset it: hold Off and Menu together for about 20 seconds until the reset screen, restart it with the 15-second Off hold, pair again, then put it on the charger.",
];

/* The skins the shared screen-remote firmware ships, and the one step a
   newly paired screen remote cannot skip: it only asks the hub for its
   setup a few seconds after charger power arrives. The pairing flow shows
   CRADLE_STEP at the moment the remote pairs, not behind a page of help
   text most people never open (#296, #422, #278). */
export const SCREEN_SKIN_IDS = [99, 100, 102, 105, 108, 111, 112];
export const CRADLE_STEP =
  "Put the remote on its charging cradle now. It asks the hub for its setup a few seconds after it feels charger power. If the remote is already on the charger, lift it off first, then set it back on so it feels the power arrive.";
/* The order a remote with a screen needs after it pairs, and what its screen
   shows at each step (#422, #402, #380). Shown at the moment of pairing in
   the web app, the desktop app and Android (ScreenRemotePairingHelp.kt keeps
   the same text; tools/webui-sim/test/remotes-model.test.mjs checks it). */
export const CRADLE_SEQUENCE = [
  "Pair: hold Menu and Mute for about 5 seconds. The screen says Pairing successful, then Set up remote using Harmony app (or an account conflict message). Both are normal here.",
  "Lift the remote off its charging cradle (or unplug its charger) and wait 5 seconds.",
  "Set it back on the cradle, close to the hub, and leave it awake. About 5 seconds after it feels power it asks the hub for its setup, and the screen shows the sync and its percentage.",
  "Wait for it to finish: the screen then shows your activities. If the percentage stops for more than a few minutes, run Remote setup diagnostics below.",
];
export const ACCOUNT_CONFLICT_STEP =
  "If the remote shows \"An account conflict between your Harmony Remote and hub has been detected\", lift it off its cradle, wait 5 seconds and set it back on: on charger power it takes this hub's setup by itself. Only if it still shows the conflict after a few minutes, factory-reset it (hold Off and Menu together for about 20 seconds), pair it again, then set it on the cradle.";
export const REMOTE_FIRMWARE_NOTE =
  "Melodious does not update remote firmware. Old remote firmware can stop the first sync, and only Logitech software can update it.";

/** A parsed remote that takes its setup from the hub only on charger power. */
export function isScreenRemote(remote) {
  return remote?.role === "screen";
}

/** Screen remotes a pairing window just added. */
export function addedScreenRemotes(outcome) {
  return (outcome?.added ?? []).filter(isScreenRemote);
}

/** Screen remotes whose first sync this page should walk the user through. */
function syncRemotes(outcome) {
  const added = addedScreenRemotes(outcome);
  if (added.length) return added;
  if (outcome?.status === "already") return (outcome.remotes ?? []).filter(isScreenRemote);
  return added;
}

/**
 * What to show right after a screen remote pairs, from the diagnostics
 * verdict the hub computes while its capture runs (#427), or null when no
 * screen remote just paired. Kinds: "cradle" (put it on the cradle),
 * "waiting" (capture running, no request seen yet), "syncing", "done",
 * "conflict" (account conflict), "next" (never asked or stopped early)
 * and "error" (the hub's own verdict text, already plain).
 */
export function firstSyncGuidance(outcome, snapshot) {
  if (!syncRemotes(outcome).length) return null;
  const code = snapshot?.verdict?.code;
  switch (code) {
    case "completed":
      return {
        kind: "done",
        title: "Setup and sync completed",
        text: "The remote asked the hub for its setup, received it and finished syncing. It is ready to use.",
      };
    case "syncing":
      return {
        kind: "syncing",
        title: "Syncing…",
        text: "The remote asked the hub for its setup and is syncing now. Leave it on the cradle near the hub.",
      };
    case "waiting":
    case "waiting_for_sync":
      return {
        kind: "waiting",
        title: "Waiting for the remote",
        text: `${CRADLE_STEP} This page watches for its setup request and updates by itself.`,
      };
    case "account_conflict":
      return { kind: "conflict", title: "Account conflict", text: ACCOUNT_CONFLICT_STEP };
    case "never_asked":
      return {
        kind: "next",
        title: "The remote has not asked yet",
        text: `Make sure the cradle has power and the remote is close to the hub. Hold Off for about 15 seconds to restart the remote, then set it back on the cradle. ${REMOTE_FIRMWARE_NOTE}`,
      };
    case "unchanged_no_sync":
      return {
        kind: "next",
        title: "The remote thinks it is already up to date",
        text: `The hub told the remote nothing had changed, so it fetched nothing. Change the background again (or save the activities again), then put the remote back on its cradle near the hub and let it sync. Do not factory reset the remote for this. ${REMOTE_FIRMWARE_NOTE}`,
      };
    case "stopped_before_sync":
    case "sync_unfinished":
      return {
        kind: "next",
        title: "The sync did not finish",
        text: `Keep the remote close to the hub, hold Off for about 15 seconds to restart it, then set it back on the cradle. ${REMOTE_FIRMWARE_NOTE}`,
      };
    case "hub_state_invalid":
    case "fetch_failed":
    case "no_screen_remote": {
      const detail = String(snapshot?.verdict?.detail || "");
      /* #278: the repair is in the Remote setup diagnostics card below. */
      const repair = code === "hub_state_invalid" ? diagnosticsRepair(snapshot?.verdict?.repair) : null;
      return {
        kind: "error",
        title: String(snapshot?.verdict?.title || "Setup did not finish"),
        text: repair?.available ? `${detail} Open Remote setup diagnostics below and press Repair hub setup.` : detail,
      };
    }
    default:
      return { kind: "cradle", title: "Put the remote on its cradle", text: CRADLE_STEP };
  }
}

function remoteKind(equadId, skinId = "") {
  const id = String(equadId ?? "");
  const kind = KINDS[id] ?? { name: `Unknown remote (EquadID ${id || "?"})`, short: "remote", role: "other" };
  const skin = id === TOUCH_EQUAD ? SKINS[String(skinId)] : null;
  return skin ? { ...kind, ...skin } : kind;
}

export function remoteKindName(equadId, skinId = "") {
  return remoteKind(equadId, skinId).name;
}

/* hal's JSON reply, given as the raw text codex_hal_ltcp printed or as an
   object; null when it isn't one. */
function halReply(reply) {
  if (reply && typeof reply === "object") return reply;
  const text = String(reply ?? "");
  const start = text.indexOf("{");
  if (start === -1) return null;
  try {
    return JSON.parse(text.slice(start));
  } catch (_) {
    return null;
  }
}

/** rf.info -> { hub, remotes: [{ slot, equadId, rfid, skinId, name, short, role }] }, or null. */
export function parseRfInfo(reply) {
  const json = halReply(reply);
  if (!json || Number(json.code) !== 200 || !json.data || typeof json.data !== "object") return null;
  const devices = Array.isArray(json.data.Devices) ? json.data.Devices : [];
  const remotes = devices
    .map((d) => ({
      slot: Number(d?.DeviceIndex) || 0,
      equadId: String(d?.EquadID ?? ""),
      rfid: String(d?.RFID ?? ""),
      skinId: String(d?.SkinId ?? ""),
    }))
    .filter((r) => r.slot > 0 && r.equadId && r.equadId !== "0")
    .map((r) => ({ ...r, ...remoteKind(r.equadId, r.skinId) }))
    .sort((a, b) => a.slot - b.slot);
  return {
    hub: { equadId: String(json.data.EquadID ?? ""), rfid: String(json.data.RFID ?? "") },
    remotes,
  };
}

const remoteIdentity = (r) => `${r.slot}:${r.equadId}:${r.rfid}`;

/**
 * The Settings switch's status line for multiple remotes of one model, from
 * /api/multi-remote (`undefined` while loading, `null` if it failed) and what
 * the page is doing ("saving", "restarting" or "").
 */
export function multiRemoteStatus(state, busy = "") {
  if (busy === "saving") return "Saving…";
  if (busy === "restarting") return "Restarting the hub… about two minutes";
  if (state === undefined) return "Checking…";
  if (!state) return "Couldn't check this setting";
  if (state.enabled && state.active) return "On";
  // Switched on, but rcS.local won't bind the copy over a hal that isn't the
  // stock build (after a firmware update, say): it stays off until turned off.
  if (state.enabled) return state.supported ? "On after the hub restarts" : "Not available on this hub's remote software; turn it off to clear";
  if (state.active) return "Off after the hub restarts";
  return state.supported ? "Off" : "Not available on this hub";
}

/**
 * The Settings switch's status line for USB Ethernet (/api/usb-eth):
 * `undefined` while loading, `null` when it couldn't be read, and `busy`
 * ("saving" or "").
 */
const USB_ETH_REASONS = {
  phy_not_ready: "USB PHY not ready",
  deps_timeout: "USB drivers did not load in time",
  controller_registered_unbound: "USB controller did not start",
  kernel_or_slot_check_failed: "kernel check failed",
  driver_load_failed: "adapter driver failed to load",
  no_network_interface: "no wired network interface appeared",
  worker_stopped: "stopped unexpectedly, back on Wi-Fi",
  route_apply_failed: "wired routing could not be applied",
  unsupported_chipset: "unsupported chipset",
  no_usb_device: "no adapter found",
  static_invalid: "static address settings need fixing",
};

/* Enabled (the saved switch) is not operational (traffic can use the
 * cable). The hub reports both; this line must never call a merely
 * enabled hub "Ethernet + Wi-Fi". Operational on another network than the
 * hub's gateway (separateNetwork) is only an extra address: local traffic
 * stays on Wi-Fi. The Wired Ethernet page (ethernet-model.js) says more. */
export function usbEthStatus(state, busy = "") {
  if (busy === "saving") return "Applying…";
  if (state === undefined) return "Checking…";
  if (!state) return "Couldn't check USB Ethernet";
  if (!state.supported) {
    return state.kernel === "unknown" ? "USB Ethernet files missing · install again" : "Not available on this hub's kernel";
  }
  const dev = state.usbProduct || state.usbDevice || "";
  if (state.enabled) {
    const operational = state.operational ??
      (!state.state || state.state === "operational"
        ? Boolean(state.ifname && state.carrier && state.ipv4)
        : false);
    if (operational && state.ifname) {
      const how = state.separateNetwork ? "Wi-Fi · cable on another network"
        : state.wifiSuspended ? "Ethernet · Wi-Fi off"
          : "Ethernet + Wi-Fi";
      const parts = [how, state.ifname, state.ipv4 || "DHCP…"];
      if (dev) parts.push(dev);
      return parts.join(" · ");
    }
    switch (state.state) {
      case "starting":
        return "Turning on… waiting for the USB controller";
      case "failed":
        return `On, but not working: ${USB_ETH_REASONS[state.reason] || (state.reason || "startup failed").replaceAll("_", " ")}`;
      case "degraded_routing":
        if (state.reason === "prefix_mismatch") return `On${state.ifname ? ` · ${state.ifname}` : ""} · Subnet mask differs from Wi-Fi's · using Wi-Fi`;
        return "On, but wired replies are not confirmed on the cable: routing could not be applied";
      case "gateway_unreachable":
        return `On${state.ifname ? ` · ${state.ifname}` : ""} · Router not answering through the cable · using Wi-Fi`;
      case "adapter_absent":
        if (state.reason === "interface_gone") return "On · Adapter disconnected";
        return "On · Waiting for self-powered OTG Ethernet adapter";
      case "adapter_unsupported":
        return dev ? `On · ${dev} (unsupported chipset)` : "On · Unsupported USB Ethernet chipset";
      case "awaiting_carrier_dhcp":
      case "nic_not_bound":
        if (state.ifname && state.reason === "gateway_check") return `On · ${state.ifname} · Checking the router…`;
        if (state.ifname) {
          const waiting = state.ipMode === "static" ? "Setting the static address…" : "Waiting for DHCP…";
          return `On · ${state.ifname} · ${state.carrier ? waiting : "No link"}`;
        }
        return "On · Waiting for the wired link";
      case "stopped":
        return "On, but stopped";
      case "platform_unbound":
      case "deps_unavailable":
      case "platform_absent":
        return "On, but not working: USB controller did not start";
      default:
        break;
    }
    if (state.ifname) {
      const parts = ["On", state.ifname];
      if (state.carrier) parts.push(state.ipv4 || "DHCP…");
      else parts.push("No link");
      if (dev) parts.push(dev);
      return parts.join(" · ");
    }
    if (dev) return `On · ${dev} (unsupported chipset)`;
    return "On · Waiting for self-powered OTG Ethernet adapter";
  }
  if (dev) return `Wi-Fi only · ${dev} detected`;
  return "Wi-Fi only · Self-powered OTG Ethernet adapter";
}

/** A line for the pairing pop-up about one pairing window's outcome; "" when there's nothing to celebrate. */
export function pairedMessage(outcome) {
  if (!outcome) return "";
  if (outcome.status === "already") return "That remote was already paired with this hub, so it kept its slot and nothing else changed.";
  if (outcome.status !== "paired" || !outcome.added?.length) return "";
  const lines = outcome.added.map((r) => `${r.name} paired in slot ${r.slot}.`);
  for (const r of outcome.sharing ?? []) {
    const twins = (outcome.remotes ?? []).filter((o) => o.equadId === r.equadId && o.slot !== r.slot).map((o) => o.slot);
    if (twins.length) lines.push(`It does the same as the ${r.short} in slot ${twins.join(", ")}: remotes of one model share their buttons.`);
  }
  if (outcome.replaced?.length) {
    lines.push(`It replaced the older ${outcome.replaced.map((r) => `${r.short} in slot ${r.slot}`).join(", ")}.`);
  }
  if (addedScreenRemotes(outcome).length) lines.push(CRADLE_STEP, ...CRADLE_SEQUENCE.slice(1));
  return lines.join(" ");
}

/**
 * Paired remotes grouped by model (EquadID), in slot order: one entry per
 * model with its `slots` and their `skinIds`. Remotes of one model share that model's maps, so
 * the page sets them up once.
 */
export function remoteModels(remotes) {
  const byModel = new Map();
  for (const r of remotes ?? []) {
    const model = byModel.get(r.equadId);
    if (model) {
      model.slots.push(r.slot);
      model.skinIds.push(r.skinId);
      // Two screen remotes of different skins (a Touch and a 950) are one model here.
      if (model.name !== r.name) Object.assign(model, KINDS[r.equadId] ?? {});
    } else byModel.set(r.equadId, { ...r, slots: [r.slot], skinIds: [r.skinId] });
  }
  return [...byModel.values()];
}

/**
 * What one pairing window did, from the slot tables read before and after
 * it. `status`:
 *   "paired"    a remote joined (`replaced` lists older ones of its kind hal
 *               dropped; `sharing`, those that joined another remote of
 *               their model and share its buttons)
 *   "lost"      a remote of another kind is gone; the page must say so loudly
 *   "already"   a remote paired but no slot changed: it was this hub's already and kept its slot
 *   "timeout"   nothing joined in the window
 *   "unknown"   the table couldn't be read afterwards
 */
export function pairOutcome({ before, after, pair } = {}) {
  const was = parseRfInfo(before);
  const now = parseRfInfo(after);
  const reported = halReply(pair);
  // A remote that pairs into the slot it already had gets code 200 with no
  // data (seen on hardware 2026-10-31); a window nobody used gets 500.
  const halPaired = Number(reported?.code) === 200;
  if (!was || !now) {
    return { status: "unknown", added: [], removed: [], replaced: [], lost: [], sharing: [], halPaired };
  }
  const wasIds = new Set(was.remotes.map(remoteIdentity));
  const nowIds = new Set(now.remotes.map(remoteIdentity));
  const added = now.remotes.filter((r) => !wasIds.has(remoteIdentity(r)));
  const removed = was.remotes.filter((r) => !nowIds.has(remoteIdentity(r)));
  const addedKinds = new Set(added.map((r) => r.equadId));
  const replaced = removed.filter((r) => addedKinds.has(r.equadId));
  const lost = removed.filter((r) => !addedKinds.has(r.equadId));
  const sharing = added.filter((r) => now.remotes.some((o) => o.equadId === r.equadId && o.slot !== r.slot));
  let status;
  if (lost.length) status = "lost";
  else if (added.length) status = "paired";
  else status = halPaired ? "already" : "timeout";
  return { status, added, removed, replaced, lost, sharing, halPaired, remotes: now.remotes };
}

/* -- Activity buttons (<EquadID>Root) -----------------------------------------
   A remote without a screen has three; each takes an activity on a press
   and another on a long press, as Logitech's app set them up. Every such
   remote has its own root map. */

export const ACTIVITY_BUTTONS = [
  { key: "WatchTVActivity", label: "TV" },
  { key: "MovieActivity", label: "Movie" },
  { key: "MusicActivity", label: "Music" },
];

const PRESS = "ButtonAction";
const LONG_PRESS = "ButtonLongPressAction";

function maps(config) {
  return config?.mapList?.ButtonMaps ?? [];
}

function activityIds(config) {
  return new Set((config?.activityList?.Activities ?? []).map((a) => String(a["Id-"])));
}

function rootMap(config, remote) {
  return maps(config).find((m) => m?.ButtonMapIdentifier === rootMapId(remote)) ?? null;
}

/* "" for no action; the activity id for an activity action; null for any
   other action, which the page leaves alone. */
function actionActivity(action) {
  if (!action) return "";
  if (String(action.__type ?? "").includes("ButtonActivityAction")) return String(action["ActivityId-"] ?? "");
  return null;
}

/**
 * The three activity buttons as rows: { key, label, press, longPress } where
 * press/longPress are an activity id, "" for nothing, or null for an action
 * this page doesn't edit. `missing` lists ids that name a deleted activity.
 */
export function readActivityButtons(config, remote = SMART_CONTROL_EQUAD) {
  const map = rootMap(config, remote);
  const known = activityIds(config);
  const rows = ACTIVITY_BUTTONS.map(({ key, label }) => {
    const button = map?.Buttons?.find((b) => b?.ButtonKey === key);
    const press = actionActivity(button?.[PRESS]);
    const longPress = actionActivity(button?.[LONG_PRESS]);
    return {
      key,
      label,
      press,
      longPress,
      missing: [press, longPress].filter((id) => id && !known.has(id)),
    };
  });
  return { hasRoot: Boolean(map), rows };
}

function activityAction(activityId, eventType) {
  return {
    __type: "ButtonActivityAction",
    "ActivityId-": Number(activityId),
    Order: 0,
    EventType: eventType,
    Id: 0,
  };
}

function harmonyDate() {
  return `/Date(${Date.now()}+0000)/`;
}

/* Surface identities for a new map of this remote, borrowed from one of its
   maps that has them (activity map first, then root, then any map of that
   remote). A screen remote (16417) never borrows Smart Control/Companion
   surface ids (stays null when no 16417 map has them); no-screen remotes fall
   back to any activity/root map, as Logitech gave a Companion the Smart Control's. */
function remoteSurface(config, remote) {
  const prefix = String(remote ?? "");
  const has = (m) => m && (m["SurfaceId-"] ?? m["ButtonMapSurfaceId-"]) != null;
  const id = (m) => String(m?.ButtonMapIdentifier ?? "");
  const all = maps(config);
  const own = all.find((m) => has(m) && String(m?.__type ?? "").includes("ActivityButtonMap") && id(m).startsWith(`${prefix}Activity`))
    ?? all.find((m) => has(m) && id(m) === `${prefix}Root`)
    ?? all.find((m) => has(m) && id(m).startsWith(prefix));
  const source = own
    ?? (prefix === TOUCH_EQUAD
      ? {}
      : all.find((m) => has(m) && String(m?.__type ?? "").includes("ActivityButtonMap"))
        ?? all.find((m) => has(m) && id(m).endsWith("Root"))
        ?? all.find((m) => has(m))
        ?? {});
  return {
    "ButtonMapSurfaceId-": source["ButtonMapSurfaceId-"] ?? null,
    "RemoteId-": source["RemoteId-"] ?? null,
    "SurfaceId-": source["SurfaceId-"] ?? null,
  };
}

/* The hub refuses a MapList that names a deleted activity anywhere, so a
   button left on one saves as nothing. */
function keptActivity(known, id) {
  return id && known.has(String(id)) ? String(id) : "";
}

/**
 * MapList with the activity buttons set as `rows` says. A row's press or
 * longPress is an activity id or "" for nothing; null leaves that action
 * as it is. Only buttons whose action changes are touched, a button still
 * on a deleted activity is cleared (a new choice must exist), and a missing
 * root map for `remote` is created. Returns { mapList, changed }.
 */
export function buildActivityButtonsMapList(config, rows, remote = SMART_CONTROL_EQUAD) {
  const known = activityIds(config);
  const mapList = cloneJsonResource(config?.mapList ?? { ButtonMaps: [] });
  if (!Array.isArray(mapList.ButtonMaps)) mapList.ButtonMaps = [];
  const alloc = createAllocator(config);
  let map = mapList.ButtonMaps.find((m) => m?.ButtonMapIdentifier === rootMapId(remote));
  const created = !map;
  if (!map) {
    map = {
      "ButtonMapId-": alloc.mapId(),
      Buttons: [],
      ...remoteSurface(config, remote),
      __type: "RootButtonMap",
      ButtonMapIdentifier: rootMapId(remote),
      DateModified: harmonyDate(),
      Sequences: null,
    };
  }
  if (!Array.isArray(map.Buttons)) map.Buttons = [];
  let changed = false;
  for (const row of rows) {
    if (!ACTIVITY_BUTTONS.some((b) => b.key === row.key)) continue;
    let button = map.Buttons.find((b) => b?.ButtonKey === row.key);
    for (const [field, value, eventType] of [[PRESS, row.press, 1], [LONG_PRESS, row.longPress, 2]]) {
      if (value === null || value === undefined) continue;
      const current = actionActivity(button?.[field]);
      let wanted = String(value);
      if (wanted && !known.has(wanted)) {
        if (wanted !== current) throw new Error("An activity button names an activity that no longer exists.");
        wanted = keptActivity(known, wanted);
      }
      if (current === wanted) continue;
      if (!button) {
        if (!wanted) continue;
        button = {
          ButtonId: alloc.id(),
          __type: "HardRemoteButton",
          [PRESS]: null,
          ButtonDoublePressAction: null,
          FunctionGroupType: 0,
          ButtonState: 1,
          ButtonKey: row.key,
          [LONG_PRESS]: null,
        };
        map.Buttons.push(button);
      }
      button[field] = wanted ? activityAction(wanted, eventType) : null;
      changed = true;
    }
  }
  if (changed) {
    map.DateModified = harmonyDate();
    if (created) mapList.ButtonMaps.push(map);
  }
  return { mapList, changed };
}

/**
 * After a save the hub didn't confirm: does the hub's config now hold the
 * rows that were sent ("saved"), the rows it had before ("unchanged"), or
 * something else ("changed")?
 */
export function activityButtonsSaveOutcome(config, baseRows, sentRows, remote = SMART_CONTROL_EQUAD) {
  const now = readActivityButtons(config, remote).rows;
  const known = activityIds(config);
  const matches = (value, hub, kept) => value === null || value === undefined || hub === (kept ? keptActivity(known, value) : String(value));
  const same = (rows, kept) => rows.every((row) => {
    const hub = now.find((r) => r.key === row.key);
    return hub && matches(row.press, hub.press, kept) && matches(row.longPress, hub.longPress, kept);
  });
  if (same(sentRows, true)) return "saved";
  if (same(baseRows, false)) return "unchanged";
  return "changed";
}

/* -- Keys for a remote missing its activity maps ------------------------------
   Pairing writes nothing to MapList, Logitech's setup made activity maps
   only for the remotes the account had, and older Melodious builds omitted
   16417Activity<id> on screen-remote-only hubs (issues #86, #250). When
   <EquadID>Activity<id> is absent, the engine silently drops presses while
   that activity runs. These give any paired remote with keys (with or
   without a screen) a map for every activity it lacks, with the command
   keys another remote already has there. */

const COMMAND_ACTION = "ButtonCommandAction";

function isCommandAction(action) {
  return Boolean(action) && String(action.__type ?? "").includes(COMMAND_ACTION) && Boolean(action.CommandName);
}

function pairedKeyRemotes(remotes) {
  const paired = new Set((remotes ?? []).map((r) => String(r?.equadId ?? r)));
  return KEY_REMOTES.filter((r) => paired.has(r));
}

/**
 * The activities a paired remote with keys (screen or no-screen) has no map
 * for: [{ remote, activityId, name }], by remote then activity order.
 * `remotes` is the paired remotes (parseRfInfo's) or their EquadIDs.
 */
export function missingRemoteActivityMaps(config, remotes) {
  const have = new Set(maps(config).map((m) => String(m?.ButtonMapIdentifier ?? "")));
  const activities = (config?.activityList?.Activities ?? [])
    .slice()
    .sort((a, b) => (a.ActivityOrder ?? 0) - (b.ActivityOrder ?? 0));
  const missing = [];
  for (const remote of pairedKeyRemotes(remotes)) {
    for (const activity of activities) {
      const activityId = String(activity["Id-"]);
      if (have.has(`${remote}Activity${activityId}`)) continue;
      missing.push({
        remote,
        activityId,
        name: activity.Name || activity.ActivityDisplayName || `Activity ${activityId}`,
      });
    }
  }
  return missing;
}

/* The keys a new map of `remote` starts with in an activity: those another
   remote has there, a remote without a screen first, then one with a screen
   (no number keys). hal names every no-screen remote's keys from one table,
   so no-screen -> no-screen keeps the names they have, also ones this editor
   doesn't list (Logitech's UpArrow, say); any conversion involving a screen
   remote respells and filters through keyOn (Dvr <-> DVR, no hard number keys
   on 16417). Command keys and sequence keys both carry over (#369), with
   the sequences they run copied into the new map; home control actions
   stay with the map they were made in. */
function borrowedKeys(config, remote, activityId, alloc) {
  const others = [...NO_SCREEN_REMOTES, ...KEY_REMOTES.filter((r) => !NO_SCREEN_REMOTES.includes(r))]
    .filter((r) => r !== remote);
  for (const other of others) {
    const source = maps(config).find((m) => m?.ButtonMapIdentifier === `${other}Activity${activityId}`);
    const buttons = [];
    const sequences = [];
    const seenSeq = new Set();
    const seen = new Set();
    const isSequenceAction = (action) => Boolean(action)
      && String(action.__type ?? "").includes("ButtonSequenceAction")
      && (Array.isArray(source?.Sequences) ? source.Sequences : [])
        .some((s) => String(s?.SequenceId) === String(action.SequenceId));
    const carry = (action) => {
      if (!action || !String(action.__type ?? "").includes("ButtonSequenceAction")) return;
      const seq = (source.Sequences ?? []).find((s) => String(s?.SequenceId) === String(action.SequenceId));
      if (seq && !seenSeq.has(String(seq.SequenceId))) {
        seenSeq.add(String(seq.SequenceId));
        sequences.push(cloneJsonResource(seq));
      }
    };
    const kept = (action) => {
      if (isCommandAction(action)) return cloneJsonResource(action);
      if (isSequenceAction(action)) { carry(action); return cloneJsonResource(action); }
      return null;
    };
    const bothNoScreen = NO_SCREEN_REMOTES.includes(remote) && NO_SCREEN_REMOTES.includes(other);
    for (const button of source?.Buttons ?? []) {
      if (button?.__type !== "HardRemoteButton" || !(isCommandAction(button[PRESS]) || isSequenceAction(button[PRESS]))) continue;
      const key = bothNoScreen ? String(button.ButtonKey ?? "") : keyOn(remote, button.ButtonKey);
      if (!key || seen.has(key)) continue;
      seen.add(key);
      buttons.push({
        ButtonId: alloc.id(),
        __type: "HardRemoteButton",
        [PRESS]: kept(button[PRESS]),
        ButtonDoublePressAction: kept(button.ButtonDoublePressAction),
        FunctionGroupType: remote !== TOUCH_EQUAD && /^Number\d$/.test(key) ? 2 : 0,
        ButtonState: 1,
        ButtonKey: key,
        [LONG_PRESS]: kept(button[LONG_PRESS]),
      });
    }
    if (buttons.length) return { buttons, sequences };
  }
  return { buttons: [], sequences: [] };
}

/**
 * MapList with an activity map for every paired remote with keys (screen or
 * no-screen) that lacks one (missingRemoteActivityMaps). A new map takes the
 * keys another remote has in that activity; with none to take it is empty,
 * which still lets the engine answer Off and the activity buttons from the
 * root map. Existing maps are never touched. Returns { mapList, created }
 * where `created` lists the new maps' identifiers.
 */
export function buildRemoteActivityMapsMapList(config, remotes) {
  const mapList = cloneJsonResource(config?.mapList ?? { ButtonMaps: [] });
  if (!Array.isArray(mapList.ButtonMaps)) mapList.ButtonMaps = [];
  const alloc = createAllocator(config);
  const created = [];
  for (const { remote, activityId } of missingRemoteActivityMaps(config, remotes)) {
    const identifier = `${remote}Activity${activityId}`;
    const surface = remoteSurface(config, remote);
    const borrowed = borrowedKeys(config, remote, activityId, alloc);
    mapList.ButtonMaps.push({
      "ButtonMapId-": alloc.mapId(),
      "ActivityId-": Number(activityId),
      Buttons: borrowed.buttons,
      "ButtonMapSurfaceId-": surface["ButtonMapSurfaceId-"],
      __type: "ActivityButtonMap",
      "RemoteId-": surface["RemoteId-"],
      ButtonMapIdentifier: identifier,
      DateModified: harmonyDate(),
      Sequences: borrowed.sequences,
      "SurfaceId-": surface["SurfaceId-"],
    });
    created.push(identifier);
  }
  return { mapList, created };
}

/**
 * After a save the hub didn't confirm: does the hub's config now hold every
 * map that was sent ("saved"), none of them ("unchanged"), or some ("changed")?
 */
export function remoteActivityMapsSaveOutcome(config, created) {
  const have = new Set(maps(config).map((m) => String(m?.ButtonMapIdentifier ?? "")));
  const landed = (created ?? []).filter((id) => have.has(id)).length;
  if (landed === (created ?? []).length) return "saved";
  return landed ? "changed" : "unchanged";
}

/* -- Keys across remotes ------------------------------------------------------
   Every remote with keys has its own key map per activity, which Logitech
   fills alike and the editor keeps alike unless the owner sets a key for
   one remote only. This lists, per activity, where one remote's keys differ
   from each other remote's. Only keys both remotes physically have are
   compared (remotes with a screen have no number keys). */

const ACTION_FIELDS = [PRESS, LONG_PRESS, "ButtonDoublePressAction"];

function hardButtons(map) {
  return (map?.Buttons ?? []).filter((b) => b?.__type === "HardRemoteButton" && ACTION_FIELDS.some((f) => b?.[f]));
}

/* A remote's hard key with an action, by any remote's spelling. */
function keyButton(map, remote, key) {
  const name = keyOn(remote, key);
  return name ? hardButtons(map).find((b) => b.ButtonKey === name) ?? null : null;
}

/**
 * Per activity, how `remote`'s keys compare with each of `others`':
 * { activityId, name, hasMap, others: [{ remote, hasMap, differ, mineOnly,
 * theirsOnly }] }. Key names are in `remote`'s spelling. `hasMap` false
 * means that remote has no keys in the activity; nothing is compared then.
 */
export function keyComparison(config, remote, others = []) {
  const byId = new Map(maps(config).map((m) => [m?.ButtonMapIdentifier, m]));
  return (config?.activityList?.Activities ?? [])
    .slice()
    .sort((a, b) => (a.ActivityOrder ?? 0) - (b.ActivityOrder ?? 0))
    .map((activity) => {
      const id = String(activity["Id-"]);
      const mine = byId.get(`${remote}Activity${id}`) ?? null;
      return {
        activityId: id,
        name: activity.Name || activity.ActivityDisplayName || `Activity ${id}`,
        hasMap: Boolean(mine),
        others: others.map((other) => {
          const theirs = byId.get(`${other}Activity${id}`) ?? null;
          const result = { remote: String(other), hasMap: Boolean(theirs), differ: [], mineOnly: [], theirsOnly: [] };
          if (!mine || !theirs) return result;
          const keys = new Set([...hardButtons(mine), ...hardButtons(theirs)]
            .map((b) => keyOn(remote, b.ButtonKey))
            .filter((k) => k && keyOn(other, k)));
          for (const key of [...keys].sort()) {
            const a = keyButton(mine, remote, key);
            const b = keyButton(theirs, other, key);
            if (a && b && sameButton(a, b)) continue;
            if (a && b) result.differ.push(key);
            else if (a) result.mineOnly.push(key);
            else result.theirsOnly.push(key);
          }
          return result;
        }),
      };
    });
}

/* -- Remote setup diagnostics -------------------------------------------------
   GET /api/remotes/diagnostics answers with the hub's saved setup (read
   without ever returning an id or a credential), what the paired remotes are,
   what the 5-minute capture is doing, and a plain-English verdict the hub works
   out from both. These turn that answer into rows, a status line, a polling
   rule and the file people attach to an issue (#422, #380, #278). The hub masks
   every line before it is kept; buildDiagnosticsReport() masks once more. */

/** What the page tells someone to do, in order. */
export const DIAGNOSTICS_STEPS = [
  "Click Start.",
  "Lift the paired remote off its powered cradle for 15 seconds, then set it back on the cradle near the hub.",
  "Watch the live status and the verdict. They update by themselves, and the check ends early if you click Stop.",
];

/** How often the page reads the capture while it runs. */
export const DIAGNOSTICS_POLL_MS = 2000;

/* Verdict code -> how the page shows it. An unknown code (a newer hub) is
   shown with the hub's own words and the neutral tone. */
const VERDICT_TONES = {
  ready: "info",
  waiting: "pending",
  waiting_for_sync: "pending",
  syncing: "pending",
  completed: "ok",
  never_asked: "warn",
  stopped_before_sync: "warn",
  unchanged_no_sync: "warn",
  sync_unfinished: "warn",
  no_screen_remote: "warn",
  account_conflict: "error",
  hub_state_invalid: "error",
  fetch_failed: "error",
};

export const DIAGNOSTICS_VERDICT_CODES = Object.keys(VERDICT_TONES);

/**
 * The verdict box: { code, tone, title, detail, pending }. `tone` is one of
 * ok, info, pending, warn, error; `pending` is true while the check is still
 * waiting on the remote. Null when the hub sent no verdict.
 */
export function diagnosticsVerdict(snapshot) {
  const v = snapshot?.verdict;
  if (!v || typeof v !== "object" || !v.code) return null;
  const tone = VERDICT_TONES[v.code] ?? "info";
  return {
    code: String(v.code),
    tone,
    title: String(v.title || "Result"),
    detail: String(v.detail || ""),
    pending: tone === "pending",
    repair: diagnosticsRepair(v.repair),
  };
}

/**
 * The repair the hub offers for a verdict (#278): { kind, available, backup,
 * steps, keeps } when "Repair hub setup" can be pressed, { kind, available:
 * false, reason } when the hub says it can't be yet (the cloud blocker is
 * off), null when the hub offers none or sends something this page doesn't
 * know (a newer hub). The steps are the hub's own words: the page shows them
 * before it sends anything.
 */
export function diagnosticsRepair(repair) {
  if (!repair || typeof repair !== "object") return null;
  /* "doctor" (Sprint 3): every other problem the hub repairs itself at boot;
     the button restarts it. Same shape, so the page shows it the same way. */
  const kind = repair.kind === "mode2" || repair.kind === "doctor" ? repair.kind : null;
  if (!kind) return null;
  if (repair.available !== true) {
    return { kind, available: false, reason: String(repair.reason || "") };
  }
  const steps = Array.isArray(repair.steps) ? repair.steps.map((x) => String(x)).filter(Boolean) : [];
  if (!steps.length) return null;
  return {
    kind,
    available: true,
    backup: String(repair.backup || ""),
    steps,
    keeps: String(repair.keeps || ""),
  };
}

/** What the hub doctor changed at boot, as the hub wrote it (Sprint 3). */
export function diagnosticsDoctorLog(snapshot) {
  const list = Array.isArray(snapshot?.doctor) ? snapshot.doctor : [];
  return list.map((x) => String(x)).filter(Boolean).slice(-10);
}

/* One explicit remote sample. The hub returns only approved fields; these
 * helpers format them for the existing diagnostics card and its text report. */
export function remoteTime(seconds) {
  const value = Number(seconds);
  if (!Number.isFinite(value) || value <= 0) return "time unknown";
  const date = new Date(value * 1000);
  return Number.isNaN(date.getTime()) ? "time unknown" : date.toISOString();
}

function remoteReading(reading) {
  if (!reading || typeof reading !== "object") return { text: "Not read", tone: "muted", at: "time unknown" };
  const at = remoteTime(reading.at);
  if (reading.status === "ok") {
    return { text: reading.value === null || reading.value === undefined ? "Read" : String(reading.value), tone: "ok", at };
  }
  if (reading.status === "timeout") return { text: "Unknown (timed out)", tone: "warn", at };
  if (reading.status === "error") {
    const code = Number.isInteger(reading.code) && reading.code >= 0 ? ` (code ${reading.code})` : "";
    return { text: `Unknown (read failed${code})`, tone: "warn", at };
  }
  return { text: "Not read", tone: "muted", at };
}

function remoteRow(label, reading, detail = "") {
  const info = remoteReading(reading);
  return { label, value: info.text, tone: info.tone, at: info.at, detail };
}

function remoteUnitRow(label, reading, unit = "", detail = "") {
  const row = remoteRow(label, reading, detail);
  if (reading?.status === "ok" && reading.value !== null && reading.value !== undefined) row.value = `${reading.value}${unit}`;
  return row;
}

const remoteNumber = (value) => value === null || value === undefined || Number(value) < 0 ? "unknown" : String(value);

function remoteDigestRows(digest) {
  const reading = digest?.reading;
  const at = remoteTime(reading?.at);
  const read = remoteReading(reading);
  return [
    { label: "Read", value: read.text, tone: read.tone, at, detail: "" },
    {
      label: "Versions",
      value: `config ${remoteNumber(digest?.configVersion)} · content ${remoteNumber(digest?.contentVersion)} · state ${remoteNumber(digest?.stateVersion)}`,
      tone: "muted", at, detail: "",
    },
    {
      label: "Mode and setup",
      value: `mode ${remoteNumber(digest?.mode)} · setup complete ${digest?.setupComplete ?? "unknown"} · sync status ${remoteNumber(digest?.syncStatus)}`,
      tone: "muted", at, detail: "",
    },
  ];
}

export function remoteDiagnosticsNotice(remote) {
  if (!remote) return null;
  const diverged = remote.divergence?.index?.match === "no";
  return {
    text: String(remote.message || "Remote read-back finished."),
    tone: remote.status === "ok" && !diverged ? "ok" : "warn",
  };
}

export function remoteDiagnosticsSections(remote) {
  if (!remote) return [];
  const sections = [];
  const divergence = remote.divergence ?? {};
  const index = divergence.index ?? {};
  const rf = remote.rf ?? {};
  const health = remote.health ?? {};
  const crashes = remote.crashLogs ?? {};
  const exposure = remote.exposure ?? {};

  const rfParts = [
    `link losses ${remoteNumber(rf.linkLoss)}`,
    `IO errors ${remoteNumber(rf.ioError)}`,
    `timeouts ${remoteNumber(rf.timeout)}`,
    `message sequence errors ${remoteNumber(rf.msgSeqError)}`,
    `RX/TX objects ${remoteNumber(rf.rxObjects)}/${remoteNumber(rf.txObjects)}`,
  ];
  const slots = Array.isArray(rf.slots) ? rf.slots.map((s) => `slot ${s.slot} link ${s.link}`) : [];
  if (slots.length) rfParts.push(slots.join(", "));
  else if (rf.linkFlagAvailable === false) rfParts.push("current-link flag not exposed by stock hot.stats");
  sections.push({
    title: "Remote answer and RF",
    note: "Counters are not a current-link flag. The ping result is shown separately.",
    rows: [
      remoteRow("Remote ping", remote.ping),
      { label: "RF counters (hot.stats)", value: rfParts.join(" · "), tone: "muted", at: remoteTime(rf.reading?.at), detail: "" },
    ],
  });

  const match = index.match || "unknown";
  const indexValue = match === "yes"
    ? `All ${Number(index.matched) || 0} compared records match`
    : match === "no"
      ? `${Number(index.matched) || 0} match · ${Number(index.different) || 0} differ · ${Number(index.remoteOnly) || 0} only on remote · ${Number(index.hubOnly) || 0} only on hub`
      : `Comparison unknown${Number(index.unknown) ? ` (${Number(index.unknown)} unknown)` : ""}`;
  const indexRows = [{
    label: "Remote committed etags vs hub current etags",
    value: indexValue,
    tone: match === "yes" ? "ok" : match === "no" ? "warn" : "muted",
    at: remoteTime(index.remote?.at),
    detail: `Hub read ${remoteTime(index.hub?.at)}`,
  }];
  for (const resource of Array.isArray(index.resources) ? index.resources : []) {
    if (resource.status === "unknown") continue;
    indexRows.push({
      label: `Etag ${resource.name}`,
      value: String(resource.status).replaceAll("_", " "),
      tone: resource.status === "match" ? "ok" : "warn",
      at: remoteTime(index.remote?.at),
      detail: "",
    });
  }
  sections.push({ title: "Divergence", note: index.role || "Raw etag values are withheld; only the comparison is shown.", rows: indexRows });
  sections.push({
    title: "Last successful sync (remote local time)",
    rows: [remoteRow("SyncCounter.json", divergence.syncCounter?.reading)],
  });
  for (const [key, fallback] of [["uiDigest", "Remote UI copy"], ["engineDigest", "Remote engine copy"], ["hubDigest", "Hub engine copy"]]) {
    const digest = divergence[key];
    if (!digest) continue;
    sections.push({ title: digest.role || fallback, rows: remoteDigestRows(digest) });
  }
  if (divergence.cachedHub) {
    const cached = divergence.cachedHub;
    const read = remoteReading(cached.reading);
    sections.push({
      title: cached.role || "Cached hub record; it may describe a different hub",
      rows: [
        { label: "Read", value: read.text, tone: read.tone, at: read.at, detail: "" },
        {
          label: "Cached values",
          value: `firmware ${cached.fwVer || "unknown"} · skin ${cached.skin || "unknown"} · link ${cached.linkHw || "unknown"}`,
          tone: "muted", at: read.at, detail: "Serial number, Bluetooth address and other identifiers are not shown",
        },
      ],
    });
  }

  const backlightDetail = `actual ${remoteTime(health.backlight?.at)} · max ${remoteTime(health.backlightMax?.at)}`;
  const ledDetail = `actual ${remoteTime(health.led?.at)} · max ${remoteTime(health.ledMax?.at)}`;
  const backlight = remoteUnitRow("Backlight actual / maximum", health.backlight, "", backlightDetail);
  if (health.backlight?.status === "ok" && health.backlightMax?.status === "ok") {
    backlight.value = `${health.backlight.value} / ${health.backlightMax.value}`;
  } else {
    backlight.value += `; maximum ${remoteReading(health.backlightMax).text}`;
  }
  const led = remoteUnitRow("LED actual / maximum", health.led, "", ledDetail);
  if (health.led?.status === "ok" && health.ledMax?.status === "ok") {
    led.value = `${health.led.value} / ${health.ledMax.value}`;
  } else {
    led.value += `; maximum ${remoteReading(health.ledMax).text}`;
  }
  sections.push({
    title: "Health",
    rows: [
      remoteUnitRow("Battery voltage", health.batteryVoltage, " V"),
      remoteUnitRow("Fuel-gauge SoC", health.fuelGaugeSoc, " %"),
      remoteUnitRow("Charge current", health.chargeCurrent, " A"),
      remoteUnitRow("Temperature", health.temperature, " °C"),
      remoteUnitRow("Power source", health.powerSource),
      backlight,
      led,
    ],
  });

  const crashRows = [remoteRow("Directory listing", crashes.reading)];
  for (const entry of Array.isArray(crashes.entries) ? crashes.entries : []) {
    crashRows.push({
      label: String(entry.name),
      value: `size unknown · ${entry.date || "date unknown"}${entry.dateRole ? ` (${entry.dateRole})` : ""}`,
      tone: "muted",
      at: remoteTime(crashes.reading?.at),
      detail: "",
    });
  }
  sections.push({ title: "Crash logs", note: crashes.sizeReason || "No crash log contents are downloaded.", rows: crashRows });

  const exposureRows = [remoteUnitRow("USB-Ethernet detection", exposure.reading)];
  const notices = [];
  if (exposure.status === "usb_ethernet") {
    exposureRows.push({
      label: "Stock listeners",
      value: (Array.isArray(exposure.services) ? exposure.services : []).map((s) => `${s.port} on ${s.bind} (${s.owner})`).join(" · "),
      tone: "warn",
      at: remoteTime(exposure.reading?.at),
      detail: "Detection and documentation only; no bind or firewall change",
    });
    if (exposure.warning) notices.push({ text: String(exposure.warning), tone: "warn" });
  }
  sections.push({ title: "USB-Ethernet exposure", rows: exposureRows, notices });
  return sections;
}

const modeRow = {
  number3: ["3", "ok"],
  number2: ["2, the mode of a hub set up as an Extender, but a remote needs the number 3", "error"],
  string3: ["The text \"3\", but a remote needs the number 3", "error"],
  missing: ["Not set", "error"],
  other: ["Not 3", "error"],
};

function remotesRow(checks) {
  const r = checks?.remotes;
  if (!r) return { key: "remotes", label: "Paired remotes", value: "Not read", tone: "muted" };
  if (r.pairingOpen) return { key: "remotes", label: "Paired remotes", value: "A pairing window is open, so the list was not read", tone: "muted" };
  if (r.skipped) return { key: "remotes", label: "Paired remotes", value: "Not read while the check runs", tone: "muted" };
  if (!r.read) return { key: "remotes", label: "Paired remotes", value: "The hub's radio did not answer", tone: "warn" };
  const paired = Array.isArray(r.paired) ? r.paired : [];
  if (!paired.length) return { key: "remotes", label: "Paired remotes", value: "None", tone: "warn" };
  const names = paired.map((p) => `${remoteKind(p.equadId, p.skinId).short} (slot ${p.slot})`).join(", ");
  const screens = paired.filter((p) => remoteKind(p.equadId, p.skinId).role === "screen").length;
  return {
    key: "remotes",
    label: "Paired remotes",
    value: screens ? names : `${names}. None has a screen, and only a remote with a screen asks for its setup`,
    tone: screens ? "ok" : "warn",
  };
}

/**
 * The instant checks as rows: { key, label, value, tone } with tone ok, warn,
 * error or muted (not read). `checks` is the snapshot's `checks` member.
 */
export function diagnosticsChecks(snapshot) {
  const c = snapshot?.checks ?? {};
  const prefs = c.preferences ?? {};
  const digest = c.statedigest ?? {};
  const context = c.context ?? {};
  const rows = [remotesRow(c)];
  if (c.multiRemote) {
    rows.push({ key: "multiRemote", label: "Multiple remotes of one model", value: c.multiRemote.active ? "On" : c.multiRemote.enabled ? "On after a restart" : "Off", tone: "muted" });
  }
  if (c.twoScreen) {
    const text = { on: "On", off: "Off", once: "On for the next start", serial: "On (serial)", "serial-once": "On for the next start (serial)" }[c.twoScreen] ?? String(c.twoScreen);
    rows.push({ key: "twoScreen", label: "Two remotes with a screen", value: text, tone: "muted" });
  }
  if (!prefs.read) {
    rows.push({ key: "mode", label: "Setup mode", value: "Not read", tone: "muted" });
  } else {
    const [text, tone] = modeRow[prefs.mode] ?? ["Unknown", "muted"];
    rows.push({ key: "mode", label: "Setup mode", value: text, tone });
    rows.push({
      key: "accountId", label: "Account id",
      value: prefs.accountId === "present" ? "Present" : "Missing",
      tone: prefs.accountId === "present" ? "ok" : "error",
    });
    const discovery = { stock: ["Stock address", "ok"], custom: ["Not the stock address", "error"], missing: ["Missing", "error"] }[prefs.discoveryServer] ?? ["Unknown", "muted"];
    rows.push({ key: "discoveryServer", label: "Discovery server", value: discovery[0], tone: discovery[1] });
  }
  if (!digest.read) {
    rows.push({ key: "setupComplete", label: "Setup complete flag", value: "Not read", tone: "muted" });
  } else {
    const ok = digest.isSetupComplete === "true";
    rows.push({
      key: "setupComplete", label: "Setup complete flag",
      value: ok ? "Set" : digest.isSetupComplete === "false" ? "Not set: a remote will not sync" : "Missing: a remote will not sync",
      tone: ok ? "ok" : "error",
    });
  }
  if (context.present === undefined) {
    rows.push({ key: "context", label: "Context file", value: "Not read", tone: "muted" });
  } else if (!context.present) {
    rows.push({ key: "context", label: "Context file", value: "Missing", tone: "error" });
  } else {
    rows.push({
      key: "context", label: "Context file",
      value: context.indexed ? "Present and listed in the resource index" : "Present, but not listed in the resource index",
      tone: context.indexed ? "ok" : "error",
    });
    rows.push({
      key: "setupSession", label: "Setup session",
      value: context.setupSessionType0 === "yes" ? "Type 0" : context.setupSessionType0 === "no" ? "Not type 0" : "Not read",
      tone: context.setupSessionType0 === "yes" ? "ok" : context.setupSessionType0 === "no" ? "error" : "muted",
    });
  }
  return rows;
}

const clock = (seconds) => {
  const s = Math.max(0, Math.round(Number(seconds) || 0));
  return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, "0")}`;
};

function plural(n, one, many) {
  return `${n} ${n === 1 ? one : many}`;
}

/**
 * The capture's live status: { running, state, text }. `running` is what the
 * page keys polling and the Start / Stop buttons on.
 */
export function diagnosticsCaptureStatus(snapshot) {
  const cap = snapshot?.capture;
  if (!cap) return { running: false, state: "unknown", text: "" };
  const kept = plural(Number(cap.lines) || 0, "line", "lines");
  switch (cap.state) {
    case "running":
      return { running: true, state: "running", text: `Checking, ${clock(cap.remainingSeconds)} left, ${kept} kept` };
    case "stopped":
      return { running: false, state: "stopped", text: `Stopped after ${clock(cap.elapsedSeconds)}, ${kept} kept` };
    case "timeout":
      return { running: false, state: "timeout", text: `Finished after ${clock(cap.elapsedSeconds)}, ${kept} kept` };
    case "done":
      return { running: false, state: "done", text: `Finished early after ${clock(cap.elapsedSeconds)}, because the remote's sync ended, ${kept} kept` };
    case "capped":
      return { running: false, state: "capped", text: `Stopped early: the capture reached its ${Math.round((Number(cap.maxBytes) || 65536) / 1024)} KiB limit, ${kept} kept` };
    case "error":
      return { running: false, state: "error", text: `The capture ended early, ${kept} kept` };
    default:
      return { running: false, state: "idle", text: "No check has run since the hub started." };
  }
}

/** Milliseconds until the page reads the capture again, or null when it need not. */
export function diagnosticsPollDelay(snapshot) {
  return snapshot?.capture?.state === "running" ? DIAGNOSTICS_POLL_MS : null;
}

/* The last line of defence for the file people attach: the hub has already
   masked every line twice, this masks emails, MAC and IPv4 addresses and
   link-local IPv6 addresses once more, so a hub that got it wrong still
   cannot put one into a report. */
export function maskLine(line) {
  return String(line ?? "")
    .replace(/[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+/g, "<email>")
    .replace(/(?<![0-9A-Fa-f:-])[0-9A-Fa-f]{2}([:-])(?:[0-9A-Fa-f]{2}\1){4}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:-])/g, "<mac>")
    .replace(/(?<![\d.])(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})(?!\d|\.\d)/g, (all, a, b, c, d) => {
      if (Number(a) === 127 || [a, b, c, d].some((o) => Number(o) > 255)) return all;
      return "<ip>";
    })
    .replace(/(?<![0-9A-Fa-f:])fe80:[0-9A-Fa-f:]*/gi, "<ip>");
}

const pad = (n) => String(n).padStart(2, "0");

/** melodious-remote-setup-YYYYMMDD-HHMMSS.txt, in UTC. */
export function diagnosticsReportFilename(now = new Date()) {
  const d = now;
  return `melodious-remote-setup-${d.getUTCFullYear()}${pad(d.getUTCMonth() + 1)}${pad(d.getUTCDate())}-${pad(d.getUTCHours())}${pad(d.getUTCMinutes())}${pad(d.getUTCSeconds())}.txt`;
}

function hubUptimeText(seconds) {
  const s = Math.floor(seconds);
  if (s < 60) return plural(s, "second", "seconds");
  const m = Math.floor(s / 60);
  if (m < 60) return plural(m, "minute", "minutes");
  const h = Math.floor(m / 60);
  if (h < 24) return m % 60 ? `${plural(h, "hour", "hours")} ${plural(m % 60, "minute", "minutes")}` : plural(h, "hour", "hours");
  const d = Math.floor(h / 24);
  return h % 24 ? `${plural(d, "day", "days")} ${plural(h % 24, "hour", "hours")}` : plural(d, "day", "days");
}

/* The hub's own lines for the report (#525): how long it has been up and how
   much memory it has. A hub that restarted minutes ago shows a clock at
   Jan 1 in the log and a remote that stopped; say so plainly. Empty when the
   hub sent nothing (an older hub). Ends with a blank line when it has lines. */
function hubReportLines(hub) {
  if (!hub || typeof hub !== "object") return [];
  const lines = [];
  const up = Number(hub.uptimeSeconds);
  if (Number.isFinite(up) && up >= 0) {
    const text = hubUptimeText(up);
    lines.push(hub.restartedRecently
      ? `Hub uptime: ${text} (the hub restarted about ${text} ago)`
      : `Hub uptime: ${text}`);
  }
  const available = Number(hub.memAvailableKb);
  const free = Number(hub.memFreeKb);
  const freeKb = Number.isFinite(available) && available >= 0 ? available : free;
  const totalKb = Number(hub.memTotalKb);
  if (Number.isFinite(freeKb) && freeKb >= 0) {
    const freeMb = Math.round(freeKb / 1024);
    lines.push(Number.isFinite(totalKb) && totalKb > 0
      ? `Hub memory free: ${freeMb} MB of ${Math.round(totalKb / 1024)} MB`
      : `Hub memory free: ${freeMb} MB`);
  }
  return lines.length ? [...lines, ""] : [];
}

/**
 * The file to attach to a GitHub issue: { filename, text }. Plain text with
 * the hub version and firmware, the instant checks, the verdict and the
 * captured lines. `snapshot` is a GET /api/remotes/diagnostics?lines=1 answer.
 * Nothing in it is an id, a credential, an address or a name: the hub masks
 * the lines and this masks them again; the checks hold only words.
 */
export function buildDiagnosticsReport(snapshot, { now = new Date(), remote = undefined } = {}) {
  const verdict = diagnosticsVerdict(snapshot);
  const status = diagnosticsCaptureStatus(snapshot);
  const rows = diagnosticsChecks(snapshot);
  const lines = (Array.isArray(snapshot?.lines) ? snapshot.lines : []).map(maskLine).filter(Boolean);
  const out = [
    "Melodious remote setup diagnostics",
    `Created: ${now.toISOString()}`,
    `Melodious on the hub: ${maskLine(snapshot?.melodious ?? "unknown")}`,
    `Hub firmware: ${maskLine(snapshot?.firmware ?? "unknown")}`,
    "",
    ...hubReportLines(snapshot?.hub),
    `Verdict: ${verdict ? verdict.title : "none"}${verdict ? ` (${verdict.code})` : ""}`,
  ];
  if (verdict?.detail) out.push(maskLine(verdict.detail));
  out.push("", "Hub checks");
  for (const row of rows) out.push(`  ${row.label}: ${maskLine(row.value)}`);
  out.push("", "Capture", `  ${status.text || "No capture"}`);
  const events = snapshot?.events;
  if (events) {
    out.push(`  Remote asked for its setup: ${events.asked ? "yes" : "no"}`);
    out.push(`  Hub answered: ${events.answered ? "yes" : "no"}`);
    out.push(`  Sync started: ${events.syncStarted ? "yes" : "no"}, ended: ${events.syncEnded ? "yes" : "no"}`);
    out.push(`  Failed requests: ${Number(events.failed) || 0}, radio link losses: ${Number(events.linkLoss) || 0}`);
  }
  if (remote) {
    const notice = remoteDiagnosticsNotice(remote);
    out.push("", "Remote read-back");
    if (notice) out.push(`  ${maskLine(notice.text)}`);
    for (const section of remoteDiagnosticsSections(remote)) {
      out.push("", maskLine(section.title));
      if (section.note) out.push(`  ${maskLine(section.note)}`);
      for (const item of section.notices ?? []) out.push(`  ${maskLine(item.text)}`);
      for (const row of section.rows ?? []) {
        const detail = row.detail ? ` (${maskLine(row.detail)})` : "";
        out.push(`  ${maskLine(row.label)}: ${maskLine(row.value)}${detail} [${maskLine(row.at)}]`);
      }
    }
  }
  out.push(
    "",
    "Captured log lines (masked on the hub: email addresses, Wi-Fi names and passwords, MAC and IP addresses, account, remote and webhook ids, serial numbers)",
    ...(lines.length ? lines : ["(none)"]),
    "",
  );
  return { filename: diagnosticsReportFilename(now), text: out.join("\n") };
}
