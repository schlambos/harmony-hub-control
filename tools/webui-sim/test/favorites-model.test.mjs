// Favorite channels: the page's pure logic (views/favorites-model.js).
import { describe, it } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import {
  ACTION_NUMBER_START,
  LOGO_SIZE,
  actionTilesSupported,
  channelDeviceId,
  cleanAction,
  favoriteErrors,
  favoritesFromReply,
  favoritesRemoteHint,
  favoritesRole,
  favoritesSaveBody,
  favoritesSignature,
  fitRect,
  fitsOneRequest,
  logoUrl,
  moveFavorite,
  newActionTile,
  newFavorite,
  nextActionNumber,
  sharingActivities,
  applyTuningDefault,
  shouldAutoTuningDefault,
  tuningDefaultNotice,
  tuningDeviceConflicts,
} from "../public/js/views/favorites-model.js";

const tv = { "Id-": 1, Name: "TV", Roles: [
  { __type: "DisplayActivityRole", "DeviceId-": 10 },
  { __type: "ChannelChangingActivityRole", "DeviceId-": 20 },
] };
const film = { "Id-": 2, Name: "Film", Roles: [{ __type: "DisplayActivityRole", "DeviceId-": 10 }] };
const guest = { "Id-": 3, Name: "Guest TV", Roles: [{ __type: "ChannelChangingActivityRole", "DeviceId-": 20 }] };
const other = { "Id-": 4, Name: "Radio", Roles: [{ __type: "ChannelChangingActivityRole", "DeviceId-": 30 }] };
const roku = { "Id-": 5, Name: "Watch using Roku", IsTuningDefault: true,
  Roles: [{ __type: "ControlsRokuActivityRole", "DeviceId-": 40 }] };
const sonos = { "Id-": 6, Name: "Listen", Roles: [{ __type: "ControlsSonosActivityRole", "DeviceId-": 41 }] };

const reply = { ok: true, etag: "\"e1\"", positions: [
  { number: "2", name: "Kids", station: "s1", image: "aa-01.png", logo: "ci_aa-01", stored: true },
  { number: "3", name: "News", station: "s2" },
] };

describe("favorites model", () => {
  it("finds the device an activity shows favorites for: tuning or an IP role", () => {
    assert.equal(channelDeviceId(tv), "20");
    assert.equal(channelDeviceId(film), "");
    assert.equal(channelDeviceId(null), "");
    assert.equal(channelDeviceId({ Roles: [{ __type: "ChannelChangingActivityRole" }] }), "");
    assert.deepEqual(favoritesRole(roku), { role: "ControlsRokuActivityRole", deviceId: "40" });
    assert.deepEqual(favoritesRole(sonos), { role: "ControlsSonosActivityRole", deviceId: "41" });
    assert.equal(channelDeviceId(roku), "40", "a Roku activity has no channel changing role");
    assert.equal(channelDeviceId(sonos), "41");
    assert.equal(channelDeviceId({ Roles: [{ __type: "ControlsRokuActivityRole" }] }), "");
  });

  it("names the other activities that show the same list", () => {
    assert.deepEqual(sharingActivities([tv, film, guest, other], "20", 1), ["Guest TV"]);
    assert.deepEqual(sharingActivities([tv, film, guest, other], "20", "3"), ["TV"]);
    assert.deepEqual(sharingActivities([tv, film], "20", 1), []);
    assert.deepEqual(sharingActivities(undefined, "20", 1), []);
  });

  it("reads the hub's list, and an answer without positions as empty", () => {
    const list = favoritesFromReply(reply);
    assert.deepEqual(list.map(({ key, ...rest }) => rest), [
      { number: "2", name: "Kids", station: "s1", image: "aa-01.png", logo: "ci_aa-01", upload: "", action: null },
      { number: "3", name: "News", station: "s2", image: "", logo: "", upload: "", action: null },
    ]);
    assert.notEqual(list[0].key, list[1].key);
    assert.deepEqual(favoritesFromReply({ ok: true, count: 0 }), []);
    assert.deepEqual(favoritesFromReply(null), []);
    assert.equal(logoUrl("ci_aa-01"), "/api/remote-images/image?name=ci_aa-01");
    assert.equal(logoUrl(""), "");
  });

  it("checks a favorite as the hub does", () => {
    assert.deepEqual(favoriteErrors({ number: "12", name: "News" }), {});
    assert.deepEqual(favoriteErrors({ number: " 12-1 ", name: " News " }), {});
    assert.deepEqual(favoriteErrors({ number: "7.2", name: "Č" }), {});
    assert.ok(favoriteErrors({ number: "", name: "News" }).number);
    assert.ok(favoriteErrors({ number: "12a", name: "News" }).number);
    assert.ok(favoriteErrors({ number: "123456789", name: "News" }).number);
    assert.ok(favoriteErrors({ number: "1", name: "   " }).name);
    assert.ok(favoriteErrors({ number: "1", name: "n".repeat(65) }).name);
    assert.ok(favoriteErrors({ number: "1", name: "č".repeat(33) }).name, "the limit is in bytes");
    assert.ok(favoriteErrors({ number: "1", name: "a\tb" }).name);
    assert.deepEqual(Object.keys(favoriteErrors({})).sort(), ["name", "number"]);
  });

  it("moves an entry and leaves the list alone at the ends", () => {
    const list = ["a", "b", "c"];
    assert.deepEqual(moveFavorite(list, 2, -1), ["a", "c", "b"]);
    assert.deepEqual(moveFavorite(list, 0, 1), ["b", "a", "c"]);
    assert.equal(moveFavorite(list, 0, -1), list);
    assert.equal(moveFavorite(list, 2, 1), list);
    assert.equal(moveFavorite(list, -1, 1), list);
    assert.deepEqual(list, ["a", "b", "c"]);
  });

  it("knows when there is something to save", () => {
    const list = favoritesFromReply(reply);
    const saved = favoritesSignature(list);
    assert.equal(favoritesSignature(favoritesFromReply(reply)), saved, "keys don't count");
    assert.equal(favoritesSignature(list.map((f) => ({ ...f, name: ` ${f.name} ` }))), saved, "nor does padding");
    assert.notEqual(favoritesSignature(moveFavorite(list, 0, 1)), saved);
    assert.notEqual(favoritesSignature([{ ...list[0], number: "9" }, list[1]]), saved);
    assert.notEqual(favoritesSignature([{ ...list[0], image: "", logo: "" }, list[1]]), saved);
    assert.notEqual(favoritesSignature([{ ...list[0], upload: "data:image/png;base64,AAAA" }, list[1]]), saved);
    assert.notEqual(favoritesSignature([...list, { ...newFavorite(), number: "1", name: "X" }]), saved);
    assert.notEqual(favoritesSignature([list[0]]), saved);
  });

  it("builds the save: kept entries by station, logos once, by place", () => {
    const [kids, news] = favoritesFromReply(reply);
    const body = favoritesSaveBody({ deviceId: 20, etag: reply.etag, list: [
      { ...news, name: " News One ", upload: "data:image/png;base64,BBBB" },
      kids,
      { ...newFavorite(), number: " 12-1 ", name: "Sport" },
      { ...kids, station: "", key: "x", upload: "data:image/png;base64,CCCC" },
    ] });
    assert.deepEqual(body, {
      deviceId: "20",
      etag: "\"e1\"",
      logos: ["data:image/png;base64,BBBB", "data:image/png;base64,CCCC"],
      positions: [
        { number: "3", name: "News One", station: "s2", action: null, logo: 0 },
        { number: "2", name: "Kids", station: "s1", action: null, image: "aa-01.png" },
        { number: "12-1", name: "Sport", action: null },
        { number: "2", name: "Kids", action: null, logo: 1 },
      ],
    });
    const empty = favoritesSaveBody({ deviceId: "20", etag: "", list: [] });
    assert.deepEqual(empty, { deviceId: "20", positions: [] });
    assert.equal(fitsOneRequest(body), true);
    assert.equal(fitsOneRequest({ ...body, logos: ["x".repeat(1000 * 1000)] }), false);
  });

});

describe("action tiles (#310)", () => {
  const tiled = { ok: true, actionTiles: true, etag: "\"e2\"", positions: [
    { number: "2", name: "Kids", station: "s1" },
    { number: "900", name: "Garage", station: "a1", action: { deviceId: 30, command: "Input 2" } },
    { number: "901", name: "Broken", station: "a2", action: { deviceId: "30" } },
  ] };

  it("offers tiles only on a hub that says it runs them", () => {
    assert.equal(actionTilesSupported(tiled), true);
    assert.equal(actionTilesSupported(reply), false, "an older hub's answer has no such word");
    assert.equal(actionTilesSupported(null), false);
  });

  it("reads a tile's action, and a broken one as a plain channel", () => {
    const list = favoritesFromReply(tiled);
    assert.deepEqual(list.map((f) => f.action), [null, { deviceId: "30", command: "Input 2" }, null]);
    assert.equal(cleanAction({ deviceId: "x", command: "a" }), null);
    assert.equal(cleanAction({ deviceId: "30", command: "" }), null);
    assert.equal(cleanAction("Input 2"), null);
  });

  it("gives a new tile the lowest number from 900 that no favorite uses", () => {
    assert.equal(ACTION_NUMBER_START, 900);
    assert.equal(nextActionNumber([]), "900");
    assert.equal(nextActionNumber(favoritesFromReply(tiled)), "902");
    assert.equal(nextActionNumber([{ number: " 900 " }, { number: "902" }]), "901");
    const tile = newActionTile(favoritesFromReply(tiled));
    assert.equal(tile.number, "902");
    assert.deepEqual(tile.action, { deviceId: "", command: "" });
    assert.equal(tile.station, "");
  });

  it("needs a device and a command, and a number of its own", () => {
    const ok = { number: "900", name: "Garage", action: { deviceId: "30", command: "Input 2" } };
    assert.deepEqual(favoriteErrors(ok), {});
    assert.ok(favoriteErrors({ ...ok, action: { deviceId: "", command: "" } }).action);
    assert.ok(favoriteErrors({ ...ok, action: { deviceId: "30", command: "" } }).action);
    assert.ok(favoriteErrors({ ...ok, action: { deviceId: "30", command: "x".repeat(65) } }).action);
    assert.ok(favoriteErrors({ ...ok, name: "" }).name);
    assert.match(favoriteErrors(ok, [{ number: "900", name: "TV 900", action: null }]).number, /number of its own|its own/);
    assert.match(favoriteErrors({ number: "900", name: "TV 900" }, [ok]).number, /action tile uses this number/);
    assert.deepEqual(favoriteErrors({ number: "3", name: "News" }, [{ number: "3", name: "News too", action: null }]), {},
      "two plain channels may share a number, as before");
    assert.deepEqual(favoriteErrors(ok, [{ number: "2", name: "Kids", action: null }]), {});
  });

  it("sends a tile's action, and null for a channel, so a removed action goes", () => {
    const [kids, garage] = favoritesFromReply(tiled);
    const body = favoritesSaveBody({ deviceId: "20", etag: tiled.etag, list: [
      garage,
      { ...kids, action: null },
      { ...newActionTile([kids, garage]), name: " Lamp ", action: { deviceId: 31, command: "PowerOn" } },
    ] });
    assert.deepEqual(body.positions, [
      { number: "900", name: "Garage", station: "a1", action: { deviceId: "30", command: "Input 2" } },
      { number: "2", name: "Kids", station: "s1", action: null },
      { number: "901", name: "Lamp", action: { deviceId: "31", command: "PowerOn" } },
    ]);
  });

  it("knows a changed, added or removed action is something to save", () => {
    const list = favoritesFromReply(tiled);
    const saved = favoritesSignature(list);
    assert.equal(favoritesSignature(favoritesFromReply(tiled)), saved);
    assert.notEqual(favoritesSignature([list[0], { ...list[1], action: { deviceId: "30", command: "PowerOn" } }, list[2]]), saved);
    assert.notEqual(favoritesSignature([list[0], { ...list[1], action: null }, list[2]]), saved);
    assert.notEqual(favoritesSignature([{ ...list[0], action: { deviceId: "30", command: "Input 2" } }, list[1], list[2]]), saved);
  });
});

describe("which activity the remote shows favorites in (#518)", () => {
  // Stock (appscommon/favoritesmanager.lua updateInfoFromActivity): every
  // activity with IsTuningDefault and one of the four roles gets favorites,
  // keyed by activity; there can be several, one per device.
  const rokuDefault = { "Id-": 5, Name: "Watch using Roku", IsTuningDefault: true,
    Roles: [{ __type: "ControlsRokuActivityRole", "DeviceId-": 40 }] };
  const rokuSecond = { "Id-": 7, Name: "Roku in the bedroom", IsTuningDefault: false,
    Roles: [{ __type: "ControlsRokuActivityRole", "DeviceId-": 40 }] };
  const pvrDefault = { "Id-": 8, Name: "Watch PVR", IsTuningDefault: true,
    Roles: [{ __type: "ChannelChangingActivityRole", "DeviceId-": 20 }] };
  const guestTv = { "Id-": 3, Name: "Guest TV", IsTuningDefault: false,
    Roles: [{ __type: "ChannelChangingActivityRole", "DeviceId-": 20 }] };
  const deviceNames = { "40": "Roku", "20": "Cable box" };
  const hintFor = (activity) => favoritesRemoteHint({
    tuningDefault: activity.IsTuningDefault === true ? true : activity.IsTuningDefault === false ? false : null,
    activityName: activity.Name,
    deviceName: deviceNames[channelDeviceId(activity)],
    ipFavorites: favoritesRole(activity)?.role !== "ChannelChangingActivityRole",
  });
  const rokuEditing = " Their order, names and which ones are shown are saved on the hub." +
    " Apps and channels the device reports stay in its list, so a refresh brings back any you remove here.";

  it("a Roku activity that is its device's default: the remote shows them there", () => {
    assert.equal(hintFor(rokuDefault),
      "The remote shows these favorites in this activity because it is the default activity for Roku." + rokuEditing);
  });

  it("a Roku activity that isn't: plainly, the remote won't show them there", () => {
    assert.equal(hintFor(rokuSecond),
      "The remote won't show these favorites in “Roku in the bedroom” because it isn't the default activity for Roku." + rokuEditing);
  });

  it("a TV activity that isn't: plainly, with no Roku editing sentence", () => {
    assert.equal(hintFor(guestTv),
      "The remote won't show these favorites in “Guest TV” because it isn't the default activity for Cable box.");
  });

  it("two default activities at once both get favorites", () => {
    const activities = [pvrDefault, guestTv, rokuDefault, rokuSecond];
    assert.deepEqual(activities.filter((a) => a.IsTuningDefault === true).map((a) => a.Name),
      ["Watch PVR", "Watch using Roku"]);
    assert.equal(hintFor(pvrDefault),
      "The remote shows these favorites in this activity because it is the default activity for Cable box.");
    assert.ok(hintFor(rokuDefault).startsWith("The remote shows these favorites in this activity"));
    for (const activity of activities) {
      assert.ok(!hintFor(activity).includes("one activity only"), activity.Name);
    }
  });

  it("when the hub doesn't say, it claims nothing about this activity", () => {
    assert.equal(hintFor(tv),
      "The remote shows favorites in an activity that is the default activity for its device.");
  });

  it("enabling default clears other activities on the same tuning device while keeping other devices' defaults", () => {
    const before = { Activities: [pvrDefault, guestTv, rokuDefault, rokuSecond] };
    assert.deepEqual(tuningDeviceConflicts(before.Activities, 3, "20").map((a) => a["Id-"]), [8]);
    assert.match(
      tuningDefaultNotice({ activities: before.Activities, activityId: 3, deviceId: "20", deviceName: "Cable box", enabled: true }),
      /Saving turns this off on “Watch PVR”, so Cable box shows its favourites here instead\./,
    );
    assert.equal(
      tuningDefaultNotice({ activities: before.Activities, activityId: 3, deviceId: "20", deviceName: "Cable box", enabled: false }),
      "",
    );
    const updated = applyTuningDefault(before, 3, true, "/Date(123+0000)/");
    assert.equal(updated.Activities.find((a) => a["Id-"] === 3).IsTuningDefault, true);
    assert.equal(updated.Activities.find((a) => a["Id-"] === 8).IsTuningDefault, false);
    assert.equal(updated.Activities.find((a) => a["Id-"] === 5).IsTuningDefault, true, "other tuning device keeps its default");
    assert.equal(updated.Activities.find((a) => a["Id-"] === 7).IsTuningDefault, false);
    assert.equal(updated.Activities.find((a) => a["Id-"] === 5).DateModified, undefined, "untouched device not re-stamped");
    assert.equal(updated.Activities.find((a) => a["Id-"] === 3).DateModified, "/Date(123+0000)/");

    assert.equal(shouldAutoTuningDefault([], rokuSecond), true);
    assert.equal(shouldAutoTuningDefault([rokuDefault], rokuSecond), false);
    assert.equal(shouldAutoTuningDefault([pvrDefault], rokuSecond), true);
    assert.equal(shouldAutoTuningDefault([], film), false);
  });
});

describe("the favorites page", () => {
  const view = readFileSync(new URL("../public/js/views/favorites.js", import.meta.url), "utf8");

  it("has Add action tile, with a picture, a device and a command", () => {
    assert.ok(view.includes('data-act="add-tile"'));
    assert.ok(view.includes(">Add action tile</button>") || view.includes("Add action tile</button>"));
    for (const hook of ['data-tile="upload"', "data-tile-device", "data-tile-command", "data-tile-name"]) {
      assert.ok(view.includes(hook), hook);
    }
    assert.match(view, /actionTilesSupported\(reply\)/, "only on a hub that runs them");
    assert.ok(view.includes("Update the hub to add action tiles"));
  });

  it("shows the one hint built from IsTuningDefault, for every role", () => {
    assert.ok(view.includes("favoritesRemoteHint("), "the page asks the model for the hint");
    assert.ok(!view.includes("one activity only"), "several activities can be tuning defaults");
    assert.ok(!view.includes("because it controls"), "an IP role alone does not mean the remote shows them here");
  });

});

describe("favorite logos", () => {
  it("fits a picture into the logo square without cropping", () => {
    assert.equal(LOGO_SIZE, 108);
    assert.deepEqual(fitRect(200, 80), { x: 0, y: 33, width: 108, height: 43 });
    assert.deepEqual(fitRect(80, 200), { x: 33, y: 0, width: 43, height: 108 });
    assert.deepEqual(fitRect(54, 54), { x: 0, y: 0, width: 108, height: 108 });
    assert.deepEqual(fitRect(1000, 1), { x: 0, y: 54, width: 108, height: 1 });
    assert.deepEqual(fitRect(0, 0), { x: 0, y: 0, width: 108, height: 108 });
    assert.deepEqual(fitRect(100, 50, 50), { x: 0, y: 13, width: 50, height: 25 });
  });
});
