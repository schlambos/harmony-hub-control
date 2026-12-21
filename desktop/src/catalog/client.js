"use strict";

const {
  DEFAULT_CLIENT_ID,
  CatalogError,
  oauthRefresh,
  USERINFO_URL,
  CHANGECLAIMS_URL,
  HARMONY_TOU_URL,
} = require("./oauth");

// Logitech catalog hosts, best first (#470): lb-svcs.myharmony.com no
// longer resolves to any address (its ELB is gone, probed 2026-12-12), while
// svcs.myharmony.com answers every catalog path and is the host Discovery
// itself hands out; cf-svcs.myharmony.com answers them too. Requests try
// their own host first, then the others in this order, lb-svcs last.
const CATALOG_HOSTS = Object.freeze([
  "svcs.myharmony.com",
  "cf-svcs.myharmony.com",
  "lb-svcs.myharmony.com",
]);
const SERVICE_GONE_MESSAGE =
  "Logitech has switched off the service Melodious uses to fetch device codes";
const CATALOG_HOST_RE =
  "(?:svcs\\.myharmony\\.com|cf-svcs\\.myharmony\\.com|lb-svcs\\.myharmony\\.com)";
const DISCOVERY_URL =
  "https://cf-svcs.myharmony.com/Discovery/Discovery.svc/json/GetJsonOperations";
const DISCOVERY_CLIENT_TYPE = "Redbull 1.0";
const HARMONY_SIGNIN_URL =
  "https://svcs.myharmony.com/CompositeSecurityServices/Security.svc/json2/signin";
const SEARCH_DEVICE_BASE_URL =
  "https://svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json2/SearchDevice";
const SEARCH_OPERATION = "DeviceManager/SearchGlobalDevices";
const GLOBAL_DEVICES_OPERATION = "DeviceManager/GetGlobalDevices";
const GLOBAL_LANGUAGE_COMMANDS_OPERATION =
  "DeviceManager/GetGlobalLanguageCommands";
const COMMANDS_OPERATION = "DeviceManager/GetCommands";
const PROTOCOL_LIST_OPERATION = "UserAccountDirector/ProtocolList";
// How stock Harmony got a new device's IR protocols (harmony_catalog.py has
// the evidence): save the device to the account, read the account's
// ProtocolList, then remove the device again.
const DEVICE_LIST_OPERATION = "UserAccountDirector/SimpleRestGetDeviceList";
const SAVE_DEVICE_OPERATION = "UserAccountDirector/SimpleRestSaveDeviceAndFeatures";
const DELETE_DEVICES_OPERATION = "DeletionManager/DeleteDevices";
const TEMP_DEVICE_PREFIX = "Melodious temp";
// Logitech's app only adds devices for the account of the hub it is set up
// with, and sends a household with no active remote to "remote not found";
// GetMyHousehold lists each account's Remotes (harmony_catalog.py).
const HOUSEHOLD_OPERATION = "AccountManager/GetMyHousehold";
const HOUSEHOLD_URL = "https://svcs.myharmony.com/HarmonyPlatform/AccountManager.svc/json2/GetMyHousehold";
// Protocols a Melodious hub adds by itself (BUILTIN_PROTOCOLS in codex_webui.c).
const BUILTIN_HUB_PROTOCOLS = new Set([
  "Toshiba 32 Bit", "Sony 15 Bit", "Sony 20 Bit", "Cambridge 32 Bit Dual", "Saitek 11 Bit", "MemorexO1 32 Bit", "Samsung 16 and 20 Bit",
]);
const PROTOCOL_LIST_TRIES = 3;
const PROTOCOL_LIST_RETRY_MS = 2000;
const PROTOCOL_LIST_URL_RE = new RegExp(
  `^https://${CATALOG_HOST_RE}/UserAccountDirectorPlatform/UserAccountDirector\\.svc/json2/Account/[A-Za-z0-9._-]+/ProtocolList$`
);
const DEVICE_LIST_URL_RE = new RegExp(
  `^https://${CATALOG_HOST_RE}/UserAccountDirectorPlatform/UserAccountDirector\\.svc/json2/Account/[A-Za-z0-9._-]+/SimpleRestGetDeviceList$`
);
const SAVE_DEVICE_URL_RE = new RegExp(
  `^https://${CATALOG_HOST_RE}/UserAccountDirectorPlatform/UserAccountDirector\\.svc/json2/Account/[A-Za-z0-9._-]+/SimpleRestSaveDeviceAndFeatures$`
);
const DELETE_DEVICES_URL =
  "https://svcs.myharmony.com/SyncPlatform/DeletionManager.svc/json/DeleteDevices";
const ACCOUNT_ID_RE = /^[A-Za-z0-9._-]+$/;
const USERINFO_URL_RE =
  /^https:\/\/accounts\.logi\.com\/identity\/userinfo\?client_id=[A-Za-z0-9._-]+$/;
const PACKAGE_SCHEMA = "0.2.0";
const PACKAGE_SOURCE = "logitech-catalog-via-melodious-desktop";
const DEFAULT_TIMEOUT_MS = 30_000;

const SECRET_KEY_RE =
  /(authorization|cookie|password|passwd|secret|access.?token|refresh.?token|id.?token|auth.?token|account.?id)/i;

const DEVICE_TYPE_LABELS = Object.freeze({
  1: "Television",
  2: "VCR",
  3: "CD player",
  4: "DVD",
  5: "Receiver",
  6: "Tape deck",
  7: "Projector",
  8: "Computer",
  9: "Game console",
  10: "Laptop",
  12: "Set-top box",
  13: "Monitor",
  14: "Cable box",
  16: "Satellite",
  18: "PVR",
  19: "Amplifier",
  22: "Game console",
  23: "Light controller",
  29: "AV switch",
  32: "Music server",
  33: "DVD recorder",
  34: "Media center PC",
  35: "Radio tuner",
  43: "Home appliance",
  44: "Climate control",
});

function formatDeviceType(value) {
  if (typeof value === "string") {
    return value.trim();
  }
  if (typeof value === "number" && Number.isInteger(value)) {
    return DEVICE_TYPE_LABELS[value] || (value > 0 ? `Type ${value}` : "");
  }
  return "";
}

function decodeJson(text) {
  if (!text) return null;
  try {
    return JSON.parse(text);
  } catch {
    return null;
  }
}

class JsonClient {
  constructor({
    timeoutMs = DEFAULT_TIMEOUT_MS,
    fetchImpl = globalThis.fetch,
    userAgent = process.env.MELODIOUS_USER_AGENT || "melodious-catalog/1.0",
  } = {}) {
    this._timeoutMs = timeoutMs;
    this._fetch = fetchImpl;
    this._userAgent = userAgent;
    this._cookies = new Map();
  }

  clearCookies() {
    this._cookies.clear();
  }

  _recordResponseCookies(headers, url) {
    if (!headers) return;
    let rawCookies = [];
    if (typeof headers.getSetCookie === "function") {
      rawCookies = headers.getSetCookie();
    } else if (typeof headers.get === "function") {
      const single = headers.get("set-cookie");
      if (single) rawCookies = [single];
    } else if (Array.isArray(headers["set-cookie"])) {
      rawCookies = headers["set-cookie"];
    } else if (typeof headers["set-cookie"] === "string") {
      rawCookies = [headers["set-cookie"]];
    }
    for (const entry of rawCookies) {
      const firstPart = String(entry || "").split(";")[0].trim();
      const eq = firstPart.indexOf("=");
      if (eq > 0) {
        const name = firstPart.slice(0, eq).trim();
        const val = firstPart.slice(eq + 1).trim();
        // Honor domain/path/expiry without ever sharing Logi ID cookies with
        // Harmony. Anonymous checks explicitly omit this jar altogether.
        if (name) {
          const u = new URL(url);
          const attrDomain = /;\s*domain=([^;]+)/i.exec(entry)?.[1]?.trim().toLowerCase().replace(/^\./, "");
          const domain = attrDomain || u.hostname;
          if (domain !== u.hostname && !(domain === "myharmony.com" && u.hostname.endsWith(".myharmony.com"))) continue;
          const attrPath = /;\s*path=([^;]+)/i.exec(entry)?.[1]?.trim();
          const path = attrPath?.startsWith("/") ? attrPath : u.pathname.slice(0, u.pathname.lastIndexOf("/") + 1);
          const maxAge = /;\s*max-age=(-?\d+)/i.exec(entry)?.[1];
          const expires = maxAge !== undefined ? Date.now() + Number(maxAge) * 1000 : Date.parse(/;\s*expires=([^;]+)/i.exec(entry)?.[1] || "");
          const key = `${domain}|${path}|${name}`;
          if (expires <= Date.now()) this._cookies.delete(key);
          else this._cookies.set(key, { domain, hostOnly: !attrDomain, path, name, val, expires });
        }
      }
    }
  }

  _cookieHeader(url) {
    if (this._cookies.size === 0) return "";
    const u = new URL(url);
    return [...this._cookies.values()]
      .filter((c) => !(c.expires <= Date.now()) && (u.hostname === c.domain || (!c.hostOnly && u.hostname.endsWith(`.${c.domain}`))) && (u.pathname === c.path || u.pathname.startsWith(c.path.endsWith("/") ? c.path : `${c.path}/`)))
      .map((c) => `${c.name}=${c.val}`)
      .join("; ");
  }

  async _request(
    url,
    { method = "GET", headers = {}, body = undefined, authenticated = false } = {}
  ) {
    const u = new URL(url);
    // Any Logitech catalog host is accepted for a known path (#470); every
    // other host, path, method or shape is refused.
    const catalogHost = CATALOG_HOSTS.includes(u.hostname);
    const deviceManagerPath = "/HarmonyPlatform/DeviceManager.svc/";
    const postPaths = new Set([
      "/Discovery/Discovery.svc/json/GetJsonOperations",
      "/CompositeSecurityServices/Security.svc/json2/signin",
      "/HarmonyPlatform/AccountManager.svc/json2/GetMyHousehold",
      "/SyncPlatform/DeletionManager.svc/json/DeleteDevices",
      `${deviceManagerPath}json2/SearchGlobalDevices`,
      `${deviceManagerPath}json2/GetGlobalDevices`,
      `${deviceManagerPath}json/GetGlobalLanguageCommands`,
    ]);
    const allowed =
      (method === "POST" &&
        (url === "https://accounts.logi.com/identity/oauth2/token" ||
          url === CHANGECLAIMS_URL ||
          (catalogHost && !u.search && (postPaths.has(u.pathname) || SAVE_DEVICE_URL_RE.test(url))))) ||
      (method === "GET" &&
        !authenticated &&
        catalogHost &&
        u.pathname.startsWith("/HarmonyPlatform/DeviceManager.svc/json2/SearchDevice/manf/")) ||
      (method === "GET" && authenticated && (PROTOCOL_LIST_URL_RE.test(url) || DEVICE_LIST_URL_RE.test(url) || USERINFO_URL_RE.test(url)));
    if (!allowed || u.protocol !== "https:" || u.username || u.password || u.hash) {
      throw new CatalogError("Refusing an unexpected catalog endpoint");
    }
    const reqHeaders = {
      Accept: "application/json",
      "User-Agent": this._userAgent,
      ...headers,
    };
    const sendCookies = method !== "GET" || authenticated;
    const cookieStr = sendCookies ? this._cookieHeader(url) : "";
    if (cookieStr && !reqHeaders.Cookie) {
      reqHeaders.Cookie = cookieStr;
    }

    // Transport failures (DNS, connect, timeout) fall through to the next
    // Logitech catalog host; an HTTP answer is the service speaking and is
    // never retried on another host. If no host answers at all, say plainly
    // that the service is gone instead of asking the user to try again.
    const candidates = catalogHostCandidates(url);
    for (const candidate of candidates) {
      const controller = new AbortController();
      const timer = setTimeout(() => controller.abort(), this._timeoutMs);
      try {
        const response = await this._fetch(candidate, {
          method,
          headers: reqHeaders,
          body,
          signal: controller.signal,
          redirect: "error",
        });
        this._recordResponseCookies(response.headers, candidate);
        const text = await response.text();
        return {
          status: response.status,
          payload: decodeJson(text),
        };
      } catch {
        // Next host.
      } finally {
        clearTimeout(timer);
      }
    }
    if (candidates.length > 1) {
      throw new CatalogError(SERVICE_GONE_MESSAGE);
    }
    throw new CatalogError(`Could not reach ${u.hostname}`);
  }

  async get(url, { token = null, headers = {}, authenticated = false } = {}) {
    const reqHeaders = { ...headers };
    if (authenticated && token) {
      reqHeaders.Authorization = `Bearer ${token}`;
    }
    return this._request(url, {
      method: "GET",
      headers: reqHeaders,
      authenticated,
    });
  }

  async post(url, payload, { token = null, headers = {} } = {}) {
    const reqHeaders = {
      "Content-Type": "application/json",
      ...headers,
    };
    if (token) {
      reqHeaders.Authorization = `Bearer ${token}`;
    }
    return this._request(url, {
      method: "POST",
      headers: reqHeaders,
      // No payload posts an empty body, as Logitech's app does for GetMyHousehold.
      body: payload === undefined ? "" : JSON.stringify(payload),
    });
  }

  async postForm(url, fields) {
    const body = new URLSearchParams(fields).toString();
    return this._request(url, {
      method: "POST",
      headers: {
        "Content-Type": "application/x-www-form-urlencoded",
      },
      body,
    });
  }
}

function rejectedMessage(what, status) {
  const hint =
    status === 401 || status === 403
      ? " -- the saved sign-in may have expired; the browser sign-in will run next"
      : "";
  return `${what}: HTTP ${status}${hint}`;
}

// After the browser sign-in already ran: refuse to promise it will run
// next (#607). Say it is on Logitech's side or the account's instead.
function refusedAfterBrowserMessage(status) {
  return (
    "Logitech refused the sign-in; this is on Logitech's side or your account. " +
    `Check you can sign in at https://www.logitech.com/my-account, then try again later (HTTP ${status})`
  );
}

const TOU_REFUSAL_MESSAGE =
  "Logitech's Harmony terms need accepting before device codes can be downloaded. " +
  "You can accept them here or in Logitech's Harmony app.";

// Mirror Logitech's app after the token exchange (en.desktop-app-main.js:
// SocialLogin -> lip.userInfo -> license-agreement -> createAccountUsingLIDS):
// read harmony_tou_accepted from identity/userinfo; if it is not true, ask,
// post the acceptance to identity/changeclaims, then sign in to Harmony with
// the access token only (the id_token is deleted). A failed userinfo call
// falls back to the tokens as exchanged, exactly as before this check.
async function ensureTouAccepted(
  client,
  tokens,
  { clientId = DEFAULT_CLIENT_ID, confirmTou = null } = {}
) {
  const cid = String(clientId || DEFAULT_CLIENT_ID).trim() || DEFAULT_CLIENT_ID;
  let info;
  try {
    info = await client.get(
      `${USERINFO_URL}?client_id=${encodeURIComponent(cid)}`,
      { token: tokens.access_token, authenticated: true }
    );
  } catch {
    return tokens;
  }
  if (
    info.status !== 200 ||
    !info.payload ||
    typeof info.payload !== "object" ||
    Array.isArray(info.payload)
  ) {
    return tokens;
  }
  if (!("harmony_tou_accepted" in info.payload)) {
    return tokens;
  }
  if (info.payload.harmony_tou_accepted === true) {
    return tokens;
  }
  if (
    typeof confirmTou !== "function" ||
    (await confirmTou({ touUrl: HARMONY_TOU_URL })) !== true
  ) {
    throw new CatalogError(TOU_REFUSAL_MESSAGE);
  }
  const claim = await client.post(
    CHANGECLAIMS_URL,
    {
      harmony_data_consent: false,
      harmony_optin_accepted: false,
      harmony_tou_accepted: true,
      client_id: cid,
    },
    { token: tokens.access_token }
  );
  if (claim.status !== 200) {
    throw new CatalogError(
      `Logitech did not accept the Harmony terms; try again later (HTTP ${claim.status})`
    );
  }
  const accepted = { access_token: tokens.access_token };
  if (tokens.refresh_token) {
    accepted.refresh_token = tokens.refresh_token;
  }
  return accepted;
}

async function harmonySignin(client, tokens, { afterBrowserSignIn = false } = {}) {
  const signinBody = { access_token: tokens.access_token };
  if (tokens.id_token) {
    signinBody.id_token = tokens.id_token;
  }
  const { status, payload } = await client.post(
    HARMONY_SIGNIN_URL,
    signinBody,
    { token: tokens.access_token }
  );
  if (status !== 200) {
    throw new CatalogError(
      afterBrowserSignIn
        ? refusedAfterBrowserMessage(status)
        : rejectedMessage("Harmony rejected the bootstrap", status)
    );
  }
  if (!payload || typeof payload !== "object" || Array.isArray(payload)) {
    throw new CatalogError("Harmony's signin did not return an object");
  }
  const inner =
    payload.SigninResult && typeof payload.SigninResult === "object"
      ? payload.SigninResult
      : payload;
  const accountId = inner.AccountId ?? payload.AccountId;
  if (typeof accountId !== "string" || !accountId) {
    throw new CatalogError("Harmony's signin did not return an AccountId");
  }
  if (inner.IsLockedOut === true || payload.IsLockedOut === true) {
    throw new CatalogError("the Harmony account is locked");
  }
  return {
    accountId,
    tokens,
  };
}

/**
 * Establish a signed-in Harmony session:
 * 1. Saved tokens first
 * 2. One silent refresh if saved tokens fail
 * 3. Browser sign-in prompt once (never a loop)
 */
async function ensureSession(
  client,
  {
    loadTokens = null,
    saveTokens = null,
    clientId = DEFAULT_CLIENT_ID,
    signIn = null,
    confirmTou = null,
  } = {}
) {
  let tokens = typeof loadTokens === "function" ? await loadTokens() : null;
  if (tokens) {
    try {
      return await harmonySignin(client, tokens);
    } catch {
      // Saved access_token rejected; try one silent refresh next.
    }
    try {
      tokens = await oauthRefresh(client, tokens, clientId);
      if (typeof saveTokens === "function") {
        await saveTokens(tokens);
      }
      return await harmonySignin(client, tokens);
    } catch {
      // Silent refresh failed; fall through to interactive sign-in once.
    }
  }

  if (typeof signIn !== "function") {
    throw new CatalogError("Sign in to Logitech first");
  }

  const freshResult = await signIn();
  if (!freshResult || freshResult.cancelled) {
    throw new CatalogError("Sign in to Logitech first");
  }
  const freshTokens = freshResult.tokens || freshResult;
  if (typeof saveTokens === "function") {
    await saveTokens(freshTokens);
  }
  const signinTokens = await ensureTouAccepted(client, freshTokens, {
    clientId,
    confirmTou,
  });
  return harmonySignin(client, signinTokens, { afterBrowserSignIn: true });
}

function swapHost(address, hosts, newHost) {
  const hostSet = hosts instanceof Set ? hosts : new Set(hosts);
  try {
    const parsed = new URL(address);
    if (!hostSet.has(parsed.hostname)) {
      return address;
    }
    parsed.hostname = newHost;
    return parsed.toString();
  } catch {
    return address;
  }
}

/** The same address on each catalog host: its own host first, then the rest. */
function catalogHostCandidates(address) {
  let parsed;
  try {
    parsed = new URL(address);
  } catch {
    return [address];
  }
  if (!CATALOG_HOSTS.includes(parsed.hostname)) return [address];
  return [parsed.hostname, ...CATALOG_HOSTS.filter((h) => h !== parsed.hostname)].map(
    (host) => {
      const copy = new URL(parsed.toString());
      copy.hostname = host;
      return copy.toString();
    }
  );
}

/**
 * Addresses Discovery hands out are used as given (svcs today); only the
 * retired lb-svcs host is moved, to svcs. The fallback order for a dead
 * host is CATALOG_HOSTS, applied by catalogHostCandidates at send time.
 */
function preferredCatalogAddress(address) {
  return swapHost(address, new Set(["lb-svcs.myharmony.com"]), "svcs.myharmony.com");
}

/** Legacy name for preferredCatalogAddress, kept for existing callers. */
function loadBalancerAddress(address) {
  return preferredCatalogAddress(address);
}

function createOperation(identifier, address, name) {
  return {
    identifier,
    address,
    name,
    endpoint({ json2 = false } = {}) {
      let url = this.address;
      if (json2) {
        url = url.replace("/json/", "/json2/");
      }
      return url + this.name;
    },
  };
}

function parseOperations(payload) {
  if (
    !payload ||
    typeof payload !== "object" ||
    !Array.isArray(payload.GetJsonOperationsResult)
  ) {
    throw new CatalogError("discovery did not return an operation table");
  }
  const operations = {};
  for (const item of payload.GetJsonOperationsResult) {
    if (!item || typeof item !== "object") continue;
    const { Identifier: identifier, Address: address, Name: name } = item;
    if (
      typeof identifier === "string" &&
      identifier &&
      typeof address === "string" &&
      address &&
      typeof name === "string" &&
      name
    ) {
      operations[identifier] = createOperation(identifier, address, name);
    }
  }
  if (Object.keys(operations).length === 0) {
    throw new CatalogError("discovery carried no usable operation");
  }
  return operations;
}

class GlobalCatalogClient {
  constructor(client, session, operationsCache = null) {
    this._client = client;
    this._session = session;
    this._operations = operationsCache;
  }

  get _bearer() {
    return this._session.tokens.access_token;
  }

  async signin() {
    this._session = await harmonySignin(this._client, this._session.tokens);
    return this._session;
  }

  async operations() {
    if (!this._operations) {
      const { status, payload } = await this._client.post(
        DISCOVERY_URL,
        { clientTypeId: DISCOVERY_CLIENT_TYPE },
        {
          token: this._bearer,
          headers: {
            "Content-Type": "application/json; charset=utf-8",
            "x-logitech-api-version": "1",
          },
        }
      );
      if (status !== 200) {
        throw new CatalogError(`discovery failed with HTTP ${status}`);
      }
      this._operations = parseOperations(payload);
    }
    return { ...this._operations };
  }

  async _post(identifier, data, { json2 = false, fallbackName = null } = {}) {
    const table = await this.operations();
    let operation = table[identifier];
    if (!operation && fallbackName) {
      const sibling = table[COMMANDS_OPERATION];
      if (sibling) {
        operation = createOperation(identifier, sibling.address, fallbackName);
      }
    }
    if (!operation) {
      throw new CatalogError(`unknown catalog operation: ${identifier}`);
    }
    const endpoint = preferredCatalogAddress(operation.endpoint({ json2 }));
    const { status, payload } = await this._client.post(endpoint, data, {
      token: this._bearer,
    });
    const message =
      payload && typeof payload === "object" ? payload.Message : null;
    if (
      status === 400 &&
      typeof message === "string" &&
      message.includes("Access is denied")
    ) {
      const err = new CatalogError(
        "Logitech refused the catalog session; sign in again"
      );
      err.accessDenied = true;
      throw err;
    }
    if (status !== 200) {
      throw new CatalogError(
        `${identifier} failed with HTTP ${status}`
      );
    }
    if (payload === null || payload === undefined) {
      throw new CatalogError(`${identifier} returned HTTP 200 without JSON`);
    }
    if (typeof payload === "object" && !Array.isArray(payload)) {
      const resultKey = `${operation.name}Result`;
      if (resultKey in payload) {
        return payload[resultKey];
      }
      if ("Data" in payload) {
        return payload.Data;
      }
    }
    return payload;
  }

  async search(manufacturer, model, { maxResults = 50 } = {}) {
    const mfr = String(manufacturer ?? "").trim();
    const mdl = String(model ?? "").trim();
    if (!mfr || !mdl) {
      throw new CatalogError(
        "the catalog searches by manufacturer AND model; both are needed (part of the model is enough)"
      );
    }
    return this._post(
      SEARCH_OPERATION,
      {
        manufacturer: mfr,
        modelNumber: mdl,
        deviceType: 0,
        searchType: 2,
        maxResults,
      },
      { json2: true }
    );
  }

  async globalDevices(deviceIds) {
    const ids = (Array.isArray(deviceIds) ? deviceIds : []).filter(
      (i) => i !== null && i !== undefined
    );
    return this._post(GLOBAL_DEVICES_OPERATION, ids, { json2: true });
  }

  async globalLanguageCommands(versionId) {
    if (versionId === null || versionId === undefined) {
      throw new CatalogError("the global language version id is missing");
    }
    return this._post(
      GLOBAL_LANGUAGE_COMMANDS_OPERATION,
      { globalLanguageVersionId: { Value: versionId } },
      { fallbackName: "GetGlobalLanguageCommands" }
    );
  }

  _accountId() {
    const accountId = String(this._session?.accountId ?? "").trim();
    if (!accountId || !ACCOUNT_ID_RE.test(accountId)) {
      throw new CatalogError("the Harmony session carries an invalid AccountId");
    }
    return accountId;
  }

  /** One account-scoped call: GET without a body, POST with one. */
  async _accountCall(identifier, body = undefined) {
    const table = await this.operations();
    const operation = table[identifier];
    if (!operation) {
      throw new CatalogError(`Logitech's service list has no ${identifier} for this sign-in`);
    }
    const endpoint = preferredCatalogAddress(
      operation
        .endpoint({ json2: true })
        .replace(/\{accountId\}|%7BaccountId%7D/gi, encodeURIComponent(this._accountId()))
    );
    const headers = { "x-logitech-api-version": "1" };
    const { status, payload } =
      body === undefined
        ? await this._client.get(endpoint, { token: this._bearer, headers, authenticated: true })
        : await this._client.post(endpoint, body, { token: this._bearer, headers });
    const message =
      payload && typeof payload === "object" ? payload.Message : null;
    if (
      status === 400 &&
      typeof message === "string" &&
      message.includes("Access is denied")
    ) {
      const err = new CatalogError(
        "Logitech refused the catalog session; sign in again"
      );
      err.accessDenied = true;
      throw err;
    }
    if (status !== 200) {
      throw new CatalogError(
        `${identifier} failed with HTTP ${status}` + (typeof message === "string" && message ? `: ${message}` : "")
      );
    }
    return payload;
  }

  async protocolList() {
    const table = await this.operations();
    if (!table[PROTOCOL_LIST_OPERATION]) {
      return [];
    }
    return extractProtocolList(await this._accountCall(PROTOCOL_LIST_OPERATION));
  }

  /** The devices on the account (stock `getDeviceList`). */
  async accountDevices() {
    return extractAccountDevices(await this._accountCall(DEVICE_LIST_OPERATION));
  }

  /** Add one device to the account, as stock `device.add` does. */
  async saveDevice(device) {
    return this._accountCall(SAVE_DEVICE_OPERATION, {
      deviceList: [{ Device: device, DeviceFeatures: null }],
      accountId: this._accountId(),
    });
  }

  /** The signed-in household (stock `getMyHousehold`: a POST with no body). */
  async household() {
    return this._post(HOUSEHOLD_OPERATION, undefined, { json2: true });
  }

  /** Remove devices from the account, as stock `device.delete` does. */
  async deleteDevices(deviceIds) {
    return this._post(DELETE_DEVICES_OPERATION, {
      accountId: { Value: this._accountId() },
      deviceIds: deviceIds.map((id) => ({ Value: Number(id) })),
    });
  }
}

function extractAccountDevices(payload) {
  let body = payload;
  if (body && typeof body === "object" && !Array.isArray(body)) {
    for (const key of ["SimpleRestGetDeviceListResult", "SimpleRestSaveDeviceAndFeaturesResult", "Data"]) {
      if (body[key] && typeof body[key] === "object" && !Array.isArray(body[key])) {
        body = body[key];
        break;
      }
    }
  }
  const entries = body && typeof body === "object" ? body.DevicesWithFeatures : null;
  if (!Array.isArray(entries)) {
    throw new CatalogError("Logitech's device list answer carried no DevicesWithFeatures");
  }
  return entries
    .filter((e) => e && typeof e === "object" && e.Device && typeof e.Device === "object" && !Array.isArray(e.Device))
    .map((e) => e.Device);
}

/**
 * Whether the signed-in account has a Harmony hub or remote registered, from a
 * GetMyHousehold answer (Accounts[].Remotes[]); null when it doesn't say.
 */
function accountHasHub(household, accountId) {
  let body = household;
  if (body && typeof body === "object" && !Array.isArray(body.Accounts)) body = body.Household || body.Data;
  const accounts = body && typeof body === "object" ? body.Accounts : null;
  if (!Array.isArray(accounts)) return null;
  for (const account of accounts) {
    if (!account || typeof account !== "object" || String(account["Id-"] ?? account.Id) !== String(accountId)) continue;
    if (account.IsRemoved === true) return false;
    return Array.isArray(account.Remotes) &&
      account.Remotes.some((r) => r && typeof r === "object" && r.IsActiveRemote !== false);
  }
  return false;
}

function describeDevices(devices) {
  return devices.map((d) => `${deviceId(d)} "${d?.Name ?? ""}"`).join(", ") || "none";
}

function deviceId(device) {
  const id = device?.["Id-"];
  return Number.isInteger(id) ? id : null;
}

// DeviceCapability -> TransportType bits (stock enums: BluetoothHid 17 -> 32,
// BluetoothAvrcp 20 -> 8, Infrared 30 -> 1).
const CAPABILITY_TRANSPORT = Object.freeze({ 17: 32, 20: 8, 30: 1 });

/**
 * The Device object stock `getBackendDeviceModel` builds for a catalog match
 * (no auto-detected IP device, a hub remote), named so it is recognisable if
 * it ever had to be removed by hand. Mirrors harmony_catalog.py temp_device.
 */
function tempDevice(match, globalDevice) {
  const m = match || {};
  const g = globalDevice || {};
  const manufacturer = g.Manufacturer || m.Manufacturer || g.PrimaryManufacturerAlias || "";
  const model = g.Model || m.DeviceModel || g.PrimaryModelAlias || "";
  const capabilities = Array.isArray(g.DeviceCapabilitiesWithPriority)
    ? g.DeviceCapabilitiesWithPriority
    : Array.isArray(m.PrioritizedDeviceCapabilityList)
      ? m.PrioritizedDeviceCapabilityList
      : [];
  let transport = 0;
  for (const item of capabilities) {
    if (item && typeof item === "object") transport |= CAPABILITY_TRANSPORT[item.DeviceCapability] || 0;
  }
  transport = transport || 1;
  const globalId = m["Id-"] ?? g.Id;
  return {
    IsScartCableSupported: false,
    "GlobalLanguageVersionId-": m["GlobalLanguageVersionId-"] ?? g.DefaultGlobalLanguageVersionId,
    GlobalDeviceSearchType: m.GlobalDeviceSearchType ?? 2,
    "ParentDevice-": globalId,
    ActivityIds: null,
    AutoDetectedDevice: null,
    BTAddress: null,
    Characterization: -1,
    ControlPort: transport & 1 ? 1 : null,
    DeviceCapabilitiesWithPriority: capabilities,
    DeviceClassification: 0,
    DeviceOrder: 0,
    DeviceSearchType: 2,
    DeviceType: m.DeviceType ?? g.DeviceType,
    DongleIndex: 0,
    DongleRFID: 0,
    EncodedEdid: null,
    "GlobalDeviceVersionId-": globalId,
    IsKeyboardAssociated: false,
    IsMultiCode: Boolean(m.IsMultiCode ?? g.IsMultiCode ?? false),
    Manufacturer: manufacturer,
    Model: model,
    Name: `${TEMP_DEVICE_PREFIX} ${manufacturer} ${model}`.trim(),
    ParentDeviceManufacturer: manufacturer,
    ParentDeviceModel: model,
    PictureId: null,
    PrivateAddType: 0,
    RegionalCharset: null,
    SetupState: 1,
    State: 1,
    SuggestedDisplay: "DEFAULT",
    Transport: transport,
  };
}

function extractProtocolList(payload) {
  if (Array.isArray(payload)) {
    return payload.filter((p) => p && typeof p === "object" && !Array.isArray(p));
  }
  if (!payload || typeof payload !== "object") return [];
  for (const key of ["ProtocolListResult", "Data"]) {
    const inner = payload[key];
    if (inner && typeof inner === "object" && Array.isArray(inner.Protocols)) {
      return inner.Protocols.filter((p) => p && typeof p === "object" && !Array.isArray(p));
    }
    if (Array.isArray(inner)) {
      return inner.filter((p) => p && typeof p === "object" && !Array.isArray(p));
    }
  }
  if (Array.isArray(payload.Protocols)) {
    return payload.Protocols.filter((p) => p && typeof p === "object" && !Array.isArray(p));
  }
  return [];
}

function isValidProtocolRecord(record) {
  if (!record || typeof record !== "object" || Array.isArray(record)) return false;
  if (record.__type !== "IrProtocol") return false;
  const pid = record["Id-"];
  if (!Number.isInteger(pid) || pid <= 0 || pid > 999999) return false;
  const name = record.Name;
  if (typeof name !== "string" || !name || name.length > 127) return false;
  if (/[:\\"\u0000-\u001f\u007f]/.test(name)) return false;
  const freq = record.CarrierFrequency;
  if (typeof freq !== "number" || !Number.isFinite(freq) || freq < 10000 || freq > 500000) {
    return false;
  }
  if (!record.KeyCode || typeof record.KeyCode !== "object" || Array.isArray(record.KeyCode)) {
    return false;
  }
  if (!Array.isArray(record.IRSegments)) return false;
  if (record.CodeSegments !== undefined && record.CodeSegments !== null && !Array.isArray(record.CodeSegments)) {
    return false;
  }
  const hasIr = record.IRSegments.some((s) => s && typeof s === "object" && !Array.isArray(s));
  const hasCode =
    Array.isArray(record.CodeSegments) &&
    record.CodeSegments.some((s) => s && typeof s === "object" && !Array.isArray(s));
  return hasIr || hasCode;
}

function neededProtocolRefs(commands) {
  const ids = new Set();
  const names = new Set();
  if (!Array.isArray(commands)) return { ids, names };
  for (const cmd of commands) {
    if (!cmd || typeof cmd !== "object") continue;
    const keycode = cmd.KeyCode;
    if (typeof keycode === "string" && keycode.startsWith("G:")) {
      const name = keycode.slice(2).split(":", 1)[0];
      if (name) names.add(name);
      const pid = cmd.ProtocolId;
      if (Number.isInteger(pid) && pid > 0) ids.add(pid);
    }
  }
  return { ids, names };
}

function selectNeededProtocols(protocolList, commands) {
  const { ids, names } = neededProtocolRefs(commands);
  if (ids.size === 0 && names.size === 0) return [];
  const entries = Array.isArray(protocolList)
    ? protocolList.filter((p) => p && typeof p === "object" && !Array.isArray(p))
    : extractProtocolList(protocolList);
  const selected = [];
  const seenIds = new Set();
  const seenNames = new Set();
  for (const proto of entries) {
    if (!isValidProtocolRecord(proto)) continue;
    const pid = proto["Id-"];
    const name = proto.Name;
    if (!ids.has(pid) && !names.has(name)) continue;
    if (seenIds.has(pid) || seenNames.has(name)) continue;
    seenIds.add(pid);
    seenNames.add(name);
    selected.push(proto);
  }
  return selected;
}

function protocolIdsByName(commands) {
  const result = {};
  for (const cmd of Array.isArray(commands) ? commands : []) {
    if (!cmd || typeof cmd.KeyCode !== "string" || !cmd.KeyCode.startsWith("G:")) continue;
    const name = cmd.KeyCode.slice(2).split(":", 1)[0];
    if (name && Number.isInteger(cmd.ProtocolId) && cmd.ProtocolId > 0 && !(name in result)) {
      result[name] = cmd.ProtocolId;
    }
  }
  return result;
}

const realSleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

/**
 * Get protocols the account lacks the way stock Harmony did: add the device
 * to the account, read the account's ProtocolList, then remove the device.
 * Nothing is written unless the account has a hub or remote registered and
 * `confirm({ deviceName, protocols })` resolves true. Only devices that were
 * not on the account before are ever removed. Mirrors harmony_catalog.py
 * fetch_protocols_by_adding_device.
 */
async function fetchProtocolsByAddingDevice(
  catalog, commands, match, globalDevice, missing,
  { sleep = realSleep, confirm = null, log = () => {} } = {}
) {
  const device = tempDevice(match, globalDevice);
  const note = {
    status: "failed",
    device_name: device.Name,
    added_ids: [],
    removed: false,
    detail: "",
    operations: [HOUSEHOLD_OPERATION, DEVICE_LIST_OPERATION, SAVE_DEVICE_OPERATION, PROTOCOL_LIST_OPERATION, DELETE_DEVICES_OPERATION],
  };
  const offered = await catalog.operations();
  const absent = note.operations.filter((op) => !offered[op]);
  if (absent.length) {
    Object.assign(note, { status: "not-offered", detail: `Logitech's service list has no ${absent.join(", ")} for this sign-in` });
    return { protocols: [], note };
  }
  let hasHub;
  try {
    hasHub = accountHasHub(await catalog.household(), catalog._accountId());
  } catch (err) {
    if (err?.accessDenied) throw err;
    note.detail = `could not check the Logitech account for a Harmony hub: ${err?.message ?? err}`;
    return { protocols: [], note };
  }
  if (!hasHub) {
    Object.assign(note, {
      status: "no-hub",
      detail: "this Logitech account has no Harmony hub or remote registered, and Logitech only adds devices to an account that has one",
    });
    return { protocols: [], note };
  }
  if (!(typeof confirm === "function" && (await confirm({ deviceName: device.Name, protocols: [...missing].sort() })) === true)) {
    Object.assign(note, { status: "declined", detail: "adding the device to your Logitech account wasn't allowed" });
    return { protocols: [], note };
  }
  let before;
  try {
    const beforeDevices = await catalog.accountDevices();
    before = new Set(beforeDevices.map(deviceId));
    log(`Logitech account devices before: ${describeDevices(beforeDevices)}`);
  } catch (err) {
    if (err?.accessDenied) throw err;
    note.detail = `could not read the account's devices before adding: ${err?.message ?? err}`;
    return { protocols: [], note };
  }
  const globalId = device["ParentDevice-"];
  let protocols = [];
  try {
    let saveError = null;
    try {
      await catalog.saveDevice(device);
    } catch (err) {
      saveError = err;
    }
    const after = await catalog.accountDevices();
    note.added_ids = after
      .filter((d) => {
        const id = deviceId(d);
        return id !== null && !before.has(id) &&
          (d["ParentDevice-"] === globalId || d["GlobalDeviceVersionId-"] === globalId || d.Name === device.Name);
      })
      .map(deviceId)
      .sort((a, b) => a - b);
    if (saveError && note.added_ids.length === 0) {
      note.detail = `Logitech didn't add the device to the account: ${saveError?.message ?? saveError}`;
      return { protocols: [], note };
    }
    for (const id of note.added_ids) log(`ADDED ${id} "${device.Name}"`);
    let reads = 0;
    for (;;) {
      reads += 1;
      protocols = selectNeededProtocols(await catalog.protocolList(), commands).filter((p) => missing.has(p.Name));
      if (protocols.length >= missing.size || reads >= PROTOCOL_LIST_TRIES) break;
      await sleep(PROTOCOL_LIST_RETRY_MS);
    }
    for (const p of protocols) log(`FETCHED ${p["Id-"]} ${p.Name}`);
    Object.assign(note, { status: "ok", detail: `${reads} ProtocolList read(s) with the device on the account` });
  } catch (err) {
    note.detail = String(err?.message ?? err);
  } finally {
    if (note.added_ids.length) {
      try {
        await catalog.deleteDevices(note.added_ids);
        const afterDevices = await catalog.accountDevices();
        const ids = afterDevices.map(deviceId);
        const left = ids.filter((id) => note.added_ids.includes(id));
        note.removed = left.length === 0;
        if (left.length) note.remove_error = "the device was still on the account after removal";
        else log(`REMOVED ${note.added_ids.join(", ")}`);
        const same = ids.length === before.size && ids.every((id) => before.has(id));
        log(`Logitech account devices after: ${describeDevices(afterDevices)} (${same ? "same as before" : "NOT the same as before"})`);
      } catch (err) {
        note.remove_error = String(err?.message ?? err);
      }
    }
  }
  return { protocols, note };
}

/**
 * The protocol records `commands` need, plus a note saying where each came
 * from or that Logitech didn't provide it (harmony_catalog.py
 * fetch_needed_protocols). The account's ProtocolList comes first; protocols
 * it lacks come by briefly adding the device when the catalog match is known.
 * Only an access-denied session throws.
 */
async function fetchNeededProtocols(
  catalog, commands,
  { match = null, globalDevice = null, sleep = realSleep, confirm = null, log = () => {} } = {}
) {
  const { ids, names } = neededProtocolRefs(commands);
  const needed = [...names].sort();
  const note = {
    status: "not-needed",
    detail: "",
    needed,
    found: [],
    missing: needed,
    operations: [],
    ids: protocolIdsByName(commands),
    sources: {},
  };
  if (ids.size === 0 && names.size === 0) return { protocols: [], note };
  let accountProtocols;
  try {
    note.operations = Object.keys(await catalog.operations()).filter((i) => /protocol/i.test(i)).sort();
    if (!note.operations.includes(PROTOCOL_LIST_OPERATION)) {
      Object.assign(note, {
        status: "not-offered",
        detail: `Logitech's service list has no ${PROTOCOL_LIST_OPERATION} for this sign-in`,
      });
      return { protocols: [], note };
    }
    accountProtocols = await catalog.protocolList();
  } catch (err) {
    if (err?.accessDenied) throw err;
    Object.assign(note, { status: "failed", detail: String(err?.message ?? err) });
    return { protocols: [], note };
  }
  const protocols = selectNeededProtocols(accountProtocols, commands);
  for (const p of protocols) {
    note.sources[p.Name] = `${PROTOCOL_LIST_OPERATION} (already on your Logitech account)`;
  }
  const missing = new Set(needed.filter((n) => !protocols.some((p) => p.Name === n)));
  for (const name of [...missing].sort()) {
    if (!BUILTIN_HUB_PROTOCOLS.has(name)) continue;
    note.sources[name] = "built into the Melodious hub, nothing to fetch";
    missing.delete(name);
  }
  if (missing.size && match && typeof match === "object" && globalDevice && typeof globalDevice === "object") {
    const added = await fetchProtocolsByAddingDevice(catalog, commands, match, globalDevice, missing, { sleep, confirm, log });
    note.account_add = added.note;
    for (const p of added.protocols) {
      if (protocols.some((q) => q["Id-"] === p["Id-"])) continue;
      protocols.push(p);
      note.sources[p.Name] =
        `${SAVE_DEVICE_OPERATION} then ${PROTOCOL_LIST_OPERATION} (device added to your Logitech account, then removed)`;
    }
  }
  const found = protocols.map((p) => p.Name).sort();
  Object.assign(note, {
    status: "ok",
    detail: `${accountProtocols.length} protocol records on the account`,
    found,
    missing: [...missing].sort().filter((n) => !found.includes(n)),
  });
  return { protocols, note };
}

async function checkDeviceModel(client, { manufacturer, model } = {}) {
  const mfr = String(manufacturer ?? "").trim();
  const mdl = String(model ?? "").trim();
  if (!mfr || !mdl) {
    throw new CatalogError("manufacturer and model are required");
  }
  const url = `${SEARCH_DEVICE_BASE_URL}/manf/${encodeURIComponent(mfr)}/model/${encodeURIComponent(mdl)}/iface/IR`;
  const { status, payload } = await client.get(url);
  if (status !== 200 || !payload || typeof payload !== "object") {
    throw new CatalogError(`Logitech's model check is unavailable: ${SERVICE_GONE_MESSAGE}`);
  }
  const devices = Array.isArray(payload.devices)
    ? payload.devices
    : Array.isArray(payload.SearchDeviceResult?.devices)
      ? payload.SearchDeviceResult.devices
      : [];
  if (devices.length === 0) {
    return { found: false, manufacturer: mfr, model: mdl };
  }
  const first = devices[0] || {};
  const alias =
    Array.isArray(first.aliases) && first.aliases.length > 0
      ? first.aliases[0]
      : first;
  const canonicalManufacturer = String(
    alias?.manf || alias?.Manufacturer || mfr
  ).trim();
  const canonicalModel = String(
    alias?.model || alias?.Model || mdl
  ).trim();
  return {
    found: true,
    manufacturer: canonicalManufacturer || mfr,
    model: canonicalModel || mdl,
  };
}

function redact(value) {
  if (Array.isArray(value)) {
    return value.map((item) => redact(item));
  }
  if (value && typeof value === "object") {
    const out = {};
    for (const [k, v] of Object.entries(value)) {
      out[String(k)] = SECRET_KEY_RE.test(String(k)) ? "[REDACTED]" : redact(v);
    }
    return out;
  }
  return value;
}

function buildPackage({
  manufacturer,
  model,
  searchResult,
  selectedMatch,
  globalDevice,
  languageCommands,
  protocols = undefined,
  protocolFetch = undefined,
  generatedAt = new Date().toISOString(),
  source = PACKAGE_SOURCE,
} = {}) {
  const resources = {
    search_result: redact(searchResult),
    selected_match: redact(selectedMatch),
    global_device: redact(globalDevice),
    global_language_commands: redact(languageCommands),
  };
  if (protocols !== undefined && protocols !== null) {
    resources.protocols = redact(protocols);
  }
  if (protocolFetch) resources.protocol_fetch = protocolFetch;
  return {
    schema_version: PACKAGE_SCHEMA,
    generated_at: generatedAt,
    source,
    query: {
      manufacturer: String(manufacturer ?? ""),
      model: String(model ?? ""),
    },
    resources,
  };
}

function searchMatches(searchResult) {
  if (!searchResult || typeof searchResult !== "object" || Array.isArray(searchResult)) {
    throw new CatalogError("SearchGlobalDevices did not return an object");
  }
  const matches = searchResult.Matches;
  if (matches === null || matches === undefined) {
    throw new CatalogError(
      "Logitech's catalog did not search: it needs the manufacturer AND the model"
    );
  }
  if (!Array.isArray(matches)) {
    throw new CatalogError("SearchGlobalDevices did not return Matches");
  }
  return matches.filter((m) => m && typeof m === "object" && !Array.isArray(m));
}

function formatSearchMatches(matches, fallbackManufacturer = "", fallbackModel = "") {
  return matches
    .map((m) => {
      const rawId = m["Id-"] ?? m.Id;
      const id = typeof rawId === "number" ? rawId : Number(rawId);
      if (!Number.isInteger(id) || id <= 0) return null;
      const manufacturer = String(m.Manufacturer || fallbackManufacturer || "").trim();
      const model = String(m.DeviceModel || m.Model || fallbackModel || "").trim();
      const displayText = String(
        m.DisplayText || m.SelectedText || `${manufacturer} ${model}`.trim()
      ).trim();
      const deviceType = formatDeviceType(m.DeviceType);
      const description = m.Description ? String(m.Description).trim() : "";
      return {
        id,
        manufacturer,
        model,
        displayText,
        deviceType,
        description,
      };
    })
    .filter(Boolean);
}

function createCatalogService({
  client = new JsonClient(),
  settingsStore = null,
  getClientId = null,
  openSignInWindow = null,
  sleep = realSleep,
  // Asked before anything is written to the Logitech account:
  // ({ deviceName, protocols }) => Promise<boolean>. Without it, nothing is.
  confirmAccountWrite = null,
  // Asked to accept Logitech's Harmony terms when the account has not:
  // ({ touUrl }) => Promise<boolean>. Without it, that sign-in stops.
  confirmTouAccept = null,
} = {}) {
  let inMemoryTokens = null;
  let currentSession = null;
  let cachedOperations = null;
  let lastSearchContext = null;
  let signInPromise = null;
  let requestChain = Promise.resolve();

  function resolveClientId() {
    if (typeof getClientId === "function") {
      return getClientId() || DEFAULT_CLIENT_ID;
    }
    return settingsStore?.getSettings?.().effectiveClientId || DEFAULT_CLIENT_ID;
  }

  function loadStoredTokens() {
    if (inMemoryTokens) return inMemoryTokens;
    const stored = settingsStore?.getLogitechTokens?.() || null;
    if (stored) {
      inMemoryTokens = stored;
    }
    return stored;
  }

  function saveStoredTokens(tokens) {
    inMemoryTokens = tokens;
    settingsStore?.setLogitechTokens?.(tokens);
  }

  function clearStoredTokens() {
    inMemoryTokens = null;
    currentSession = null;
    cachedOperations = null;
    lastSearchContext = null;
    client.clearCookies?.();
    settingsStore?.clearLogitechTokens?.();
  }

  function runExclusive(fn) {
    const next = requestChain.then(fn, fn);
    requestChain = next.catch(() => {});
    return next;
  }

  async function ensureActiveSession() {
    if (currentSession) {
      return currentSession;
    }
    const cid = resolveClientId();
    try {
      currentSession = await ensureSession(client, {
        loadTokens: () => loadStoredTokens(),
        saveTokens: (t) => saveStoredTokens(t),
        clientId: cid,
        signIn: typeof openSignInWindow === "function"
          ? () => openSignInWindow({ client, clientId: cid })
          : null,
        confirmTou: confirmTouAccept,
      });
    } catch (error) {
      clearStoredTokens();
      throw error;
    }
    return currentSession;
  }

  async function withCatalogRetry(action) {
    const session = await ensureActiveSession();
    let catalog = new GlobalCatalogClient(client, session, cachedOperations);
    try {
      const res = await action(catalog);
      cachedOperations = await catalog.operations();
      return res;
    } catch (err) {
      if (err && err.accessDenied && session?.tokens?.refresh_token) {
        // Exactly one silent refresh-and-retry on "Access is denied"
        try {
          const cid = resolveClientId();
          const refreshed = await oauthRefresh(client, session.tokens, cid);
          saveStoredTokens(refreshed);
          currentSession = await harmonySignin(client, refreshed);
          catalog = new GlobalCatalogClient(
            client,
            currentSession,
            cachedOperations
          );
          const res = await action(catalog);
          cachedOperations = await catalog.operations();
          return res;
        } catch {
          clearStoredTokens();
          throw new CatalogError(
            "Logitech refused the catalog session; sign in again"
          );
        }
      }
      if (err?.accessDenied) clearStoredTokens();
      throw err;
    }
  }

  function isSignedIn() {
    return Boolean(currentSession || loadStoredTokens());
  }

  async function status() {
    return { signedIn: isSignedIn() };
  }

  async function signIn() {
    if (signInPromise) {
      return signInPromise;
    }
    signInPromise = runExclusive(async () => {
      try {
        await ensureActiveSession();
        return { signedIn: true };
      } catch (error) {
        if (error?.message === "Sign in to Logitech first") return { signedIn: false };
        throw error;
      }
    });
    try {
      return await signInPromise;
    } finally {
      signInPromise = null;
    }
  }

  async function signOut() {
    return runExclusive(() => {
      clearStoredTokens();
      return { signedIn: false };
    });
  }

  async function checkModel({ manufacturer, model }) {
    return runExclusive(() =>
      checkDeviceModel(client, { manufacturer, model })
    );
  }

  async function search({ manufacturer, model }) {
    return runExclusive(async () => {
      lastSearchContext = null;
      const raw = await withCatalogRetry((catalog) =>
        catalog.search(manufacturer, model)
      );
      const matches = searchMatches(raw);
      if (matches.length === 0) {
        throw new CatalogError(
          `No catalog device matches ${manufacturer} ${model}`
        );
      }
      lastSearchContext = { manufacturer, model, raw, matches };
      return formatSearchMatches(matches, manufacturer, model);
    });
  }

  async function download({ id, manufacturer, model }) {
    return runExclusive(async () => {
      return withCatalogRetry(async (catalog) => {
        const result = await catalog.globalDevices([id]);
        if (
          !Array.isArray(result) ||
          result.length !== 1 ||
          !result[0] ||
          typeof result[0] !== "object"
        ) {
          throw new CatalogError("GetGlobalDevices did not return the device");
        }
        const globalDevice = result[0];
        if (Number(globalDevice.Id ?? globalDevice["Id-"]) !== id) {
          throw new CatalogError("The catalog returned a different device; search again");
        }
        const versionId = globalDevice.DefaultGlobalLanguageVersionId;
        if (
          (typeof versionId !== "number" && typeof versionId !== "string") ||
          typeof versionId === "boolean"
        ) {
          throw new CatalogError("the device carries no language version id");
        }
        const commands = await catalog.globalLanguageCommands(versionId);
        if (!Array.isArray(commands)) throw new CatalogError("The catalog returned no command list");
        const matched =
          lastSearchContext?.matches?.find(
            (m) => Number(m["Id-"] ?? m.Id) === Number(id)
          ) || {
            "Id-": id,
            Manufacturer: manufacturer,
            DeviceModel: model,
          };
        const { protocols, note: protocolFetch } = await fetchNeededProtocols(catalog, commands, {
          match: matched,
          globalDevice,
          sleep,
          confirm: confirmAccountWrite,
        });
        const searchResult = lastSearchContext?.raw || {
          Matches: [matched],
          Status: 0,
        };
        return buildPackage({
          manufacturer,
          model,
          searchResult,
          selectedMatch: matched,
          globalDevice,
          languageCommands: commands,
          protocols,
          protocolFetch,
        });
      });
    });
  }

  return {
    isSignedIn,
    status,
    signIn,
    signOut,
    checkModel,
    search,
    download,
  };
}

module.exports = {
  DISCOVERY_URL,
  DISCOVERY_CLIENT_TYPE,
  HARMONY_SIGNIN_URL,
  SEARCH_DEVICE_BASE_URL,
  SEARCH_OPERATION,
  GLOBAL_DEVICES_OPERATION,
  GLOBAL_LANGUAGE_COMMANDS_OPERATION,
  COMMANDS_OPERATION,
  PROTOCOL_LIST_OPERATION,
  DEVICE_LIST_OPERATION,
  SAVE_DEVICE_OPERATION,
  DELETE_DEVICES_OPERATION,
  PROTOCOL_LIST_TRIES,
  PROTOCOL_LIST_RETRY_MS,
  PACKAGE_SCHEMA,
  PACKAGE_SOURCE,
  CatalogError,
  JsonClient,
  USERINFO_URL,
  CHANGECLAIMS_URL,
  HARMONY_TOU_URL,
  TOU_REFUSAL_MESSAGE,
  ensureTouAccepted,
  harmonySignin,
  ensureSession,
  CATALOG_HOSTS,
  SERVICE_GONE_MESSAGE,
  swapHost,
  catalogHostCandidates,
  preferredCatalogAddress,
  loadBalancerAddress,
  createOperation,
  parseOperations,
  GlobalCatalogClient,
  extractProtocolList,
  isValidProtocolRecord,
  neededProtocolRefs,
  selectNeededProtocols,
  fetchNeededProtocols,
  fetchProtocolsByAddingDevice,
  extractAccountDevices,
  tempDevice,
  protocolIdsByName,
  accountHasHub,
  BUILTIN_HUB_PROTOCOLS,
  HOUSEHOLD_OPERATION,
  checkDeviceModel,
  redact,
  buildPackage,
  searchMatches,
  formatSearchMatches,
  createCatalogService,
};
