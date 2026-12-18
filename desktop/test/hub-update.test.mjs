import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import zlib from "node:zlib";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const { DROPBEAR_BUILDS, DROPBEAR_DEST, DROPBEAR_SHA256, FLASH_PROBE, HUB_FILES, HUB_INSTALLER_HELPERS, HUB_PATCH_INPUTS, HUB_PLUGIN_PACKAGES, HubUpdateError, changedFiles, defaultSshPath, fetchDropbear, findHubKey, flashEstimate, planBatches, readHubPayload, readLocalHubZip, unzipCommand, updateHub: realUpdateHub } = require("../src/hub-update.js");
const ROOT = fileURLToPath(new URL("../..", import.meta.url));
const mac = process.platform === "darwin";
const win = process.platform === "win32";
const linux = process.platform === "linux";
const md5 = (b) => crypto.createHash("md5").update(b).digest("hex");
const sha = (b) => crypto.createHash("sha256").update(b).digest("hex");
const PINNED_DROPBEAR = fs.readFileSync(path.join(ROOT, "payload/bin/dropbearmulti"));
// Every update in these tests uses the pinned Dropbear as the offline copy,
// unless a test passes its own (or none, to prove the fetch/refusal paths).
const updateHub = (options) => realUpdateHub({ dropbearBody: PINNED_DROPBEAR, ...options });

function tmp() {
  return fs.mkdtempSync(path.join(fs.realpathSync(os.tmpdir()), "melodious-hubupdate-"));
}

/** A hub zip like the release's: melodious-hub-<v>/payload/... plus MANIFEST.txt. */
function makeHubZip(dir, version, { extra = {}, badManifest = false, folder = `melodious-hub-${version}`, omit = [] } = {}) {
  const top = path.join(dir, folder);
  const files = { ...Object.fromEntries([...Object.keys(HUB_FILES), ...HUB_PLUGIN_PACKAGES].map((rel) => [rel, Buffer.from(`${rel} ${version}\n`)])), ...extra };
  for (const rel of omit) delete files[rel];
  let manifest = "";
  for (const [rel, body] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(top, rel)), { recursive: true });
    fs.writeFileSync(path.join(top, rel), body);
    if (rel.startsWith("payload/bin/")) manifest += `${badManifest ? "0".repeat(32) : md5(body)}  ${path.basename(rel)}\n`;
  }
  fs.writeFileSync(path.join(top, "payload/bin/MANIFEST.txt"), manifest);
  fs.writeFileSync(path.join(top, "install_webui.py"), "# installer\n");
  const zip = path.join(dir, `melodious-hub-${version}.zip`);
  if (win) execFileSync(unzipCommand(zip, dir)[0], ["-a", "-c", "-f", zip, "-C", dir, path.basename(top)]);
  else if (linux) execFileSync("python3", ["-m", "zipfile", "-c", zip, top]);
  else execFileSync("/usr/bin/ditto", ["-c", "-k", "--keepParent", top, zip]);
  return zip;
}

test("the destination map matches tools/releases/release.py", () => {
  const py = fs.readFileSync(path.join(ROOT, "tools/releases/release.py"), "utf8");
  const pyMap = Object.fromEntries([...py.matchAll(/^\s+"(payload\/[^"]+)": \("([^"]+)", "(\d+)", \d\),$/gm)].map((m) => [m[1], [m[2], m[3]]]));
  assert.deepEqual(
    Object.fromEntries(Object.entries(HUB_FILES).map(([rel, [dest, mode]]) => [rel, [dest, mode]])),
    pyMap,
  );
});

test("the installers' helpers are skipped, as in tools/releases/release.py", () => {
  const py = fs.readFileSync(path.join(ROOT, "tools/releases/release.py"), "utf8");
  const block = py.match(/^HUB_INSTALLER_HELPERS = \{([^}]*)\}/m)[1];
  assert.deepEqual([...HUB_INSTALLER_HELPERS].sort(), [...block.matchAll(/"([^"]+)"/g)].map((m) => m[1]).sort());
  assert.ok(HUB_INSTALLER_HELPERS.size > 0);
  for (const rel of HUB_INSTALLER_HELPERS) assert.equal(HUB_FILES[rel], undefined, `${rel} is never installed`);
});

test("the hub zip's patch inputs are accepted, not treated as unknown, matching tools/releases/release.py", () => {
  const py = fs.readFileSync(path.join(ROOT, "tools/releases/release.py"), "utf8");
  const block = py.match(/^HUB_PATCH_INPUTS = \{([^}]*)\}/m)[1];
  // The desktop app must know the same patch inputs release.py ships in the zip,
  // or unpackHubZip rejects a valid current hub zip with "doesn't know how to
  // install". (This surfaced once the Windows USB root step started completing.)
  assert.deepEqual([...HUB_PATCH_INPUTS].sort(), [...block.matchAll(/"([^"]+)"/g)].map((m) => m[1]).sort());
  assert.ok(HUB_PATCH_INPUTS.size > 0);
  for (const rel of HUB_PATCH_INPUTS) assert.equal(HUB_FILES[rel], undefined, `${rel} is a build input, never installed`);
});

test("another build of the same Dropbear counts as current, as in install_webui.py", () => {
  const py = fs.readFileSync(path.join(ROOT, "install_webui.py"), "utf8");
  const block = py.match(/^DROPBEAR_BUILDS = \{([\s\S]*?)^\}/m)[1];
  const pyBuilds = new Map([...block.matchAll(/"([0-9a-f]{32})": "([^"]+)"/g)].map((m) => [m[1], m[2]]));
  assert.deepEqual([...DROPBEAR_BUILDS].sort(), [...pyBuilds].sort());

  const ours = md5(fs.readFileSync(path.join(ROOT, "payload/bin/dropbearmulti")));
  assert.ok(DROPBEAR_BUILDS.has(ours));
  const twin = [...DROPBEAR_BUILDS.keys()].find((m) => m !== ours && DROPBEAR_BUILDS.get(m) === DROPBEAR_BUILDS.get(ours));
  assert.ok(twin, "another build of our Dropbear version is listed");
  const dropbear = { dest: DROPBEAR_DEST, md5: ours };
  const webui = { dest: HUB_FILES["payload/bin/codex_webui"][0], md5: "a".repeat(32) };
  const names = (current) => changedFiles([dropbear, webui], new Map(current)).map((f) => f.dest);
  // The hub has the other build of our Dropbear (the root tool's, linked): nothing to send.
  assert.deepEqual(names([[dropbear.dest, twin], [webui.dest, webui.md5]]), []);
  // Some other Dropbear, or none: send ours.
  assert.deepEqual(names([[dropbear.dest, "b".repeat(32)], [webui.dest, webui.md5]]), [dropbear.dest]);
  assert.deepEqual(names([[webui.dest, webui.md5]]), [dropbear.dest]);
  // Equivalence is only for Dropbear.
  assert.deepEqual(names([[dropbear.dest, ours], [webui.dest, twin]]), [webui.dest]);
});

test("the hub zip no longer carries Dropbear", async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.5.0"));
    assert.ok(payload.files.every((f) => f.rel !== "payload/bin/dropbearmulti"));
    assert.equal(payload.dropbear, null);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a hub without Dropbear gets it from the release, in memory", async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.5.0"));
    const hub = makeFakeHub(dir);
    fs.rmSync(path.join(hub.hubRoot, "data/codex/bin/dropbearmulti"));
    const urls = [];
    const result = await realUpdateHub({
      payload,
      release: { version: "9.5.0", assets: { dropbearmulti: "https://github.com/schlambos/harmony-hub-control/releases/download/v9.5.0/dropbearmulti" } },
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      pollMs: 10,
      versionProbe: async () => ({ version: "9.5.0" }),
      fetchImpl: async (url) => {
        urls.push(url);
        return { ok: true, status: 200, arrayBuffer: async () => PINNED_DROPBEAR };
      },
      allowUrl: () => true,
    });
    assert.equal(result.ok, true);
    assert.deepEqual(urls, ["https://github.com/schlambos/harmony-hub-control/releases/download/v9.5.0/dropbearmulti"]);
    // It was streamed to the hub's RAM stage and installed there, never saved here.
    assert.match(hub.commands(), /cat > \/var\/volatile\/codex-update-\d+\/files\/payload_bin_dropbearmulti/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a hub that already has our Dropbear downloads nothing", async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.5.0"));
    const hub = makeFakeHub(dir);
    const result = await realUpdateHub({
      payload,
      release: { version: "9.5.0", assets: { dropbearmulti: "https://github.com/schlambos/harmony-hub-control/releases/download/v9.5.0/dropbearmulti" } },
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      pollMs: 10,
      versionProbe: async () => ({ version: "9.5.0" }),
      fetchImpl: () => assert.fail("must not download Dropbear"),
    });
    assert.equal(result.ok, true);
    assert.ok(!hub.commands().includes("files/payload_bin_dropbearmulti"));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a Dropbear that doesn't match the pin is refused", async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.5.0"));
    const hub = makeFakeHub(dir);
    fs.rmSync(path.join(hub.hubRoot, "data/codex/bin/dropbearmulti"));
    await assert.rejects(
      realUpdateHub({
        payload,
        release: { version: "9.5.0", assets: { dropbearmulti: "https://github.com/schlambos/harmony-hub-control/releases/download/v9.5.0/dropbearmulti" } },
        host: "127.0.0.1",
        keyPath: hub.keyPath,
        sshPath: hub.sshPath,
        pollMs: 10,
        versionProbe: async () => ({ version: "9.5.0" }),
        fetchImpl: async () => ({ ok: true, status: 200, arrayBuffer: async () => Buffer.from("tampered") }),
        allowUrl: () => true,
      }),
      new RegExp("SHA-256 mismatch")
    );
    assert.ok(!hub.commands().includes("apply"));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a chosen local Dropbear file is the offline fallback", async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.5.0"));
    const hub = makeFakeHub(dir);
    fs.rmSync(path.join(hub.hubRoot, "data/codex/bin/dropbearmulti"));
    const result = await realUpdateHub({
      payload,
      dropbearBody: PINNED_DROPBEAR,
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      pollMs: 10,
      versionProbe: async () => ({ version: "9.5.0" }),
      fetchImpl: () => assert.fail("must not download when a local file is chosen"),
    });
    assert.equal(result.ok, true);
    assert.match(hub.commands(), /payload_bin_dropbearmulti/);
    await assert.rejects(
      realUpdateHub({
        payload,
        dropbearBody: Buffer.from("wrong build"),
        host: "127.0.0.1",
        keyPath: hub.keyPath,
        sshPath: hub.sshPath,
        pollMs: 10,
        versionProbe: async () => ({ version: "9.5.0" }),
      }),
      new RegExp("SHA-256 mismatch")
    );
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("fetchDropbear only accepts this project's GitHub release asset", async () => {
  const good = "https://github.com/schlambos/harmony-hub-control/releases/download/v9.5.0/dropbearmulti";
  const opts = (url, body = PINNED_DROPBEAR) => ({
    release: { version: "9.5.0", assets: { dropbearmulti: url } },
    fetchImpl: async () => ({ ok: true, status: 200, arrayBuffer: async () => body }),
  });
  assert.equal(sha(await fetchDropbear(opts(good))), DROPBEAR_SHA256);
  for (const url of ["https://cdn.example.com/dropbearmulti", "http://github.com/x/dropbearmulti"]) {
    await assert.rejects(fetchDropbear(opts(url)), /Couldn't download the Dropbear/);
  }
  await assert.rejects(fetchDropbear(opts(good, Buffer.from("tampered"))), /SHA-256 mismatch/);
  await assert.rejects(fetchDropbear({ release: { version: "9.5.0", assets: {} } }), /no Dropbear SSH server/);
});

test("finds the installer's key: newest harmony_owner_* that isn't .pub", () => {
  const home = tmp();
  try {
    assert.equal(findHubKey(home), null);
    fs.mkdirSync(path.join(home, ".ssh"));
    fs.writeFileSync(path.join(home, ".ssh", "harmony_owner_old"), "k");
    fs.utimesSync(path.join(home, ".ssh", "harmony_owner_old"), 1000, 1000);
    fs.writeFileSync(path.join(home, ".ssh", "harmony_owner_ed25519"), "k");
    fs.writeFileSync(path.join(home, ".ssh", "harmony_owner_ed25519.pub"), "k");
    fs.writeFileSync(path.join(home, ".ssh", "id_ed25519"), "k");
    assert.equal(findHubKey(home), path.join(home, ".ssh", "harmony_owner_ed25519"));
  } finally {
    fs.rmSync(home, { recursive: true, force: true });
  }
});

test("each platform uses its own unzip and ssh", () => {
  assert.deepEqual(unzipCommand("/t/a.zip", "/t/out", "darwin"), ["/usr/bin/ditto", ["-x", "-k", "/t/a.zip", "/t/out"]]);
  assert.deepEqual(unzipCommand("/t/a.zip", "/t/out", "linux"), ["/usr/bin/unzip", ["-q", "/t/a.zip", "-d", "/t/out"]]);
  assert.deepEqual(unzipCommand("C:\\t\\a.zip", "C:\\t\\out", "win32", { SystemRoot: "D:\\Windows" }),
    ["D:\\Windows\\System32\\tar.exe", ["-x", "-f", "C:\\t\\a.zip", "-C", "C:\\t\\out"]]);
  assert.equal(defaultSshPath("darwin"), "/usr/bin/ssh");
  assert.equal(defaultSshPath("win32", { SystemRoot: "D:\\Windows" }), "D:\\Windows\\System32\\OpenSSH\\ssh.exe");
  assert.equal(defaultSshPath("win32", {}), "C:\\Windows\\System32\\OpenSSH\\ssh.exe");
});

test("Windows has the OpenSSH client and bsdtar where the app looks for them", { skip: !win }, () => {
  const ssh = execFileSync(defaultSshPath(), ["-V"], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
  assert.ok(fs.existsSync(defaultSshPath()), ssh);
  assert.match(execFileSync(unzipCommand("", "")[0], ["--version"], { encoding: "utf8" }), /bsdtar/);
});

test("reads the payload: every mapped file, md5s, refuses unknown files and a wrong MANIFEST", { skip: !mac && !win && !linux }, async () => {
  const dir = tmp();
  try {
    const files = await readHubPayload(makeHubZip(dir, "9.0.0"), "9.0.0");
    assert.equal(files.length, Object.keys(HUB_FILES).length);
    const webui = files.find((f) => f.dest === "/data/codex/bin/codex_webui");
    assert.equal(webui.md5, md5(Buffer.from("payload/bin/codex_webui 9.0.0\n")));
    assert.equal(files.find((f) => f.dest.endsWith("codexactivity.lua")).reboot, 1);

    fs.rmSync(path.join(dir, "melodious-hub-9.0.0"), { recursive: true });
    const unknown = makeHubZip(dir, "9.0.1", { extra: { "payload/bin/codex_new": Buffer.from("x") } });
    await assert.rejects(readHubPayload(unknown, "9.0.1"), /doesn't know how to install/);
    const bad = makeHubZip(dir, "9.0.2", { badManifest: true });
    await assert.rejects(readHubPayload(bad, "9.0.2"), /MANIFEST\.txt doesn't match/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("reads a hub zip the user chose: version from its folder, helpers skipped, anything else refused", { skip: !mac && !win && !linux }, async () => {
  const dir = tmp();
  try {
    const helper = [...HUB_INSTALLER_HELPERS][0];
    // The file's name says nothing: the version is the folder's.
    const zip = makeHubZip(dir, "9.3.0", { extra: { [helper]: Buffer.from("probe") } });
    const renamed = path.join(dir, "from-my-build.zip");
    fs.renameSync(zip, renamed);
    const { version, files } = await readLocalHubZip(renamed);
    assert.equal(version, "9.3.0");
    assert.equal(files.length, Object.keys(HUB_FILES).length);
    assert.ok(!files.some((f) => f.rel === helper), "the helper is not installed");
    assert.equal((await readHubPayload(renamed, "9.3.0")).length, files.length);

    const other = makeHubZip(dir, "9.3.1", { folder: "something-else" });
    await assert.rejects(readLocalHubZip(other), /isn't a Melodious hub zip/);
    const unknown = makeHubZip(dir, "9.3.2", { extra: { "payload/helpers/other": Buffer.from("x") } });
    await assert.rejects(readLocalHubZip(unknown), /doesn't know how to install/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("reads a local candidate zip and requires its breadcrumb script starting at 2.6.0-rc1", { skip: !mac && !win && !linux }, async () => {
  const dir = tmp();
  const breadcrumb = "payload/scripts/codex_breadcrumb.sh";
  try {
    const candidate = await readLocalHubZip(makeHubZip(dir, "2.6.0-rc1"));
    assert.equal(candidate.version, "2.6.0-rc1");
    const file = candidate.files.find((f) => f.rel === breadcrumb);
    assert.equal(file.dest, "/data/codex/codex_breadcrumb.sh");
    assert.equal(file.mode, "755");
    assert.equal(file.reboot, 1);

    const stable = await readLocalHubZip(makeHubZip(dir, "2.5.0", { omit: [breadcrumb] }));
    assert.ok(!stable.files.some((f) => f.rel === breadcrumb));
    const incomplete = makeHubZip(dir, "2.6.0-rc2", { omit: [breadcrumb] });
    await assert.rejects(readLocalHubZip(incomplete), /missing files .*codex_breadcrumb\.sh/);

    // A candidate fix release is still a candidate: its folder name parses.
    const fix = await readLocalHubZip(makeHubZip(dir, "2.6.0-rc2.1"));
    assert.equal(fix.version, "2.6.0-rc2.1");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("keeps refusing an older hub zip missing required files, with a clear older-than-this-app message", { skip: !mac && !win && !linux }, async () => {
  const dir = tmp();
  try {
    makeHubZip(dir, "2.1.0");
    const top = path.join(dir, "melodious-hub-2.1.0");
    fs.rmSync(path.join(top, "payload/bin/codex_hbus"));
    fs.rmSync(path.join(top, "payload/bin/codex_usbeth"));
    const olderZip = path.join(dir, "melodious-hub-2.1.0-older.zip");
    if (win) execFileSync(unzipCommand(olderZip, dir)[0], ["-a", "-c", "-f", olderZip, "-C", dir, "melodious-hub-2.1.0"]);
    else if (linux) execFileSync("python3", ["-m", "zipfile", "-c", olderZip, top]);
    else execFileSync("/usr/bin/ditto", ["-c", "-k", "--keepParent", top, olderZip]);

    for (const call of [() => readLocalHubZip(olderZip), () => readHubPayload(olderZip, "2.1.0")]) {
      await assert.rejects(call, (err) => {
        assert.match(err.message, /older than this app/i);
        assert.match(err.message, /payload\/bin\/codex_hbus/);
        assert.match(err.message, /payload\/bin\/codex_usbeth/);
        assert.doesNotMatch(err.message, /USB cable/i);
        return true;
      });
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("refuses a hub zip with a link in its payload", { skip: !mac }, async () => {
  const dir = tmp();
  try {
    makeHubZip(dir, "9.4.0");
    const target = path.join(dir, "melodious-hub-9.4.0", "payload/scripts/init.sh");
    fs.rmSync(target);
    fs.symlinkSync("/etc/hosts", target);
    const zip = path.join(dir, "linked.zip");
    execFileSync("/usr/bin/ditto", ["-c", "-k", "--keepParent", path.join(dir, "melodious-hub-9.4.0"), zip]);
    await assert.rejects(readLocalHubZip(zip), /isn't a plain file/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

/** A tiny md5sum stand-in for the fake hubs: `md5fake.cjs <real> <shown> [flip]`. */
function writeMd5Helper(dir) {
  const helper = path.join(dir, "md5fake.cjs");
  fs.writeFileSync(helper, [
    'const c = require("crypto"), f = require("fs");',
    'let d = c.createHash("md5").update(f.readFileSync(process.argv[2])).digest("hex");',
    'if (process.argv[4] === "flip") d = (d[0] === "0" ? "1" : "0") + d.slice(1);',
    'console.log(d + "  " + process.argv[3]);',
    "",
  ].join("\n"));
  return helper;
}

/**
 * The Windows stand-in ssh for makeFakeHub: a hard link to this Node binary,
 * named fake-ssh.exe. Production passes real ssh flags (`-p`, `-i`, …) that
 * Node would reject as its own, so NODE_OPTIONS=--require=<preload> loads
 * the fake before Node parses its command line; the preload reads stdin
 * synchronously, answers the one hub command, and exits — the ssh flags are
 * never parsed. (A .cmd shim would need shell:true, which Node refuses for
 * .bat/.cmd spawns since CVE-2024-27980, and a .sh script is `spawn EFTYPE`
 * on Windows.) It emulates only the status/apply surface makeFakeHub's
 * shell fake has: status answers from hubRoot as hub_update.sh status does,
 * apply records its RESULT line. POSIX keeps the shell fake, which runs the
 * real hub_update.sh status. The preload lives at a stable per-process path
 * (not in the per-test dir, which the test deletes) and ignores any Node
 * launch whose arguments are not ssh-shaped.
 */
function writeWindowsFakeSsh(dir, { hubRoot, realStage, fakeStage, realCacheStage, fakeCacheStage, log, cacheAvail, cacheOta, cacheOtaProbeFails }) {
  const preload = path.join(fs.realpathSync(os.tmpdir()), `melodious-fake-ssh-${process.pid}.cjs`);
  fs.writeFileSync(preload, [
    "'use strict';",
    'if (!process.argv.some((a) => /^root@/.test(a))) return; // not a fake-ssh launch: a plain Node child runs on',
    'const fs = require("fs"), path = require("path"), crypto = require("crypto");',
    "const HUB_ROOT = " + JSON.stringify(hubRoot) + ";",
    "const REAL_STAGE = " + JSON.stringify(realStage) + ";",
    "const FAKE_STAGE = " + JSON.stringify(fakeStage) + ";",
    "const REAL_CACHE = " + JSON.stringify(realCacheStage) + ";",
    "const FAKE_CACHE = " + JSON.stringify(fakeCacheStage) + ";",
    "const LOG = " + JSON.stringify(log) + ";",
    "const CACHE_AVAIL = " + JSON.stringify(cacheAvail) + ";",
    "const CACHE_OTA = " + JSON.stringify(cacheOta) + ";",
    "const CACHE_OTA_FAILS = " + JSON.stringify(cacheOtaProbeFails) + ";",
    'const cmd = process.argv[process.argv.length - 1] || "";',
    "function readStdin() { const chunks = [], buf = Buffer.alloc(65536); for (;;) { let n; try { n = fs.readSync(0, buf, 0, buf.length, null); } catch { break; } if (!n) break; chunks.push(Buffer.from(buf.subarray(0, n))); } return Buffer.concat(chunks); }",
    "const input = readStdin();",
    'try { fs.appendFileSync(LOG, cmd + "\\n"); } catch {}',
    "const out = (s) => { if (s) fs.writeSync(1, s); };",
    "const hubPath = (d) => path.join(HUB_ROOT, ...d.split(\"/\").filter(Boolean));",
    "const isFile = (p) => { try { return fs.statSync(p).isFile(); } catch { return false; } };",
    "const md5File = (p) => crypto.createHash(\"md5\").update(fs.readFileSync(p)).digest(\"hex\");",
    "function statusText(dests) {",
    "  const lines = [];",
    "  for (const d of dests) { const p = hubPath(d);",
    '    if (isFile(p)) lines.push("file " + md5File(p) + " " + d, "file_size " + fs.statSync(p).size + " " + d);',
    '    else lines.push("file absent " + d); }',
    "  let mem = 0;",
    '  try { for (const line of fs.readFileSync(hubPath("/proc/meminfo"), "utf8").split("\\n")) { const m = /^(MemFree|Inactive\\(file\\)|SReclaimable):\\s+(\\d+)/.exec(line); if (m) mem += Number(m[2]); } } catch {}',
    '  let wiring = "ok";',
    '  try { if (!isFile(hubPath("/data/codex/bin/dropbearmulti")) || fs.readlinkSync(hubPath("/data/codex/bin/dropbear")) !== "dropbearmulti" || fs.readlinkSync(hubPath("/data/codex/bin/dropbearkey")) !== "dropbearmulti") wiring = "broken"; } catch { wiring = "broken"; }',
    '  lines.push("memfree_kb " + mem, "wiring " + wiring, "hub_id " + (isFile(hubPath("/data/codex/hub_id")) ? "yes" : "no"));',
    '  if (isFile(hubPath("/etc/melodious-off")) || isFile(hubPath("/data/codex/melodious-off"))) lines.push("melodious off");',
    '  return lines.join("\\n") + "\\n"; }',
    'if (cmd.startsWith("S=/var/volatile/codex-update-")) { fs.mkdirSync(path.join(REAL_STAGE, "files"), { recursive: true }); out(FAKE_STAGE + "\\n"); process.exit(0); }',
    'if (cmd.startsWith("S=/cache/codex-update-")) { fs.mkdirSync(path.join(REAL_CACHE, "files"), { recursive: true }); out(FAKE_CACHE + "\\n"); process.exit(0); }',
    "for (const [fake, real] of [[FAKE_STAGE, REAL_STAGE], [FAKE_CACHE, REAL_CACHE]]) {",
    '  const md5pre = "md5sum " + fake + "/";',
    '  if (cmd.startsWith(md5pre)) { out(md5File(path.join(real, ...cmd.slice(md5pre.length).split("/"))) + "  " + cmd.slice(7) + "\\n"); process.exit(0); }',
    '  const rmpre = "rm -f " + fake + "/";',
    '  if (cmd.startsWith(rmpre)) { try { fs.rmSync(path.join(real, ...cmd.slice(rmpre.length).split("/")), { force: true }); } catch {} process.exit(0); }',
    '  const spre = "sh " + fake + "/hub_update.sh status ";',
    "  if (cmd.startsWith(spre)) { out(statusText(cmd.slice(spre.length).trim().split(/\\s+/).filter(Boolean))); process.exit(0); }",
    '  const ppre = "sh " + fake + "/hub_update.sh preflight ";',
    '  if (cmd.startsWith(ppre)) { out("RESULT ok preflight\\n"); process.exit(0); }',
    '  if (cmd === fake + "/codex_flash_free /cache") {',
    "    if (CACHE_AVAIL === null) process.exit(1);",
    '    out("flash type=0x72b6 total_bytes=5242880 free_bytes=" + CACHE_AVAIL + " avail_bytes=" + CACHE_AVAIL + " path=/cache\\n"); process.exit(0); }',
    '  if (cmd === "mkdir " + fake + "/plugins") { fs.mkdirSync(path.join(real, "plugins"), { recursive: true }); process.exit(0); }',
    '  const catpre = "cat > " + fake + "/";',
    '  if (cmd.startsWith(catpre)) { const dest = path.join(real, ...cmd.slice(catpre.length).split(" ")[0].split("/")); fs.mkdirSync(path.dirname(dest), { recursive: true }); fs.writeFileSync(dest, input); process.exit(0); }',
    '  if (cmd.includes("hub_update.sh apply " + fake)) { fs.mkdirSync(real, { recursive: true }); fs.writeFileSync(path.join(real, "log"), "RESULT ok restarted\\n"); process.exit(0); }',
    '  if (cmd.startsWith("cat " + fake + "/log")) { try { out(fs.readFileSync(path.join(real, "log"), "utf8")); } catch {} process.exit(0); }',
    '  if (cmd.includes("rm -rf " + fake + "; fi")) { fs.rmSync(real, { recursive: true, force: true }); process.exit(0); }',
    "}",
    'if (cmd.startsWith("[ -d /cache ] && [ -x /cache ] || exit 1; for p in /cache/tempOta ")) { if (CACHE_OTA_FAILS) process.exit(1); out(CACHE_OTA.map((p) => "ota=" + p + "\\n").join("")); process.exit(0); }',
    "process.exit(99);",
    "",
  ].join("\n"));
  process.env.NODE_OPTIONS = `--require=${preload}`;
  const sshPath = path.join(dir, "fake-ssh.exe");
  try { fs.linkSync(process.execPath, sshPath); } catch { fs.copyFileSync(process.execPath, sshPath); }
  return sshPath;
}

/** A stand-in ssh: the real hub_update.sh answers `status` from hubRoot; `apply` only records a result. */
function makeFakeHub(dir, { memFreeKb = 16384, cacheAvail = null, cacheType = "0x72b6", cacheOta = [], cacheOtaProbeFails = false, osrelease = null, mtd = null } = {}) {
  const hubRoot = path.join(dir, "hubroot");
  const realStage = path.join(dir, "volatile", "codex-update-1700000000");
  const fakeStage = "/var/volatile/codex-update-1700000000";
  // #453: the same stand-in for a /cache flash stage.
  const realCacheStage = path.join(dir, "cache", "codex-update-1700000000");
  const fakeCacheStage = "/cache/codex-update-1700000000";
  const log = path.join(dir, "ssh.log");
  fs.mkdirSync(path.join(hubRoot, "data/codex"), { recursive: true });
  fs.mkdirSync(path.join(hubRoot, "proc"), { recursive: true });
  fs.writeFileSync(path.join(hubRoot, "data/codex/hub_id"), "1234\n");
  fs.writeFileSync(path.join(hubRoot, "proc/meminfo"), `MemFree: ${memFreeKb} kB\n`);
  if (osrelease !== null) {
    fs.mkdirSync(path.join(hubRoot, "proc/sys/kernel"), { recursive: true });
    fs.writeFileSync(path.join(hubRoot, "proc/sys/kernel/osrelease"), `${osrelease}\n`);
  }
  if (mtd !== null) {
    fs.writeFileSync(path.join(hubRoot, "proc/mtd"), mtd);
  }
  // Intact post-install wiring, as on a hub whose install finished.
  fs.mkdirSync(path.join(hubRoot, "data/codex/bin"), { recursive: true });
  // The pinned build, as an installed Melodious hub has it. Dropbear is no
  // longer in the zip; an update only fetches it when this is not current.
  fs.writeFileSync(path.join(hubRoot, "data/codex/bin/dropbearmulti"), PINNED_DROPBEAR, { mode: 0o755 });
  for (const name of ["dropbear", "dropbearkey"]) {
    fs.symlinkSync("dropbearmulti", path.join(hubRoot, `data/codex/bin/${name}`));
  }
  const md5helper = writeMd5Helper(dir);
  // The POSIX fake runs the app's actual CACHE_OTA_PROBE string under /bin/sh
  // against this fixture /cache (path-substituted), so its exit code is real
  // -- faking it always-0 hid the loop-exits-1 bug that disabled /cache
  // staging on every hub. cacheOtaProbeFails points it at a missing dir.
  const probeCacheDir = cacheOtaProbeFails ? path.join(dir, "probe-cache-missing") : path.join(dir, "probe-cache");
  if (!cacheOtaProbeFails) {
    fs.mkdirSync(probeCacheDir, { recursive: true });
    for (const p of cacheOta) fs.writeFileSync(path.join(probeCacheDir, path.basename(p)), "");
  }
  const sshPath = win
    ? writeWindowsFakeSsh(dir, { hubRoot, realStage, fakeStage, realCacheStage, fakeCacheStage, log, cacheAvail, cacheOta, cacheOtaProbeFails })
    : path.join(dir, "fake-ssh.sh");
  if (!win) fs.writeFileSync(sshPath, [
    "#!/bin/sh",
    "shift $(( $# - 1 ))",
    "cmd=$1",
    `printf '%s\\n' "$cmd" >> "${log}"`,
    "case \"$cmd\" in",
    `  S=/var/volatile/codex-update-*) mkdir -p "${realStage}/files" && echo "${fakeStage}" ;;`,
    `  S=/cache/codex-update-*) mkdir -p "${realCacheStage}/files" && echo "${fakeCacheStage}" ;;`,
    `  "md5sum ${fakeStage}/"*) node "${md5helper}" "${realStage}/\${cmd#md5sum ${fakeStage}/}" "\${cmd#md5sum }" ;;`,
    `  "md5sum ${fakeCacheStage}/"*) node "${md5helper}" "${realCacheStage}/\${cmd#md5sum ${fakeCacheStage}/}" "\${cmd#md5sum }" ;;`,
    `  "rm -f ${fakeStage}/"*) rm -f "${realStage}/\${cmd#rm -f ${fakeStage}/}" ;;`,
    `  "rm -f ${fakeCacheStage}/"*) rm -f "${realCacheStage}/\${cmd#rm -f ${fakeCacheStage}/}" ;;`,
    `  "sh ${fakeStage}/hub_update.sh status "*) HUB_UPDATE_ROOT="${hubRoot}" /bin/sh "${realStage}/hub_update.sh" status \${cmd#* status } ;;`,
    `  "mkdir ${fakeStage}/plugins") mkdir -p "${realStage}/plugins" ;;`,
    `  "mkdir ${fakeCacheStage}/plugins") mkdir -p "${realCacheStage}/plugins" ;;`,
    `  "sh ${fakeCacheStage}/hub_update.sh status "*) HUB_UPDATE_ROOT="${hubRoot}" /bin/sh "${realCacheStage}/hub_update.sh" status \${cmd#* status } ;;`,
    `  "sh ${fakeStage}/hub_update.sh preflight "*) echo "RESULT ok preflight" ;;`,
    `  "sh ${fakeCacheStage}/hub_update.sh preflight "*) echo "RESULT ok preflight" ;;`,
    `  "${fakeStage}/codex_flash_free /cache") ${cacheAvail === null ? "exit 1" : `echo "flash type=${cacheType} total_bytes=5242880 free_bytes=${cacheAvail} avail_bytes=${cacheAvail} path=/cache"`} ;;`,
    `  "[ -d /cache ] && [ -x /cache ] || exit 1; for p in /cache/tempOta "*) eval "$(printf '%s' "$cmd" | sed 's|/cache|${probeCacheDir}|g')" ;;`,
    `  "cat > ${fakeStage}/codex_flash_free"*) cat > "${realStage}/codex_flash_free"; chmod 700 "${realStage}/codex_flash_free" ;;`,
    `  "cat > ${fakeCacheStage}/codex_flash_free"*) cat > "${realCacheStage}/codex_flash_free"; chmod 700 "${realCacheStage}/codex_flash_free" ;;`,
    `  "cat > ${fakeStage}/"*) cat > "${realStage}/\${cmd#cat > ${fakeStage}/}" ;;`,
    `  "cat > ${fakeCacheStage}/"*) cat > "${realCacheStage}/\${cmd#cat > ${fakeCacheStage}/}" ;;`,
    `  *"hub_update.sh apply ${fakeStage}"*) echo "RESULT ok restarted" > "${realStage}/log" ;;`,
    `  "uname -r") cat "${hubRoot}/proc/sys/kernel/osrelease" 2>/dev/null || echo 2.6.31-g89d565c ;;`,
    `  *"hub_update.sh apply ${fakeCacheStage}"*) echo "RESULT ok restarted" > "${realCacheStage}/log" ;;`,
    `  "cat ${fakeStage}/log "*) cat "${realStage}/log" ;;`,
    `  "cat ${fakeCacheStage}/log "*) cat "${realCacheStage}/log" ;;`,
    `  *"rm -rf ${fakeStage}; fi") rm -rf "${realStage}" ;;`,
    `  *"rm -rf ${fakeCacheStage}; fi") rm -rf "${realCacheStage}" ;;`,
    "  *) exit 99 ;;",
    "esac",
  ].join("\n"), { mode: 0o755 });
  const keyPath = path.join(dir, "key");
  fs.writeFileSync(keyPath, "fake-key\n");
  return {
    hubRoot, realStage, realCacheStage, sshPath, keyPath,
    put(files) {
      for (const f of files) {
        fs.mkdirSync(path.dirname(path.join(hubRoot, f.dest)), { recursive: true });
        fs.writeFileSync(path.join(hubRoot, f.dest), f.body);
      }
    },
    commands: () => (fs.existsSync(log) ? fs.readFileSync(log, "utf8") : ""),
  };
}

test("repairs from a chosen zip with no download: nothing to do, a declined change, and a full reinstall", { skip: !mac }, async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.2.0"));
    const total = payload.files.length;
    const hub = makeFakeHub(dir);
    hub.put(payload.files);
    const common = {
      payload,
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10,
      versionProbe: async () => ({ version: "9.2.0" }),
    };

    // The hub has these very files: a repair sends nothing.
    const asked = [];
    const same = await updateHub({ ...common, confirmChange: async (c) => { asked.push(c); return true; } });
    assert.deepEqual({ ok: same.ok, alreadyCurrent: same.alreadyCurrent, total: same.total }, { ok: true, alreadyCurrent: true, total });
    assert.equal(asked.length, 0);
    assert.ok(!hub.commands().includes("/files/"));
    assert.equal(fs.existsSync(hub.realStage), false);

    // One file on the hub differs and the user says no: nothing is sent.
    const webui = payload.files.find((f) => f.dest.endsWith("/codex_webui"));
    fs.writeFileSync(path.join(hub.hubRoot, webui.dest), "something else");
    const declined = await updateHub({ ...common, confirmChange: async (c) => { asked.push(c); return false; } });
    assert.deepEqual({ ok: declined.ok, cancelled: declined.cancelled }, { ok: false, cancelled: true });
    assert.deepEqual(asked.map((c) => [c.differing.map((f) => f.dest), c.total]), [[[webui.dest], total]]);
    assert.ok(!hub.commands().includes("/files/"));
    assert.ok(!hub.commands().includes("apply"));
    assert.equal(fs.existsSync(hub.realStage), false);

    // A repair sends only that file.
    const repaired = await updateHub(common);
    assert.deepEqual({ ok: repaired.ok, replaced: repaired.replaced, version: repaired.version }, { ok: true, replaced: 1, version: "9.2.0" });
    assert.equal(fs.existsSync(hub.realStage), false);
    // The plugin stamp is unchanged, so the hub's first-party plugin packages are not sent.
    assert.ok(!hub.commands().includes("codex-update-1700000000/plugins"), "no plugin package travels with an update that leaves the stamp alone");

    // Reinstall All Files sends every file, byte for byte, codex_webui last.
    hub.put(payload.files);
    const steps = [];
    const sent = [];
    const forced = await updateHub({
      ...common,
      force: true,
      onStep: (s) => {
        steps.push(s);
        if (s.startsWith("Installing")) {
          for (const f of payload.files) assert.ok(fs.readFileSync(path.join(hub.realStage, "files", f.name)).equals(f.body), f.name);
          // A changed stamp sends the first-party plugin packages to the staging folder (RAM), never as plan files.
          for (const p of payload.plugins) {
            assert.ok(fs.readFileSync(path.join(hub.realStage, "plugins", p.name)).equals(p.body), p.name);
            assert.ok(!fs.readFileSync(path.join(hub.realStage, "plan"), "utf8").includes(p.name), `${p.name} is not a plan file`);
          }
          sent.push(...fs.readFileSync(path.join(hub.realStage, "plan"), "utf8").trim().split("\n"));
        }
      },
    });
    assert.deepEqual({ ok: forced.ok, replaced: forced.replaced, total: forced.total }, { ok: true, replaced: total, total });
    assert.equal(sent.length, total);
    assert.match(sent[total - 1], / \/data\/codex\/bin\/codex_webui$/);
    assert.ok(!steps.some((s) => s.startsWith("Downloading")));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("every file current but the Dropbear wiring broken: repair runs apply with an empty plan instead of alreadyCurrent", { skip: !mac }, async () => {
  // The rc2 Hub 1 half-install: all payload files matched the zip, but
  // the wiring step had died after destroying both Dropbear links. A
  // repair that only compares md5s answers "already has this software"
  // forever and never restores SSH.
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.2.0"));
    const hub = makeFakeHub(dir);
    hub.put(payload.files);
    // Break the wiring the way the full flash did: one link gone.
    fs.unlinkSync(path.join(hub.hubRoot, "data/codex/bin/dropbearkey"));
    const asked = [];
    const result = await updateHub({
      payload,
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      confirmChange: async (c) => { asked.push(c); return true; },
      pollMs: 10,
      versionProbe: async () => ({ version: "9.2.0" }),
      onStep: (s) => {
        if (s.startsWith("Installing")) {
          assert.equal(fs.readFileSync(path.join(hub.realStage, "plan"), "utf8"), "", "wiring-only repair sends an empty plan");
        }
      },
    });
    assert.deepEqual({ ok: result.ok, alreadyCurrent: result.alreadyCurrent ?? false, replaced: result.replaced }, { ok: true, alreadyCurrent: false, replaced: 0 });
    assert.deepEqual(asked.map((c) => c.differing), [[]]);
    assert.ok(hub.commands().includes("hub_update.sh apply"), "apply ran to finish the wiring");
    assert.ok(!hub.commands().includes("/files/"), "no file needed sending");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("refuses to update a hub where /etc/melodious-off is set and cleans up staging", { skip: !mac }, async () => {
  const dir = tmp();
  const server = http.createServer();
  try {
    const zip = makeHubZip(dir, "9.1.0");
    const zipBody = fs.readFileSync(zip);
    const sumsBody = `${sha(zipBody)}  melodious-hub-9.1.0.zip\n`;
    server.on("request", (req, res) => {
      if (req.url === "/zip") { res.writeHead(200, { "Content-Length": zipBody.length }); return res.end(zipBody); }
      if (req.url === "/sums") { res.writeHead(200); return res.end(sumsBody); }
      res.writeHead(404); res.end();
    });
    await new Promise((r) => server.listen(0, "127.0.0.1", r));
    const base = `http://127.0.0.1:${server.address().port}`;

    // 1. Direct hub_update.sh check (both /etc/melodious-off and legacy fallback).
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    for (const relMarker of ["etc/melodious-off", "data/codex/melodious-off"]) {
      const fakeRoot = path.join(dir, relMarker.replace(/\//g, "_"));
      fs.mkdirSync(path.join(fakeRoot, "data/codex"), { recursive: true });
      fs.mkdirSync(path.join(fakeRoot, "etc"), { recursive: true });
      fs.mkdirSync(path.join(fakeRoot, "proc"), { recursive: true });
      fs.writeFileSync(path.join(fakeRoot, "data/codex/hub_id"), "1234\n");
      fs.writeFileSync(path.join(fakeRoot, "proc/meminfo"), "MemFree: 16384 kB\n");
      fs.writeFileSync(path.join(fakeRoot, relMarker), "off\n");
      const statusOut = execFileSync("/bin/sh", [script, "status"], {
        env: { ...process.env, HUB_UPDATE_ROOT: fakeRoot },
        encoding: "utf8",
      });
      assert.match(statusOut, /^hub_id yes$/m);
      assert.match(statusOut, /^melodious off$/m);

      const stage = path.join(fakeRoot, "var/volatile/codex-update-1");
      fs.mkdirSync(stage, { recursive: true });
      fs.writeFileSync(path.join(stage, "plan"), "");
      let applyCode = 0;
      try {
        execFileSync("/bin/sh", [script, "apply", stage], {
          env: { ...process.env, HUB_UPDATE_ROOT: fakeRoot },
        });
      } catch (e) {
        applyCode = e.status;
      }
      assert.equal(applyCode, 1);
      const log = fs.readFileSync(path.join(stage, "log"), "utf8");
      assert.match(log, /^RESULT refused Melodious is turned off on this hub\. Run with --turn-on to turn it back on first\.$/m);
    }

    // 2. Full updateHub() refusal over fake SSH running the real hub_update.sh.
    const hubRoot = path.join(dir, "hubroot");
    const stageParent = path.join(dir, "volatile");
    fs.mkdirSync(path.join(hubRoot, "data/codex"), { recursive: true });
    fs.mkdirSync(path.join(hubRoot, "etc"), { recursive: true });
    fs.mkdirSync(path.join(hubRoot, "proc"), { recursive: true });
    fs.mkdirSync(stageParent, { recursive: true });
    fs.writeFileSync(path.join(hubRoot, "data/codex/hub_id"), "1234\n");
    fs.writeFileSync(path.join(hubRoot, "etc/melodious-off"), "off\n");
    fs.writeFileSync(path.join(hubRoot, "proc/meminfo"), "MemFree: 16384 kB\n");

    const sshCommands = path.join(dir, "ssh.log");
    const fakeSsh = path.join(dir, "fake-ssh.sh");
    const fakeStage = "/var/volatile/codex-update-1700000000";
    const realStage = path.join(stageParent, "codex-update-1700000000");
    fs.writeFileSync(fakeSsh, [
      "#!/bin/sh",
      "shift $(( $# - 1 ))",
      "cmd=$1",
      `printf '%s\\n' "$cmd" >> "${sshCommands}"`,
      "case \"$cmd\" in",
      `  S=/var/volatile/codex-update-*) mkdir -p "${realStage}/files" && echo "${fakeStage}" ;;`,
      `  "cat > ${fakeStage}/hub_update.sh") cat > "${realStage}/hub_update.sh" ;;`,
      `  "sh ${fakeStage}/hub_update.sh status "*) HUB_UPDATE_ROOT="${hubRoot}" /bin/sh "${realStage}/hub_update.sh" status ;;`,
      `  *"rm -rf ${fakeStage}; fi") rm -rf "${realStage}" ;;`,
      "  *) exit 99 ;;",
      "esac",
    ].join("\n"), { mode: 0o755 });
    const keyFile = path.join(dir, "key");
    fs.writeFileSync(keyFile, "fake-key\n");

    await assert.rejects(
      updateHub({
        release: {
          version: "9.1.0",
          url: "x",
          assets: { "melodious-hub-9.1.0.zip": `${base}/zip`, "SHA256SUMS.txt": `${base}/sums` },
        },
        host: "127.0.0.1",
        keyPath: keyFile,
        sshPath: fakeSsh,
        allowUrl: (u) => u.startsWith(base),
      }),
      /Melodious is turned off on this hub\. Run with --turn-on to turn it back on first\./,
    );
    assert.equal(fs.existsSync(realStage), false, "staging folder must be cleaned up on refusal");
    const ran = fs.readFileSync(sshCommands, "utf8");
    assert.ok(!ran.includes("apply"), "apply must never run on a turned-off hub");
  } finally {
    server.close();
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub_update.sh cleanup removes dead legacy data and keeps the protected list", { skip: !mac }, () => {
  const dir = tmp();
  try {
    const fakeRoot = path.join(dir, "hubroot");
    const stage = path.join(fakeRoot, "stage");
    const put = (rel, body = "x") => {
      fs.mkdirSync(path.dirname(path.join(fakeRoot, rel)), { recursive: true });
      fs.writeFileSync(path.join(fakeRoot, rel), body);
    };
    put("data/codex/hub_id", "1234\n");
    put("proc/meminfo", "MemFree: 16384 kB\n");
    // Dead data: root-tool stage, old resource generations, incomplete handoff, temps.
    put("data/codexssh_abc123_stage/chunks/0001", "chunk");
    for (let i = 1; i <= 5; i++) put(`data/codex/resource-backups/2026010${i}_000000/DeviceList.json`, "{}");
    put("data/codex-backups/.incomplete-webui-handoff-20260101-000000/part", "p");
    put("data/codex/bin/codex_webui.codex-new", "partial");
    put("data/codex/bin/codex_webui.codex-rb", "partial");
    // Protected: user resources, the running SSH Dropbear, current files.
    put("data/resources/DeviceList.json", "{}");
    put("data/codex/bin/dropbearmulti", "installed dropbear");
    fs.chmodSync(path.join(fakeRoot, "data/codex/bin/dropbearmulti"), 0o755);
    fs.symlinkSync("dropbearmulti", path.join(fakeRoot, "data/codex/bin/dropbear"));
    put("usr/sbin/dropbear", "exec /data/codex/bin/dropbear\n");
    put("data/rootssh/bin/dropbearmulti", "root tool copy");
    fs.mkdirSync(stage, { recursive: true });
    fs.writeFileSync(path.join(stage, "plan"), `${"0".repeat(32)} 755 0 payload_bin_codex_webui /data/codex/bin/codex_webui\n`);
    execFileSync("/bin/sh", [path.join(ROOT, "desktop/src/hub-update/hub_update.sh"), "cleanup", stage], {
      env: { ...process.env, HUB_UPDATE_ROOT: fakeRoot },
      encoding: "utf8",
    });
    const log = fs.readFileSync(path.join(stage, "log"), "utf8");
    assert.match(log, /STEP cleanup removed .*codexssh_abc123_stage/);
    assert.equal(fs.existsSync(path.join(fakeRoot, "data/codexssh_abc123_stage")), false);
    for (let i = 1; i <= 2; i++) assert.equal(fs.existsSync(path.join(fakeRoot, `data/codex/resource-backups/2026010${i}_000000`)), false);
    for (let i = 3; i <= 5; i++) assert.equal(fs.existsSync(path.join(fakeRoot, `data/codex/resource-backups/2026010${i}_000000`)), true);
    assert.equal(fs.existsSync(path.join(fakeRoot, "data/codex-backups/.incomplete-webui-handoff-20260101-000000")), false);
    assert.equal(fs.existsSync(path.join(fakeRoot, "data/codex/bin/codex_webui.codex-new")), false);
    assert.equal(fs.existsSync(path.join(fakeRoot, "data/resources/DeviceList.json")), true);
    assert.equal(fs.existsSync(path.join(fakeRoot, "data/codex/bin/dropbearmulti")), true);
    // The root tool copy goes only when it has no second name (link count 1).
    assert.equal(fs.existsSync(path.join(fakeRoot, "data/rootssh/bin/dropbearmulti")), false);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

/** A stand-in ssh whose `apply` runs the real hub_update.sh against hubRoot, or writes `result` as its log. */
function makeApplyingHub(dir, { memFreeKb, result = null, loseLaunchReply = false, uploadFailTimes = {}, md5CorruptOnce = [], osrelease = null, mtd = null }) {
  const hubRoot = path.join(dir, "hubroot");
  const realStage = path.join(hubRoot, "var/volatile/codex-update-1700000000");
  const fakeStage = "/var/volatile/codex-update-1700000000";
  fs.mkdirSync(path.join(hubRoot, "data/codex"), { recursive: true });
  fs.mkdirSync(path.join(hubRoot, "proc"), { recursive: true });
  fs.writeFileSync(path.join(hubRoot, "data/codex/hub_id"), "1234\n");
  fs.writeFileSync(path.join(hubRoot, "proc/meminfo"), `MemFree: ${memFreeKb} kB\n`);
  if (osrelease !== null) {
    fs.mkdirSync(path.join(hubRoot, "proc/sys/kernel"), { recursive: true });
    fs.writeFileSync(path.join(hubRoot, "proc/sys/kernel/osrelease"), `${osrelease}\n`);
  }
  if (mtd !== null) {
    fs.writeFileSync(path.join(hubRoot, "proc/mtd"), mtd);
  }
  const apply = result
    ? `echo "RESULT ${result}" > "${realStage}/log"`
    : `sed "s#${fakeStage}#${realStage}#" "${realStage}/plan" > "${realStage}/plan.real" && mv "${realStage}/plan.real" "${realStage}/plan"; HUB_UPDATE_ROOT="${hubRoot}" /bin/sh "${realStage}/hub_update.sh" apply "${realStage}" || true`; // the app runs it in the background and reads only its log
  // #456: a flaky link, on cue: uploadFailTimes[name] stalls that many sends
  // of stage/files/<name> (partial file left behind, ssh dies), and
  // md5CorruptOnce lists stage files whose first md5sum answer lies.
  const failsDir = path.join(dir, "uploadfails");
  fs.mkdirSync(failsDir, { recursive: true });
  for (const [name, times] of Object.entries(uploadFailTimes)) fs.writeFileSync(path.join(failsDir, name), `${times}\n`);
  const corruptDir = path.join(dir, "md5corrupt");
  fs.mkdirSync(corruptDir, { recursive: true });
  for (const name of md5CorruptOnce) fs.writeFileSync(path.join(corruptDir, name), "1\n");
  const md5helper = writeMd5Helper(dir);
  const log = path.join(dir, "ssh.log");
  const sshPath = path.join(dir, "fake-ssh.sh");
  fs.writeFileSync(sshPath, [
    "#!/bin/sh",
    "shift $(( $# - 1 ))",
    "cmd=$1",
    `printf '%s\\n' "$cmd" >> "${log}"`,
    "case \"$cmd\" in",
    `  S=/var/volatile/codex-update-*) mkdir -p "${realStage}/files" && echo "${fakeStage}" ;;`,
    `  "sh ${fakeStage}/hub_update.sh status "*) HUB_UPDATE_ROOT="${hubRoot}" /bin/sh "${realStage}/hub_update.sh" status \${cmd#* status } ;;`,
    `  "md5sum ${fakeStage}/"*) rel=\${cmd#md5sum ${fakeStage}/}; marker="${corruptDir}/$(basename "$rel")"; if [ -f "$marker" ]; then rm -f "$marker"; node "${md5helper}" "${realStage}/$rel" "\${cmd#md5sum }" flip; else node "${md5helper}" "${realStage}/$rel" "\${cmd#md5sum }"; fi ;;`,
    `  "rm -f ${fakeStage}/"*) rm -f "${realStage}/\${cmd#rm -f ${fakeStage}/}" ;;`,
    `  "cat > ${fakeStage}/codex_flash_free"*) cat > "${realStage}/codex_flash_free"; chmod 700 "${realStage}/codex_flash_free" ;;`,
    `  "cat > ${fakeStage}/files/"*) rel=\${cmd#cat > ${fakeStage}/files/}; cf="${failsDir}/$rel"; n=$(cat "$cf" 2>/dev/null || echo 0); if [ "$n" -gt 0 ]; then echo $((n-1)) > "$cf"; printf partial > "${realStage}/files/$rel"; echo "ssh: connect to host 127.0.0.1 port 22: Operation timed out" >&2; exit 255; fi; cat > "${realStage}/files/$rel" ;;`,
    `  "cat > ${fakeStage}/"*) cat > "${realStage}/\${cmd#cat > ${fakeStage}/}" ;;`,
    `  *"hub_update.sh apply ${fakeStage}"*) ${loseLaunchReply ? `echo "STEP writing" > "${realStage}/log"; echo "SSH reply lost" >&2; exit 255` : apply} ;;`,
    `  "cat ${fakeStage}/log "*) cat "${realStage}/log" ;;`,
    `  *"rm -rf ${fakeStage}; fi") rm -rf "${realStage}" ;;`,
    "  *) exit 99 ;;",
    "esac",
  ].join("\n"), { mode: 0o755 });
  const keyPath = path.join(dir, "key");
  fs.writeFileSync(keyPath, "fake-key\n");
  return {
    realStage, sshPath, keyPath,
    commands: () => (fs.existsSync(log) ? fs.readFileSync(log, "utf8") : ""),
  };
}

function oneFilePayload() {
  // A destination that is on no test machine, so the memory check needs no file.
  const body = Buffer.from("new codex_webui\n");
  return {
    version: "9.5.0",
    files: [{ rel: "payload/bin/codex_webui", dest: "/melodious-test-absent/codex_webui", mode: "755", reboot: 0, body, md5: md5(body), name: "payload_bin_codex_webui" }],
  };
}

test("a refused or rolled-back update leaves no staging in the hub's RAM; a failed rollback keeps it", { skip: win }, async () => {
  const run = async (dir, hubOpts) => {
    const hub = makeApplyingHub(dir, hubOpts);
    const outcome = await updateHub({
      payload: oneFilePayload(),
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10,
      versionProbe: async () => ({ version: "9.5.0" }),
    }).then(() => null, (err) => err);
    return { hub, err: outcome };
  };
  for (const [label, hubOpts, message, kept] of [
    // #453: the refusal now comes before anything is uploaded, with the numbers.
    ["not enough memory (real hub_update.sh)", { memFreeKb: 1000 }, /can't hold this update/, false],
    ["rolled back", { memFreeKb: 16384, result: "rolled-back The new hub software didn't start, so the hub went back to its previous software." }, /went back to its previous software/, false],
    ["rollback failed", { memFreeKb: 16384, result: "rollback-failed Couldn't restore everything. Staging kept for the installer." }, /Staging kept/, true],
  ]) {
    const dir = tmp();
    try {
      const { hub, err } = await run(dir, hubOpts);
      assert.ok(err, `${label}: rejects`);
      assert.match(err.message, message, label);
      assert.equal(fs.existsSync(hub.realStage), kept, `${label}: staging ${kept ? "kept" : "removed"}`);
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
});

test("hub_update.sh frees its staged files itself when it refuses, keeping plan and log", { skip: win }, () => {
  const dir = tmp();
  try {
    const hubRoot = path.join(dir, "hubroot");
    fs.mkdirSync(path.join(hubRoot, "data/codex"), { recursive: true });
    fs.mkdirSync(path.join(hubRoot, "proc"), { recursive: true });
    fs.writeFileSync(path.join(hubRoot, "data/codex/hub_id"), "1234\n");
    fs.writeFileSync(path.join(hubRoot, "proc/meminfo"), "MemFree: 1000 kB\n");
    const stage = path.join(hubRoot, "var/volatile/codex-update-1");
    const f = oneFilePayload().files[0];
    fs.mkdirSync(path.join(stage, "files"), { recursive: true });
    fs.writeFileSync(path.join(stage, "files", f.name), f.body);
    fs.writeFileSync(path.join(stage, "plan"), `${f.md5} ${f.mode} ${f.reboot} ${f.name} ${f.dest}\n`);
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    assert.throws(() => execFileSync("/bin/sh", [script, "apply", stage], { env: { ...process.env, HUB_UPDATE_ROOT: hubRoot } }));
    assert.match(fs.readFileSync(path.join(stage, "log"), "utf8"), /^RESULT nothing-changed The hub doesn't have enough free memory/m);
    assert.equal(fs.existsSync(path.join(stage, "files")), false, "staged files removed");
    assert.equal(fs.existsSync(path.join(stage, "plan")), true, "plan kept");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub_update.sh refuses staging reached through a symlink or traversal", { skip: win }, () => {
  const dir = tmp();
  try {
    const volatile = path.join(dir, "var/volatile");
    const outside = path.join(dir, "var/outside");
    const stage = path.join(volatile, "codex-update-1");
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    fs.mkdirSync(volatile, { recursive: true });
    fs.mkdirSync(path.join(outside, "files"), { recursive: true });
    fs.writeFileSync(path.join(outside, "files", "keep"), "keep");
    fs.symlinkSync(outside, stage, "dir");
    for (const candidate of [stage, `${volatile}/../outside`]) {
      assert.throws(() => execFileSync("/bin/sh", [script, "apply", candidate], {
        env: { ...process.env, HUB_UPDATE_ROOT: dir }, stdio: "pipe",
      }), { status: 2 });
      assert.equal(fs.readFileSync(path.join(outside, "files", "keep"), "utf8"), "keep");
      assert.equal(fs.existsSync(path.join(outside, "log")), false);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("status sweeps stale update stages but never a live apply's, its own, or a rollback-failed stage", { skip: win }, async () => {
  const dir = tmp();
  let sleeper = null;
  try {
    const fakeRoot = path.join(dir, "hubroot");
    const volatile = path.join(fakeRoot, "var/volatile");
    fs.mkdirSync(path.join(fakeRoot, "data/codex"), { recursive: true });
    fs.mkdirSync(path.join(fakeRoot, "proc"), { recursive: true });
    fs.writeFileSync(path.join(fakeRoot, "data/codex/hub_id"), "1234\n");
    fs.writeFileSync(path.join(fakeRoot, "proc/meminfo"), "MemFree: 16384 kB\n");
    const stage = (name, log = null) => {
      const p = path.join(volatile, `codex-update-${name}`);
      fs.mkdirSync(path.join(p, "files"), { recursive: true });
      fs.writeFileSync(path.join(p, "files", "f"), "staged");
      fs.writeFileSync(path.join(p, "plan"), "x\n");
      if (log !== null) fs.writeFileSync(path.join(p, "log"), log);
      return p;
    };
    const rebootStale = stage("1111", "RESULT ok reboot\n");
    const neverApplied = stage("2222");
    const live = stage("3333"); // no log, but a running apply owns it below
    const crashed = stage("4444", "STEP writing\n");
    const rollbackFailed = stage("5555", "RESULT rollback-failed Staging kept\n");
    const own = stage("6666", "RESULT ok reboot\n");
    const outside = path.join(dir, "outside");
    fs.mkdirSync(path.join(outside, "files"), { recursive: true });
    fs.writeFileSync(path.join(outside, "files", "keep"), "keep");
    fs.symlinkSync(outside, path.join(volatile, "codex-update-7777"), "dir");
    fs.mkdirSync(path.join(volatile, "codex-other"), { recursive: true });
    // A /cache stage a crashed install_webui.py left (Sprint 2 matrix, "half"):
    // swept. A lookalike name is not.
    const cacheLeft = path.join(fakeRoot, "cache/codex-install-0123456789ab");
    fs.mkdirSync(cacheLeft, { recursive: true });
    fs.writeFileSync(path.join(cacheLeft, "rb-00-x"), "old copy");
    const cacheOther = path.join(fakeRoot, "cache/codex-install-NOT.ours");
    fs.mkdirSync(cacheOther, { recursive: true });

    // A live apply for `live`: a shell staying alive with that command line.
    fs.writeFileSync(path.join(live, "hub_update.sh"), "sleep 60\n");
    sleeper = spawn("/bin/sh", [path.join(live, "hub_update.sh"), "apply", live], { stdio: "ignore" });
    for (let i = 0; i < 50; i++) {
      let visible;
      try {
        visible = execFileSync("ps", ["-ax", "-o", "command="], { encoding: "utf8" }).includes(`hub_update.sh apply ${live}`);
      } catch {
        // No ps binary (a minimal Linux container): hub_update.sh reads
        // /proc itself, so just give the sleeper a moment to exec.
        await new Promise((r) => setTimeout(r, 100));
        break;
      }
      if (visible) break;
      await new Promise((r) => setTimeout(r, 20));
    }

    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    fs.copyFileSync(script, path.join(own, "hub_update.sh"));
    const out = execFileSync("/bin/sh", [path.join(own, "hub_update.sh"), "status"], {
      env: { ...process.env, HUB_UPDATE_ROOT: fakeRoot }, encoding: "utf8",
    });
    assert.match(out, /^hub_id yes$/m, "status still answers as before");
    assert.equal(fs.existsSync(rebootStale), false, "the reboot that never came: stage swept");
    assert.equal(fs.existsSync(neverApplied), false, "never applied and unowned: swept");
    assert.equal(fs.existsSync(live), true, "a running apply keeps its stage");
    assert.equal(fs.readFileSync(path.join(live, "files", "f"), "utf8"), "staged");
    assert.equal(fs.existsSync(crashed), true, "no RESULT yet: rollback copies may still be needed");
    assert.equal(fs.existsSync(rollbackFailed), true, "rollback-failed stages stay for the installer");
    assert.equal(fs.existsSync(own), true, "the caller's own stage is never swept");
    assert.equal(fs.readFileSync(path.join(outside, "files", "keep"), "utf8"), "keep", "a symlinked stage is left alone");
    assert.equal(fs.existsSync(path.join(volatile, "codex-other")), true);
    assert.equal(fs.existsSync(cacheLeft), false, "a crashed installer's /cache stage is swept");
    assert.equal(fs.existsSync(cacheOther), true, "only the exact codex-install-<hex> shape");
  } finally {
    sleeper?.kill("SIGKILL");
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a lost SSH launch reply keeps staging that the updater may still be using", { skip: win }, async () => {
  const dir = tmp();
  try {
    const hub = makeApplyingHub(dir, { memFreeKb: 16384, loseLaunchReply: true });
    const payload = oneFilePayload();
    await assert.rejects(updateHub({
      payload,
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
    }), /SSH reply lost/);
    assert.ok(fs.existsSync(path.join(hub.realStage, "plan")));
    assert.deepEqual(fs.readFileSync(path.join(hub.realStage, "files", payload.files[0].name)), payload.files[0].body);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// #456: one stalled file upload used to abort the whole update. Each file is
// now resent (partial removed first, md5 checked after) up to 3 attempts,
// and only a link that keeps dropping stops the update, saying so plainly.
test("a file upload that stalls once is resent and the update continues (#456)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const hub = makeApplyingHub(dir, { memFreeKb: 16384, result: "ok restarted", uploadFailTimes: { payload_bin_codex_webui: 1 } });
    const steps = [];
    const result = await updateHub({
      payload: oneFilePayload(),
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10,
      uploadRetryWaitMs: 10,
      versionProbe: async () => ({ version: "9.5.0" }),
      onStep: (s) => steps.push(s),
    });
    assert.equal(result.ok, true);
    const commands = hub.commands();
    assert.ok(commands.includes("rm -f /var/volatile/codex-update-1700000000/files/payload_bin_codex_webui"), commands);
    assert.equal(commands.split("cat > /var/volatile/codex-update-1700000000/files/payload_bin_codex_webui").length - 1, 2, commands);
    assert.ok(steps.some((s) => /Sent payload_bin_codex_webui \(\d+ bytes in \d+\.\d\d?s\)/.test(s)), steps.join("\n"));
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a file upload that keeps dropping stops after 3 attempts with the plain link message (#456)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const hub = makeApplyingHub(dir, { memFreeKb: 16384, result: "ok restarted", uploadFailTimes: { payload_bin_codex_webui: 3 } });
    const err = await updateHub({
      payload: oneFilePayload(),
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10,
      uploadRetryWaitMs: 10,
      versionProbe: async () => ({ version: "9.5.0" }),
    }).then(() => null, (e) => e);
    assert.ok(err, "rejects");
    assert.match(err.message, /link to the hub keeps dropping/);
    assert.match(err.message, /move the hub closer to the router or use a wired computer/);
    assert.match(err.message, /Nothing changed on the hub/);
    const commands = hub.commands();
    assert.equal(commands.split("cat > /var/volatile/codex-update-1700000000/files/payload_bin_codex_webui").length - 1, 3, commands);
    assert.ok(!commands.includes("hub_update.sh apply"), "apply never ran");
    assert.equal(fs.existsSync(hub.realStage), false, "staging cleaned up");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a staged file whose md5 doesn't match after upload is resent (#456)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const hub = makeApplyingHub(dir, { memFreeKb: 16384, result: "ok restarted", md5CorruptOnce: ["payload_bin_codex_webui"] });
    const result = await updateHub({
      payload: oneFilePayload(),
      host: "127.0.0.1",
      keyPath: hub.keyPath,
      sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10,
      uploadRetryWaitMs: 10,
      versionProbe: async () => ({ version: "9.5.0" }),
    });
    assert.equal(result.ok, true);
    const commands = hub.commands();
    assert.equal(commands.split("cat > /var/volatile/codex-update-1700000000/files/payload_bin_codex_webui").length - 1, 2, commands);
    assert.ok(commands.includes("rm -f /var/volatile/codex-update-1700000000/files/payload_bin_codex_webui"), commands);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub_update.sh refuses before changing files if it cannot make a rollback copy", { skip: win }, () => {
  const dir = tmp();
  try {
    const { realStage } = makeApplyingHub(dir, { memFreeKb: 16384 });
    const hubRoot = path.join(dir, "hubroot");
    const dest = path.join(hubRoot, "data/codex/installed");
    const bin = path.join(dir, "bin");
    fs.mkdirSync(bin);
    fs.mkdirSync(path.join(realStage, "files"), { recursive: true });
    fs.writeFileSync(dest, "old");
    fs.writeFileSync(path.join(realStage, "files", "installed"), "new");
    fs.writeFileSync(path.join(realStage, "plan"), `${md5("new")} 755 0 installed ${dest}\n`);
    fs.writeFileSync(path.join(bin, "cp"), `#!/bin/sh
if [ "$3" = "${realStage}/rb/installed" ]; then exit 1; fi
exec /bin/cp "$@"
`, { mode: 0o755 });
    // If the updater wrongly proceeds, stop it at the install rename so the
    // test never reaches service startup on the test host.
    fs.writeFileSync(path.join(bin, "mv"), `#!/bin/sh
if [ "$2" = "${dest}.codex-new" ]; then exit 1; fi
exec /bin/mv "$@"
`, { mode: 0o755 });
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    assert.throws(() => execFileSync("/bin/sh", [script, "apply", realStage], {
      env: { ...process.env, HUB_UPDATE_ROOT: hubRoot, PATH: `${bin}:${process.env.PATH}` }, stdio: "pipe",
    }), { status: 1 });
    const log = fs.readFileSync(path.join(realStage, "log"), "utf8");
    assert.match(log, /RESULT nothing-changed Couldn't make a safe copy/);
    assert.doesNotMatch(log, /STEP writing/);
    assert.equal(fs.readFileSync(dest, "utf8"), "old");
    assert.equal(fs.existsSync(path.join(realStage, "files")), false);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub_update.sh low-flash: prunes backups, frees the big file, rolls back when its rename fails", { skip: win }, () => {
  // #411: the big file's .codex-new write fails while its old copy exists
  // (stubbed ENOSPC), backups prune to the newest generation, the old copy
  // is freed (tier 2) and the write then succeeds, but the install rename
  // is stubbed to fail, so everything touched rolls back from RAM. The
  // rename stub also keeps the test off the wiring step (absolute hub
  // paths) on the test host; the successful tier-2 install is covered by
  // tools/hub-emu/hub-update-qa.mjs.
  const dir = tmp();
  try {
    const { realStage } = makeApplyingHub(dir, { memFreeKb: 16384 });
    const hubRoot = path.join(dir, "hubroot");
    const dest1 = path.join(hubRoot, "data/codex/bin/small");
    const dest2 = path.join(hubRoot, "data/codex/bin/big");
    const bin = path.join(dir, "bin");
    fs.mkdirSync(bin);
    fs.mkdirSync(path.join(realStage, "files"), { recursive: true });
    fs.mkdirSync(path.dirname(dest1), { recursive: true });
    fs.writeFileSync(dest1, "old-small");
    fs.writeFileSync(dest2, "old-big");
    fs.writeFileSync(path.join(realStage, "files", "small"), "new-small");
    fs.writeFileSync(path.join(realStage, "files", "big"), "new-big");
    fs.writeFileSync(path.join(realStage, "plan"),
      `${md5("new-small")} 755 1 small ${dest1}\n${md5("new-big")} 755 1 big ${dest2}\n`);
    for (let i = 1; i <= 3; i++) {
      const res = path.join(hubRoot, `data/codex/resource-backups/2026010${i}_000000`);
      fs.mkdirSync(res, { recursive: true });
      fs.writeFileSync(path.join(res, "MapList.json"), "{}");
      const ho = path.join(hubRoot, `data/codex-backups/webui-handoff-2026010${i}-000000`);
      fs.mkdirSync(ho, { recursive: true });
      fs.writeFileSync(path.join(ho, "part"), "x");
    }
    fs.writeFileSync(path.join(bin, "cp"), `#!/bin/sh
if [ "$2" = "${dest2}.codex-new" ] && [ -e "${dest2}" ]; then echo "cp: write error: No space left on device" >&2; exit 1; fi
exec /bin/cp "$@"
`, { mode: 0o755 });
    fs.writeFileSync(path.join(bin, "mv"), `#!/bin/sh
if [ "$2" = "${dest2}.codex-new" ]; then exit 1; fi
exec /bin/mv "$@"
`, { mode: 0o755 });
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    assert.throws(() => execFileSync("/bin/sh", [script, "apply", realStage], {
      env: { ...process.env, HUB_UPDATE_ROOT: hubRoot, PATH: `${bin}:${process.env.PATH}` }, stdio: "pipe",
    }), { status: 1 });
    const log = fs.readFileSync(path.join(realStage, "log"), "utf8");
    assert.match(log, /STEP pruning backup generations to the newest one/);
    assert.match(log, new RegExp(`STEP freed ${dest2.replace(/\//g, "\\/")} \\(previous copy in RAM\\)`));
    assert.match(log, /^RESULT rolled-back Couldn't put .* in place/m);
    assert.equal(fs.readFileSync(dest1, "utf8"), "old-small");
    assert.equal(fs.readFileSync(dest2, "utf8"), "old-big");
    assert.equal(fs.existsSync(path.join(hubRoot, "data/codex/resource-backups/20260101_000000")), false);
    assert.equal(fs.existsSync(path.join(hubRoot, "data/codex/resource-backups/20260103_000000/MapList.json")), true);
    assert.equal(fs.existsSync(path.join(hubRoot, "data/codex-backups/webui-handoff-20260101-000000")), false);
    assert.equal(fs.existsSync(path.join(hubRoot, "data/codex-backups/webui-handoff-20260103-000000/part")), true);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub_update.sh sequential install rolls back earlier files when a later write fails", { skip: win }, () => {
  // The second destination's directory is a regular file, so its write
  // fails even after pruning and (dest absent) no tier-2 free is possible:
  // the first file, already installed, is rolled back from RAM.
  const dir = tmp();
  try {
    const { realStage } = makeApplyingHub(dir, { memFreeKb: 16384 });
    const hubRoot = path.join(dir, "hubroot");
    const dest1 = path.join(hubRoot, "data/codex/bin/small");
    fs.mkdirSync(path.join(realStage, "files"), { recursive: true });
    fs.mkdirSync(path.dirname(dest1), { recursive: true });
    fs.writeFileSync(dest1, "old-small");
    fs.writeFileSync(path.join(hubRoot, "data/codex/notadir"), "x");
    const dest2 = path.join(hubRoot, "data/codex/notadir/x");
    fs.writeFileSync(path.join(realStage, "files", "small"), "new-small");
    fs.writeFileSync(path.join(realStage, "files", "big"), "new-big");
    fs.writeFileSync(path.join(realStage, "plan"),
      `${md5("new-small")} 755 1 small ${dest1}\n${md5("new-big")} 755 1 big ${dest2}\n`);
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    assert.throws(() => execFileSync("/bin/sh", [script, "apply", realStage], {
      env: { ...process.env, HUB_UPDATE_ROOT: hubRoot }, stdio: "pipe",
    }), { status: 1 });
    const log = fs.readFileSync(path.join(realStage, "log"), "utf8");
    assert.match(log, /^RESULT rolled-back The hub ran out of flash while writing .*, so it went back to its previous software\. Free space on the hub/m);
    assert.equal(fs.readFileSync(dest1, "utf8"), "old-small");
    assert.equal(fs.existsSync(`${dest1}.codex-new`), false);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// #452: a stage as the app sends it since then, with the flash probe (here a
// stub printing what `avail` holds) and the per-file flash estimates.
function flashStage(dir, { avail, files }) {
  const { realStage } = makeApplyingHub(dir, { memFreeKb: 16384 });
  const hubRoot = path.join(dir, "hubroot");
  fs.mkdirSync(path.join(realStage, "files"), { recursive: true });
  fs.mkdirSync(path.join(hubRoot, "data/codex/bin"), { recursive: true });
  const plan = [];
  const flash = [];
  for (const f of files) {
    f.dest = path.join(hubRoot, "data/codex/bin", f.name);
    fs.writeFileSync(f.dest, `old-${f.name}`);
    fs.writeFileSync(path.join(realStage, "files", f.name), `new-${f.name}`);
    plan.push(`${md5(`new-${f.name}`)} 755 1 ${f.name} ${f.dest}`);
    flash.push(`${f.name} ${f.flash}`);
  }
  fs.writeFileSync(path.join(realStage, "plan"), plan.join("\n") + "\n");
  fs.writeFileSync(path.join(realStage, "flash"), flash.join("\n") + "\n");
  fs.writeFileSync(path.join(realStage, "avail"), `${avail}\n`);
  fs.writeFileSync(path.join(realStage, "codex_flash_free"), `#!/bin/sh
echo "flash type=0xf15f083d total_bytes=5242880 free_bytes=$(cat "${realStage}/avail") avail_bytes=$(cat "${realStage}/avail") path=$1"
`, { mode: 0o700 });
  return { realStage, hubRoot };
}

test("hub_update.sh measures free flash before each file and frees the old copy first when the new one won't fit beside it (#452)", { skip: win }, () => {
  // codexactivity.lua's numbers: 139,568 bytes on flash, 200,000 reported
  // free. rc2 wrote the new copy beside the old one and ran out of flash.
  // Now the step measures, sees 200,000 < 139,568 + margin, and never
  // attempts that write: the old copy is freed first. The small file
  // before it fits and is written beside its old copy as usual. (The
  // rename stub ends the run before the wiring step, which uses absolute
  // hub paths; the finished install is the Hub 1 run.)
  const dir = tmp();
  try {
    const files = [{ name: "small", flash: 3368 }, { name: "big", flash: 139568 }];
    const { realStage, hubRoot } = flashStage(dir, { avail: 200000, files });
    const [small, big] = files;
    const bin = path.join(dir, "bin");
    fs.mkdirSync(bin);
    fs.writeFileSync(path.join(bin, "cp"), `#!/bin/sh
if [ "$2" = "${big.dest}.codex-new" ] && [ -e "${big.dest}" ]; then echo beside >> "${dir}/wrote-beside"; fi
exec /bin/cp "$@"
`, { mode: 0o755 });
    fs.writeFileSync(path.join(bin, "mv"), `#!/bin/sh
if [ "$2" = "${big.dest}.codex-new" ]; then exit 1; fi
exec /bin/mv "$@"
`, { mode: 0o755 });
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    assert.throws(() => execFileSync("/bin/sh", [script, "apply", realStage], {
      env: { ...process.env, HUB_UPDATE_ROOT: hubRoot, HUB_FLASH_SETTLE: "0", PATH: `${bin}:${process.env.PATH}` }, stdio: "pipe",
    }), { status: 1 });
    const log = fs.readFileSync(path.join(realStage, "log"), "utf8");
    assert.ok(log.includes(`FLASH ${small.dest} free=200000 need=${3368 + 131072 + 336} tier=1`), log);
    assert.ok(log.includes(`FLASH ${big.dest} free=200000 need=${139568 + 131072 + 13956} tier=2`), log);
    assert.ok(log.includes(`STEP freed ${big.dest} (previous copy in RAM)`), log);
    assert.equal(fs.existsSync(path.join(dir, "wrote-beside")), false, "the new copy was written beside the old one");
    assert.doesNotMatch(log, /STEP pruning/);
    assert.match(log, /^RESULT rolled-back Couldn't put .* in place/m);
    assert.equal(fs.readFileSync(small.dest, "utf8"), "old-small");
    assert.equal(fs.readFileSync(big.dest, "utf8"), "old-big");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub_update.sh refuses before writing anything when the update can't fit even with old copies freed first, and says how short (#452)", { skip: win }, () => {
  const dir = tmp();
  try {
    const files = [{ name: "big", flash: 139568 }];
    const { realStage, hubRoot } = flashStage(dir, { avail: 100000, files });
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    assert.throws(() => execFileSync("/bin/sh", [script, "apply", realStage], {
      env: { ...process.env, HUB_UPDATE_ROOT: hubRoot, HUB_FLASH_SETTLE: "0" }, stdio: "pipe",
    }), { status: 1 });
    const log = fs.readFileSync(path.join(realStage, "log"), "utf8");
    // Same size as the old copy, so the need is the margin alone:
    // 131,072 + 10% of 139,568 = 145,028; 45,028 short of 100,000.
    assert.match(log, /^RESULT nothing-changed The hub doesn't have enough free flash for this update: it is about 44 KB short \(97 KB free\), even with older backup generations removed\..* Nothing changed\.$/m);
    assert.doesNotMatch(log, /STEP backing up|STEP installing/);
    assert.equal(fs.readFileSync(files[0].dest, "utf8"), "old-big");
    assert.equal(fs.existsSync(`${files[0].dest}.codex-new`), false);
    assert.equal(fs.existsSync(path.join(realStage, "rb")), false);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub_update.sh refuses before writing anything when the flash probe it was sent gives no answer", { skip: win }, () => {
  // rc3 virtual test, finding 4: "couldn't measure" used to fall through to
  // write-and-see. A probe that was sent and stays silent is not a
  // measurement: refuse, say so, change nothing.
  const dir = tmp();
  try {
    const files = [{ name: "big", flash: 139568 }];
    const { realStage, hubRoot } = flashStage(dir, { avail: 4000000, files });
    fs.writeFileSync(path.join(realStage, "codex_flash_free"), "#!/bin/sh\nexit 1\n", { mode: 0o700 });
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    assert.throws(() => execFileSync("/bin/sh", [script, "apply", realStage], {
      env: { ...process.env, HUB_UPDATE_ROOT: hubRoot, HUB_FLASH_SETTLE: "0" }, stdio: "pipe",
    }), { status: 1 });
    const log = fs.readFileSync(path.join(realStage, "log"), "utf8");
    assert.match(log, /^RESULT nothing-changed The hub's free flash couldn't be measured.* Nothing changed\.$/m);
    assert.doesNotMatch(log, /STEP backing up|STEP installing/);
    assert.equal(fs.readFileSync(files[0].dest, "utf8"), "old-big");
    assert.equal(fs.existsSync(path.join(realStage, "files")), false, "staged files released");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("hub_update.sh drops its staged files and rollback copies before it reboots (#338 follow-up)", { skip: win }, () => {
  // If the reboot silently fails, nothing would ever free that RAM. The
  // files are installed by then, so the copies are not needed any more.
  const dir = tmp();
  try {
    const { realStage } = makeApplyingHub(dir, { memFreeKb: 16384 });
    const hubRoot = path.join(dir, "hubroot");
    const dest = path.join(hubRoot, "data/codex/plugin.lua");
    fs.mkdirSync(path.join(realStage, "files"), { recursive: true });
    fs.writeFileSync(dest, "old");
    fs.writeFileSync(path.join(realStage, "files", "p"), "new");
    fs.writeFileSync(path.join(realStage, "plan"), `${md5("new")} 644 1 p ${dest}\n`);
    // A reboot that does nothing: the script must not depend on it.
    const bin = path.join(dir, "bin");
    fs.mkdirSync(bin);
    for (const name of ["reboot", "sleep"]) fs.writeFileSync(path.join(bin, name), "#!/bin/sh\nexit 0\n", { mode: 0o755 });
    const script = path.join(ROOT, "desktop/src/hub-update/hub_update.sh");
    execFileSync("/bin/sh", [script, "apply", realStage], {
      env: { ...process.env, HUB_UPDATE_ROOT: hubRoot, PATH: `${bin}:${process.env.PATH}` }, stdio: "pipe",
    });
    const log = fs.readFileSync(path.join(realStage, "log"), "utf8");
    assert.match(log, /^RESULT ok reboot$/m);
    assert.equal(fs.readFileSync(dest, "utf8"), "new");
    assert.equal(fs.existsSync(path.join(realStage, "files")), false, "staged files freed before the reboot");
    assert.equal(fs.existsSync(path.join(realStage, "rb")), false, "rollback copies freed before the reboot");
    assert.equal(fs.existsSync(path.join(realStage, "log")), true, "the log stays for the app");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("the app's flash estimate is the installer's (install_webui.py flash_estimate)", () => {
  // 40-byte directory entry + name, then one 68-byte node header per 4 KiB
  // page holding the smaller of the page and its zlib level-3 stream.
  assert.equal(flashEstimate(Buffer.alloc(0), "x.codex-new"), 52);
  const zeros = flashEstimate(Buffer.alloc(8192), "x.codex-new");
  assert.equal(zeros, 52 + 2 * ((68 + zlib.deflateSync(Buffer.alloc(4096), { level: 3 }).length + 3) & ~3));
  const noise = crypto.randomBytes(4096);
  assert.equal(flashEstimate(noise, "x.codex-new"), 52 + 68 + 4096);
});

// End to end against tools/hub-emu with Dropbear on 127.0.0.1:2222 and a test
// key (see the Auto-Update notes). Off by default.
test("updates hub-emu over SSH, then finds nothing left to do", { skip: !process.env.HUB_EMU_SSH }, async () => {
  const zipPath = process.env.HUB_ZIP;
  const version = process.env.HUB_ZIP_VERSION;
  const body = fs.readFileSync(zipPath);
  const name = `melodious-hub-${version}.zip`;
  const server = http.createServer((req, res) => {
    if (req.url === "/zip") { res.writeHead(200, { "Content-Length": body.length }); return res.end(body); }
    if (req.url === "/sums") { res.writeHead(200); return res.end(`${sha(body)}  ${name}\n`); }
    res.writeHead(404); res.end();
  });
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const base = `http://127.0.0.1:${server.address().port}`;
  const known = path.join(tmp(), "known_hosts");
  const common = {
    release: { version, url: "x", assets: { [name]: `${base}/zip`, "SHA256SUMS.txt": `${base}/sums` } },
    host: "127.0.0.1", httpPort: 8788, sshPort: 2222, knownHosts: known,
    keyPath: process.env.HUB_EMU_KEY, allowUrl: (u) => u.startsWith(base), pollMs: 500, rebootWaitMs: 1000,
  };
  try {
    const steps = [];
    const first = await updateHub({ ...common, onStep: (s) => steps.push(s) });
    console.log(steps.join("\n"), "\n", first);
    assert.equal(first.ok, true);
    assert.equal(first.rebooted, true, "boot scripts and plugins changed, so the hub restarts");
    const second = await updateHub(common);
    assert.equal(second.alreadyCurrent, true);
  } finally {
    server.close();
  }
});

// #453: a 32 MB hub can't hold the staged files and the rollback copies in
// RAM. The app must measure RAM and choose where to stage BEFORE it sends a
// single file (the old order uploaded first, which is how a hub running out
// of memory lost the SSH connection mid-upload, #456).

test("placement: RAM first, then /cache flash, then batches, then a refusal", () => {
  const file = (name, bytes, dest) => ({ name, dest, body: Buffer.alloc(bytes, 1), md5: md5(Buffer.alloc(bytes, 1)) });
  const estimates = new Map();
  const sizes = new Map();
  const ctx = { memfreeBytes: 8 * 1024 * 1024, cacheAvail: 4_000_000, estimates, sizes };
  const one = [file("a", 300_000, "/data/codex/a")];
  estimates.set("/data/codex/a", 150_000);
  sizes.set("/data/codex/a", 100_000);
  const placementFor = (files, c) => planBatches(files, c)?.[0]?.where ?? null;
  assert.equal(placementFor(one, ctx), "ram");

  // @clemon79's hub: about 5.5 MB of RAM free against 2.55 MB of rollback
  // copies plus the 4 MiB margin, so RAM is short and /cache flash takes it.
  const tight = { ...ctx, memfreeBytes: 4_000_000 };
  assert.equal(placementFor(one, tight), "cache", "RAM is short, so /cache flash takes it");

  // Below the flash-stage RAM floor /cache is not offered either (rc4
  // hub-VM gate: hub_update.sh would refuse after the upload).
  const tooLittleRam = { ...ctx, memfreeBytes: 900 * 1024 };
  assert.equal(placementFor(one, tooLittleRam), null, "below the 1 MiB flash-stage floor, /cache flash is not placed");

  // Nothing fits anywhere: no placement at all, and no batch either.
  const none = { ...ctx, memfreeBytes: 1_000_000, cacheAvail: 10_000 };
  assert.equal(placementFor(one, none), null);
  assert.equal(planBatches(one, none), null);

  // Too small for everything at once, big enough in batches.
  const many = [file("a", 300_000, "/data/codex/a"), file("b", 300_000, "/data/codex/b"), file("c", 300_000, "/data/codex/c")];
  for (const f of many) { estimates.set(f.dest, 150_000); sizes.set(f.dest, 100_000); }
  const batches = planBatches(many, { ...ctx, memfreeBytes: 5_200_000, cacheAvail: 600_000 });
  assert.ok(batches && batches.length > 1, `expected several batches, got ${JSON.stringify(batches?.map((b) => b.files.length))}`);
  assert.equal(batches.flatMap((b) => b.files).length, 3, "every file is in exactly one batch");
});

test("a RAM-short hub stages the update on /cache flash, not in RAM (#453)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.3.0", { extra: { [FLASH_PROBE]: Buffer.from("probe\n") } }));
    const hub = makeFakeHub(dir, { memFreeKb: 2000, cacheAvail: 4_000_000 });
    const result = await updateHub({
      payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10, versionProbe: async () => ({ version: "9.3.0" }),
    });
    assert.equal(result.ok, true);
    const commands = hub.commands();
    assert.ok(commands.includes("S=/cache/codex-update-"), "a /cache staging folder was created");
    assert.ok(commands.includes("/cache/codex-update-1700000000/files/"), "the files went to /cache, not to /var/volatile");
    assert.ok(!commands.includes("/var/volatile/codex-update-1700000000/files/"), "nothing was staged in RAM");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("below the flash-stage RAM floor the app refuses before uploading (rc4 hub-VM gate)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.3.1", { extra: { [FLASH_PROBE]: Buffer.from("probe\n") } }));
    const hub = makeFakeHub(dir, { memFreeKb: 900, cacheAvail: 4_000_000 });
    const err = await updateHub({
      payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10, versionProbe: async () => ({ version: "9.3.1" }),
    }).then(() => null, (e) => e);
    assert.ok(err, "rejects");
    assert.match(err.message, /900 kB free, 1024 kB needed/);
    assert.ok(!hub.commands().includes("S=/cache/codex-update-"), "no /cache staging folder was created");
    assert.ok(!hub.commands().includes("codex-update-1700000000/files/"), "no file was uploaded");
    assert.ok(!hub.commands().includes("hub_update.sh apply"), "nothing was installed");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("/cache staging is refused while a Logitech firmware download is staged there (#460)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.3.2", { extra: { [FLASH_PROBE]: Buffer.from("probe\n") } }));
    const hub = makeFakeHub(dir, { memFreeKb: 2000, cacheAvail: 4_000_000, cacheOta: ["/cache/tempOta4.15.600.zip"] });
    const err = await updateHub({
      payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10, versionProbe: async () => ({ version: "9.3.2" }),
    }).then(() => null, (e) => e);
    assert.ok(err, "rejects");
    assert.match(err.message, /can't hold this update/);
    assert.match(err.message, /Logitech firmware update is staged there/);
    assert.ok(!hub.commands().includes("S=/cache/codex-update-"), "no /cache staging folder was created");
    assert.ok(!hub.commands().includes("hub_update.sh apply"), "nothing was installed");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("/cache staging is refused when its update probe cannot answer (#460)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.3.3", { extra: { [FLASH_PROBE]: Buffer.from("probe\n") } }));
    const hub = makeFakeHub(dir, { memFreeKb: 2000, cacheAvail: 4_000_000, cacheOtaProbeFails: true });
    const err = await updateHub({
      payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10, versionProbe: async () => ({ version: "9.3.3" }),
    }).then(() => null, (e) => e);
    assert.ok(err, "rejects");
    assert.match(err.message, /the \/cache update check didn't answer/);
    assert.ok(!hub.commands().includes("S=/cache/codex-update-"), "no /cache staging folder was created");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("/cache staging leaves stock's 1 MiB reserve free (#460)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.3.4", { extra: { [FLASH_PROBE]: Buffer.from("probe\n") } }));
    // The payload's one changed file needs little /cache, but 1 MiB must stay
    // free for stock's crash logs and firmware download.
    const hub = makeFakeHub(dir, { memFreeKb: 2000, cacheAvail: 1024 * 1024 - 1 });
    const err = await updateHub({
      payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10, versionProbe: async () => ({ version: "9.3.4" }),
    }).then(() => null, (e) => e);
    assert.ok(err, "rejects");
    assert.match(err.message, /at least 1048576 stay/);
    assert.ok(!hub.commands().includes("S=/cache/codex-update-"), "no /cache staging folder was created");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("a hub that can hold the update nowhere is refused before anything is uploaded (#453, #456)", { skip: win }, async () => {
  const dir = tmp();
  try {
    const payload = await readLocalHubZip(makeHubZip(dir, "9.3.1", { extra: { [FLASH_PROBE]: Buffer.from("probe\n") } }));
    const hub = makeFakeHub(dir, { memFreeKb: 2000, cacheAvail: 10_000 });
    const err = await updateHub({
      payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10, versionProbe: async () => ({ version: "9.3.1" }),
    }).then(() => null, (e) => e);
    assert.ok(err, "rejects");
    assert.match(err.message, /can't hold this update/);
    assert.ok(!hub.commands().includes("/files/"), "no file was uploaded into the hub's RAM");
    assert.ok(!hub.commands().includes("hub_update.sh apply"), "nothing was installed");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// #460: the hub installed and verified the update, then rebooted, and the
// app reported "The hub didn't finish the update in 6 minutes" because the
// RAM staging log was gone before its poll read RESULT. The app must now
// finish the story: the persistent result hub_update.sh writes to /data, and
// the files themselves after the hub is back. "Updated" only when they match.

test("hub_update.sh writes its reboot result to /data before rebooting", { skip: win }, () => {
  const script = fs.readFileSync(path.join(ROOT, "desktop/src/hub-update/hub_update.sh"), "utf8");
  const body = /  RESULT_FILE=.*\n(?:.*\n)*?  result\(\) \{[\s\S]*?\n  \}/.exec(script)?.[0];
  assert.ok(body, "the result file and result() are in the script");
  const dir = tmp();
  try {
    const hubRoot = path.join(dir, "hubroot");
    fs.mkdirSync(path.join(hubRoot, "data/codex"), { recursive: true });
    const stage = path.join(hubRoot, "var/volatile/codex-update-1700000000");
    fs.mkdirSync(stage, { recursive: true });
    const run = (args) => execFileSync("/bin/sh", ["-c",
      `set -u\nS=${stage}\nR=${hubRoot}\nLOG=${stage}/log\nPLAN=${stage}/plan\n${body}\nresult ${args}\n`,
    ], { encoding: "utf8" });
    run("ok reboot");
    assert.equal(fs.readFileSync(path.join(hubRoot, "data/codex/.hub-update-result"), "utf8"),
      "RESULT ok reboot\nstage codex-update-1700000000\n");
    fs.rmSync(path.join(hubRoot, "data/codex/.hub-update-result"));
    run("ok restarted");
    assert.equal(fs.existsSync(path.join(hubRoot, "data/codex/.hub-update-result")), false,
      "only a reboot result needs to outlive the RAM staging");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

/**
 * A stand-in ssh for the reboot case: apply writes `installed` at the one
 * destination and removes the RAM staging (the reboot), and the post-reboot
 * `status` answers from hubRoot. `persistent` writes the /data result the
 * fixed hub script writes before rebooting.
 */
function makeRebootingHub(dir, { installed, persistent }) {
  const hubRoot = path.join(dir, "hubroot");
  const realStage = path.join(dir, "volatile", "codex-update-1700000000");
  const fakeStage = "/var/volatile/codex-update-1700000000";
  const dest = "/data/codex/bin/testfile";
  const log = path.join(dir, "ssh.log");
  fs.mkdirSync(path.join(hubRoot, "data/codex/bin"), { recursive: true });
  fs.mkdirSync(path.join(hubRoot, "proc"), { recursive: true });
  fs.writeFileSync(path.join(hubRoot, "data/codex/hub_id"), "1234\n");
  fs.writeFileSync(path.join(hubRoot, "proc/meminfo"), "MemFree: 16384 kB\n");
  // The pinned build, as an installed Melodious hub has it. Dropbear is no
  // longer in the zip; an update only fetches it when this is not current.
  fs.writeFileSync(path.join(hubRoot, "data/codex/bin/dropbearmulti"), PINNED_DROPBEAR, { mode: 0o755 });
  for (const name of ["dropbear", "dropbearkey"]) {
    fs.symlinkSync("dropbearmulti", path.join(hubRoot, `data/codex/bin/${name}`));
  }
  fs.writeFileSync(path.join(hubRoot, "data/codex/bin/testfile"), "old\n");
  const md5helper = writeMd5Helper(dir);
  const sshPath = path.join(dir, "fake-ssh.sh");
  fs.writeFileSync(sshPath, [
    "#!/bin/sh",
    "shift $(( $# - 1 ))",
    "cmd=$1",
    `printf '%s\\n' "$cmd" >> "${log}"`,
    "case \"$cmd\" in",
    `  S=/var/volatile/codex-update-*) mkdir -p "${realStage}/files" && echo "${fakeStage}" ;;`,
    `  "sh ${fakeStage}/hub_update.sh status "*) HUB_UPDATE_ROOT="${hubRoot}" /bin/sh "${realStage}/hub_update.sh" status \${cmd#* status } ;;`,
    `  "md5sum ${fakeStage}/"*) node "${md5helper}" "${realStage}/\${cmd#md5sum ${fakeStage}/}" "\${cmd#md5sum }" ;;`,
    `  "rm -f ${fakeStage}/"*) rm -f "${realStage}/\${cmd#rm -f ${fakeStage}/}" ;;`,
    `  "cat > ${fakeStage}/"*) mkdir -p "${realStage}"; cat > "${realStage}/\${cmd#cat > ${fakeStage}/}" ;;`,
    `  *"hub_update.sh apply ${fakeStage}"*)`,
    `     printf '%s' "${installed}" > "${hubRoot}${dest}"`,
    persistent
      ? `     printf 'RESULT ok reboot\\nstage ${fakeStage.slice(fakeStage.lastIndexOf("/") + 1)}\\n' > "${hubRoot}/data/codex/.hub-update-result"`
      : `     rm -f "${hubRoot}/data/codex/.hub-update-result"`,
    `     rm -rf "${realStage}" ;;`,
    `  *"cat ${fakeStage}/log"*)`,
    `     echo "@@codex-update-result@@"`,
    `     cat "${hubRoot}/data/codex/.hub-update-result" 2>/dev/null || true`,
    `     echo "@@codex-update-stage-gone@@" ;;`,
    `  *"rm -rf ${fakeStage}; fi") rm -rf "${realStage}" ;;`,
    "  *) exit 99 ;;",
    "esac",
  ].join("\n"), { mode: 0o755 });
  const keyPath = path.join(dir, "key");
  fs.writeFileSync(keyPath, "fake-key\n");
  return { hubRoot, dest, sshPath, keyPath };
}

async function runRebootCase(dir, hub) {
  const body = Buffer.from("new payload\n");
  const payload = {
    version: "9.5.0",
    files: [{ rel: "payload/bin/testfile", dest: hub.dest, mode: "755", reboot: 1, body, md5: md5(body), name: "testfile" }],
  };
  return updateHub({
    payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
    fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
    pollMs: 10, rebootWaitMs: 10, versionProbe: async () => ({ version: "9.5.0" }),
  }).then((result) => ({ result }), (err) => ({ err }));
}

test("the RAM log is gone after the reboot, the files match: the app reports success", { skip: win }, async () => {
  const dir = tmp();
  try {
    const hub = makeRebootingHub(dir, { installed: "new payload\n", persistent: true });
    const { result, err } = await runRebootCase(dir, hub);
    assert.equal(err, undefined);
    assert.deepEqual({ ok: result.ok, rebooted: result.rebooted, version: result.version },
      { ok: true, rebooted: true, version: "9.5.0" });
    assert.match(result.message, /The hub was updated and restarted/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("the RAM log and the /data result are both gone, the files match: still success, verified after the reboot", { skip: win }, async () => {
  const dir = tmp();
  try {
    const hub = makeRebootingHub(dir, { installed: "new payload\n", persistent: false });
    const { result, err } = await runRebootCase(dir, hub);
    assert.equal(err, undefined);
    assert.deepEqual({ ok: result.ok, rebooted: result.rebooted }, { ok: true, rebooted: true });
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("the log is gone after the reboot and the files don't match: the app never reports success", { skip: win }, async () => {
  const dir = tmp();
  try {
    // The persistent result says the install reached its reboot, but the
    // file on the hub is not the payload: the app must not trust the result.
    const hub = makeRebootingHub(dir, { installed: "something else\n", persistent: true });
    const { result, err } = await runRebootCase(dir, hub);
    assert.equal(result, undefined);
    assert.ok(err, "rejects");
    assert.match(err.message, /don't match the update/);
    assert.doesNotMatch(err.message, /The hub was updated/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("/cache staging is skipped on Linux 6.18 / Layout R and non-JFFS2 /cache", { skip: win }, async () => {
  for (const label of ["kernel6", "layout-r", "tmpfs-type"]) {
    const dir = tmp();
    try {
      const payload = await readLocalHubZip(makeHubZip(dir, "9.3.5", { extra: { [FLASH_PROBE]: Buffer.from("probe\n") } }));
      const opts = label === "kernel6"
        ? { memFreeKb: 1000, cacheAvail: 8_388_608, cacheType: "0x1021994", osrelease: "6.18.65" }
        : label === "layout-r"
          ? { memFreeKb: 1000, cacheAvail: 8_388_608, mtd: 'mtd5: 004a0000 00010000 "store"\n' }
          : { memFreeKb: 1000, cacheAvail: 8_388_608, cacheType: "0x1021994" };
      const hub = makeFakeHub(dir, opts);
      const err = await updateHub({
        payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
        fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
        pollMs: 10, versionProbe: async () => ({ version: "9.3.5" }),
      }).then(() => null, (e) => e);
      assert.ok(err, `${label} refuses instead of /cache staging`);
      assert.ok(!hub.commands().includes("S=/cache/codex-update-"), `${label} must not create /cache stage`);
      if (label !== "tmpfs-type") {
        assert.match(err.message, /Linux 6\.18 \/ Layout R/);
      } else {
        assert.match(err.message, /0x1021994, not JFFS2 flash/);
      }
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
});

test("a Linux 6.18 hub does not get the 2.6.31 USB Ethernet modules; a 2.x hub does", { skip: win }, async () => {
  for (const [label, osrelease, wantsModules] of [["2.x", null, true], ["6.18", "6.18.65", false]]) {
    const dir = tmp();
    try {
      const payload = await readLocalHubZip(makeHubZip(dir, "9.5.0"));
      const hub = makeFakeHub(dir, { osrelease });
      const result = await updateHub({
        payload, host: "127.0.0.1", keyPath: hub.keyPath, sshPath: hub.sshPath,
        fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
        pollMs: 10, versionProbe: async () => ({ version: "9.5.0" }),
      });
      assert.equal(result.ok, true);
      const sent = /\/files\/payload_modules_usb-net_/.test(hub.commands());
      assert.equal(sent, wantsModules, `${label}: the modules were ${sent ? "sent" : "not sent"}`);
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
});

test("multi-batch update runs whole-update flash preflight before batch 1 and refuses cleanly without touching batch 1", { skip: win }, async () => {
  const dir = tmp();
  try {
    // Two large files so capacityPlacement splits them into 2 /cache batches
    // (onCache sum for both > cacheAvail - 1 MiB reserve, each alone fits).
    // Batch 1 fits /data alone, but Batch 1 + Batch 2 together exceed /data.
    const helperBody = crypto.randomBytes(1_100_000);
    const webuiBody = crypto.randomBytes(1_100_000);
    const payloadFiles = [
      { rel: "payload/bin/codex_hbus", dest: "/data/codex/bin/codex_hbus", mode: "755", reboot: 0, body: helperBody, md5: md5(helperBody), name: "payload_bin_codex_hbus" },
      { rel: "payload/bin/codex_webui", dest: "/data/codex/bin/codex_webui", mode: "755", reboot: 1, body: webuiBody, md5: md5(webuiBody), name: "payload_bin_codex_webui" },
    ];
    payloadFiles.flashProbe = Buffer.from("#!/bin/sh\necho \"flash type=0xf15f083d total_bytes=5242880 free_bytes=300000 avail_bytes=300000 path=$1\"\n");
    const payload = {
      version: "9.6.0",
      files: payloadFiles,
    };
    const hubRoot = path.join(dir, "hubroot");
    const realRam = path.join(hubRoot, "var/volatile/codex-update-1700000000");
    const fakeRam = "/var/volatile/codex-update-1700000000";
    const realCache = path.join(hubRoot, "cache/codex-update-1700000001");
    const fakeCache = "/cache/codex-update-1700000001";
    fs.mkdirSync(path.join(hubRoot, "data/codex/bin"), { recursive: true });
    fs.mkdirSync(path.join(hubRoot, "proc"), { recursive: true });
    fs.writeFileSync(path.join(hubRoot, "data/codex/hub_id"), "1234\n");
    fs.writeFileSync(path.join(hubRoot, "proc/meminfo"), "MemFree: 2048 kB\n");
    fs.writeFileSync(path.join(hubRoot, "data/codex/bin/dropbearmulti"), PINNED_DROPBEAR, { mode: 0o755 });
    for (const name of ["dropbear", "dropbearkey"]) fs.symlinkSync("dropbearmulti", path.join(hubRoot, `data/codex/bin/${name}`));
    fs.writeFileSync(path.join(hubRoot, "data/codex/bin/codex_hbus"), "old-hbus");
    fs.writeFileSync(path.join(hubRoot, "data/codex/bin/codex_webui"), "old-webui");
    const probeCacheDir = path.join(dir, "probe-cache");
    fs.mkdirSync(probeCacheDir, { recursive: true });
    const log = path.join(dir, "ssh.log");
    const sshPath = path.join(dir, "fake-ssh.sh");
    fs.writeFileSync(sshPath, [
      "#!/bin/sh",
      "shift $(( $# - 1 ))",
      "cmd=$1",
      `printf '%s\\n' "$cmd" >> "${log}"`,
      "case \"$cmd\" in",
      `  S=/var/volatile/codex-update-*) mkdir -p "${realRam}/files" && echo "${fakeRam}" ;;`,
      `  S=/cache/codex-update-*) mkdir -p "${realCache}/files" && echo "${fakeCache}" ;;`,
      `  "sh ${fakeRam}/hub_update.sh status "*) HUB_UPDATE_ROOT="${hubRoot}" /bin/sh "${realRam}/hub_update.sh" status \${cmd#* status } ;;`,
      `  "sh ${fakeRam}/hub_update.sh preflight "*) HUB_UPDATE_ROOT="${hubRoot}" HUB_FLASH_SETTLE=0 /bin/sh "${realRam}/hub_update.sh" preflight "${realRam}" || true ;;`,
      `  "${fakeRam}/codex_flash_free /cache") echo "flash type=0x72b6 total_bytes=5242880 free_bytes=3000000 avail_bytes=3000000 path=/cache" ;;`,
      `  "[ -d /cache ] && [ -x /cache ] || exit 1; for p in /cache/tempOta "*) eval "$(printf '%s' "$cmd" | sed 's|/cache|${probeCacheDir}|g')" ;;`,
      `  "cat > ${fakeRam}/codex_flash_free"*) cat > "${realRam}/codex_flash_free"; chmod 700 "${realRam}/codex_flash_free" ;;`,
      `  "cat > ${fakeRam}/"*) cat > "${realRam}/\${cmd#cat > ${fakeRam}/}" ;;`,
      `  *"rm -rf ${fakeRam}; fi") rm -rf "${realRam}" ;;`,
      "  *) exit 99 ;;",
      "esac",
    ].join("\n"), { mode: 0o755 });
    const keyPath = path.join(dir, "key");
    fs.writeFileSync(keyPath, "fake-key\n");

    const err = await updateHub({
      payload, host: "127.0.0.1", keyPath, sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10, versionProbe: async () => ({ version: "9.6.0" }),
    }).then(() => null, (e) => e);

    assert.ok(err, "refuses before starting batch 1");
    assert.match(err.message, /doesn't have enough free flash.*Nothing changed/);
    assert.ok(!fs.readFileSync(log, "utf8").includes("hub_update.sh apply"), "apply never ran");
    assert.ok(!fs.readFileSync(log, "utf8").includes("S=/cache/codex-update-"), "batch 1 stage never created");
    assert.equal(fs.readFileSync(path.join(hubRoot, "data/codex/bin/codex_hbus"), "utf8"), "old-hbus");
    assert.equal(fs.readFileSync(path.join(hubRoot, "data/codex/bin/codex_webui"), "utf8"), "old-webui");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("multi-batch update passes preflight-ok, pruned, and no-handoff flags and applies intermediate batches without mid-update handoff", { skip: win }, async () => {
  const dir = tmp();
  try {
    const helperBody = crypto.randomBytes(1_100_000);
    const webuiBody = crypto.randomBytes(1_100_000);
    const hubRoot = path.join(dir, "hubroot");
    const oldBackup = path.join(hubRoot, "data/codex-backups/webui-handoff-20260101-000001");
    const newBackup = path.join(hubRoot, "data/codex-backups/webui-handoff-20260102-000001");
    fs.mkdirSync(oldBackup, { recursive: true });
    fs.mkdirSync(newBackup, { recursive: true });
    fs.writeFileSync(path.join(oldBackup, "f"), "old");
    fs.writeFileSync(path.join(newBackup, "f"), "new");
    // Flash free starts tight (300 KB, needs prune) and rises to 4 MB once preflight prunes oldBackup.
    const probeScript = [
      "#!/bin/sh",
      `if [ -d "${oldBackup}" ]; then avail=300000; else avail=4000000; fi`,
      'echo "flash type=0xf15f083d total_bytes=5242880 free_bytes=$avail avail_bytes=$avail path=$1"',
      "",
    ].join("\n");
    const payloadFiles = [
      { rel: "payload/bin/codex_hbus", dest: "/data/codex/bin/codex_hbus", mode: "755", reboot: 0, body: helperBody, md5: md5(helperBody), name: "payload_bin_codex_hbus" },
      { rel: "payload/bin/codex_webui", dest: "/data/codex/bin/codex_webui", mode: "755", reboot: 1, body: webuiBody, md5: md5(webuiBody), name: "payload_bin_codex_webui" },
    ];
    payloadFiles.flashProbe = Buffer.from(probeScript);
    const payload = {
      version: "9.6.1",
      files: payloadFiles,
    };
    const realRam = path.join(hubRoot, "var/volatile/codex-update-1700000000");
    const fakeRam = "/var/volatile/codex-update-1700000000";
    const realB1 = path.join(hubRoot, "cache/codex-update-1700000001");
    const realB2 = path.join(hubRoot, "cache/codex-update-1700000002");
    const fakeB1 = "/cache/codex-update-1700000001";
    const fakeB2 = "/cache/codex-update-1700000002";
    fs.mkdirSync(path.join(hubRoot, "data/codex/bin"), { recursive: true });
    fs.mkdirSync(path.join(hubRoot, "proc"), { recursive: true });
    fs.writeFileSync(path.join(hubRoot, "data/codex/hub_id"), "1234\n");
    fs.writeFileSync(path.join(hubRoot, "proc/meminfo"), "MemFree: 2048 kB\n");
    fs.writeFileSync(path.join(hubRoot, "data/codex/bin/dropbearmulti"), PINNED_DROPBEAR, { mode: 0o755 });
    for (const name of ["dropbear", "dropbearkey"]) fs.symlinkSync("dropbearmulti", path.join(hubRoot, `data/codex/bin/${name}`));
    fs.writeFileSync(path.join(hubRoot, "data/codex/bin/codex_hbus"), "old-hbus");
    fs.writeFileSync(path.join(hubRoot, "data/codex/bin/codex_webui"), "old-webui");
    const probeCacheDir = path.join(dir, "probe-cache");
    fs.mkdirSync(probeCacheDir, { recursive: true });
    const countFile = path.join(dir, "batch-num");
    fs.writeFileSync(countFile, "0");
    const md5helper = writeMd5Helper(dir);
    const seen = [];
    const sshPath = path.join(dir, "fake-ssh.sh");
    fs.writeFileSync(sshPath, [
      "#!/bin/sh",
      "shift $(( $# - 1 ))",
      "cmd=$1",
      "case \"$cmd\" in",
      `  S=/var/volatile/codex-update-*) mkdir -p "${realRam}/files" && echo "${fakeRam}" ;;`,
      `  S=/cache/codex-update-*) n=$(($(cat "${countFile}") + 1)); echo "$n" > "${countFile}"; s="${hubRoot}/cache/codex-update-170000000$n"; mkdir -p "$s/files" && echo "/cache/codex-update-170000000$n" ;;`,
      `  "sh ${fakeRam}/hub_update.sh status "*) HUB_UPDATE_ROOT="${hubRoot}" /bin/sh "${realRam}/hub_update.sh" status \${cmd#* status } ;;`,
      `  "sh ${fakeRam}/hub_update.sh preflight "*) HUB_UPDATE_ROOT="${hubRoot}" HUB_FLASH_SETTLE=0 /bin/sh "${realRam}/hub_update.sh" preflight "${realRam}" || true ;;`,
      `  "${fakeRam}/codex_flash_free /cache") echo "flash type=0x72b6 total_bytes=5242880 free_bytes=3000000 avail_bytes=3000000 path=/cache" ;;`,
      `  "[ -d /cache ] && [ -x /cache ] || exit 1; for p in /cache/tempOta "*) eval "$(printf '%s' "$cmd" | sed 's|/cache|${probeCacheDir}|g')" ;;`,
      `  "cat > ${fakeRam}/codex_flash_free"*) cat > "${realRam}/codex_flash_free"; chmod 700 "${realRam}/codex_flash_free" ;;`,
      `  "cat > ${fakeRam}/"*) cat > "${realRam}/\${cmd#cat > ${fakeRam}/}" ;;`,
      `  "cat > ${fakeB1}/codex_flash_free"*) cat > "${realB1}/codex_flash_free"; chmod 700 "${realB1}/codex_flash_free" ;;`,
      `  "cat > ${fakeB2}/codex_flash_free"*) cat > "${realB2}/codex_flash_free"; chmod 700 "${realB2}/codex_flash_free" ;;`,
      `  "cat > ${fakeB1}/"*) cat > "${realB1}/\${cmd#cat > ${fakeB1}/}" ;;`,
      `  "cat > ${fakeB2}/"*) cat > "${realB2}/\${cmd#cat > ${fakeB2}/}" ;;`,
      `  "md5sum ${fakeB1}/"*) node "${md5helper}" "${realB1}/\${cmd#md5sum ${fakeB1}/}" "\${cmd#md5sum }" ;;`,
      `  "md5sum ${fakeB2}/"*) node "${md5helper}" "${realB2}/\${cmd#md5sum ${fakeB2}/}" "\${cmd#md5sum }" ;;`,
      `  *"hub_update.sh apply ${fakeB1}"*)`,
      `    echo "$(ls "${realB1}" | tr '\\n' ' ')" > "${dir}/b1-files"`,
      `    cp "${realB1}/files/payload_bin_codex_hbus" "${hubRoot}/data/codex/bin/codex_hbus"`,
      `    echo "RESULT ok restarted" > "${realB1}/log" ;;`,
      `  *"hub_update.sh apply ${fakeB2}"*)`,
      `    echo "$(ls "${realB2}" | tr '\\n' ' ')" > "${dir}/b2-files"`,
      `    cp "${realB2}/files/payload_bin_codex_webui" "${hubRoot}/data/codex/bin/codex_webui"`,
      `    echo "RESULT ok reboot" > "${realB2}/log" ;;`,
      `  "cat ${fakeB1}/log"*) cat "${realB1}/log" ;;`,
      `  "cat ${fakeB2}/log"*) cat "${realB2}/log" ;;`,
      `  "rm -f ${hubRoot}"*|"rm -f /data/codex/.hub-update-result"*) ;;`,
      `  *"rm -rf ${fakeRam}; fi") rm -rf "${realRam}" ;;`,
      `  *"rm -rf ${fakeB1}; fi") rm -rf "${realB1}" ;;`,
      `  *"rm -rf ${fakeB2}; fi") rm -rf "${realB2}" ;;`,
      "  *) exit 99 ;;",
      "esac",
    ].join("\n"), { mode: 0o755 });
    const keyPath = path.join(dir, "key");
    fs.writeFileSync(keyPath, "fake-key\n");

    const res = await updateHub({
      payload, host: "127.0.0.1", keyPath, sshPath,
      fetchImpl: () => assert.fail("a chosen zip downloads nothing"),
      pollMs: 10, rebootWaitMs: 10, versionProbe: async () => ({ version: "9.6.1" }),
      onStep: (s) => seen.push(s),
    });
    assert.equal(res.ok, true);
    assert.equal(fs.existsSync(oldBackup), false, "preflight pruned old handoff backup");
    assert.equal(fs.existsSync(newBackup), true, "preflight kept newest handoff backup");
    const b1Files = fs.readFileSync(path.join(dir, "b1-files"), "utf8");
    const b2Files = fs.readFileSync(path.join(dir, "b2-files"), "utf8");
    assert.match(b1Files, /\bpreflight-ok\b/);
    assert.match(b1Files, /\bpruned\b/);
    assert.match(b1Files, /\bno-handoff\b/);
    assert.match(b2Files, /\bpreflight-ok\b/);
    assert.match(b2Files, /\bpruned\b/);
    assert.doesNotMatch(b2Files, /\bno-handoff\b/);

    // Also run the real hub_update.sh apply with preflight-ok + no-handoff on a
    // tight flash stage: verify it skips per-batch flash_short and writes no handoff.
    const stageDir = path.join(dir, "stage2");
    fs.mkdirSync(stageDir);
    const { realStage: s2, hubRoot: hr2 } = flashStage(stageDir, { avail: 100000, files: [{ name: "big", flash: 139568 }] });
    fs.writeFileSync(path.join(s2, "preflight-ok"), "");
    fs.writeFileSync(path.join(s2, "no-handoff"), "");
    const bin = path.join(dir, "bin");
    fs.mkdirSync(bin);
    for (const name of ["reboot", "sleep"]) fs.writeFileSync(path.join(bin, name), "#!/bin/sh\nexit 0\n", { mode: 0o755 });
    // Replace plan line with reboot=1 so apply exits without running hub-wide start_services.
    fs.writeFileSync(path.join(s2, "plan"), `${md5("new-big")} 755 1 big ${path.join(hr2, "data/codex/bin/big")}\n`);
    execFileSync("/bin/sh", [path.join(ROOT, "desktop/src/hub-update/hub_update.sh"), "apply", s2], {
      env: { ...process.env, HUB_UPDATE_ROOT: hr2, HUB_FLASH_SETTLE: "0", PATH: `${bin}:${process.env.PATH}` }, stdio: "pipe",
    });
    const log2 = fs.readFileSync(path.join(s2, "log"), "utf8");
    assert.match(log2, /^RESULT ok reboot$/m);
    assert.equal(fs.existsSync(path.join(hr2, "data/codex-backups")), false, "no-handoff wrote no intermediate handoff backup");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
