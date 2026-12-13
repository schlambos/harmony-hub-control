"use strict";

// Update notices: once a day (only after the user says yes) ask GitHub for
// this project's releases, and say when a newer Melodious for this computer or a
// newer hub release exists. Nothing is downloaded or installed here.
//
// Trust is "it came from the owner's GitHub": only HTTPS to this repository's
// release API, and release links only on github.com under this repository.

const fs = require("node:fs");
const http = require("node:http");
const path = require("node:path");

const REPO = "schlambos/harmony-hub-control";
const REPO_ID = 1313194597;
const REPO_NAMES = [REPO, "schlambos/Melodious"];
const RELEASES_URL = `https://api.github.com/repositories/${REPO_ID}/releases?per_page=20`;
const CHECK_INTERVAL_MS = 24 * 60 * 60 * 1000;
const UPDATES_FILE = "updates.json";
// Release downloads leave api.github.com for GitHub's own download hosts.
const GITHUB_HOSTS = new Set([
  "api.github.com",
  "github.com",
  "release-assets.githubusercontent.com",
  "objects.githubusercontent.com",
]);

function parseVersion(value) {
  const m = /^(\d+)\.(\d+)\.(\d+)(?:-rc([1-9]\d*)(?:\.(\d+))?)?$/.exec(String(value ?? "").trim());
  return m
    ? {
        numbers: m.slice(1, 4).map(Number),
        rc: m[4] ? Number(m[4]) : null,
        // A candidate's fix release: 2.6.0-rc2.1 comes after 2.6.0-rc2 and
        // before 2.6.0-rc3. No suffix means .0.
        rcFix: m[5] ? Number(m[5]) : 0,
      }
    : null;
}

function compareVersions(a, b) {
  const x = parseVersion(a);
  const y = parseVersion(b);
  if (!x || !y) throw new Error(`not a version: ${!x ? a : b}`);
  for (let i = 0; i < 3; i++) {
    if (x.numbers[i] !== y.numbers[i]) return x.numbers[i] - y.numbers[i];
  }
  if (x.rc === y.rc) return x.rc === null ? 0 : x.rcFix - y.rcFix;
  return (x.rc ?? Infinity) - (y.rc ?? Infinity);
}

/** True only for HTTPS URLs on GitHub's hosts; github.com and the API must
    also be inside this repository, by either name or by repository id. */
function isGitHubUrl(rawUrl) {
  let u;
  try {
    u = new URL(String(rawUrl ?? ""));
  } catch {
    return false;
  }
  if (u.protocol !== "https:" || u.username || u.password || u.port) return false;
  if (!GITHUB_HOSTS.has(u.hostname)) return false;
  const pathname = u.pathname.toLowerCase();
  if (u.hostname === "github.com") {
    return REPO_NAMES.some((name) => pathname.startsWith(`/${name.toLowerCase()}/`));
  }
  if (u.hostname === "api.github.com") {
    return pathname.startsWith(`/repositories/${REPO_ID}/`)
      || REPO_NAMES.some((name) => pathname.startsWith(`/repos/${name.toLowerCase()}/`));
  }
  return true;
}

function isReleasePageUrl(rawUrl) {
  let u;
  try {
    u = new URL(String(rawUrl ?? ""));
  } catch {
    return false;
  }
  if (!isGitHubUrl(rawUrl) || u.hostname !== "github.com") return false;
  const pathname = u.pathname.toLowerCase();
  return REPO_NAMES.some((name) => pathname.startsWith(`/${name.toLowerCase()}/releases/`));
}

/**
 * Newest published release whose tag matches a supported version for one of the
 * prefixes and which carries the asset `assetFor(version)` names. Drafts and
 * unsupported tags never count. Prereleases are opt-in.
 */
function latestRelease(releases, { prefixes, assetFor, allowUrl, releaseCandidates }) {
  let best = null;
  for (const rel of Array.isArray(releases) ? releases : []) {
    if (!rel || rel.draft) continue;
    const tag = String(rel.tag_name ?? "");
    const prefix = prefixes.find((p) => tag.startsWith(p));
    if (prefix === undefined) continue;
    const version = tag.slice(prefix.length);
    const parsed = parseVersion(version);
    if (!parsed) continue;
    const prerelease = Boolean(rel.prerelease) || parsed.rc !== null;
    if (prerelease && !releaseCandidates) continue;
    const assets = {};
    for (const a of rel.assets ?? []) {
      if (a && typeof a.name === "string" && allowUrl(a.browser_download_url)) assets[a.name] = a.browser_download_url;
    }
    if (!assets[assetFor(version)]) continue;
    const url = String(rel.html_url ?? "");
    if (!isReleasePageUrl(url)) continue;
    if (best && compareVersions(version, best.version) <= 0) continue;
    best = { version, tag, url, publishedAt: String(rel.published_at ?? ""), assets, prerelease };
  }
  return best;
}

/** The download a release must carry for this computer: the Mac zip, or the Windows installer. */
function appAssetName(version, arch, platform = process.platform) {
  return platform === "win32" ? `Melodious-${version}-win-${arch}-setup.exe` : `Melodious-${version}-${arch}.zip`;
}

/** The app's newest release for a platform: a full `v*` release or an app-only `desktop-v*`. */
function latestAppRelease(releases, arch, platform = process.platform, allowUrl = isGitHubUrl, releaseCandidates = false) {
  return latestRelease(releases, {
    prefixes: ["desktop-v", "v"],
    assetFor: (v) => appAssetName(v, arch, platform),
    allowUrl,
    releaseCandidates,
  });
}

/** The Mac app's newest release. */
function latestMacRelease(releases, arch, allowUrl = isGitHubUrl) {
  return latestAppRelease(releases, arch, "darwin", allowUrl);
}

/** "macOS" or "Windows", for the User-Agent GitHub sees. */
function osLabel(platform = process.platform) {
  return platform === "darwin" ? "macOS" : platform === "win32" ? "Windows" : platform;
}

/** The hub's newest release: only full `v*` releases carry the hub zip. */
function latestHubRelease(releases, allowUrl = isGitHubUrl, releaseCandidates = false) {
  return latestRelease(releases, {
    prefixes: ["v"],
    assetFor: (v) => `melodious-hub-${v}.zip`,
    allowUrl,
    releaseCandidates,
  });
}

/**
 * The hub release carrying exactly `version` — the release this app itself
 * shipped in — or null. A first-time setup must install the hub software
 * that matches the app doing the setup, never an older stable.
 */
function hubReleaseForVersion(releases, version, allowUrl = isGitHubUrl) {
  const wanted = String(version ?? "").trim();
  if (!parseVersion(wanted)) return null;
  const sameVersion = (Array.isArray(releases) ? releases : []).filter((rel) => {
    const tag = String(rel?.tag_name ?? "");
    if (!tag.startsWith("v")) return false;
    const v = tag.slice(1);
    return parseVersion(v) !== null && compareVersions(v, wanted) === 0;
  });
  return latestRelease(sameVersion, {
    prefixes: ["v"],
    assetFor: (v) => `melodious-hub-${v}.zip`,
    allowUrl,
    releaseCandidates: true,
  });
}

function releaseVersionLabel(release) {
  return `${release.version}${release.prerelease ? " (release candidate)" : ""}`;
}

/** One line about the hub, or "" when there is nothing to say. `hub` is
    { version } from GET /api/version, { legacy: true } for a hub that answers
    404 there (1.2.x or older), or null when unknown. */
function hubUpdateNote(hub, latestHub) {
  if (!hub || !latestHub) return "";
  if (hub.legacy) {
    return `Your hub runs Melodious 1.2 or older. Hub ${releaseVersionLabel(latestHub)} is out.`;
  }
  if (parseVersion(hub.version) && compareVersions(latestHub.version, hub.version) > 0) {
    return `Your hub runs Melodious ${hub.version}. Hub ${releaseVersionLabel(latestHub)} is out.`;
  }
  return "";
}

function createUpdateStore({ dir }) {
  const file = path.join(dir, UPDATES_FILE);
  const empty = () => ({
    checks: null,
    releaseCandidates: false,
    lastCheckedAt: 0,
    etag: "",
    latestApp: null,
    latestHub: null,
    withCandidates: null,
    dismissed: "",
    dismissedHub: "",
  });
  function read() {
    try {
      const parsed = JSON.parse(fs.readFileSync(file, "utf8"));
      if (!parsed || typeof parsed !== "object") return empty();
      return {
        ...empty(),
        checks: typeof parsed.checks === "boolean" ? parsed.checks : null,
        releaseCandidates: parsed.releaseCandidates === true,
        lastCheckedAt: Number(parsed.lastCheckedAt) || 0,
        etag: typeof parsed.etag === "string" ? parsed.etag : "",
        latestApp: parsed.latestApp && typeof parsed.latestApp === "object" ? parsed.latestApp : null,
        latestHub: parsed.latestHub && typeof parsed.latestHub === "object" ? parsed.latestHub : null,
        withCandidates: parsed.withCandidates && typeof parsed.withCandidates === "object" ? parsed.withCandidates : null,
        dismissed: typeof parsed.dismissed === "string" ? parsed.dismissed : "",
        dismissedHub: typeof parsed.dismissedHub === "string" ? parsed.dismissedHub : "",
      };
    } catch {
      return empty();
    }
  }
  function write(patch) {
    const next = { ...read(), ...patch };
    fs.mkdirSync(dir, { recursive: true });
    const tmp = `${file}.${process.pid}.tmp`;
    fs.writeFileSync(tmp, `${JSON.stringify(next, null, 2)}\n`, { mode: 0o600 });
    fs.renameSync(tmp, file);
    return next;
  }
  return { read, write };
}

/** GET /api/version from the hub: { version } or { legacy: true } on 404;
    null when the hub can't be asked. */
function fetchHubVersion({ host, port, authHeader = null, timeoutMs = 5000, request = http.request }) {
  return new Promise((resolve) => {
    if (!host) return resolve(null);
    const headers = { Accept: "application/json" };
    if (authHeader) headers.Authorization = authHeader;
    const req = request({ host, port, path: "/api/version", method: "GET", headers, timeout: timeoutMs }, (res) => {
      let body = "";
      res.setEncoding("utf8");
      res.on("data", (chunk) => {
        if (body.length < 16384) body += chunk;
      });
      res.on("end", () => {
        if (res.statusCode === 404) return resolve({ legacy: true });
        if (res.statusCode !== 200) return resolve(null);
        try {
          const json = JSON.parse(body);
          resolve(parseVersion(json?.version) ? { version: json.version } : null);
        } catch {
          resolve(null);
        }
      });
    });
    req.on("timeout", () => req.destroy());
    req.on("error", () => resolve(null));
    req.end();
  });
}

function createUpdateChecker({
  store,
  appVersion,
  arch,
  platform = process.platform,
  fetchImpl = globalThis.fetch,
  now = Date.now,
  getHubVersion = async () => null,
  releasesUrl = RELEASES_URL,
  allowUrl = isGitHubUrl,
}) {
  let checking = null;

  function isDue() {
    const s = store.read();
    return s.checks === true && now() - s.lastCheckedAt >= CHECK_INTERVAL_MS;
  }

  function summarize(s, hub, extra = {}) {
    const picks = s.releaseCandidates && s.withCandidates;
    const latestApp = picks ? picks.app : s.latestApp;
    const latestHub = picks ? picks.hub : s.latestHub;
    const app = latestApp && parseVersion(latestApp.version) && compareVersions(latestApp.version, appVersion) > 0
      ? latestApp
      : null;
    return {
      checks: s.checks,
      releaseCandidates: s.releaseCandidates,
      lastCheckedAt: s.lastCheckedAt,
      appVersion,
      app,
      latestHub,
      hub,
      hubNote: hubUpdateNote(hub, latestHub),
      dismissed: s.dismissed,
      ...extra,
    };
  }

  async function runCheck() {
    const before = store.read();
    const headers = {
      Accept: "application/vnd.github+json",
      "User-Agent": `Melodious/${appVersion} (${osLabel(platform)})`,
    };
    // A 304 reuses both sets of picks. Older caches only have stable picks.
    if (before.withCandidates && before.etag && before.lastCheckedAt) headers["If-None-Match"] = before.etag;
    const hub = await getHubVersion();
    let res;
    try {
      res = await fetchImpl(releasesUrl, { headers, redirect: "error" });
    } catch (err) {
      return summarize(store.read(), hub, { state: "error", error: "Couldn't reach GitHub." });
    }
    if (res.status === 304) {
      const s = store.write({ lastCheckedAt: now() });
      return summarize(s, hub, { state: "checked" });
    }
    if (res.status === 403 || res.status === 429) {
      const reset = Number(res.headers.get("x-ratelimit-reset")) * 1000;
      const retry = Number(res.headers.get("retry-after")) * 1000;
      const until = reset > 0 ? reset : now() + (retry > 0 ? retry : 60 * 60 * 1000);
      return summarize(store.read(), hub, { state: "rate-limited", until });
    }
    if (!res.ok) {
      return summarize(store.read(), hub, { state: "error", error: `GitHub answered ${res.status}.` });
    }
    let releases;
    try {
      releases = await res.json();
    } catch {
      return summarize(store.read(), hub, { state: "error", error: "GitHub sent something that isn't a release list." });
    }
    const s = store.write({
      lastCheckedAt: now(),
      etag: res.headers.get("etag") || "",
      latestApp: latestAppRelease(releases, arch, platform, allowUrl),
      latestHub: latestHubRelease(releases, allowUrl),
      withCandidates: {
        app: latestAppRelease(releases, arch, platform, allowUrl, true),
        hub: latestHubRelease(releases, allowUrl, true),
      },
    });
    return summarize(s, hub, { state: "checked" });
  }

  return {
    isDue,
    async status() {
      const hub = await getHubVersion();
      return summarize(store.read(), hub, { state: "idle" });
    },
    setEnabled(enabled) {
      return store.write({ checks: Boolean(enabled) });
    },
    setReleaseCandidates(enabled) {
      return store.write({ releaseCandidates: enabled === true });
    },
    dismiss(version) {
      store.write({ dismissed: String(version ?? "") });
    },
    /** One check at a time; a second caller shares the first one's result. */
    check() {
      if (!checking) checking = runCheck().finally(() => { checking = null; });
      return checking;
    },
  };
}

module.exports = {
  CHECK_INTERVAL_MS,
  RELEASES_URL,
  appAssetName,
  compareVersions,
  createUpdateChecker,
  createUpdateStore,
  fetchHubVersion,
  hubReleaseForVersion,
  hubUpdateNote,
  isGitHubUrl,
  latestAppRelease,
  latestHubRelease,
  latestMacRelease,
  osLabel,
  parseVersion,
  releaseVersionLabel,
};
