"use strict";

const crypto = require("node:crypto");
const fs = require("node:fs");
const path = require("node:path");
const {
  generateUniqueHubName,
  normalizeHubName,
  namesEqual,
  isNameTaken,
} = require("./hub-names");

const DEFAULT_CLIENT_ID = "9d88df5e-7edf-4288-8634-26721cbe7add";
const DEFAULT_PORT = 8080;
const SETTINGS_FILE = "settings.json";
const HUB_AUTH_FILE = "hub-auth.bin";
const LOGITECH_TOKENS_FILE = "logitech-tokens.bin";

function normalizeHost(value) {
  const s = String(value ?? "").trim();
  if (!s) return "";
  if (s.length > 253) throw new Error("Invalid hub host");
  if (/[\u0000-\u0020\u007f/\\?#@:]/.test(s)) {
    throw new Error("Invalid hub host");
  }
  return s;
}

function normalizePort(value) {
  if (value === undefined || value === null || value === "") return DEFAULT_PORT;
  const n = typeof value === "number" ? value : Number(String(value).trim());
  if (!Number.isInteger(n) || n < 1 || n > 65535) {
    throw new Error("Port must be an integer between 1 and 65535");
  }
  return n;
}

function normalizeClientId(value) {
  const s = String(value ?? "").trim();
  if (!s) return "";
  if (s.length > 128 || /[\u0000-\u0020\u007f]/.test(s)) {
    throw new Error("Invalid client_id");
  }
  return s;
}

function normalizeHubId(value) {
  const s = String(value ?? "").trim();
  if (!s) return "";
  if (s.length > 128 || /[\u0000-\u0020\u007f]/.test(s)) {
    throw new Error("Invalid hub id");
  }
  return s;
}

function hubIdentity({ host, port, hubId }) {
  if (hubId) return `hub:${hubId}`;
  return `addr:${host}:${port}`;
}

function makeHubRecordId(identity) {
  return `h_${crypto.createHash("sha256").update(identity).digest("hex").slice(0, 16)}`;
}

function basicAuthHeader(username, password) {
  const u = String(username ?? "");
  const p = String(password ?? "");
  if (!u || !p) {
    throw new Error("Username and password are required");
  }
  if (u.includes(":") || /[\r\n\u0000]/.test(u) || /[\r\n\u0000]/.test(p)) {
    throw new Error("Invalid username or password");
  }
  const token = Buffer.from(`${u}:${p}`, "utf8").toString("base64");
  return `Basic ${token}`;
}

function writeFileAtomic600(filePath, data) {
  const dir = path.dirname(filePath);
  fs.mkdirSync(dir, { recursive: true });
  const tmpPath = `${filePath}.${process.pid}.${Date.now()}.tmp`;
  fs.writeFileSync(tmpPath, data, { mode: 0o600 });
  fs.chmodSync(tmpPath, 0o600);
  fs.renameSync(tmpPath, filePath);
}

function publicHub(hub) {
  return {
    id: hub.id,
    host: hub.host,
    port: hub.port,
    name: hub.name,
    ...(hub.hubId ? { hubId: hub.hubId } : {}),
  };
}

function createSettingsStore({ dir, safeStorage = null, env = process.env } = {}) {
  if (!dir || typeof dir !== "string") {
    throw new Error("settings directory is required");
  }
  const settingsPath = path.join(dir, SETTINGS_FILE);
  const hubAuthPath = path.join(dir, HUB_AUTH_FILE);
  const logitechTokensPath = path.join(dir, LOGITECH_TOKENS_FILE);

  function sanitizeHub(raw) {
    if (!raw || typeof raw !== "object") return null;
    let host = "";
    let port = DEFAULT_PORT;
    let hubId = "";
    try {
      host = normalizeHost(raw.host);
      port = normalizePort(raw.port);
      hubId = normalizeHubId(raw.hubId);
    } catch {
      return null;
    }
    if (!host) return null;
    let name = "";
    try {
      name = normalizeHubName(raw.name);
    } catch {
      name = "";
    }
    return {
      id: typeof raw.id === "string" && raw.id ? raw.id : "",
      host,
      port,
      name,
      ...(hubId ? { hubId } : {}),
    };
  }

  function withFreshIdentity(hub) {
    const identity = hubIdentity(hub);
    return { ...hub, id: makeHubRecordId(identity) };
  }

  function uniqueNameFor(state, preferred, exceptId = "") {
    const existingNames = state.hubs
      .filter((h) => h.id !== exceptId)
      .map((h) => h.name);
    let name = preferred || "";
    if (name && isNameTaken(name, existingNames)) {
      throw new Error("That name is already used by another hub");
    }
    if (!name) name = generateUniqueHubName(existingNames);
    return name;
  }

  function readRawSettings() {
    try {
      const parsed = JSON.parse(fs.readFileSync(settingsPath, "utf8"));
      if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) return null;
      return parsed;
    } catch {
      return null;
    }
  }

  function readState() {
    const parsed = readRawSettings();
    if (!parsed) {
      return { hubs: [], active: null, clientId: "" };
    }
    let clientId = "";
    try {
      clientId = normalizeClientId(parsed.clientId);
    } catch {
      clientId = "";
    }
    const seenIds = new Set();
    const hubs = [];
    let needsPersist = false;
    const rawHubs = Array.isArray(parsed.hubs) ? parsed.hubs : [];
    for (const raw of rawHubs) {
      const clean = sanitizeHub(raw);
      if (!clean) continue;
      if (!clean.id) {
        clean.id = makeHubRecordId(hubIdentity(clean));
        needsPersist = true;
      }
      if (seenIds.has(clean.id)) continue;
      seenIds.add(clean.id);
      if (!clean.name) {
        clean.name = generateUniqueHubName(hubs.map((h) => h.name));
        needsPersist = true;
      }
      hubs.push(clean);
    }
    // Migrate the old single {host, port} settings shape in memory. The
    // first write (or `migrateLegacySettings`) persists the list.
    if (!Array.isArray(parsed.hubs)) {
      let host = "";
      let port = DEFAULT_PORT;
      try {
        host = normalizeHost(parsed.host);
        port = normalizePort(parsed.port);
      } catch {
        host = "";
        port = DEFAULT_PORT;
      }
      if (host) {
        const hub = withFreshIdentity({ host, port, name: "" });
        hub.name = generateUniqueHubName([]);
        hubs.push(hub);
      }
    }
    // Names are unique, case-insensitively, among remembered hubs.
    for (const hub of hubs) {
      if (!hub.name) hub.name = generateUniqueHubName(hubs.filter((h) => h !== hub).map((h) => h.name));
    }
    let active = typeof parsed.active === "string" ? parsed.active : null;
    if (active && !hubs.some((h) => h.id === active)) active = null;
    if (!active && hubs.length) {
      const legacyHost = (() => {
        try {
          return normalizeHost(parsed.host);
        } catch {
          return "";
        }
      })();
      const legacyPort = (() => {
        try {
          return normalizePort(parsed.port);
        } catch {
          return DEFAULT_PORT;
        }
      })();
      const legacyMatch = legacyHost
        ? hubs.find((h) => h.host === legacyHost && h.port === legacyPort)
        : null;
      active = (legacyMatch || hubs[0]).id;
    }
    const state = { hubs, active: hubs.length ? active : null, clientId };
    // Assigned ids/names must survive restarts; otherwise every read would
    // mint different random names for the same hub.
    if (needsPersist) writeState(state);
    return state;
  }

  function writeState(state) {
    const clean = {
      hubs: state.hubs.map((h) => publicHub(h)),
      active: state.active || null,
      clientId: state.clientId ? normalizeClientId(state.clientId) : "",
    };
    writeFileAtomic600(settingsPath, `${JSON.stringify(clean, null, 2)}\n`);
    return clean;
  }

  // Migrate old single-hub settings to the list on disk the first time a
  // store opens it, so the rename and the active pointer survive restarts.
  function migrateLegacySettings() {
    const parsed = readRawSettings();
    if (!parsed || Array.isArray(parsed.hubs)) return;
    let host = "";
    try {
      host = normalizeHost(parsed.host);
    } catch {
      host = "";
    }
    if (!host) return;
    writeState(readState());
  }
  migrateLegacySettings();

  function isEncryptionAvailable() {
    try {
      return Boolean(
        safeStorage &&
          typeof safeStorage.isEncryptionAvailable === "function" &&
          safeStorage.isEncryptionAvailable() &&
          typeof safeStorage.encryptString === "function" &&
          typeof safeStorage.decryptString === "function"
      );
    } catch {
      return false;
    }
  }

  function getSettings() {
    const current = readState();
    const active = current.hubs.find((h) => h.id === current.active) || null;
    const envClientId = String(env?.MELODIOUS_CLIENT_ID ?? "").trim();
    const effectiveClientId = current.clientId || envClientId || DEFAULT_CLIENT_ID;
    return {
      host: active?.host || "",
      port: active?.port || DEFAULT_PORT,
      clientId: current.clientId,
      effectiveClientId,
    };
  }

  function getHub() {
    const current = readState();
    const active = current.hubs.find((h) => h.id === current.active);
    if (!active) return null;
    return { host: active.host, port: active.port };
  }

  function findHubIndex(state, { id = null, host = "", port = null, hubId = "" } = {}) {
    if (id) {
      const byId = state.hubs.findIndex((h) => h.id === id);
      if (byId >= 0) return byId;
    }
    const cleanHubId = hubId ? normalizeHubId(hubId) : "";
    if (cleanHubId) {
      const byHubId = state.hubs.findIndex((h) => h.hubId && h.hubId === cleanHubId);
      if (byHubId >= 0) return byHubId;
    }
    const cleanHost = host ? normalizeHost(host) : "";
    if (!cleanHost) return -1;
    const cleanPort = normalizePort(port);
    return state.hubs.findIndex((h) => h.host === cleanHost && h.port === cleanPort);
  }

  function listHubs() {
    const state = readState();
    return state.hubs.map((h) => publicHub(h));
  }

  function getActiveHubId() {
    return readState().active;
  }

  function getActiveHub() {
    const state = readState();
    const active = state.hubs.find((h) => h.id === state.active);
    return active ? publicHub(active) : null;
  }

  /**
   * Remember a hub and make it active unless `activate: false`. Existing
   * entries are matched by hubId first, then host:port. Returns
   * { hub, added, suggestedName } where `added` is true for a new hub.
   */
  function setHub({
    host,
    port = DEFAULT_PORT,
    name = "",
    hubId = "",
    id = "",
    activate = true,
  } = {}) {
    const cleanHost = normalizeHost(host);
    if (!cleanHost) throw new Error("Hub host is required");
    const cleanPort = normalizePort(port);
    const cleanHubId = normalizeHubId(hubId);
    const state = readState();
    let index = findHubIndex(state, {
      id: id || null,
      host: cleanHost,
      port: cleanPort,
      hubId: cleanHubId,
    });
    const existing = index >= 0 ? state.hubs[index] : null;
    let added = false;
    let suggestedName = null;
    if (existing) {
      // A hub we know by hubId may appear at a new DHCP address.
      const oldHost = existing.host;
      const oldPort = existing.port;
      const hadHubId = existing.hubId || "";
      existing.host = cleanHost;
      existing.port = cleanPort;
      if (cleanHubId) existing.hubId = cleanHubId;
      if (name) {
        existing.name = uniqueNameFor(state, name, existing.id);
      }
      if (existing.hubId && (existing.host !== oldHost || existing.port !== oldPort || !hadHubId)) {
        rekeyHubAuth(existing, { host: oldHost, port: oldPort, hubId: hadHubId || existing.hubId });
      }
    } else {
      added = true;
      const requestedName = name || "";
      const finalName = uniqueNameFor(state, requestedName);
      if (!requestedName && state.hubs.length > 0) {
        suggestedName = finalName;
      }
      state.hubs.push({
        id: makeHubRecordId(hubIdentity({ host: cleanHost, port: cleanPort, hubId: cleanHubId })),
        host: cleanHost,
        port: cleanPort,
        name: finalName,
        ...(cleanHubId ? { hubId: cleanHubId } : {}),
      });
      index = state.hubs.length - 1;
    }
    const hub = state.hubs[index];
    if (activate) state.active = hub.id;
    writeState(state);
    return { hub: publicHub(hub), added, suggestedName };
  }

  function setActiveHub(id) {
    const state = readState();
    const hub = state.hubs.find((h) => h.id === id);
    if (!hub) throw new Error("That hub is no longer remembered");
    state.active = id;
    writeState(state);
    return publicHub(hub);
  }

  function renameHub(id, name) {
    const cleanName = normalizeHubName(name);
    if (!cleanName) throw new Error("Enter a name for this hub");
    const state = readState();
    const hub = state.hubs.find((h) => h.id === id);
    if (!hub) throw new Error("That hub is no longer remembered");
    if (isNameTaken(cleanName, state.hubs.filter((h) => h.id !== id).map((h) => h.name))) {
      throw new Error("That name is already used by another hub");
    }
    hub.name = cleanName;
    writeState(state);
    return publicHub(hub);
  }

  function removeHub(id) {
    const state = readState();
    const index = state.hubs.findIndex((h) => h.id === id);
    if (index < 0) return { removed: false, active: state.active };
    const [removed] = state.hubs.splice(index, 1);
    clearHubAuth({ id: removed.id, host: removed.host, port: removed.port, hubId: removed.hubId });
    if (state.active === id) {
      state.active = state.hubs[0]?.id || null;
    }
    writeState(state);
    return { removed: true, active: state.active };
  }

  function clearHub() {
    const state = readState();
    const active = state.hubs.find((h) => h.id === state.active);
    if (active) {
      return removeHub(active.id);
    }
    clearHubAuth();
    writeState({ ...state, active: null });
    return { removed: false, active: null };
  }

  function setClientId(clientId) {
    const cleanClientId = normalizeClientId(clientId);
    const current = readState();
    writeState({ ...current, clientId: cleanClientId });
    return cleanClientId;
  }

  // ---- per-hub sign-in -------------------------------------------------

  function authKeyForTarget(target) {
    const hubId = normalizeHubId(target?.hubId);
    if (hubId) return `hub:${hubId}`;
    const host = normalizeHost(target?.host);
    if (!host) return null;
    return `addr:${host}:${normalizePort(target?.port)}`;
  }

  function readAuthEntries() {
    if (!isEncryptionAvailable()) return {};
    try {
      if (!fs.existsSync(hubAuthPath)) return {};
      const encrypted = fs.readFileSync(hubAuthPath);
      const decrypted = safeStorage.decryptString(encrypted);
      const parsed = JSON.parse(decrypted);
      if (!parsed || typeof parsed !== "object") return {};
      if (parsed.entries && typeof parsed.entries === "object") {
        const out = {};
        for (const [key, value] of Object.entries(parsed.entries)) {
          if (
            value &&
            typeof value === "object" &&
            typeof value.header === "string" &&
            value.header.startsWith("Basic ") &&
            !/[\r\n\u0000]/.test(value.header)
          ) {
            out[key] = {
              username: typeof value.username === "string" ? value.username : "",
              header: value.header,
              host: typeof value.host === "string" ? value.host : "",
              port: Number.isInteger(value.port) ? value.port : DEFAULT_PORT,
              ...(typeof value.hubId === "string" && value.hubId ? { hubId: value.hubId } : {}),
            };
          }
        }
        return out;
      }
      // Legacy single credential (with or without the host/port tag the
      // previous version added). It belongs to one hub only.
      if (
        typeof parsed.header === "string" &&
        parsed.header.startsWith("Basic ") &&
        !/[\r\n\u0000]/.test(parsed.header)
      ) {
        let host = "";
        let port = DEFAULT_PORT;
        try {
          host = normalizeHost(parsed.host);
          port = normalizePort(parsed.port);
        } catch {
          host = "";
        }
        if (!host) {
          const active = getActiveHub();
          if (!active) return {};
          host = active.host;
          port = active.port;
        }
        const key = `addr:${host}:${port}`;
        return {
          [key]: {
            username: typeof parsed.username === "string" ? parsed.username : "",
            header: parsed.header,
            host,
            port,
          },
        };
      }
      return {};
    } catch {
      return {};
    }
  }

  function writeAuthEntries(entries) {
    const keys = Object.keys(entries);
    if (!keys.length) {
      try {
        fs.rmSync(hubAuthPath, { force: true });
      } catch {}
      return;
    }
    if (!isEncryptionAvailable()) {
      try {
        fs.rmSync(hubAuthPath, { force: true });
      } catch {}
      return;
    }
    const encrypted = safeStorage.encryptString(JSON.stringify({ version: 2, entries }));
    const buf = Buffer.isBuffer(encrypted) ? encrypted : Buffer.from(encrypted);
    writeFileAtomic600(hubAuthPath, buf);
  }

  function findAuthEntry(entries, target) {
    if (!target) return null;
    const key = authKeyForTarget(target);
    if (key && entries[key]) return { key, entry: entries[key] };
    if (target.hubId) {
      for (const [entryKey, entry] of Object.entries(entries)) {
        if (entry.hubId && entry.hubId === target.hubId) return { key: entryKey, entry };
      }
    }
    let host = "";
    let port = DEFAULT_PORT;
    try {
      host = normalizeHost(target.host);
      port = normalizePort(target.port);
    } catch {
      return null;
    }
    if (!host) return null;
    for (const [entryKey, entry] of Object.entries(entries)) {
      if (entry.host === host && entry.port === port) return { key: entryKey, entry };
    }
    return null;
  }

  function resolveAuthTarget(target) {
    if (target && typeof target === "object") {
      if (target.id) {
        const state = readState();
        const hub = state.hubs.find((h) => h.id === target.id);
        if (hub) return hub;
        // An id for a hub we no longer remember resolves to nothing, never
        // to whatever hub happens to be active.
        if (target.host === undefined && target.hubId === undefined) return null;
      }
      if (target.host !== undefined || target.hubId !== undefined) {
        const host = target.host !== undefined ? normalizeHost(target.host) : "";
        if (host || target.hubId) {
          // Discovery candidates carry the web port as `webUiPort`.
          const rawPort = target.port !== undefined ? target.port : target.webUiPort;
          return {
            ...target,
            host,
            port: rawPort !== undefined ? normalizePort(rawPort) : DEFAULT_PORT,
          };
        }
      }
    }
    const active = getActiveHub();
    return active || null;
  }

  // Move a hub's sign-in along when its address (or freshly learned id)
  // changes, so the credential never stays behind on a stale DHCP address.
  function rekeyHubAuth(hub, oldTarget) {
    if (!isEncryptionAvailable()) return;
    const entries = readAuthEntries();
    const found = findAuthEntry(entries, oldTarget);
    if (!found) return;
    delete entries[found.key];
    const key = authKeyForTarget(hub);
    entries[key] = {
      username: found.entry.username,
      header: found.entry.header,
      host: hub.host,
      port: hub.port,
      ...(hub.hubId ? { hubId: hub.hubId } : {}),
    };
    for (const [otherKey, entry] of Object.entries(entries)) {
      if (otherKey === key) continue;
      if (hub.hubId && entry.hubId === hub.hubId) delete entries[otherKey];
    }
    writeAuthEntries(entries);
  }

  function setHubAuth({ username, password, host, port, hubId, id } = {}) {
    const header = basicAuthHeader(username, password);
    if (!isEncryptionAvailable()) {
      try {
        fs.rmSync(hubAuthPath, { force: true });
      } catch {}
      return { stored: false, username: String(username), header: null };
    }
    const target = resolveAuthTarget(
      host !== undefined || port !== undefined || hubId !== undefined || id !== undefined
        ? { host, port, hubId, id }
        : null
    );
    if (!target || !target.host) throw new Error("No hub is set up for this sign-in");
    const key = authKeyForTarget(target);
    if (!key) throw new Error("No hub is set up for this sign-in");
    const entries = readAuthEntries();
    entries[key] = {
      username: String(username),
      header,
      host: target.host,
      port: normalizePort(target.port),
      ...(target.hubId ? { hubId: target.hubId } : {}),
    };
    // Drop stale keys for the same hub so an address change doesn't leave
    // the old credential behind under a second key.
    for (const [otherKey, entry] of Object.entries(entries)) {
      if (otherKey === key) continue;
      if (
        (target.hubId && entry.hubId === target.hubId) ||
        (entry.host === target.host && entry.port === normalizePort(target.port))
      ) {
        delete entries[otherKey];
      }
    }
    writeAuthEntries(entries);
    return { stored: true, username: String(username), header };
  }

  function getHubAuth(target = null) {
    const resolved = resolveAuthTarget(target);
    if (!resolved) return null;
    const entries = readAuthEntries();
    const found = findAuthEntry(entries, resolved);
    if (!found) return null;
    return { username: found.entry.username, header: found.entry.header };
  }

  function getHubAuthHeader(target = null) {
    return getHubAuth(target)?.header ?? null;
  }

  function clearHubAuth(target = null) {
    const entries = readAuthEntries();
    if (target === null || target === undefined) {
      // No target clears the active hub's sign-in only, never every hub's.
      const active = getActiveHub();
      if (!active) {
        writeAuthEntries({});
        return;
      }
      const activeFound = findAuthEntry(entries, active);
      if (!activeFound) return;
      delete entries[activeFound.key];
      writeAuthEntries(entries);
      return;
    }
    const resolved = resolveAuthTarget(target);
    const found = findAuthEntry(entries, resolved);
    if (!found) return;
    delete entries[found.key];
    writeAuthEntries(entries);
  }

  function setLogitechTokens(tokens) {
    if (
      !tokens ||
      typeof tokens !== "object" ||
      typeof tokens.access_token !== "string" ||
      !tokens.access_token ||
      typeof tokens.id_token !== "string" ||
      !tokens.id_token
    ) {
      throw new Error("access_token and id_token are required");
    }
    const clean = {
      access_token: tokens.access_token,
      id_token: tokens.id_token,
      ...(typeof tokens.refresh_token === "string" && tokens.refresh_token
        ? { refresh_token: tokens.refresh_token }
        : {}),
    };
    if (!isEncryptionAvailable()) {
      try {
        fs.rmSync(logitechTokensPath, { force: true });
      } catch {}
      return { stored: false };
    }
    try {
      const encrypted = safeStorage.encryptString(JSON.stringify(clean));
      const buf = Buffer.isBuffer(encrypted) ? encrypted : Buffer.from(encrypted);
      writeFileAtomic600(logitechTokensPath, buf);
      return { stored: true };
    } catch {
      clearLogitechTokens();
      return { stored: false };
    }
  }

  function getLogitechTokens() {
    if (!isEncryptionAvailable()) return null;
    try {
      if (!fs.existsSync(logitechTokensPath)) return null;
      const encrypted = fs.readFileSync(logitechTokensPath);
      const decrypted = safeStorage.decryptString(encrypted);
      const parsed = JSON.parse(decrypted);
      if (
        !parsed ||
        typeof parsed !== "object" ||
        typeof parsed.access_token !== "string" ||
        !parsed.access_token ||
        typeof parsed.id_token !== "string" ||
        !parsed.id_token
      ) {
        return null;
      }
      return {
        access_token: parsed.access_token,
        id_token: parsed.id_token,
        ...(typeof parsed.refresh_token === "string" && parsed.refresh_token
          ? { refresh_token: parsed.refresh_token }
          : {}),
      };
    } catch {
      return null;
    }
  }

  function clearLogitechTokens() {
    try {
      fs.rmSync(logitechTokensPath, { force: true });
    } catch {}
  }

  function hasLogitechTokens() {
    return Boolean(getLogitechTokens());
  }

  return {
    getSettings,
    getHub,
    setHub,
    clearHub,
    listHubs,
    getActiveHub,
    getActiveHubId,
    setActiveHub,
    renameHub,
    removeHub,
    suggestHubName: () => generateUniqueHubName(readState().hubs.map((h) => h.name)),
    setClientId,
    isEncryptionAvailable,
    setHubAuth,
    getHubAuth,
    getHubAuthHeader,
    clearHubAuth,
    setLogitechTokens,
    getLogitechTokens,
    clearLogitechTokens,
    hasLogitechTokens,
  };
}

module.exports = {
  DEFAULT_CLIENT_ID,
  DEFAULT_PORT,
  normalizeHost,
  normalizePort,
  normalizeClientId,
  normalizeHubId,
  basicAuthHeader,
  createSettingsStore,
};