"use strict";

// Sync the images a screen remote shows (activity icons and favorite
// channel logos) from where Logitech kept them, so the web UI can store them
// on the hub (docs/REMOTE_IMAGES.md). The hub never fetches them itself:
// its cloud access is blocked.
//
// The page passes the address the hub listed for an image. Only three shapes
// are fetched, so the page can't make the desktop fetch anything else:
// - an activity icon: https://<host>.myharmony.com/Activity/<name>.png
// - a channel logo: content-image://<version>/image/<id>.png, mapped onto the
//   logo host from the hub's discovery data (a cloudfront.net or
//   myharmony.com host), or Logitech's known one when the hub has none.
// - a Roku app icon: http://<roku address>:8060/query/icon/<app id>, where
//   the address is the one the hub listed for that Roku device
//   (rokuAddress). The desktop app is on the same network as the Roku, so
//   it fetches directly from the stick; the hub never fetches it itself.
// No sign-in is needed: Logitech served these as plain files, and a Roku
// serves its icons the same way.

const { CatalogError } = require("./oauth");

const IMAGE_MAX_BYTES = 512 * 1024;
const REMOTE_IMAGE_MAX_BYTES = 64 * 1024;
const ROKU_ICON_MAX_SIDE = 54;
const IMAGE_TIMEOUT_MS = 15000;
const LOGO_SIZE_HINT = ";maxX=54;maxY=54";
const DEFAULT_LOGO_HOST = "https://d1tk8oqnnsddt5.cloudfront.net";
const ACTIVITY_IMAGE = /^https:\/\/(?:[a-z0-9-]+\.)+myharmony\.com\/Activity\/[A-Za-z0-9_-]{1,96}\.png$/i;
const CONTENT_IMAGE = /^content-image:\/\/([0-9]{1,3}(?:\.[0-9]{1,3}){0,2})\/image\/([A-Za-z0-9-]{1,64})\.png$/;
const LOGO_HOST = /^https:\/\/(?:[a-z0-9-]+\.)+(?:cloudfront\.net|myharmony\.com)$/i;
const ROKU_ICON = /^http:\/\/(\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}):8060\/query\/icon\/(\d{1,16})$/;
const IPV4 = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/;
const PNG_SIGNATURE = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

function isIpv4(value) {
  const match = typeof value === "string" && IPV4.exec(value);
  return Boolean(match) && match.slice(1).every((octet) => Number(octet) <= 255);
}

/** The https (or Roku http) address to fetch for an image the hub listed, or null. */
function imageSourceUrl(uri, contentImageHost, rokuAddress) {
  if (typeof uri !== "string" || uri.length > 300) return null;
  if (ACTIVITY_IMAGE.test(uri)) return uri;
  const roku = ROKU_ICON.exec(uri);
  if (roku) return isIpv4(rokuAddress) && roku[1] === rokuAddress ? uri : null;
  const logo = CONTENT_IMAGE.exec(uri);
  if (!logo) return null;
  const host = typeof contentImageHost === "string" && LOGO_HOST.test(contentImageHost)
    ? contentImageHost
    : DEFAULT_LOGO_HOST;
  return `${host}/${logo[1]}/image/${logo[2]}.png${LOGO_SIZE_HINT}`;
}

/** The body as a Buffer, stopping as soon as it passes IMAGE_MAX_BYTES. */
async function readCapped(response, tooBigMessage = "The image is larger than 512 KB") {
  const reader = response.body?.getReader?.();
  if (!reader) {
    const whole = Buffer.from(await response.arrayBuffer());
    if (whole.length > IMAGE_MAX_BYTES) throw new CatalogError(tooBigMessage);
    return whole;
  }
  const chunks = [];
  let total = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    total += value.byteLength;
    if (total > IMAGE_MAX_BYTES) {
      await reader.cancel().catch(() => {});
      throw new CatalogError(tooBigMessage);
    }
    chunks.push(Buffer.from(value.buffer, value.byteOffset, value.byteLength));
  }
  return Buffer.concat(chunks, total);
}

/** {width, height} when bytes are a PNG (signature and IHDR), else null. */
function pngSize(bytes) {
  if (!bytes || bytes.length < 24 || !bytes.subarray(0, 8).equals(PNG_SIGNATURE) ||
      bytes.toString("latin1", 12, 16) !== "IHDR") {
    return null;
  }
  return { width: bytes.readUInt32BE(16), height: bytes.readUInt32BE(20) };
}

/** What picture bytes are, by their opening bytes, or null when unknown. */
function pictureFormat(bytes) {
  if (bytes.length >= 8 && bytes.subarray(0, 8).equals(PNG_SIGNATURE)) return "PNG";
  if (bytes.length >= 3 && bytes[0] === 0xff && bytes[1] === 0xd8 && bytes[2] === 0xff) return "JPEG";
  if (bytes.length >= 12 && bytes.toString("latin1", 0, 4) === "RIFF" &&
      bytes.toString("latin1", 8, 12) === "WEBP") return "WebP";
  if (bytes.length >= 4 && bytes.toString("latin1", 0, 4) === "GIF8") return "GIF";
  return null;
}

function electronBrowserWindow() {
  try {
    const electron = require("electron");
    if (electron && typeof electron === "object" && typeof electron.BrowserWindow === "function") {
      return electron.BrowserWindow;
    }
  } catch {}
  return null;
}

/**
 * Decode bytes (WebP, JPEG, GIF, or PNG) and resize down to fit inside
 * maxSide x maxSide as an 8-bit RGBA PNG via a sandboxed hidden BrowserWindow,
 * or null when Electron is unavailable or the bytes aren't a readable picture.
 */
async function electronToPng(bytes, maxSide = ROKU_ICON_MAX_SIDE) {
  const BrowserWindow = electronBrowserWindow();
  if (!BrowserWindow) return null;
  let win = null;
  try {
    win = new BrowserWindow({
      show: false,
      width: 1,
      height: 1,
      webPreferences: {
        sandbox: true,
        contextIsolation: true,
        nodeIntegration: false,
        partition: "melodious-image-decoder",
        backgroundThrottling: false,
      },
    });
    win.webContents.setWindowOpenHandler(() => ({ action: "deny" }));
    await win.loadURL("about:blank");
    const dataUrl = await win.webContents.executeJavaScript(`(async (b64, max) => {
      const bin = atob(b64);
      const buf = new Uint8Array(bin.length);
      for (let i = 0; i < bin.length; i++) buf[i] = bin.charCodeAt(i);
      const bmp = await createImageBitmap(new Blob([buf]));
      try {
        const w = bmp.width, h = bmp.height;
        if (!w || !h) return null;
        const scale = Math.min(1, max / w, max / h);
        const outW = Math.max(1, Math.round(w * scale));
        const outH = Math.max(1, Math.round(h * scale));
        const canvas = document.createElement("canvas");
        canvas.width = outW;
        canvas.height = outH;
        const ctx = canvas.getContext("2d");
        ctx.imageSmoothingEnabled = true;
        ctx.imageSmoothingQuality = "high";
        ctx.drawImage(bmp, 0, 0, outW, outH);
        return canvas.toDataURL("image/png");
      } finally {
        bmp.close();
      }
    })(${JSON.stringify(bytes.toString("base64"))}, ${Number(maxSide)})`);
    if (typeof dataUrl !== "string" || !dataUrl.startsWith("data:image/png;base64,")) return null;
    const png = Buffer.from(dataUrl.slice("data:image/png;base64,".length), "base64");
    return png.length ? png : null;
  } catch {
    return null;
  } finally {
    if (win && !win.isDestroyed()) win.destroy();
  }
}

/**
 * The PNG at url as a Buffer; a CatalogError with a plain message otherwise.
 * With roku, url is a Roku stick's app icon: the replies and the picture
 * formats are the Roku's, named as such, and a non-PNG icon (Roku sticks
 * serve JPEG and WebP icons too) is changed to a PNG when this app can.
 */
async function fetchImage(url, { fetchImpl = globalThis.fetch, timeoutMs = IMAGE_TIMEOUT_MS, roku = false, toPng } = {}) {
  const host = new URL(url).hostname;
  const tooBig = roku ? "The Roku's icon is larger than 512 KB" : "The image is larger than 512 KB";
  let response;
  try {
    response = await fetchImpl(url, {
      method: "GET",
      redirect: "error",
      headers: { Accept: roku ? "image/png,image/jpeg,image/webp,image/gif" : "image/png" },
      signal: AbortSignal.timeout(timeoutMs),
    });
  } catch {
    throw new CatalogError(roku
      ? `Could not reach the Roku at ${host}; check it is switched on and on this network`
      : `Could not reach ${host}; try again`);
  }
  if (roku) {
    if (response.status === 404 || response.status === 410) {
      throw new CatalogError("The Roku has no icon for this app; it may have been removed from the Roku");
    }
    if (response.status === 403) {
      throw new CatalogError('The Roku refused the request; allow network control on the Roku ("Control by mobile apps" in its settings)');
    }
  } else if (response.status === 404 || response.status === 403) {
    throw new CatalogError("Logitech no longer has this image");
  }
  if (response.status !== 200) {
    throw new CatalogError(roku ? `The Roku answered ${response.status}` : `${host} answered ${response.status}`);
  }
  const declared = Number(response.headers?.get?.("content-length"));
  if (Number.isFinite(declared) && declared > IMAGE_MAX_BYTES) {
    throw new CatalogError(tooBig);
  }
  const bytes = await readCapped(response, tooBig);
  const size = pngSize(bytes);
  if (!roku) {
    if (size) return bytes;
    throw new CatalogError("The answer isn't a PNG image");
  }
  if (toPng === undefined && electronBrowserWindow()) {
    const converted = await electronToPng(bytes, ROKU_ICON_MAX_SIDE);
    const convertedBuf = converted ? Buffer.from(converted) : null;
    const convertedSize = convertedBuf ? pngSize(convertedBuf) : null;
    if (convertedSize && convertedSize.width <= ROKU_ICON_MAX_SIDE && convertedSize.height <= ROKU_ICON_MAX_SIDE) {
      if (convertedBuf.length > REMOTE_IMAGE_MAX_BYTES) {
        throw new CatalogError("The Roku's icon is larger than 64 KB");
      }
      return convertedBuf;
    }
    const format = pictureFormat(bytes);
    throw new CatalogError(format
      ? `The Roku's icon is a corrupt or unreadable ${format} picture`
      : "The Roku's answer isn't a picture this app can use");
  }
  if (size) {
    if (size.width > 512 || size.height > 512) {
      throw new CatalogError(`The Roku's icon is ${size.width}x${size.height} pixels; the hub takes at most 512x512`);
    }
    if (bytes.length > REMOTE_IMAGE_MAX_BYTES) {
      throw new CatalogError("The Roku's icon is larger than 64 KB");
    }
    return bytes;
  }
  let converted = null;
  try {
    converted = typeof toPng === "function" ? await toPng(bytes, ROKU_ICON_MAX_SIDE) : null;
  } catch {
    converted = null;
  }
  const convertedBuf = converted ? Buffer.from(converted) : null;
  const convertedSize = convertedBuf && convertedBuf.length <= IMAGE_MAX_BYTES ? pngSize(convertedBuf) : null;
  if (convertedSize && convertedSize.width <= 512 && convertedSize.height <= 512) {
    if (convertedBuf.length > REMOTE_IMAGE_MAX_BYTES) {
      throw new CatalogError("The Roku's icon is larger than 64 KB");
    }
    return convertedBuf;
  }
  const format = pictureFormat(bytes);
  throw new CatalogError(format
    ? `The Roku's icon is a ${format} picture, not a PNG, and this app can't change it to a PNG`
    : "The Roku's answer isn't a PNG picture this app can use");
}

function validateImageArgs(args) {
  if (!args || typeof args !== "object" || Array.isArray(args)) {
    throw new Error("Invalid image arguments");
  }
  if (Object.keys(args).some((k) => !["uri", "contentImageHost", "rokuAddress"].includes(k))) {
    throw new Error("Invalid image arguments");
  }
  for (const key of ["contentImageHost", "rokuAddress"]) {
    if (args[key] !== undefined && args[key] !== null &&
        (typeof args[key] !== "string" || args[key].length > 100)) {
      throw new Error("Invalid image arguments");
    }
  }
  const url = imageSourceUrl(args.uri, args.contentImageHost, args.rokuAddress);
  if (!url) throw new Error("Invalid image address");
  return url;
}

function createImageFetcher({ fetchImpl = globalThis.fetch, toPng } = {}) {
  return {
    /** {uri, contentImageHost?, rokuAddress?} -> {image: "data:image/png;base64,..."} */
    async fetch(args) {
      const url = validateImageArgs(args);
      const bytes = await fetchImage(url, { fetchImpl, roku: ROKU_ICON.test(url), toPng });
      return { image: `data:image/png;base64,${bytes.toString("base64")}` };
    },
  };
}

module.exports = {
  IMAGE_MAX_BYTES,
  DEFAULT_LOGO_HOST,
  imageSourceUrl,
  fetchImage,
  validateImageArgs,
  createImageFetcher,
};
