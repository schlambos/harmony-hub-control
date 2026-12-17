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
  if (bytes.length >= 3 && bytes[0] === 0xff && bytes[1] === 0xd8 && bytes[2] === 0xff) return "JPEG";
  if (bytes.length >= 12 && bytes.toString("latin1", 0, 4) === "RIFF" &&
      bytes.toString("latin1", 8, 12) === "WEBP") return "WebP";
  if (bytes.length >= 4 && bytes.toString("latin1", 0, 4) === "GIF8") return "GIF";
  return null;
}

/**
 * Bytes as a PNG, via the desktop app's own image decoder (Electron's
 * nativeImage, in the main process), or null when this copy of the app has
 * no decoder or the bytes aren't a picture it can read. Roku sticks serve
 * app icons as PNG, JPEG or WebP depending on the app; the hub stores PNGs.
 */
function electronToPng(bytes) {
  let nativeImage = null;
  try {
    const electron = require("electron");
    if (electron && typeof electron === "object") nativeImage = electron.nativeImage || null;
  } catch {
    nativeImage = null;
  }
  if (!nativeImage || typeof nativeImage.createFromBuffer !== "function") return null;
  try {
    const image = nativeImage.createFromBuffer(bytes);
    if (!image || typeof image.isEmpty !== "function" || image.isEmpty()) return null;
    const png = image.toPNG();
    return png && png.length ? Buffer.from(png) : null;
  } catch {
    return null;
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
      headers: { Accept: roku ? "image/png,image/jpeg,image/webp" : "image/png" },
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
  if (size) {
    if (roku && (size.width > 512 || size.height > 512)) {
      throw new CatalogError(`The Roku's icon is ${size.width}x${size.height} pixels; the hub takes at most 512x512`);
    }
    return bytes;
  }
  if (!roku) {
    throw new CatalogError("The answer isn't a PNG image");
  }
  const convert = toPng === undefined ? electronToPng : toPng;
  let converted = null;
  try {
    converted = convert ? await convert(bytes) : null;
  } catch {
    converted = null;
  }
  const convertedSize = converted && converted.length <= IMAGE_MAX_BYTES ? pngSize(Buffer.from(converted)) : null;
  if (convertedSize && convertedSize.width <= 512 && convertedSize.height <= 512) {
    return Buffer.from(converted);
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
