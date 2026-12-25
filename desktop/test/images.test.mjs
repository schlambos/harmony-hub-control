// Remote images (catalog/images.js): only Logitech's activity icon and
// channel logo addresses are fetched, the answer must be a PNG of at most
// 512 KB, and the IPC channel keeps the sender check. fetch is stubbed; no
// network.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const __dirname = path.dirname(fileURLToPath(import.meta.url));
const {
  DEFAULT_LOGO_HOST,
  imageSourceUrl,
  createImageFetcher,
} = require("../src/catalog/images.js");
const { CATALOG_CHANNELS, createCatalogIpcHandlers } = require("../src/ipc.js");

function findElectronBinary() {
  try {
    const bin = require("electron");
    return typeof bin === "string" && fs.existsSync(bin) ? bin : null;
  } catch {
    return null;
  }
}

function png(width = 70, height = 70, extra = 0) {
  const b = Buffer.alloc(40 + extra);
  Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]).copy(b, 0);
  b.writeUInt32BE(13, 8);
  b.write("IHDR", 12, "latin1");
  b.writeUInt32BE(width, 16);
  b.writeUInt32BE(height, 20);
  return b;
}

function stubFetch(answer) {
  const calls = [];
  const fetchImpl = async (url, options) => {
    calls.push({ url, options });
    if (answer instanceof Error) throw answer;
    const { status = 200, body = png(), length } = answer;
    return {
      status,
      headers: { get: (name) => (name === "content-length" && length !== undefined ? String(length) : null) },
      arrayBuffer: async () => body.buffer.slice(body.byteOffset, body.byteOffset + body.length),
    };
  };
  return { fetchImpl, calls };
}

const ACTIVITY = "https://rcbu-example.myharmony.com/Activity/123_ab-cd.png";
const LOGO = "content-image://1.0/image/0bab-11.png";

test("only activity icon and channel logo addresses are fetched", () => {
  assert.equal(imageSourceUrl(ACTIVITY), ACTIVITY);
  assert.equal(imageSourceUrl("https://rcbu-prod-ssl-eu.myharmony.com/Activity/1_x_small.png"),
    "https://rcbu-prod-ssl-eu.myharmony.com/Activity/1_x_small.png");
  assert.equal(imageSourceUrl(LOGO, "https://logos.cloudfront.net"),
    "https://logos.cloudfront.net/1.0/image/0bab-11.png;maxX=54;maxY=54");
  assert.equal(imageSourceUrl(LOGO), `${DEFAULT_LOGO_HOST}/1.0/image/0bab-11.png;maxX=54;maxY=54`);
  assert.equal(imageSourceUrl(LOGO, "https://evil.example.com"), `${DEFAULT_LOGO_HOST}/1.0/image/0bab-11.png;maxX=54;maxY=54`);
  for (const bad of [
    "http://rcbu-example.myharmony.com/Activity/1_x.png",
    "https://myharmony.com.evil.example/Activity/1_x.png",
    "https://evil.example/Activity/1_x.png",
    "https://rcbu-example.myharmony.com/UserImages/100/x.png",
    "https://rcbu-example.myharmony.com/Activity/../x.png",
    "https://rcbu-example.myharmony.com/Activity/x.png?y=1",
    "content-image://1.0/station/0bab/image",
    "content-image://1.0/image/../x.png",
    "file:///etc/passwd",
    "",
    null,
  ]) {
    assert.equal(imageSourceUrl(bad, "https://logos.cloudfront.net"), null, String(bad));
  }
});

test("a PNG comes back as a data URL; the request refuses redirects", async () => {
  const { fetchImpl, calls } = stubFetch({ body: png(38, 38) });
  const res = await createImageFetcher({ fetchImpl }).fetch({ uri: ACTIVITY });
  assert.match(res.image, /^data:image\/png;base64,/);
  assert.equal(Buffer.from(res.image.split(",")[1], "base64").readUInt32BE(16), 38);
  assert.equal(calls[0].url, ACTIVITY);
  assert.equal(calls[0].options.redirect, "error");
  assert.equal(calls[0].options.method, "GET");
});

test("missing, oversized, non-PNG and unreachable images give plain errors", async () => {
  const fetcher = (answer) => createImageFetcher({ fetchImpl: stubFetch(answer).fetchImpl });
  await assert.rejects(fetcher({ status: 404 }).fetch({ uri: ACTIVITY }), /no longer has this image/);
  await assert.rejects(fetcher({ status: 500 }).fetch({ uri: ACTIVITY }), /answered 500/);
  await assert.rejects(fetcher({ length: 600000 }).fetch({ uri: ACTIVITY }), /larger than 512 KB/);
  await assert.rejects(fetcher({ body: png(70, 70, 512 * 1024) }).fetch({ uri: ACTIVITY }), /larger than 512 KB/);
  await assert.rejects(fetcher({ body: Buffer.from("GIF89a".padEnd(40, "x")) }).fetch({ uri: ACTIVITY }), /isn't a PNG/);
  await assert.rejects(fetcher(new Error("ECONNRESET")).fetch({ uri: ACTIVITY }), /Could not reach rcbu-example\.myharmony\.com/);
  await assert.rejects(fetcher({}).fetch({ uri: "https://evil.example/x.png" }), /Invalid image address/);
  await assert.rejects(fetcher({}).fetch({ uri: ACTIVITY, extra: 1 }), /Invalid image arguments/);
  await assert.rejects(fetcher({}).fetch("nope"), /Invalid image arguments/);
});

test("a streamed body is read in chunks and cut off past 512 KB", async () => {
  const streamed = (chunks) => {
    let cancelled = false;
    let read = 0;
    const fetchImpl = async () => ({
      status: 200,
      headers: { get: () => null },
      body: { getReader: () => ({
        read: async () => (read < chunks.length ? { done: false, value: chunks[read++] } : { done: true }),
        cancel: async () => { cancelled = true; },
      }) },
      arrayBuffer: async () => { throw new Error("the whole body must not be read"); },
    });
    return { fetchImpl, state: () => ({ cancelled, read }) };
  };
  const image = png(54, 50);
  const ok = streamed([new Uint8Array(image.subarray(0, 10)), new Uint8Array(image.subarray(10))]);
  const res = await createImageFetcher({ fetchImpl: ok.fetchImpl }).fetch({ uri: ACTIVITY });
  assert.deepEqual(Buffer.from(res.image.split(",")[1], "base64"), image);

  const block = new Uint8Array(200 * 1024);
  const big = streamed([block, block, block, block, block]);
  await assert.rejects(createImageFetcher({ fetchImpl: big.fetchImpl }).fetch({ uri: ACTIVITY }), /larger than 512 KB/);
  assert.deepEqual(big.state(), { cancelled: true, read: 3 });
});

const ROKU = "http://192.168.1.50:8060/query/icon/12";
const ROKU_ADDRESS = "192.168.1.50";

test("a Roku icon address is fetched only for the hub's own Roku address", () => {
  assert.equal(imageSourceUrl(ROKU, null, ROKU_ADDRESS), ROKU);
  for (const [uri, address] of [
    [ROKU, null],
    [ROKU, undefined],
    [ROKU, "192.168.1.51"],
    [ROKU, "roku.example.com"],
    [ROKU, "999.168.1.50"],
    ["http://192.168.1.50:8061/query/icon/12", ROKU_ADDRESS],
    ["https://192.168.1.50:8060/query/icon/12", ROKU_ADDRESS],
    ["http://192.168.1.50:8060/query/apps", ROKU_ADDRESS],
    ["http://192.168.1.50:8060/query/icon/", ROKU_ADDRESS],
    ["http://192.168.1.50:8060/query/icon/12x", ROKU_ADDRESS],
    ["http://192.168.1.50:8060/query/icon/12/../apps", ROKU_ADDRESS],
    ["http://192.168.1.50:8060/query/icon/12?x=1", ROKU_ADDRESS],
    ["http://192.168.1.50@evil.example:8060/query/icon/12", ROKU_ADDRESS],
    ["http://evil.example:8060/query/icon/12", ROKU_ADDRESS],
    ["http://192.168.1.50:8060/query/icon/tvinput.dtv", ROKU_ADDRESS],
  ]) {
    assert.equal(imageSourceUrl(uri, "https://logos.cloudfront.net", address), null, `${uri} for ${address}`);
  }
});

// A fake Roku stick: its app list and icons over ECP, on the LAN address the
// hub listed. `off` mimics a stick that can't be reached at all.
function fakeRoku({ icon = png(144, 144), off = false, status = 200 } = {}) {
  const calls = [];
  const fetchImpl = async (url, options) => {
    calls.push({ url, options });
    if (off) throw new Error("ECONNREFUSED");
    const path = new URL(url).pathname;
    if (path === "/query/apps") {
      return {
        status: 200,
        headers: { get: () => null },
        arrayBuffer: async () => Buffer.from('<apps><app id="12">Netflix</app><app id="13">Prime Video</app></apps>').buffer,
      };
    }
    if (status !== 200) {
      return { status, headers: { get: () => null }, arrayBuffer: async () => new ArrayBuffer(0) };
    }
    return {
      status: 200,
      headers: { get: () => null },
      arrayBuffer: async () => icon.buffer.slice(icon.byteOffset, icon.byteOffset + icon.length),
    };
  };
  return { fetchImpl, calls };
}

test("a Roku app icon comes back from the stick itself", async () => {
  const { fetchImpl, calls } = fakeRoku();
  const res = await createImageFetcher({ fetchImpl }).fetch({ uri: ROKU, rokuAddress: ROKU_ADDRESS });
  assert.match(res.image, /^data:image\/png;base64,/);
  assert.equal(calls[0].url, ROKU);
  assert.equal(calls[0].options.redirect, "error");
});

test("a Roku icon that isn't a PNG is changed to one, or refused in plain words", async () => {
  const jpeg = Buffer.concat([Buffer.from([0xff, 0xd8, 0xff, 0xe0]), png(144, 144).subarray(8)]);
  const converted = png(144, 144);
  const withConverter = createImageFetcher({
    fetchImpl: fakeRoku({ icon: jpeg }).fetchImpl,
    toPng: async (bytes) => (bytes[0] === 0xff ? converted : null),
  });
  const res = await withConverter.fetch({ uri: ROKU, rokuAddress: ROKU_ADDRESS });
  assert.deepEqual(Buffer.from(res.image.split(",")[1], "base64"), converted);

  const withoutConverter = createImageFetcher({ fetchImpl: fakeRoku({ icon: jpeg }).fetchImpl, toPng: () => null });
  await assert.rejects(withoutConverter.fetch({ uri: ROKU, rokuAddress: ROKU_ADDRESS }),
    /Roku's icon is a JPEG picture, not a PNG, and this app can't change it/);
});

test("a Roku that is off, has no such app, or refuses gives plain reasons", async () => {
  const args = { uri: ROKU, rokuAddress: ROKU_ADDRESS };
  await assert.rejects(createImageFetcher({ fetchImpl: fakeRoku({ off: true }).fetchImpl }).fetch(args),
    /Could not reach the Roku at 192\.168\.1\.50; check it is switched on/);
  await assert.rejects(createImageFetcher({ fetchImpl: fakeRoku({ status: 404 }).fetchImpl }).fetch(args),
    /Roku has no icon for this app/);
  await assert.rejects(createImageFetcher({ fetchImpl: fakeRoku({ status: 403 }).fetchImpl }).fetch(args),
    /Roku refused the request.*Control by mobile apps/);
  await assert.rejects(createImageFetcher({ fetchImpl: fakeRoku({ status: 500 }).fetchImpl }).fetch(args),
    /Roku answered 500/);
  await assert.rejects(createImageFetcher({ fetchImpl: fakeRoku({ icon: png(600, 600) }).fetchImpl }).fetch(args),
    /Roku's icon is 600x600 pixels; the hub takes at most 512x512/);
  await assert.rejects(createImageFetcher({ fetchImpl: fakeRoku().fetchImpl })
    .fetch({ uri: "http://192.168.1.51:8060/query/icon/12", rokuAddress: ROKU_ADDRESS }), /Invalid image address/);
  await assert.rejects(createImageFetcher({ fetchImpl: fakeRoku().fetchImpl })
    .fetch({ uri: ROKU }), /Invalid image address/);
});

test("catalog:remote-image keeps the sender check and passes plain errors", async () => {
  const mainWin = {
    isDestroyed: () => false,
    webContents: { mainFrame: { url: "melodious://app/#editor" } },
  };
  mainWin.webContents.mainFrame.top = mainWin.webContents.mainFrame;
  const trusted = { sender: mainWin.webContents, senderFrame: mainWin.webContents.mainFrame };
  const handlers = createCatalogIpcHandlers({
    getMainWindow: () => mainWin,
    getCatalogService: () => null,
    imageFetcher: createImageFetcher({ fetchImpl: stubFetch({ status: 404 }).fetchImpl }),
  });
  const handler = handlers[CATALOG_CHANNELS.remoteImage];
  await assert.rejects(handler({ sender: {}, senderFrame: {} }, { uri: ACTIVITY }), /Untrusted IPC sender/);
  await assert.rejects(handler(trusted, { uri: ACTIVITY }), /^Error: Logitech no longer has this image$/);
  await assert.rejects(handler(trusted, { uri: "https://evil.example/x.png" }), /^Error: Invalid image address$/);
  const ok = createCatalogIpcHandlers({
    getMainWindow: () => mainWin,
    imageFetcher: createImageFetcher({ fetchImpl: stubFetch({}).fetchImpl }),
  })[CATALOG_CHANNELS.remoteImage];
  assert.match((await ok(trusted, { uri: LOGO, contentImageHost: "https://logos.cloudfront.net" })).image, /^data:image\/png;base64,/);
  const rokuHandler = createCatalogIpcHandlers({
    getMainWindow: () => mainWin,
    imageFetcher: createImageFetcher({ fetchImpl: fakeRoku().fetchImpl }),
  })[CATALOG_CHANNELS.remoteImage];
  assert.match((await rokuHandler(trusted, { uri: ROKU, rokuAddress: ROKU_ADDRESS })).image, /^data:image\/png;base64,/);
  await assert.rejects(rokuHandler(trusted, { uri: ROKU, rokuAddress: "192.168.1.51" }), /^Error: Invalid image address$/);
  await assert.rejects(rokuHandler({ sender: {}, senderFrame: {} }, { uri: ROKU, rokuAddress: ROKU_ADDRESS }), /Untrusted IPC sender/);
});

test("a Roku icon over the hub's 64 KiB remote-image cap is refused", async () => {
  const args = { uri: ROKU, rokuAddress: ROKU_ADDRESS };
  const oversizedPng = png(54, 54, 64 * 1024);
  await assert.rejects(
    createImageFetcher({ fetchImpl: fakeRoku({ icon: oversizedPng }).fetchImpl }).fetch(args),
    /larger than 64 KB/,
  );
  const jpeg = Buffer.concat([Buffer.from([0xff, 0xd8, 0xff, 0xe0]), Buffer.alloc(32)]);
  await assert.rejects(
    createImageFetcher({
      fetchImpl: fakeRoku({ icon: jpeg }).fetchImpl,
      toPng: async () => oversizedPng,
    }).fetch(args),
    /larger than 64 KB/,
  );
});

const ELECTRON_BIN = findElectronBinary();

test(
  "Electron decodes Roku WebP/JPEG/PNG icons to <=54x54 8-bit RGBA PNG under 64 KiB and rejects corrupt data honestly",
  { skip: !ELECTRON_BIN && "Electron binary not installed" },
  () => {
    const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "melodious-roku-img-"));
    const scriptPath = path.join(tmpDir, "run.js");
    const imagesModulePath = path.resolve(__dirname, "../src/catalog/images.js");
    const script = `
"use strict";
const assert = require("node:assert/strict");
const { app, BrowserWindow } = require("electron");
const { createImageFetcher } = require(${JSON.stringify(imagesModulePath)});

const ROKU = "http://192.168.1.50:8060/query/icon/12";
const ROKU_ADDRESS = "192.168.1.50";

function fakeFetch(body) {
  return async () => ({
    status: 200,
    headers: { get: () => String(body.length) },
    arrayBuffer: async () => body.buffer.slice(body.byteOffset, body.byteOffset + body.length),
  });
}

function pngMeta(dataUrl) {
  assert.match(dataUrl, /^data:image\\/png;base64,/);
  const buf = Buffer.from(dataUrl.split(",")[1], "base64");
  assert.equal(buf.subarray(0, 8).toString("hex"), "89504e470d0a1a0a");
  assert.equal(buf.toString("latin1", 12, 16), "IHDR");
  return {
    bytes: buf.length,
    width: buf.readUInt32BE(16),
    height: buf.readUInt32BE(20),
    bitDepth: buf[24],
    colorType: buf[25],
  };
}

app.on("window-all-closed", (e) => e.preventDefault());

app.whenReady().then(async () => {
  const gen = new BrowserWindow({
    show: false,
    width: 1,
    height: 1,
    webPreferences: { sandbox: true, contextIsolation: true, nodeIntegration: false, backgroundThrottling: false },
  });
  await gen.loadURL("about:blank");
  const samples = await gen.webContents.executeJavaScript(\`(() => {
    const make = (w, h, mime, quality) => {
      const c = document.createElement("canvas");
      c.width = w;
      c.height = h;
      const ctx = c.getContext("2d");
      ctx.fillStyle = "#e50914";
      ctx.fillRect(0, 0, w, h);
      ctx.fillStyle = "#ffffff";
      ctx.fillRect(Math.floor(w * 0.2), Math.floor(h * 0.2), Math.floor(w * 0.6), Math.floor(h * 0.6));
      return c.toDataURL(mime, quality).split(",")[1];
    };
    return {
      lossyWebp: make(540, 402, "image/webp", 0.8),
      losslessWebp: make(540, 402, "image/webp", 1.0),
      largeJpeg: make(540, 402, "image/jpeg", 0.85),
      largePng: make(540, 402, "image/png"),
      smallPng: make(40, 30, "image/png"),
    };
  })()\`);
  gen.destroy();

  const lossyWebp = Buffer.from(samples.lossyWebp, "base64");
  const losslessWebp = Buffer.from(samples.losslessWebp, "base64");
  assert.ok(lossyWebp.includes("VP8 "), "expected lossy WebP sample");
  assert.ok(losslessWebp.includes("VP8L"), "expected lossless WebP sample");

  const cases = [
    ["lossyWebp", lossyWebp, 54, 40],
    ["losslessWebp", losslessWebp, 54, 40],
    ["largeJpeg", Buffer.from(samples.largeJpeg, "base64"), 54, 40],
    ["largePng", Buffer.from(samples.largePng, "base64"), 54, 40],
    ["smallPng", Buffer.from(samples.smallPng, "base64"), 40, 30],
    ["smallGif", Buffer.from("R0lGODlhAgACAIAAAP8AAAAAACH5BAAAAAAALAAAAAACAAIAAAIChFEAOw==", "base64"), 2, 2],
  ];

  for (const [name, buf, wantW, wantH] of cases) {
    const res = await createImageFetcher({ fetchImpl: fakeFetch(buf) }).fetch({ uri: ROKU, rokuAddress: ROKU_ADDRESS });
    const meta = pngMeta(res.image);
    assert.equal(meta.width, wantW, name + " width");
    assert.equal(meta.height, wantH, name + " height");
    assert.ok(meta.width <= 54 && meta.height <= 54, name + " fits inside 54x54");
    assert.equal(meta.bitDepth, 8, name + " 8-bit");
    assert.equal(meta.colorType, 6, name + " RGBA colorType 6");
    assert.ok(meta.bytes <= 64 * 1024, name + " under 64 KiB cap");
  }

  const corruptWebp = Buffer.concat([Buffer.from("RIFF"), Buffer.alloc(4), Buffer.from("WEBP"), Buffer.from("not-a-valid-webp")]);
  await assert.rejects(
    createImageFetcher({ fetchImpl: fakeFetch(corruptWebp) }).fetch({ uri: ROKU, rokuAddress: ROKU_ADDRESS }),
    (err) => /WebP/.test(err.message) && !/not a PNG, and this app can't change it/.test(err.message),
  );

  const corruptPng = Buffer.alloc(40);
  Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]).copy(corruptPng, 0);
  corruptPng.writeUInt32BE(13, 8);
  corruptPng.write("IHDR", 12, "latin1");
  corruptPng.writeUInt32BE(40, 16);
  corruptPng.writeUInt32BE(40, 20);
  await assert.rejects(
    createImageFetcher({ fetchImpl: fakeFetch(corruptPng) }).fetch({ uri: ROKU, rokuAddress: ROKU_ADDRESS }),
    (err) => /PNG/.test(err.message) && !/not a PNG, and this app can't change it/.test(err.message),
  );

  const notAnImage = Buffer.from("<html><body>not an icon</body></html>");
  await assert.rejects(
    createImageFetcher({ fetchImpl: fakeFetch(notAnImage) }).fetch({ uri: ROKU, rokuAddress: ROKU_ADDRESS }),
    /isn't a picture this app can use/,
  );

  assert.equal(BrowserWindow.getAllWindows().length, 0, "no lingering decoder windows");
  app.exit(0);
}).catch((err) => {
  console.error(err);
  app.exit(1);
});
`;
    fs.writeFileSync(scriptPath, script, "utf8");
    try {
      execFileSync(ELECTRON_BIN, [scriptPath], { stdio: "pipe", timeout: 30000 });
    } catch (err) {
      const stderr = err.stderr ? err.stderr.toString("utf8") : "";
      const stdout = err.stdout ? err.stdout.toString("utf8") : "";
      assert.fail(`Electron image test failed:\n${stdout}\n${stderr}`);
    } finally {
      fs.rmSync(tmpDir, { recursive: true, force: true });
    }
  },
);
