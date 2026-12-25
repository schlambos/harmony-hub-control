/* Favorite channels, the part with no DOM: what the hub's list becomes on
   the page, what an edited list becomes for the hub, and the checks the hub
   makes too (so a mistake shows before Save). docs/REMOTE_IMAGES.md

   An action tile (#310) is a favorite with an `action` { deviceId, command }:
   choosing it on the remote runs that device command instead of tuning. The
   remote still sends the favorite's number, so a tile gets a number no
   channel uses, from ACTION_NUMBER_START up. */

/** Side of the square an uploaded logo is drawn into, in pixels. The remote
    asks for at most 54x54 and draws what it gets without scaling it, so a
    bigger picture would be cropped. */
export const LOGO_SIZE = 54;

export const NAME_MAX_BYTES = 64;
export const NUMBER_MAX = 8;

/** Where action tiles' numbers start: above any channel a tuner has. */
export const ACTION_NUMBER_START = 900;
export const ACTION_COMMAND_MAX_BYTES = 64;

/** Whether this hub runs action tiles (its favorites answer says so). */
export function actionTilesSupported(reply) {
  return reply?.actionTiles === true;
}

/** A stored action as { deviceId, command }, or null when it isn't one. */
export function cleanAction(action) {
  if (!action || typeof action !== "object") return null;
  const deviceId = typeof action.deviceId === "number" ? String(action.deviceId) : action.deviceId;
  if (typeof deviceId !== "string" || !/^[0-9]{1,12}$/.test(deviceId)) return null;
  if (typeof action.command !== "string" || !action.command) return null;
  return { deviceId, command: action.command };
}

/** The lowest number from ACTION_NUMBER_START up that no favorite in the list uses. */
export function nextActionNumber(list) {
  const used = new Set((list ?? []).map((f) => String(f?.number ?? "").trim()));
  let number = ACTION_NUMBER_START;
  while (used.has(String(number))) number += 1;
  return String(number);
}

/** A whole save may be 1 MB; leave room for the list itself. */
export const REQUEST_MAX_BYTES = 1000 * 1000;

/** The device an activity shows favorites for: the tuning device, or an
    IP device whose list is its apps or favorites (Roku, Sonos, HEOS).
    Stock: appscommon/favoritesmanager.lua updateInfoFromActivity in the
    Touch/Ultimate remote software. */
export const FAVORITE_ROLES = [
  "ChannelChangingActivityRole",
  "ControlsRokuActivityRole",
  "ControlsSonosActivityRole",
  "ControlsSpeakerActivityRole",
];

export function favoritesRole(activity) {
  const role = (activity?.Roles ?? []).find((r) =>
    FAVORITE_ROLES.includes(r?.__type) && r["DeviceId-"] != null);
  return role ? { role: role.__type, deviceId: String(role["DeviceId-"]) } : null;
}

export function channelDeviceId(activity) {
  return favoritesRole(activity)?.deviceId ?? "";
}

/** Other activities with a favourite role on `deviceId` whose IsTuningDefault is true. */
export function tuningDeviceConflicts(activities, activityId, deviceId) {
  if (!deviceId) return [];
  return (activities ?? []).filter((a) => String(a?.["Id-"]) !== String(activityId)
    && favoritesRole(a)?.deviceId === String(deviceId)
    && a?.IsTuningDefault === true);
}

/** Clone `activityList` with `activityId`'s IsTuningDefault set to `enabled`.
    Stock remotes (appscommon/favoritesmanager.lua) keep at most one tuning
    default per device, so enabling it clears the flag on other activities for
    the same device while leaving other tuning devices untouched. */
export function applyTuningDefault(activityList, activityId, enabled, stamp = null) {
  const copy = structuredClone(activityList ?? { Activities: [] });
  const acts = Array.isArray(copy.Activities) ? copy.Activities : [];
  const target = acts.find((a) => String(a?.["Id-"]) === String(activityId));
  if (!target) return copy;
  const devId = favoritesRole(target)?.deviceId;
  const flag = Boolean(enabled);
  target.IsTuningDefault = flag;
  if (stamp) target.DateModified = stamp;
  if (flag && devId) {
    for (const other of acts) {
      if (String(other?.["Id-"]) !== String(activityId)
        && favoritesRole(other)?.deviceId === devId
        && other?.IsTuningDefault === true) {
        other.IsTuningDefault = false;
        if (stamp) other.DateModified = stamp;
      }
    }
  }
  return copy;
}

/** True when a newly created activity is its favourite device's only activity. */
export function shouldAutoTuningDefault(activities, activity) {
  const fav = favoritesRole(activity);
  if (!fav) return false;
  const id = String(activity?.["Id-"] ?? "");
  return !(activities ?? []).some((a) => String(a?.["Id-"] ?? "") !== id && favoritesRole(a)?.deviceId === fav.deviceId);
}

/** Pre-save notice when enabling clears another activity's default for the same device. */
export function tuningDefaultNotice({ activities, activityId, deviceId, deviceName, enabled }) {
  if (!enabled) return "";
  const conflicts = tuningDeviceConflicts(activities, activityId, deviceId);
  if (!conflicts.length) return "";
  const names = conflicts.map((a) => `“${String(a.Name ?? "another activity")}”`).join(", ");
  return `Saving turns this off on ${names}, so ${deviceName || "this device"} shows its favourites here instead.`;
}

/* The one hint about where the remote shows these favorites, for every
   role. Stock (appscommon/favoritesmanager.lua updateInfoFromActivity, in
   both the Touch/Ultimate juniper skin and the Elite/950 hops skin): every
   activity with IsTuningDefault and one of FAVORITE_ROLES gets favorites,
   keyed by activity id — several can, one per device — and an activity
   without IsTuningDefault gets none, whatever its role. `tuningDefault` is
   true/false, or null when the hub doesn't say. An IP device's list (Roku,
   Sonos, speaker) keeps the apps/channels the device reports, so removing
   one here only hides it until a refresh; that is said either way. */
export function favoritesRemoteHint({ tuningDefault, activityName, deviceName, ipFavorites }) {
  const lead = tuningDefault === true
    ? `The remote shows these favorites in this activity because it is the default activity for ${deviceName}.`
    : tuningDefault === false
      ? `The remote won't show these favorites in “${activityName}” because it isn't the default activity for ${deviceName}.`
      : "The remote shows favorites in an activity that is the default activity for its device.";
  return ipFavorites
    ? `${lead} Their order, names and which ones are shown are saved on the hub. Apps and channels the device reports stay in its list, so a refresh brings back any you remove here.`
    : lead;
}

/** Names of the other activities that list the same device's favorites. */
export function sharingActivities(activities, deviceId, activityId) {
  return (activities ?? [])
    .filter((a) => String(a?.["Id-"]) !== String(activityId) && channelDeviceId(a) === String(deviceId))
    .map((a) => String(a.Name ?? ""))
    .filter(Boolean);
}

/** Where the hub serves a stored logo ("ci_<uuid>"), or "". */
export function logoUrl(logo) {
  return logo ? `/api/remote-images/image?name=${encodeURIComponent(logo)}` : "";
}

let nextKey = 1;

/** A new favorite, not on the hub yet. */
export function newFavorite() {
  return { key: `n${nextKey++}`, number: "", name: "", station: "", image: "", logo: "", upload: "", action: null };
}

/** A new action tile for this list: it has its number, and no device or command yet. */
export function newActionTile(list) {
  return { ...newFavorite(), number: nextActionNumber(list), action: { deviceId: "", command: "" } };
}

/** The hub's answer as the page's list. Each entry: key (for the page only),
    number, name, station ("" for a new one), image and logo (the stored
    logo's file and name, "" for none), upload (a PNG data URL chosen here
    and not saved yet, "" for none), action (an action tile's device and
    command, null for a channel). */
export function favoritesFromReply(reply) {
  return (Array.isArray(reply?.positions) ? reply.positions : []).map((p) => ({
    key: `s${nextKey++}`,
    number: String(p?.number ?? ""),
    name: String(p?.name ?? ""),
    station: String(p?.station ?? ""),
    image: p?.logo ? String(p.image ?? "") : "",
    logo: String(p?.logo ?? ""),
    upload: "",
    action: cleanAction(p?.action),
  }));
}

const byteLength = (text) => new TextEncoder().encode(text).length;

/** Why a favorite can't be saved, by field, in the hub's own terms; an
    empty object when it can. With `others` (the rest of the list), an action
    tile is also checked for a number no other favorite uses. */
export function favoriteErrors({ number, name, action }, others = []) {
  const errors = {};
  const n = String(number ?? "").trim();
  if (!n) errors.number = "Enter the channel number.";
  else if (!/^[0-9.-]+$/.test(n)) errors.number = "Only digits, “.” and “-”.";
  else if (n.length > NUMBER_MAX) errors.number = `At most ${NUMBER_MAX} characters.`;
  const text = String(name ?? "").trim();
  if (!text) errors.name = "Enter a name.";
  else if (byteLength(text) > NAME_MAX_BYTES) errors.name = "That name is too long.";
  // eslint-disable-next-line no-control-regex
  else if (/[\x00-\x1f\x7f]/.test(text)) errors.name = "Use plain text only.";
  if (action) {
    const command = String(action.command ?? "");
    if (!cleanAction(action)) errors.action = "Pick a device and a command.";
    // eslint-disable-next-line no-control-regex
    else if (byteLength(command) > ACTION_COMMAND_MAX_BYTES || /[\x00-\x1f\x7f]/.test(command)) {
      errors.action = "That command's name is too long for a tile.";
    }
  }
  // The remote finds a tile by its number, so a tile and another favorite can't share one.
  if (!errors.number && others.some((f) => String(f?.number ?? "").trim() === n && (action || f.action))) {
    errors.number = action
      ? "Another favorite uses this number. A tile needs one of its own."
      : "An action tile uses this number.";
  }
  return errors;
}

/** The list with the entry at `index` moved by `step` (-1 up, 1 down). */
export function moveFavorite(list, index, step) {
  const to = index + step;
  if (index < 0 || index >= list.length || to < 0 || to >= list.length) return list;
  const next = [...list];
  [next[index], next[to]] = [next[to], next[index]];
  return next;
}

/** What only the hub's part of an entry looks like; two lists that match
    here have nothing to save. */
export function favoritesSignature(list) {
  return JSON.stringify(list.map((f) => [
    f.station, f.number.trim(), f.name.trim(),
    f.upload ? `new:${f.upload.length}:${f.upload.slice(-24)}` : f.image,
    f.action ? [String(f.action.deviceId), String(f.action.command)] : null,
  ]));
}

/** The POST /api/favorites body for an edited list. Uploaded logos travel
    once in `logos`; an entry names its own by place. An action tile carries
    its `action`; a channel says `action: null`. */
export function favoritesSaveBody({ deviceId, etag, list }) {
  const logos = [];
  const positions = list.map((f) => {
    const position = { number: f.number.trim(), name: f.name.trim() };
    if (f.station) position.station = f.station;
    // Always said, so a tile turned back into a channel loses its action
    // (an entry with no "action" keeps the one it had).
    position.action = f.action ? { deviceId: String(f.action.deviceId), command: String(f.action.command) } : null;
    if (f.upload) {
      position.logo = logos.length;
      logos.push(f.upload);
    } else if (f.image) {
      position.image = f.image;
    }
    return position;
  });
  const body = { deviceId: String(deviceId), positions };
  if (etag) body.etag = etag;
  if (logos.length) body.logos = logos;
  return body;
}

/** True when the body fits one request to the hub. */
export function fitsOneRequest(body) {
  return byteLength(JSON.stringify(body)) <= REQUEST_MAX_BYTES;
}

/** Where a w x h picture goes in a size x size square: as large as fits,
    centred, nothing cropped (the rest stays transparent). */
export function fitRect(width, height, size = LOGO_SIZE) {
  if (!(width > 0) || !(height > 0)) return { x: 0, y: 0, width: size, height: size };
  const scale = Math.min(size / width, size / height);
  const w = Math.max(1, Math.round(width * scale));
  const h = Math.max(1, Math.round(height * scale));
  return { x: Math.round((size - w) / 2), y: Math.round((size - h) / 2), width: w, height: h };
}
