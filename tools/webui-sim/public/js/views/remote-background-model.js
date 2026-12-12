/* Remote background (Remotes → a remote with a screen → Background): the
   models behind the card in remotes.js. Pure functions, no DOM.

   The hub keeps the paired screen remote's own settings in its Settings
   resource (GET /api/remote-background answers them as the hub has them).
   BackgroundImage is the picture on the remote's screen and UserImages the
   pictures saved for it (newest first, at most MaxCount). A picture uploaded
   here is a 240x320 PNG plus a 60x80 thumbnail, both made in the browser; the
   hub saves them and the remote fetches them the next time it syncs.

   A screen remote pulls pictures at about 7 KB/s (#463), so a stored
   background is at most 32 KB — a few seconds' transfer, well inside the hub
   watchdog's 15 s. The card therefore encodes each picture itself as a
   small 8-bit palette PNG (backgroundPicture below), reducing colours
   until it fits and refusing one that still doesn't, rather than sending
   the canvas's RGBA PNG, which a photo makes 100 KB and more.

   docs/REMOTE_BACKGROUNDS.md has the whole flow. */

export const SCREEN = { width: 240, height: 320 };
export const THUMBNAIL = { width: 60, height: 80 };

/* A picture's base name in the hub's store: <name>.png and <name>_small.png. */
const NAME = /^([A-Za-z0-9_-]{1,96})\.png$/;

function settingValues(settings, name) {
  const entry = (settings?.Settings ?? []).find((s) => s?.Name === name);
  if (!entry) return null;
  return {
    values: (Array.isArray(entry.Values) ? entry.Values : []).filter((v) => typeof v === "string"),
    defaultValue: typeof entry.DefaultValue === "string" ? entry.DefaultValue : "",
    maxCount: Number.isInteger(entry.MaxCount) && entry.MaxCount > 0 ? entry.MaxCount : 5,
  };
}

/** The remote's background as the card shows it, or null when the hub has
    no settings for a remote with a screen (none has synced with it yet). */
export function readBackground(settings) {
  if (!settings || typeof settings !== "object") return null;
  const background = settingValues(settings, "BackgroundImage");
  const user = settingValues(settings, "UserImages");
  if (!background || !user) return null;
  const current = background.values[0] ?? "";
  return {
    remoteName: typeof settings.RemoteName === "string" ? settings.RemoteName : "",
    current,
    defaultImage: background.defaultValue,
    isDefault: !current || current === background.defaultValue || !user.values.includes(current),
    pictures: user.values,
    maxCount: user.maxCount,
  };
}

/** The base name of a picture saved on the hub ("" for anything else). */
export function pictureBase(fileName) {
  return NAME.exec(String(fileName ?? ""))?.[1] ?? "";
}

/** Where the web app can show a saved picture (or its thumbnail); "" when
    the name isn't one the hub serves. */
export function pictureUrl(fileName, { small = false } = {}) {
  const base = pictureBase(fileName);
  return base ? `/api/remote-background/image?name=${encodeURIComponent(small ? `${base}_small` : base)}` : "";
}

/** The source rectangle that fills the 3:4 screen: the largest 3:4 area of
    the picture divided by zoom (1 = as large as fits, up to 4), moved by pan
    (-1…1 each way, 0 = centred). */
export function cropRect(sourceWidth, sourceHeight, { zoom = 1, panX = 0, panY = 0 } = {}) {
  const w0 = Math.max(1, Number(sourceWidth) || 1);
  const h0 = Math.max(1, Number(sourceHeight) || 1);
  const aspect = SCREEN.width / SCREEN.height;
  const z = Math.min(4, Math.max(1, Number(zoom) || 1));
  let width = w0 / h0 > aspect ? h0 * aspect : w0;
  let height = width / aspect;
  width /= z;
  height /= z;
  const clamp = (v) => Math.min(1, Math.max(-1, Number(v) || 0));
  const x = (w0 - width) / 2 * (1 + clamp(panX));
  const y = (h0 - height) / 2 * (1 + clamp(panY));
  return { x, y, width, height };
}

/** The pan that keeps the same picture under the frame after a drag of
    (dx, dy) screen pixels on a frame drawn displayWidth wide. */
export function dragPan(pan, rect, sourceWidth, sourceHeight, dx, dy, displayWidth) {
  const scale = rect.width / Math.max(1, displayWidth);
  const slackX = (sourceWidth - rect.width) / 2;
  const slackY = (sourceHeight - rect.height) / 2;
  const clamp = (v) => Math.min(1, Math.max(-1, v));
  return {
    panX: slackX > 0 ? clamp(pan.panX - (dx * scale) / slackX) : 0,
    panY: slackY > 0 ? clamp(pan.panY - (dy * scale) / slackY) : 0,
  };
}

/** The body POST /api/remote-background takes for an upload: the two PNGs as
    data URLs (or bare base64). */
export function uploadRequest(imageDataUrl, thumbnailDataUrl) {
  return { action: "upload", image: String(imageDataUrl ?? ""), thumbnail: String(thumbnailDataUrl ?? "") };
}

/** What the card says after a save, from the hub's answer. */
export function savedMessage(reply) {
  if (!reply?.ok) return reply?.error || "The hub didn't save the background.";
  return "Saved on the hub. On the remote, open its settings and choose Sync remote to see it.";
}

/* -- A small palette PNG encoder -------------------------------------------
   The browser's canvas PNG is RGBA; a 240x320 photo comes out at 100 KB or
   more, and at ~7 KB/s that fetch outlasts the hub watchdog's 15 s and the
   hub reboots (#463). A palette PNG of the same picture is far smaller, and
   a screen remote shows palette pictures (an Elite does, #462). So the card
   quantizes the framed pixels here (median cut, alpha ignored: the frame is
   filled edge to edge) and writes an 8-bit palette PNG itself: PLTE + IDAT
   (zlib-wrapped DEFLATE, fixed Huffman with a small LZ77 search — enough
   for a picture, no library needed). */

/** The largest background the hub stores, in bytes. */
export const MAX_BACKGROUND_BYTES = 32 * 1024;

/** Median-cut the pixels (RGBA, top row first) to at most maxColors colours.
    Returns the palette ([r,g,b] entries) and one palette index per pixel. */
function quantizeToPalette(width, height, rgba, maxColors) {
  const limit = Math.max(1, Math.min(256, maxColors | 0 || 256));
  const pixelCount = width * height;
  const counts = new Map();
  for (let i = 0; i < pixelCount; i++) {
    const at = i * 4;
    const key = (rgba[at] << 16) | (rgba[at + 1] << 8) | rgba[at + 2];
    const entry = counts.get(key);
    if (entry) entry.n += 1;
    else counts.set(key, { r: rgba[at], g: rgba[at + 1], b: rgba[at + 2], n: 1, key });
  }
  const entries = [...counts.values()];
  const indexByKey = new Map();
  let palette;
  if (entries.length <= limit) {
    entries.sort((a, b) => a.key - b.key);
    palette = entries.map((e) => [e.r, e.g, e.b]);
    entries.forEach((e, i) => indexByKey.set(e.key, i));
  } else {
    const population = (box) => box.reduce((sum, e) => sum + e.n, 0);
    const boxes = [entries];
    while (boxes.length < limit) {
      let best = -1;
      let bestPop = 0;
      boxes.forEach((box, i) => {
        if (box.length > 1) {
          const pop = population(box);
          if (pop > bestPop) {
            bestPop = pop;
            best = i;
          }
        }
      });
      if (best < 0) break;
      const box = boxes.splice(best, 1)[0];
      let channel = "r";
      let range = -1;
      for (const c of ["r", "g", "b"]) {
        let lo = 255;
        let hi = 0;
        for (const e of box) {
          lo = Math.min(lo, e[c]);
          hi = Math.max(hi, e[c]);
        }
        if (hi - lo > range) {
          range = hi - lo;
          channel = c;
        }
      }
      box.sort((a, b) => a[channel] - b[channel] || a.key - b.key);
      const total = population(box);
      let acc = 0;
      let cut = box.length >> 1;
      for (let i = 0; i < box.length - 1; i++) {
        acc += box[i].n;
        if (acc * 2 >= total) {
          cut = i + 1;
          break;
        }
      }
      boxes.push(box.slice(0, cut), box.slice(cut));
    }
    palette = boxes.map((box) => {
      let n = 0;
      let r = 0;
      let g = 0;
      let b = 0;
      for (const e of box) {
        n += e.n;
        r += e.r * e.n;
        g += e.g * e.n;
        b += e.b * e.n;
      }
      return [Math.round(r / n), Math.round(g / n), Math.round(b / n)];
    });
    boxes.forEach((box, i) => box.forEach((e) => indexByKey.set(e.key, i)));
  }
  const indices = new Uint8Array(pixelCount);
  for (let i = 0; i < pixelCount; i++) {
    const at = i * 4;
    indices[i] = indexByKey.get((rgba[at] << 16) | (rgba[at + 1] << 8) | rgba[at + 2]);
  }
  return { palette, indices };
}

/* Each row filtered (None or Sub, whichever scores smaller) and prefixed
   with its filter byte, as PNG image data requires. */
function filteredRows(width, height, indices) {
  const raw = new Uint8Array(height * (1 + width));
  const signed = (v) => (v < 128 ? v : v - 256);
  for (let y = 0; y < height; y++) {
    const rowAt = y * width;
    const outAt = y * (1 + width);
    let none = 0;
    let sub = 0;
    for (let x = 0; x < width; x++) {
      const v = indices[rowAt + x];
      none += Math.abs(signed(v));
      sub += Math.abs(signed((v - (x ? indices[rowAt + x - 1] : 0)) & 0xff));
    }
    if (sub < none) {
      raw[outAt] = 1;
      for (let x = 0; x < width; x++) {
        raw[outAt + 1 + x] = (indices[rowAt + x] - (x ? indices[rowAt + x - 1] : 0)) & 0xff;
      }
    } else {
      raw[outAt] = 0;
      raw.set(indices.subarray(rowAt, rowAt + width), outAt + 1);
    }
  }
  return raw;
}

const LENGTH_BASE = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258];
const LENGTH_EXTRA = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0];
const DIST_BASE = [1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577];
const DIST_EXTRA = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13];

/* DEFLATE with fixed Huffman codes and a hash-chain LZ77 search: one final
   block. Enough for a 240x320 picture (tens of KB in, well under the cap
   out for anything but noise). */
function deflateFixed(data) {
  const out = [];
  let bitBuf = 0;
  let bitCnt = 0;
  const emit = (value, count) => {
    bitBuf |= value << bitCnt;
    bitCnt += count;
    while (bitCnt >= 8) {
      out.push(bitBuf & 0xff);
      bitBuf >>= 8;
      bitCnt -= 8;
    }
  };
  const reversed = (code, len) => {
    let r = 0;
    for (let i = 0; i < len; i++) r = (r << 1) | ((code >> i) & 1);
    return r;
  };
  const emitCode = (code, len) => emit(reversed(code, len), len);
  const literal = (sym) => {
    if (sym < 144) return [0x30 + sym, 8];
    if (sym < 256) return [0x190 + (sym - 144), 9];
    if (sym < 280) return [sym - 256, 7];
    return [0xc0 + (sym - 280), 8];
  };
  const HASH = 2048;
  const head = new Int32Array(HASH).fill(-1);
  const prev = new Int32Array(data.length).fill(-1);
  const hashAt = (i) => (((data[i] << 10) ^ (data[i + 1] << 5) ^ data[i + 2]) & (HASH - 1)) >>> 0;
  const insert = (pos) => {
    if (pos + 2 < data.length) {
      const h = hashAt(pos);
      prev[pos] = head[h];
      head[h] = pos;
    }
  };
  emit(1, 1); // BFINAL
  emit(1, 2); // BTYPE: fixed Huffman
  let i = 0;
  while (i < data.length) {
    let bestLen = 0;
    let bestDist = 0;
    if (i + 2 < data.length) {
      let cand = head[hashAt(i)];
      let tries = 0;
      const maxLen = Math.min(258, data.length - i);
      while (cand >= 0 && i - cand <= 32768 && tries < 64) {
        let len = 0;
        while (len < maxLen && data[cand + len] === data[i + len]) len++;
        if (len >= 3 && len > bestLen) {
          bestLen = len;
          bestDist = i - cand;
          if (len >= 258) break;
        }
        cand = prev[cand];
        tries++;
      }
    }
    if (bestLen >= 3) {
      let li = 28;
      while (li > 0 && LENGTH_BASE[li] > bestLen) li--;
      const [code, clen] = literal(257 + li);
      emitCode(code, clen);
      if (LENGTH_EXTRA[li]) emit(bestLen - LENGTH_BASE[li], LENGTH_EXTRA[li]);
      let di = 29;
      while (di > 0 && DIST_BASE[di] > bestDist) di--;
      emitCode(di, 5);
      if (DIST_EXTRA[di]) emit(bestDist - DIST_BASE[di], DIST_EXTRA[di]);
      const end = i + bestLen;
      for (let p = i; p < end; p++) insert(p);
      i = end;
    } else {
      const [code, clen] = literal(data[i]);
      emitCode(code, clen);
      insert(i);
      i++;
    }
  }
  emitCode(256, 7); // end of block
  if (bitCnt > 0) out.push(bitBuf & 0xff);
  return Uint8Array.from(out);
}

const CRC_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    table[n] = c >>> 0;
  }
  return table;
})();

function crc32(bytes) {
  let c = 0xffffffff;
  for (const b of bytes) c = CRC_TABLE[(c ^ b) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

function adler32(data) {
  let a = 1;
  let b = 0;
  for (const byte of data) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  return ((b << 16) | a) >>> 0;
}

function pngChunk(type, data) {
  const out = new Uint8Array(12 + data.length);
  const view = new DataView(out.buffer);
  view.setUint32(0, data.length);
  for (let i = 0; i < 4; i++) out[4 + i] = type.charCodeAt(i);
  out.set(data, 8);
  view.setUint32(8 + data.length, crc32(out.subarray(4, 8 + data.length)));
  return out;
}

function be32(value) {
  const bytes = new Uint8Array(4);
  new DataView(bytes.buffer).setUint32(0, value);
  return bytes;
}

function encodePalette(width, height, rgba, maxColors) {
  const { palette, indices } = quantizeToPalette(width, height, rgba, maxColors);
  const raw = filteredRows(width, height, indices);
  const compressed = deflateFixed(raw);
  const zlib = new Uint8Array(2 + compressed.length + 4);
  zlib[0] = 0x78;
  zlib[1] = 0x9c;
  zlib.set(compressed, 2);
  new DataView(zlib.buffer).setUint32(2 + compressed.length, adler32(raw));
  const ihdr = new Uint8Array(13);
  ihdr.set(be32(width), 0);
  ihdr.set(be32(height), 4);
  ihdr[8] = 8; // bit depth
  ihdr[9] = 3; // colour type: palette
  const plte = new Uint8Array(palette.length * 3);
  palette.forEach((rgb, i) => plte.set(rgb, i * 3));
  const parts = [
    Uint8Array.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    pngChunk("IHDR", ihdr),
    pngChunk("PLTE", plte),
    pngChunk("IDAT", zlib),
    pngChunk("IEND", new Uint8Array(0)),
  ];
  const bytes = new Uint8Array(parts.reduce((sum, p) => sum + p.length, 0));
  let at = 0;
  for (const part of parts) {
    bytes.set(part, at);
    at += part.length;
  }
  return { bytes, colors: palette.length };
}

/** The picture as an 8-bit palette PNG (Uint8Array), quantized to at most
    maxColors colours (default 256). */
export function encodePalettePng(width, height, rgba, maxColors = 256) {
  return encodePalette(width, height, rgba, maxColors).bytes;
}

function base64(bytes) {
  let text = "";
  // A chunk must be a whole number of 3-byte groups: btoa pads the end of
  // every call, and the hub's decoder stops at the first '=' (#463). 6144 is
  // 3 * 2048, so only the final chunk can carry padding.
  for (let i = 0; i < bytes.length; i += 6144) {
    text += btoa(String.fromCharCode(...bytes.subarray(i, i + 6144)));
  }
  return text;
}

/** The framed pixels as a palette PNG data URL that fits maxBytes, trying
    fewer colours (256, 128, 64, 32, 16) until one does; null when even the
    fewest colours are still too big. */
export function backgroundPicture(width, height, rgba, maxBytes = MAX_BACKGROUND_BYTES) {
  for (const colors of [256, 128, 64, 32, 16]) {
    const encoded = encodePalette(width, height, rgba, colors);
    if (encoded.bytes.length <= maxBytes) {
      return {
        bytes: encoded.bytes,
        dataUrl: `data:image/png;base64,${base64(encoded.bytes)}`,
        colors: encoded.colors,
      };
    }
  }
  return null;
}

/** What the card says when a picture is still too large after reducing its
    colours: a plain refusal, not the hub's error. */
export function pictureTooLargeMessage() {
  return `That picture is too large for the remote. The hub keeps a remote picture of at most ${MAX_BACKGROUND_BYTES / 1024} KB, and this one is still bigger with fewer colours. Try a different picture.`;
}
