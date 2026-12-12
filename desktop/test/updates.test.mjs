import assert from "node:assert/strict";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const {
  CHECK_INTERVAL_MS,
  RELEASES_URL,
  compareVersions,
  createUpdateChecker,
  createUpdateStore,
  fetchHubVersion,
  hubReleaseForVersion,
  hubUpdateNote,
  isGitHubUrl,
  latestHubRelease,
  latestAppRelease,
  latestMacRelease,
  parseVersion,
} = require("../src/updates.js");

const REPO_URL = "https://github.com/schlambos/harmony-hub-control";

function release(tag, assets, extra = {}) {
  return {
    tag_name: tag,
    draft: false,
    prerelease: false,
    html_url: `${REPO_URL}/releases/tag/${tag}`,
    published_at: "2026-10-28T00:00:00Z",
    assets: assets.map((name) => ({
      name,
      browser_download_url: `${REPO_URL}/releases/download/${tag}/${name}`,
    })),
    ...extra,
  };
}

function fullRelease(v, extra) {
  return release(`v${v}`, [
    `melodious-hub-${v}.zip`,
    `melodious-${v}.apk`,
    `Melodious-${v}-arm64.zip`,
    `Melodious-${v}-x64.zip`,
    "SHA256SUMS.txt",
  ], extra);
}

function tmpDir() {
  return fs.mkdtempSync(path.join(os.tmpdir(), "melodious-updates-test-"));
}

function fakeResponse(status, body, headers = {}) {
  const h = new Map(Object.entries(headers).map(([k, v]) => [k.toLowerCase(), String(v)]));
  return {
    status,
    ok: status >= 200 && status < 300,
    headers: { get: (k) => h.get(k.toLowerCase()) ?? null },
    json: async () => body,
  };
}

test("versions compare numerically", () => {
  assert.ok(compareVersions("1.10.0", "1.9.9") > 0);
  assert.equal(compareVersions("1.2.0", "1.2.0"), 0);
  assert.ok(compareVersions("1.2.0", "1.3.0") < 0);
  assert.ok(compareVersions("2.6.0-rc1", "2.5.0") > 0);
  assert.ok(compareVersions("2.6.0-rc10", "2.6.0-rc2") > 0);
  assert.ok(compareVersions("2.6.0-rc1", "2.6.0") < 0);
  // Fix release of one candidate: after that candidate, before the next.
  assert.ok(compareVersions("2.6.0-rc2.1", "2.6.0-rc2") > 0);
  assert.ok(compareVersions("2.6.0-rc2.1", "2.6.0-rc2.0") > 0);
  assert.equal(compareVersions("2.6.0-rc2.0", "2.6.0-rc2"), 0);
  assert.ok(compareVersions("2.6.0-rc2.1", "2.6.0-rc3") < 0);
  assert.ok(compareVersions("2.6.0-rc2.1", "2.6.0") < 0);
  assert.ok(compareVersions("2.6.0-rc10", "2.6.0-rc2.1") > 0);
  assert.equal(parseVersion("2.6.0-rc2.1").rcFix, 1);
  assert.equal(parseVersion("2.6.0-rc2").rcFix, 0);
  assert.equal(parseVersion("2.6.0-rc2.1").rc, 2);
  assert.equal(parseVersion("2.6.0.1"), null);
  assert.throws(() => compareVersions("1.2", "1.2.0"));
});

test("only HTTPS GitHub URLs inside this repository count", () => {
  assert.equal(RELEASES_URL, "https://api.github.com/repositories/1313194597/releases?per_page=20");
  assert.ok(isGitHubUrl(`${REPO_URL}/releases/tag/v1.3.0`));
  assert.ok(isGitHubUrl("https://github.com/SCHLAMBOS/HARMONY-HUB-CONTROL/releases/tag/v1.3.0"));
  assert.ok(isGitHubUrl("https://github.com/schlambos/Melodious/releases/tag/v1.3.0"));
  assert.ok(isGitHubUrl("https://github.com/SCHLAMBOS/MELODIOUS/releases/download/v1.3.0/Melodious-1.3.0-arm64.zip"));
  assert.ok(isGitHubUrl("https://api.github.com/repos/schlambos/harmony-hub-control/releases"));
  assert.ok(isGitHubUrl("https://api.github.com/repos/schlambos/Melodious/releases"));
  assert.ok(isGitHubUrl("https://api.github.com/repositories/1313194597/releases?per_page=20"));
  assert.ok(isGitHubUrl("https://release-assets.githubusercontent.com/x/y"));
  assert.ok(!isGitHubUrl("http://github.com/schlambos/Melodious/releases"));
  assert.ok(!isGitHubUrl("https://github.com/someone-else/harmony-hub-control/releases"));
  assert.ok(!isGitHubUrl("https://github.com/schlambos/not-melodious/releases"));
  assert.ok(!isGitHubUrl("https://github.com/someone-else/Melodious/releases"));
  assert.ok(!isGitHubUrl("https://api.github.com/repos/someone-else/Melodious/releases"));
  assert.ok(!isGitHubUrl("https://api.github.com/repositories/9999999999/releases"));
  assert.ok(!isGitHubUrl("https://downloads.evil.example/schlambos/Melodious/releases/download/v1.3.0/x.zip"));
  assert.ok(!isGitHubUrl("https://github.com.evil.example/schlambos/harmony-hub-control/"));
  assert.ok(!isGitHubUrl("https://user:pw@github.com/schlambos/Melodious/"));
  assert.ok(!isGitHubUrl("not a url"));
});

test("the Mac picks the newest v* or desktop-v* release with its arch, ignoring drafts and prereleases", () => {
  const releases = [
    release("v1.4.0", ["Melodious-1.4.0-arm64.zip"], { prerelease: true }),
    release("v1.5.0", ["Melodious-1.5.0-arm64.zip"], { draft: true }),
    release("desktop-v1.3.1", ["Melodious-1.3.1-arm64.zip"]),
    fullRelease("1.3.0"),
    fullRelease("1.2.0"),
  ];
  assert.equal(latestMacRelease(releases, "arm64").version, "1.3.1");
  assert.equal(latestMacRelease(releases, "x64").version, "1.3.0");
  assert.equal(latestHubRelease(releases).version, "1.3.0", "desktop-v releases carry no hub");
});

test("Windows picks the newest release with its installer, never the Mac zip", () => {
  const releases = [
    release("desktop-v1.4.0", ["Melodious-1.4.0-x64.zip", "Melodious-1.4.0-arm64.zip"]),
    release("desktop-v1.3.1", ["Melodious-1.3.1-x64.zip", "Melodious-1.3.1-win-x64-setup.exe"]),
  ];
  assert.equal(latestAppRelease(releases, "x64", "win32").version, "1.3.1");
  assert.equal(latestAppRelease(releases, "x64", "darwin").version, "1.4.0");
  assert.equal(latestAppRelease(releases, "arm64", "win32"), null);
});

test("an RC tag stays out of Mac, Windows and hub offers even without the prerelease flag", () => {
  const releases = [
    release("v2.6.0-rc1", [
      "Melodious-2.6.0-rc1-arm64.zip",
      "Melodious-2.6.0-rc1-win-x64-setup.exe",
      "melodious-hub-2.6.0-rc1.zip",
    ]),
    release("v2.5.0", [
      "Melodious-2.5.0-arm64.zip",
      "Melodious-2.5.0-win-x64-setup.exe",
      "melodious-hub-2.5.0.zip",
    ]),
  ];
  assert.equal(latestMacRelease(releases, "arm64").version, "2.5.0");
  assert.equal(latestAppRelease(releases, "x64", "win32").version, "2.5.0");
  assert.equal(latestHubRelease(releases).version, "2.5.0");
});

test("#509: the hub release for one exact version (an rc app gets its rc, a stable app its stable)", () => {
  const releases = [
    fullRelease("2.5.0"),
    fullRelease("2.6.0-rc3", { prerelease: true }),
    fullRelease("2.6.0-rc2", { prerelease: true }),
  ];
  assert.equal(hubReleaseForVersion(releases, "2.6.0-rc3").version, "2.6.0-rc3", "rc app gets its own rc hub, never the older stable");
  assert.equal(hubReleaseForVersion(releases, "2.5.0").version, "2.5.0", "stable app gets its own stable hub, never a newer rc");
  assert.equal(hubReleaseForVersion(releases, "2.6.0-rc9"), null, "an unpublished version has no hub release");
  assert.equal(hubReleaseForVersion(releases, "dev"), null, "an unparseable version matches nothing");

  const draftOnly = [fullRelease("2.6.0-rc3", { draft: true, prerelease: true })];
  assert.equal(hubReleaseForVersion(draftOnly, "2.6.0-rc3"), null, "drafts never count");

  const appOnly = [release("desktop-v2.6.0-rc3", ["melodious-hub-2.6.0-rc3.zip"], { prerelease: true })];
  assert.equal(hubReleaseForVersion(appOnly, "2.6.0-rc3"), null, "desktop-v releases carry no hub zip");

  const noAsset = [release("v2.6.0-rc3", ["Melodious-2.6.0-rc3-arm64.zip"], { prerelease: true })];
  assert.equal(hubReleaseForVersion(noAsset, "2.6.0-rc3"), null, "a release without the hub zip never counts");
});

test("releases whose links leave the repository are ignored", () => {
  const evil = release("v9.0.0", ["Melodious-9.0.0-arm64.zip", "melodious-hub-9.0.0.zip"], {
    html_url: "https://github.com/someone-else/harmony-hub-control/releases/tag/v9.0.0",
  });
  const evilAsset = fullRelease("8.0.0");
  evilAsset.assets[0].browser_download_url = "https://downloads.evil.example/melodious-hub-8.0.0.zip";
  const releases = [evil, evilAsset, fullRelease("1.3.0")];
  assert.equal(latestMacRelease(releases, "arm64").version, "8.0.0", "8.0.0's Mac zip is still on GitHub");
  assert.equal(latestHubRelease(releases).version, "1.3.0");
});

test("release pages and assets under the future repository name are accepted", () => {
  const renamed = fullRelease("1.4.0");
  renamed.html_url = "https://github.com/SCHLAMBOS/MELODIOUS/releases/tag/v1.4.0";
  for (const asset of renamed.assets) {
    asset.browser_download_url = asset.browser_download_url.replace(REPO_URL, "https://github.com/schlambos/Melodious");
  }
  assert.equal(latestMacRelease([renamed], "arm64").version, "1.4.0");
  assert.equal(latestHubRelease([renamed]).version, "1.4.0");
  assert.equal(latestAppRelease([fullRelease("1.3.0")], "arm64", "darwin").version, "1.3.0", "the current name still works");
});

test("hub note: older hub, legacy hub, current hub, unknown", () => {
  const latest = { version: "1.3.0" };
  assert.match(hubUpdateNote({ version: "1.2.5" }, latest), /runs Melodious 1\.2\.5\. Hub 1\.3\.0 is out/);
  assert.match(hubUpdateNote({ legacy: true }, latest), /1\.2 or older/);
  assert.equal(hubUpdateNote({ version: "1.3.0" }, latest), "");
  assert.match(hubUpdateNote({ version: "1.3.0-rc1" }, latest), /Hub 1\.3\.0 is out/);
  assert.equal(hubUpdateNote(null, latest), "");
  assert.equal(hubUpdateNote({ version: "1.3.0" }, null), "");
});

test("checker: one GitHub call, saves picks, reuses them on 304, and is due again after a day", async () => {
  const dir = tmpDir();
  let clock = 1_800_000_000_000;
  const calls = [];
  const responses = [
    fakeResponse(200, [fullRelease("1.3.0"), fullRelease("1.2.0")], { etag: 'W/"abc"' }),
    fakeResponse(304, null),
  ];
  const store = createUpdateStore({ dir });
  const checker = createUpdateChecker({
    store,
    appVersion: "1.2.0",
    arch: "arm64",
    platform: "darwin",
    now: () => clock,
    fetchImpl: async (url, opts) => {
      calls.push({ url, headers: opts.headers });
      return responses.shift();
    },
    getHubVersion: async () => ({ legacy: true }),
  });

  assert.equal(checker.isDue(), false, "never checks before the user says yes");
  checker.setEnabled(true);
  assert.equal(checker.isDue(), true);

  const first = await checker.check();
  assert.equal(calls[0].url, RELEASES_URL);
  assert.match(calls[0].headers["User-Agent"], /^Melodious\/1\.2\.0/);
  assert.equal(calls[0].headers["If-None-Match"], undefined);
  assert.equal(first.state, "checked");
  assert.equal(first.app.version, "1.3.0");
  assert.match(first.hubNote, /1\.2 or older/);
  assert.equal(checker.isDue(), false);

  clock += CHECK_INTERVAL_MS;
  assert.equal(checker.isDue(), true);
  const second = await checker.check();
  assert.equal(calls[1].headers["If-None-Match"], 'W/"abc"');
  assert.equal(second.app.version, "1.3.0", "304 keeps the saved pick");
  fs.rmSync(dir, { recursive: true, force: true });
});

test("checker: up to date, rate limited, offline", async () => {
  const dir = tmpDir();
  const store = createUpdateStore({ dir });
  store.write({ checks: true });
  const make = (fetchImpl) => createUpdateChecker({ store, appVersion: "1.3.0", arch: "arm64", platform: "darwin", fetchImpl });

  const current = await make(async () => fakeResponse(200, [fullRelease("1.3.0")])).check();
  assert.equal(current.app, null);

  const limited = await make(async () =>
    fakeResponse(403, {}, { "x-ratelimit-remaining": "0", "x-ratelimit-reset": "1900000000" })).check();
  assert.equal(limited.state, "rate-limited");
  assert.equal(limited.until, 1_900_000_000_000);

  const offline = await make(async () => { throw new Error("ENOTFOUND"); }).check();
  assert.equal(offline.state, "error");
  assert.match(offline.error, /Couldn't reach GitHub/);
  fs.rmSync(dir, { recursive: true, force: true });
});

test("checker only offers candidates after opt-in, including the latest GitHub hub release used for repair", async (t) => {
  const dir = tmpDir();
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  // A cache from before the setting existed has an ETag but only stable picks.
  fs.writeFileSync(path.join(dir, "updates.json"), JSON.stringify({ lastCheckedAt: 1, etag: 'W/"old"' }));
  const releases = [
    fullRelease("2.6.0-rc1", { prerelease: true }),
    fullRelease("2.5.0"),
    fullRelease("2.7.0-rc1", { prerelease: true, draft: true }),
    fullRelease("2.8.0-beta1", { prerelease: true }),
  ];
  const makeChecker = () => createUpdateChecker({
    store: createUpdateStore({ dir }),
    appVersion: "2.5.0",
    arch: "arm64",
    platform: "darwin",
    getHubVersion: async () => ({ version: "2.5.0" }),
    fetchImpl: async (_url, { headers }) => headers["If-None-Match"]
      ? fakeResponse(304, null)
      : fakeResponse(200, releases, { etag: 'W/"current"' }),
  });
  const checker = makeChecker();
  const stable = await checker.check();
  assert.equal(stable.releaseCandidates, false);
  assert.equal(stable.latestHub.version, "2.5.0", "repair picks the latest stable release");
  assert.equal(stable.hubNote, "", "no hub update from 2.5.0");
  assert.equal(stable.app, null);

  checker.setReleaseCandidates(true);
  const restarted = makeChecker();
  const candidate = await restarted.check();
  assert.equal(candidate.releaseCandidates, true);
  assert.equal(candidate.latestHub.version, "2.6.0-rc1", "repair can use the candidate");
  assert.match(candidate.hubNote, /Hub 2\.6\.0-rc1 \(release candidate\) is out/);
  assert.equal(candidate.app.version, "2.6.0-rc1");

  restarted.setReleaseCandidates(false);
  for (const stableAgain of [await restarted.status(), await restarted.check()]) {
    assert.equal(stableAgain.latestHub.version, "2.5.0", "an opt-out applies even to cached picks");
    assert.equal(stableAgain.hubNote, "");
    assert.equal(stableAgain.app, null);
  }
});

test("a candidate fix release is newer than its candidate, but an unchanged app build is not", async () => {
  const dir = tmpDir();
  const releases = [
    fullRelease("2.6.0-rc2.1", { prerelease: true }),
    fullRelease("2.6.0-rc2", { prerelease: true }),
  ];
  const makeChecker = (appVersion) => createUpdateChecker({
    store: createUpdateStore({ dir }),
    appVersion,
    arch: "arm64",
    platform: "darwin",
    getHubVersion: async () => ({ version: "2.6.0-rc2" }),
    fetchImpl: async () => fakeResponse(200, releases),
  });
  createUpdateStore({ dir }).write({ checks: true, releaseCandidates: true });
  // The rc2 desktop app sees the rc2.1 release and is offered both updates.
  const fromRc2 = await makeChecker("2.6.0-rc2").check();
  assert.equal(fromRc2.app.version, "2.6.0-rc2.1");
  assert.equal(fromRc2.latestHub.version, "2.6.0-rc2.1");
  assert.match(fromRc2.hubNote, /Hub 2\.6\.0-rc2\.1 \(release candidate\) is out/);
  // The rc2.1 desktop app is up to date on the app, but still points the hub
  // at rc2.1 when the hub is on rc2.
  const fromRc21 = await makeChecker("2.6.0-rc2.1").check();
  assert.equal(fromRc21.app, null);
  assert.equal(fromRc21.latestHub.version, "2.6.0-rc2.1");
  assert.match(fromRc21.hubNote, /Hub 2\.6\.0-rc2\.1/);
  fs.rmSync(dir, { recursive: true, force: true });
});

test("store: the user's choice and the dismissed version survive a restart", () => {
  const dir = tmpDir();
  createUpdateStore({ dir }).write({ checks: false, dismissed: "1.3.0" });
  const again = createUpdateStore({ dir }).read();
  assert.equal(again.checks, false);
  assert.equal(again.dismissed, "1.3.0");
  fs.writeFileSync(path.join(dir, "updates.json"), "{broken");
  assert.equal(createUpdateStore({ dir }).read().checks, null, "a broken file means: ask again");
  fs.rmSync(dir, { recursive: true, force: true });
});

test("hub version: 200, 404 (older hub) and no hub", async () => {
  let reply = { status: 200, body: '{"ok":true,"version":"1.3.0"}' };
  let seenAuth = null;
  const server = http.createServer((req, res) => {
    seenAuth = req.headers.authorization ?? null;
    assert.equal(req.url, "/api/version");
    res.writeHead(reply.status, { "Content-Type": "application/json" });
    res.end(reply.body);
  });
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const port = server.address().port;
  try {
    assert.deepEqual(await fetchHubVersion({ host: "127.0.0.1", port, authHeader: "Basic eDp5" }), { version: "1.3.0" });
    assert.equal(seenAuth, "Basic eDp5");
    reply = { status: 200, body: '{"ok":true,"version":"2.6.0-rc1"}' };
    assert.deepEqual(await fetchHubVersion({ host: "127.0.0.1", port }), { version: "2.6.0-rc1" });
    reply = { status: 404, body: '{"ok":false}' };
    assert.deepEqual(await fetchHubVersion({ host: "127.0.0.1", port }), { legacy: true });
    reply = { status: 401, body: "" };
    assert.equal(await fetchHubVersion({ host: "127.0.0.1", port }), null);
  } finally {
    server.close();
  }
  assert.equal(await fetchHubVersion({ host: "" }), null);
});
