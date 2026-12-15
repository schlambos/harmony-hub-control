// Remote backgrounds: remote-background-model.js, and the simulator's
// /api/remote-background routes behaving like codex_webui's and codexactivity's.
import { describe, it, before, after, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { readFileSync } from "node:fs";
import { inflateSync } from "node:zlib";
import { fileURLToPath } from "node:url";
import {
  MAX_BACKGROUND_BYTES,
  SCREEN,
  THUMBNAIL,
  backgroundPicture,
  cropRect,
  dragPan,
  encodePalettePng,
  pictureBase,
  pictureTooLargeMessage,
  pictureUrl,
  readBackground,
  savedMessage,
  uploadRequest,
} from "../public/js/views/remote-background-model.js";

const DEFAULT = "00000000-0000-4000-8000-0000000000d1.png";
const settings = (pictures = [], current = [DEFAULT]) => ({
  RemoteName: "Harmony Elite",
  Settings: [
    { Name: "UserImages", MaxCount: 5, DefaultValue: null, Values: pictures },
    { Name: "BackgroundImage", MaxCount: 1, DefaultValue: DEFAULT, Values: current },
    { Name: "ScreenBrightness", Values: ["85"] },
  ],
});

describe("remote background model", () => {
  it("reads the background and the saved pictures", () => {
    const bg = readBackground(settings(["a.png", "b.png"], ["b.png"]));
    assert.equal(bg.remoteName, "Harmony Elite");
    assert.equal(bg.current, "b.png");
    assert.equal(bg.isDefault, false);
    assert.deepEqual(bg.pictures, ["a.png", "b.png"]);
    assert.equal(bg.maxCount, 5);
  });

  it("calls Logitech's default (or a picture not saved here) the default", () => {
    assert.equal(readBackground(settings()).isDefault, true);
    assert.equal(readBackground(settings(["a.png"], ["somewhere-else.png"])).isDefault, true);
    assert.equal(readBackground(settings(["a.png"], [])).isDefault, true);
  });

  it("is null when the hub has no screen remote settings", () => {
    assert.equal(readBackground(null), null);
    assert.equal(readBackground({ Settings: [] }), null);
    assert.equal(readBackground({ Settings: [{ Name: "BackgroundImage", Values: [] }] }), null);
  });

  it("only links pictures with a name the hub serves", () => {
    assert.equal(pictureBase("12345678_ab-cd.png"), "12345678_ab-cd");
    assert.equal(pictureUrl("ab-cd.png"), "/api/remote-background/image?name=ab-cd");
    assert.equal(pictureUrl("ab-cd.png", { small: true }), "/api/remote-background/image?name=ab-cd_small");
    for (const bad of ["../x.png", "x.jpg", "x y.png", "", null, `${"a".repeat(97)}.png`]) {
      assert.equal(pictureUrl(bad), "", String(bad));
    }
  });

  it("fills the 3:4 screen: the largest 3:4 area, centred", () => {
    assert.deepEqual(cropRect(240, 320), { x: 0, y: 0, width: 240, height: 320 });
    const wide = cropRect(1600, 900);
    assert.equal(wide.height, 900);
    assert.equal(wide.width, 675);
    assert.equal(wide.x, (1600 - 675) / 2);
    const tall = cropRect(971, 1619);
    assert.equal(tall.width, 971);
    assert.ok(Math.abs(tall.height - 971 * 4 / 3) < 1e-9);
    assert.ok(Math.abs(tall.y - (1619 - tall.height) / 2) < 1e-9);
  });

  it("zooms in and pans within the picture, never past its edges", () => {
    const z = cropRect(1600, 900, { zoom: 2 });
    assert.equal(z.width, 337.5);
    assert.equal(z.height, 450);
    const left = cropRect(1600, 900, { zoom: 2, panX: -1, panY: -1 });
    assert.equal(left.x, 0);
    assert.equal(left.y, 0);
    const right = cropRect(1600, 900, { zoom: 2, panX: 5, panY: 5 });
    assert.equal(right.x + right.width, 1600);
    assert.equal(right.y + right.height, 900);
    assert.equal(cropRect(1600, 900, { zoom: 99 }).width, 675 / 4);
  });

  it("drags the picture with the pointer", () => {
    const pan = { zoom: 1, panX: 0, panY: 0 };
    const rect = cropRect(1600, 900, pan);
    const moved = dragPan(pan, rect, 1600, 900, 30, 0, 120);
    assert.ok(moved.panX < 0, "dragging right shows more of the left");
    assert.equal(moved.panY, 0, "no room to move up or down");
    assert.equal(dragPan(pan, rect, 1600, 900, -100000, 0, 120).panX, 1);
  });

  it("builds the upload body and the messages", () => {
    assert.deepEqual(uploadRequest("data:image/png;base64,AA==", "data:image/png;base64,BB=="),
      { action: "upload", image: "data:image/png;base64,AA==", thumbnail: "data:image/png;base64,BB==" });
    assert.match(savedMessage({ ok: true }), /Sync remote/);
    assert.equal(savedMessage({ ok: false, error: "The picture isn't a PNG." }), "The picture isn't a PNG.");
    assert.deepEqual(SCREEN, { width: 240, height: 320 });
    assert.deepEqual(THUMBNAIL, { width: 60, height: 80 });
  });
});

/* The palette encoder (#463): a screen remote pulls pictures at about
   7 KB/s, so a stored background is at most 32 KB — well inside the hub
   watchdog's 15 s — and still a picture an Elite/Ultimate shows (8-bit
   palette PNG). The card reduces colours until the picture fits and
   refuses one that still doesn't. */
function rgbaPixels(width, height, fn) {
  const px = new Uint8ClampedArray(width * height * 4);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const [r, g, b] = fn(x, y);
      px.set([r, g, b, 255], (y * width + x) * 4);
    }
  }
  return px;
}
function pngChunks(input) {
  const bytes = Buffer.from(input);
  assert.deepEqual([...bytes.subarray(0, 8)], [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  const chunks = [];
  let at = 8;
  while (at < bytes.length) {
    const len = bytes.readUInt32BE(at);
    chunks.push({ type: bytes.toString("latin1", at + 4, at + 8), data: bytes.subarray(at + 8, at + 8 + len) });
    at += 12 + len;
  }
  return chunks;
}
function inflateRows(bytes, width, height) {
  const idat = Buffer.concat(pngChunks(bytes).filter((c) => c.type === "IDAT").map((c) => c.data));
  const raw = inflateSync(idat);
  assert.equal(raw.length, height * (1 + width));
  const rows = [];
  for (let y = 0; y < height; y++) {
    const row = raw.subarray(y * (1 + width), (y + 1) * (1 + width));
    const filter = row[0];
    assert.ok(filter === 0 || filter === 1, `filter ${filter}`);
    const idx = [...row.subarray(1)];
    if (filter === 1) for (let x = 1; x < width; x++) idx[x] = (idx[x] + idx[x - 1]) & 0xff;
    rows.push(idx);
  }
  return rows;
}

describe("palette background encoding", () => {
  it("caps a stored background at 32 KB", () => {
    assert.equal(MAX_BACKGROUND_BYTES, 32 * 1024);
  });

  it("writes an 8-bit palette PNG the zlib way", () => {
    const px = rgbaPixels(4, 2, () => [200, 30, 90]);
    const bytes = encodePalettePng(4, 2, px, 256);
    const chunks = pngChunks(bytes);
    const ihdr = chunks.find((c) => c.type === "IHDR").data;
    assert.equal(ihdr.readUInt32BE(0), 4);
    assert.equal(ihdr.readUInt32BE(4), 2);
    assert.equal(ihdr[8], 8);
    assert.equal(ihdr[9], 3); // palette
    const plte = chunks.find((c) => c.type === "PLTE").data;
    assert.deepEqual([...plte], [200, 30, 90]);
    const rows = inflateRows(bytes, 4, 2);
    assert.deepEqual(rows, [[0, 0, 0, 0], [0, 0, 0, 0]]);
  });

  it("shrinks a photo-sized gradient to a small palette PNG under the cap", () => {
    const { width, height } = SCREEN;
    const px = rgbaPixels(width, height, (x, y) => [
      Math.round((x * 255) / (width - 1)),
      Math.round((y * 255) / (height - 1)),
      128,
    ]);
    const picture = backgroundPicture(width, height, px);
    assert.ok(picture, "a gradient fits");
    assert.ok(picture.bytes.length <= MAX_BACKGROUND_BYTES, `${picture.bytes.length} bytes`);
    assert.ok(picture.colors <= 256);
    assert.match(picture.dataUrl, /^data:image\/png;base64,/);
    assert.deepEqual(Buffer.from(picture.dataUrl.slice(22), "base64"), Buffer.from(picture.bytes));
    // btoa pads each call it gets, so the encoder must not split the bytes
    // inside a 3-byte group. Every "=" belongs to the one final chunk.
    const encoded = picture.dataUrl.slice(22);
    for (let i = 0; i < encoded.length - 4; i += 6144) {
      assert.ok(!encoded.slice(i, i + 6144).includes("="), `padding inside chunk at ${i}`);
    }
    const rows = inflateRows(picture.bytes, width, height);
    assert.equal(rows.length, height);
    for (const row of rows) for (const v of row) assert.ok(v < picture.colors);
  });

  it("refuses a picture that is still over the cap with fewer colours", () => {
    let seed = 123456789;
    const noise = () => {
      seed = (seed * 1103515245 + 12345) & 0x7fffffff;
      return (seed >> 16) & 0xff;
    };
    const px = rgbaPixels(SCREEN.width, SCREEN.height, () => [noise(), noise(), noise()]);
    assert.equal(backgroundPicture(SCREEN.width, SCREEN.height, px, 1024), null);
    assert.match(pictureTooLargeMessage(), /32 KB/);
  });

  it("the Background card encodes through the palette encoder and refuses over the cap", () => {
    const view = readFileSync(new URL("../public/js/views/remotes.js", import.meta.url), "utf8");
    assert.match(view, /backgroundPicture\(size\.width, size\.height/);
    assert.match(view, /pictureTooLargeMessage\(\)/);
    assert.doesNotMatch(view, /canvas\.toDataURL\("image\/png"\)/);
  });
});

/* The picked file is shown as an Image to frame it. The desktop app's CSP
   (desktop/src/scheme.js) and the web gateway's (webui.py) both allow
   img-src 'self' data: only, so a blob: URL blocked every background upload
   in the desktop app ("That file isn't a picture the browser can open.").
   The picker therefore reads the file as a data: URL, like favorites'
   logos and the activity icon upload already do. */
describe("the background picker under the desktop/gateway image policy", () => {
  const view = readFileSync(new URL("../public/js/views/remotes.js", import.meta.url), "utf8");
  const chooseFile = view.slice(view.indexOf("function chooseFile"), view.indexOf("function stopFraming"));

  it("reads the picked file as a data: URL, not a blob: one", () => {
    assert.match(chooseFile, /readAsDataURL\(file\)/);
    assert.doesNotMatch(chooseFile, /createObjectURL/);
    assert.doesNotMatch(chooseFile, /revokeObjectURL/);
  });

  it("leaves no other picked-file image on a blob: URL in the shared UI", () => {
    // The one remaining createObjectURL in remotes.js downloads the
    // diagnostics text file through an <a>, never an <img>.
    assert.doesNotMatch(view, /createObjectURL\(file\)/);
    for (const file of ["../public/js/views/favorites.js", "../public/js/views/advanced-editor.js"]) {
      const source = readFileSync(new URL(file, import.meta.url), "utf8");
      assert.match(source, /readAsDataURL\(file\)/, file);
      assert.doesNotMatch(source, /createObjectURL\(file\)/, file);
    }
  });
});

/* The Remotes page re-renders on every hub update. The Background card must
   survive that: on the hub a file picked while the page re-rendered went to a
   detached input and was lost, and a drag or zoom broke mid-gesture. */
describe("remote background card survives the page's re-renders", () => {
  const view = readFileSync(new URL("../public/js/views/remotes.js", import.meta.url), "utf8");

  it("keeps the file input outside the re-rendered page", () => {
    assert.doesNotMatch(view, /<input[^>]*type="file"/, "no file input in the rendered markup");
    assert.match(view, /fileInput\s*=\s*document\.createElement\("input"\)/);
    assert.match(view, /section\.append\(fileInput\)/);
  });

  it("puts the card's own element back instead of rebuilding it", () => {
    assert.match(view, /<div data-bg-slot><\/div>/);
    assert.match(view, /querySelector\("\[data-bg-slot\]"\)\?\.replaceWith\(backgroundHost\)/);
    const card = view.slice(view.indexOf("function backgroundCard()"), view.indexOf("/* One section per model"));
    assert.doesNotMatch(card, /[^a-zA-Z]render\(\)/, "background code redraws only its card");
  });
});

/* -- the simulator, like the hub ----------------------------------------- */

const SERVER = fileURLToPath(new URL("../server.mjs", import.meta.url));
const PORT = 19000 + Math.floor(Math.random() * 90);
const BASE = `http://127.0.0.1:${PORT}`;
let proc;

const post = (path, body, headers = {}) => fetch(`${BASE}${path}`, {
  method: "POST",
  headers: { "Content-Type": "application/json", ...headers },
  body: JSON.stringify(body),
});
const getJson = async (path) => (await fetch(`${BASE}${path}`)).json();

// The header the hub checks: signature, IHDR, width, height, bit depth and
// colour type (8-bit RGBA by default, as a browser canvas writes), plus
// optional padding so a test can make a picture larger than the hub's cap.
function png(width, height, colourType = 6, bitDepth = 8, pad = 0) {
  const b = Buffer.alloc(40 + pad);
  Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]).copy(b, 0);
  b.writeUInt32BE(13, 8);
  b.write("IHDR", 12, "latin1");
  b.writeUInt32BE(width, 16);
  b.writeUInt32BE(height, 20);
  b[24] = bitDepth;
  b[25] = colourType;
  return `data:image/png;base64,${b.toString("base64")}`;
}
const upload = () => post("/api/remote-background", uploadRequest(png(240, 320), png(60, 80)));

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

describe("simulator remote background", () => {
  it("starts on Logitech's default with no saved pictures", async () => {
    const bg = readBackground((await getJson("/api/remote-background")).settings);
    assert.equal(bg.isDefault, true);
    assert.deepEqual(bg.pictures, []);
  });

  it("saves an upload, serves it and its thumbnail, and makes it the background", async () => {
    const reply = await upload();
    assert.equal(reply.status, 200);
    assert.equal((await reply.json()).ok, true);
    const bg = readBackground((await getJson("/api/remote-background")).settings);
    assert.equal(bg.isDefault, false);
    assert.deepEqual(bg.pictures, [bg.current]);
    for (const small of [false, true]) {
      const image = await fetch(`${BASE}${pictureUrl(bg.current, { small })}`);
      assert.equal(image.status, 200);
      assert.equal(image.headers.get("content-type"), "image/png");
    }
  });

  it("keeps the newest five pictures and drops the oldest one's files", async () => {
    for (let i = 0; i < 6; i++) await upload();
    const bg = readBackground((await getJson("/api/remote-background")).settings);
    assert.equal(bg.pictures.length, 5);
    assert.equal(bg.pictures[0], bg.current);
    assert.equal((await fetch(`${BASE}/api/remote-background/image?name=00000000-0000-4000-8000-000000000001`)).status, 404);
  });

  it("switches to a saved picture and back to the default", async () => {
    await upload();
    await upload();
    let bg = readBackground((await getJson("/api/remote-background")).settings);
    const older = bg.pictures[1];
    assert.equal((await post("/api/remote-background", { action: "select", image: older })).status, 200);
    bg = readBackground((await getJson("/api/remote-background")).settings);
    assert.equal(bg.current, older);
    assert.equal((await post("/api/remote-background", { action: "default" })).status, 200);
    bg = readBackground((await getJson("/api/remote-background")).settings);
    assert.equal(bg.isDefault, true);
    assert.equal(bg.pictures.length, 2);
  });

  it("refuses wrong sizes, non-PNGs, unknown pictures and actions", async () => {
    const wrong = await post("/api/remote-background", uploadRequest(png(320, 240), png(60, 80)));
    assert.equal(wrong.status, 400);
    assert.match((await wrong.json()).error, /must be 240x320/);
    const thumb = await post("/api/remote-background", uploadRequest(png(240, 320), png(80, 60)));
    assert.match((await thumb.json()).error, /must be 60x80/);
    const notPng = await post("/api/remote-background", uploadRequest("data:image/png;base64,R0lGODlh", png(60, 80)));
    assert.match((await notPng.json()).error, /isn't a PNG|isn't base64/);
    // A remote can't show an RGB PNG (it stays blank on an Ultimate, #238),
    // and only 8-bit pictures; a palette PNG shows on an Elite (#462).
    const rgb = await post("/api/remote-background", uploadRequest(png(240, 320, 2), png(60, 80)));
    assert.equal(rgb.status, 400);
    assert.match((await rgb.json()).error, /8-bit RGBA or palette/);
    const deep = await post("/api/remote-background", uploadRequest(png(240, 320, 6, 16), png(60, 80)));
    assert.equal(deep.status, 400);
    assert.match((await deep.json()).error, /8-bit RGBA or palette/);
    // A remote fetches pictures at about 7 KB/s, so the hub stores a
    // background of at most 32 KB, well inside its watchdog's 15 s (#463).
    const big = await post("/api/remote-background", uploadRequest(png(240, 320, 6, 8, 40 * 1024), png(60, 80)));
    assert.equal(big.status, 400);
    assert.match((await big.json()).error, /larger than 32 KB/);
    assert.equal((await post("/api/remote-background", { action: "select", image: "nope.png" })).status, 422);
    assert.equal((await post("/api/remote-background", { action: "select", image: "../x.png" })).status, 400);
    assert.equal((await post("/api/remote-background", { action: "rotate" })).status, 400);
    assert.equal((await fetch(`${BASE}/api/remote-background/image?name=..%2Fx`)).status, 400);
    const bg = readBackground((await getJson("/api/remote-background")).settings);
    assert.equal(bg.isDefault, true);
    assert.deepEqual(bg.pictures, []);
  });

  it("accepts a palette PNG, which an Elite shows (#462)", async () => {
    const palette = await post("/api/remote-background", uploadRequest(png(240, 320, 3), png(60, 80, 3)));
    assert.equal(palette.status, 200);
    assert.equal((await palette.json()).ok, true);
    const bg = readBackground((await getJson("/api/remote-background")).settings);
    assert.equal(bg.isDefault, false);
    assert.deepEqual(bg.pictures, [bg.current]);
  });

  it("takes changes only as JSON from the hub's own pages", async () => {
    const cross = await post("/api/remote-background", { action: "default" }, { Origin: "http://evil.example" });
    assert.equal(cross.status, 403);
    const text = await fetch(`${BASE}/api/remote-background`, {
      method: "POST",
      headers: { "Content-Type": "text/plain" },
      body: JSON.stringify({ action: "default" }),
    });
    assert.equal(text.status, 403);
  });

  it("lists remote-background among the hub's features", async () => {
    assert.ok((await getJson("/api/version")).features.includes("remote-background"));
  });
});
