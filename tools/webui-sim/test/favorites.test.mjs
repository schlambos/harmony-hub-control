// Favorite channels: the simulator's /api/favorites routes behaving like
// codex_webui's and codexactivity's (Favorites, CommitFavorites).
import { describe, it, before, after, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { LOGO_SIZE } from "../public/js/views/favorites-model.js";

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 19200 + Math.floor(Math.random() * 90);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

const post = (path, body) => fetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json" },
  body: JSON.stringify(body),
});
const getJson = async (path) => (await fetch(`${BASE}${path}`)).json();

// The header the hub checks: signature, IHDR, width, height.
function png(width, height, tag = 0) {
  const b = Buffer.alloc(40);
  Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]).copy(b, 0);
  b.writeUInt32BE(13, 8);
  b.write("IHDR", 12, "latin1");
  b.writeUInt32BE(width, 16);
  b.writeUInt32BE(height, 20);
  b[24] = 8;
  b[25] = 6; // RGBA, as the hub now requires for exact-size pictures (#462)
  b[39] = tag;
  return `data:image/png;base64,${b.toString("base64")}`;
}

before(async () => {
  proc = spawn(process.execPath, [SERVER], { env: { ...process.env, PORT: String(PORT) }, stdio: ["ignore", "pipe", "pipe"] });
  await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error("simulator didn't start")), 10000);
    proc.stdout.on("data", (chunk) => {
      if (String(chunk).includes("Listening")) {
        clearTimeout(timer);
        resolve();
      }
    });
    proc.on("exit", (code) => reject(new Error(`simulator exited (${code})`)));
  });
});

after(() => proc?.kill());
beforeEach(() => post("/api/sim/reset", {}));

const TV = "74521691"; // the fixture's LG TV: the sim's two made-up favorites
const list = (id = TV) => getJson(`/api/favorites?deviceId=${id}`);

describe("simulator favorites", () => {
  it("lists a device's favorites with their logo names", async () => {
    const r = await list();
    assert.equal(r.ok, true);
    assert.equal(r.exists, true);
    assert.equal(r.count, 2);
    assert.equal(r.max, 64);
    assert.deepEqual(r.positions.map((p) => [p.number, p.name, p.stored]), [["2", "Kids Channel", false], ["5", "News 24", false]]);
    assert.match(r.positions[0].logo, /^ci_[0-9a-f-]+$/);
    assert.equal(r.positions[0].image, `${r.positions[0].logo.slice(3)}.png`);
    assert.equal(typeof r.etag, "string");
    assert.ok((await getJson("/api/version")).features.includes("favorites"));
  });

  it("tells whether a device without favorites can get some", async () => {
    const amp = await list("81897247");
    assert.deepEqual([amp.exists, amp.canCreate, amp.count, amp.positions], [false, true, 0, undefined]);
    const madeHere = await list("93111391");
    assert.equal(madeHere.canCreate, false);
    assert.match(madeHere.reason, /made on the hub/);
    assert.equal((await list("1")).canCreate, false);
    assert.equal((await fetch(`${BASE}/api/favorites?deviceId=5x`)).status, 400);
    assert.equal((await fetch(`${BASE}/api/favorites`)).status, 400);
  });

  it("replaces the list: reorder, rename, add, upload a logo, remove one", async () => {
    const before = await list();
    const [kids, news] = before.positions;
    const res = await post("/api/favorites", {
      deviceId: TV,
      etag: before.etag,
      logos: [png(54, 54, 7)],
      positions: [
        { number: "50", name: " News One ", station: news.station, logo: 0 },
        { number: "2", name: "Kids Channel", station: kids.station },
        { number: "12-1", name: "Sport" },
      ],
    });
    assert.equal(res.status, 200);
    const r = await res.json();
    assert.equal(r.count, 3);
    assert.deepEqual(r.positions.map((p) => [p.number, p.name]), [["50", "News One"], ["2", "Kids Channel"], ["12-1", "Sport"]]);
    assert.equal(r.positions[0].station, news.station);
    assert.notEqual(r.positions[0].image, news.image, "an uploaded logo gets a fresh name");
    assert.equal(r.positions[0].stored, true);
    assert.equal(r.positions[1].logo, undefined, "a logo left out is removed");
    assert.ok(r.positions[2].station && r.positions[2].logo === undefined);
    assert.notEqual(r.etag, before.etag);
    assert.deepEqual(await list(), r);
    const logo = await fetch(`${BASE}/api/remote-images/image?name=${r.positions[0].logo}`);
    assert.equal(logo.status, 200);
    assert.equal(logo.headers.get("content-type"), "image/png");
    // The image list follows: only the new logo is asked for, and it is stored.
    const images = (await getJson("/api/remote-images")).images.filter((i) => i.kind === "logo");
    assert.deepEqual(images.map((i) => [i.name, i.stored, i.deviceId]), [[r.positions[0].logo, true, TV]]);
  });

  it("stores an uploaded logo at 54x54, the size the remote asks for", async () => {
    const before = await list();
    const [kids] = before.positions;
    // The page draws the picture into a LOGO_SIZE square and the hub keeps what it is sent.
    const res = await post("/api/favorites", { deviceId: TV, etag: before.etag, logos: [png(LOGO_SIZE, LOGO_SIZE, 9)], positions: [
      { number: kids.number, name: kids.name, station: kids.station, logo: 0 },
    ] });
    assert.equal(res.status, 200);
    const r = await res.json();
    const stored = Buffer.from(await (await fetch(`${BASE}/api/remote-images/image?name=${r.positions[0].logo}`)).arrayBuffer());
    assert.deepEqual([stored.readUInt32BE(16), stored.readUInt32BE(20)], [54, 54]);
  });

  it("saves an action tile with its action, keeps it when unsaid, and removes it on null (#310)", async () => {
    const before = await list();
    assert.equal(before.actionTiles, true, "the hub says it runs action tiles");
    const [kids] = before.positions;
    const config = await getJson("/api/activity-config");
    const tv = config.deviceList.DevicesWithFeatures.find((e) => String(e.Device["Id-"]) === TV);
    const command = (tv.Commands ?? tv.Device.Commands)[0].Name;
    let res = await post("/api/favorites", { deviceId: TV, etag: before.etag, logos: [png(54, 54, 3)], positions: [
      { number: kids.number, name: kids.name, station: kids.station, action: null },
      { number: "900", name: "Garage", logo: 0, action: { deviceId: TV, command } },
    ] });
    assert.equal(res.status, 200);
    let r = await res.json();
    assert.deepEqual(r.positions[1].action, { deviceId: TV, command });
    assert.equal(r.positions[1].stored, true, "a tile has a picture like any favorite");
    assert.equal(r.positions[0].action, undefined);
    const tile = r.positions[1];
    // An app that says nothing about actions moves the tile: it keeps its action.
    res = await post("/api/favorites", { deviceId: TV, etag: r.etag, positions: [
      { number: "900", name: "Garage door", station: tile.station, image: tile.image },
      { number: kids.number, name: kids.name, station: kids.station },
    ] });
    r = await res.json();
    assert.deepEqual(r.positions[0].action, { deviceId: TV, command });
    res = await post("/api/favorites", { deviceId: TV, etag: r.etag, positions: [
      { number: "12", name: "Channel 12", station: tile.station, action: null },
    ] });
    r = await res.json();
    assert.equal(r.positions[0].action, undefined, "null turns it back into a channel");
  });

  it("refuses a tile the hub couldn't run, or one that shares its number", async () => {
    const before = await list();
    const [kids] = before.positions;
    const config = await getJson("/api/activity-config");
    const tv = config.deviceList.DevicesWithFeatures.find((e) => String(e.Device["Id-"]) === TV);
    const command = (tv.Commands ?? tv.Device.Commands)[0].Name;
    const tryTile = async (action, number = "900") => {
      const res = await post("/api/favorites", { deviceId: TV, etag: before.etag, positions: [
        { number: kids.number, name: kids.name, station: kids.station },
        { number, name: "Tile", action },
      ] });
      return [res.status, (await res.json()).error];
    };
    assert.deepEqual((await tryTile({ deviceId: "4242", command }))[0], 422);
    assert.match((await tryTile({ deviceId: "4242", command }))[1], /isn't on this hub/);
    assert.match((await tryTile({ deviceId: TV, command: "No such command" }))[1], /no command named/);
    assert.match((await tryTile({ deviceId: TV }))[1], /command/);
    assert.match((await tryTile("Input 2"))[1], /must name a device/);
    assert.match((await tryTile({ deviceId: TV, command }, kids.number))[1], /no other favorite uses/);
    assert.deepEqual(await list(), before, "nothing was saved");
  });

  it("keeps a logo by naming its image, and deletes a stored one nobody uses", async () => {
    const before = await list();
    const [kids, news] = before.positions;
    await post("/api/remote-images", { images: [{ name: kids.logo, image: png(54, 50) }, { name: news.logo, image: png(54, 50) }] });
    const r = await (await post("/api/favorites", {
      deviceId: TV,
      positions: [{ number: "2", name: "Kids Channel", station: kids.station, image: kids.image }],
    })).json();
    assert.deepEqual([r.count, r.positions[0].image, r.positions[0].stored], [1, kids.image, true]);
    assert.equal((await fetch(`${BASE}/api/remote-images/image?name=${news.logo}`)).status, 404);
  });

  it("saves an empty list and leaves positions out of the answer", async () => {
    const r = await (await post("/api/favorites", { deviceId: TV, positions: [] })).json();
    assert.deepEqual([r.ok, r.count, r.positions], [true, 0, undefined]);
  });

  it("starts favorites for a device that had none, but not for one made on the hub", async () => {
    const r = await (await post("/api/favorites", { deviceId: "81897247", positions: [{ number: "1", name: "One" }] })).json();
    assert.deepEqual([r.ok, r.exists, r.count], [true, true, 1]);
    const refused = await post("/api/favorites", { deviceId: "93111391", positions: [{ number: "1", name: "One" }] });
    assert.equal(refused.status, 422);
    assert.match((await refused.json()).error, /made on the hub/);
  });

  it("answers 400 for a malformed request and 422 for one the hub refuses", async () => {
    const before = await list();
    const bad = async (body, status, pattern) => {
      const res = await post("/api/favorites", body);
      assert.equal(res.status, status, JSON.stringify(body).slice(0, 80));
      const json = await res.json();
      assert.equal(json.ok, false);
      if (pattern) assert.match(json.error, pattern);
    };
    await bad({ deviceId: 74521691, positions: [] }, 400, /deviceId/);
    await bad({ deviceId: TV }, 400, /positions/);
    await bad({ deviceId: TV, positions: [], logos: ["R0lGODlh"] }, 400);
    await bad({ deviceId: TV, positions: [], logos: [png(600, 54)] }, 400, /512x512/);
    await bad({ deviceId: TV, etag: "\"old\"", positions: [] }, 422, /changed on the hub/);
    await bad({ deviceId: TV, positions: [{ number: "12a", name: "X" }] }, 422, /channel number/);
    await bad({ deviceId: TV, positions: [{ number: "123456789", name: "X" }] }, 422, /channel number/);
    await bad({ deviceId: TV, positions: [{ number: "1", name: "  " }] }, 422, /name/);
    await bad({ deviceId: TV, positions: [{ number: "1", name: "n".repeat(65) }] }, 422, /name/);
    await bad({ deviceId: TV, positions: [{ number: "1", name: "X", station: "nope" }] }, 422, /favorites/);
    await bad({ deviceId: TV, positions: [{ number: "1", name: "X", image: "eeee.png" }] }, 422, /logo/);
    await bad({ deviceId: TV, positions: [{ number: "1", name: "X", logo: 0 }] }, 422, /logo/);
    await bad({ deviceId: TV, positions: Array.from({ length: 65 }, (_, i) => ({ number: String(i), name: "C" })) }, 422, /at most 64/);
    assert.deepEqual(await list(), before, "nothing changed");
  });

  it("refuses a cross-site POST", async () => {
    const res = await fetch(`${BASE}/api/favorites`, {
      method: "POST",
      headers: { "Content-Type": "application/json", Origin: "http://evil.example" },
      body: JSON.stringify({ deviceId: TV, positions: [] }),
    });
    assert.equal(res.status, 403);
  });
});

describe("simulator favorites with Logitech-shaped data (#516)", () => {
  const logitechList = async (id) => {
    await post("/api/sim/reset", { fixture: "logitech-favorites" });
    return getJson(`/api/favorites?deviceId=${id}`);
  };

  it("reads the real list from CD_<ContentProfileKey>, not the stale CD_<deviceId>", async () => {
    const r = await logitechList("555");
    assert.equal(r.ok, true);
    assert.equal(r.exists, true);
    assert.equal(r.serviceId, "{zzz-remote-service}", "ContentUser's service, not the first by id");
    assert.deepEqual(r.positions.map((p) => [p.number, p.name, p.station]), [
      ["12", "Channel 12", "s12"],
      ["11", "Channel 11", "s11"],
    ]);
    assert.equal(r.count, 2, "the stale CD_555's two entries are not the remote's list");
  });

  it("writes the profile-key resource and both ContentUser keys", async () => {
    const before = await logitechList("555");
    const res = await post("/api/favorites", {
      deviceId: "555",
      etag: before.etag,
      positions: [
        { number: "12", name: "Channel 12", station: "s12" },
        { number: "13", name: "Channel 13", station: "s11" },
      ],
    });
    assert.equal(res.status, 200);
    const r = await res.json();
    assert.deepEqual(r.positions.map((p) => p.station), ["s12", "s11"]);
    assert.deepEqual(await list("555"), r);
  });

  it("shows a Roku activity's apps and edits their order without deleting them", async () => {
    const r = await logitechList("556");
    assert.equal(r.ok, true);
    assert.equal(r.serviceId, "RokuApps");
    assert.deepEqual(r.positions.map((p) => p.name), ["YouTube", "Netflix"]);
    const saved = await (await post("/api/favorites", {
      deviceId: "556",
      etag: r.etag,
      positions: [{ number: "13", name: "YouTube", station: "RokuApps-13" }],
    })).json();
    assert.equal(saved.ok, true);
    assert.equal(saved.count, 1);
    assert.deepEqual(saved.positions.map((p) => p.name), ["YouTube"]);
  });
});

describe("simulator favorites with a provider lineup", () => {
  it("lists chosen CS lineup stations with CD overrides and normalized station ids", async () => {
    await post("/api/sim/reset", { fixture: "provider-lineup-favorites" });
    const r = await list("555");
    assert.equal(r.ok, true);
    assert.equal(r.count, 4);
    assert.deepEqual(r.positions.map((p) => [p.number, p.name, p.station]), [
      ["1", "Lineup One", "1001"],
      ["202", "Override Two", "1002"],
      ["3", "Lineup Three", "1003"],
      ["4", "Override Four", "1004"],
    ]);
  });
});
