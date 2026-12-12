#!/usr/bin/env node
// QA for desktop/src/hub-update/hub_update.sh (the hub-side update the apps
// run over SSH), inside the running hub-emu container. PATH is limited to
// the command names the real hub's BusyBox 1.13 has, so a script that calls
// anything else fails here. The container's shell and tools are Debian's, not
// BusyBox: the constructs the script relies on were also checked read-only on
// the real hub.
//
//   tools/hub-emu/run.sh && node tools/hub-emu/hub-update-qa.mjs

import { execFileSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const SCRIPT = path.join(HERE, "..", "..", "desktop", "src", "hub-update", "hub_update.sh");
const C = process.env.HUB_EMU_NAME ?? "hub-emu";
const CTRL = process.env.CTRL ?? "http://127.0.0.1:8789";
const HUB_APPLETS = ["[", "awk", "cat", "chmod", "cp", "cut", "date", "dirname", "echo", "expr", "grep", "kill", "killall",
  "ln", "ls", "md5sum", "mkdir", "mv", "ps", "reboot", "rm", "sed", "sh", "sleep", "test", "touch", "tr", "uname"];

let failed = 0;
const check = (name, ok, detail = "") => {
  console.log(`${ok ? "  ok " : "FAIL "} ${name}${ok || !detail ? "" : ` — ${detail}`}`);
  if (!ok) failed++;
};
const dx = (cmd, env = "") =>
  execFileSync("docker", ["exec", C, "sh", "-c", `${env} PATH=/tmp/hubpath ${cmd}`], { encoding: "utf8" });
const root = (cmd) => execFileSync("docker", ["exec", C, "sh", "-c", cmd], { encoding: "utf8" });
const md5 = (b) => crypto.createHash("md5").update(b).digest("hex");

function setup() {
  const missing = root(`rm -rf /tmp/hubpath && mkdir -p /tmp/hubpath /tmp/qa && for a in ${HUB_APPLETS.map((a) => `'${a}'`).join(" ")}; do
    p=$(command -v "$a" 2>/dev/null)
    case "$p" in /*) ln -s "$p" "/tmp/hubpath/$a" ;; "$a") ;; *) echo "$a" ;; esac; done`).trim();
  execFileSync("docker", ["cp", SCRIPT, `${C}:/tmp/qa/hub_update.sh`]);
  return missing;
}

/** Build a stage on this Mac and copy it into the container. files: [{dest, mode, reboot, body, md5?}] */
function stage(name, files) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "hubqa-"));
  fs.mkdirSync(path.join(dir, "files"));
  const plan = files.map((f, i) => {
    const n = `f${i}_${path.basename(f.dest)}`;
    fs.writeFileSync(path.join(dir, "files", n), f.body);
    return `${f.md5 ?? md5(f.body)} ${f.mode ?? "755"} ${f.reboot ? 1 : 0} ${n} ${f.dest}`;
  });
  fs.writeFileSync(path.join(dir, "plan"), plan.join("\n") + "\n");
  const remote = `/var/volatile/codex-update-${name}`;
  root(`rm -rf ${remote}; mkdir -p /var/volatile`);
  execFileSync("docker", ["cp", dir, `${C}:${remote}`]);
  fs.rmSync(dir, { recursive: true, force: true });
  return remote;
}

function apply(remote, env = "") {
  try {
    dx(`sh /tmp/qa/hub_update.sh apply ${remote}`, env);
  } catch {}
  const log = root(`cat ${remote}/log 2>/dev/null || true`);
  return { log, result: (log.match(/^RESULT .*$/m) || ["(none)"])[0] };
}

const fileMd5 = (p) => root(`md5sum ${p} 2>/dev/null | cut -d' ' -f1 || true`).trim();

const missing = setup();
// Shell builtins need no file. The container has no killall (the hub does);
// the script only uses it to stop processes, with errors silenced.
check("every hub command the script needs exists in the container (killall aside)",
  missing.split(/\s+/).filter((a) => a && a !== "killall").length === 0, `missing: ${missing}`);

console.log("\n== status");
const status = dx("sh /tmp/qa/hub_update.sh status /data/codex/bin/codex_hbus /data/codex/bin/nope");
check("status reports md5, absent, free memory and hub_id",
  /^file [0-9a-f]{32} \/data\/codex\/bin\/codex_hbus$/m.test(status) && /^file absent \/data\/codex\/bin\/nope$/m.test(status) &&
  /^memfree_kb \d+$/m.test(status) && /^hub_id yes$/m.test(status), status);

console.log("\n== binary update: restart + health on :8080");
const hbusBefore = fileMd5("/data/codex/bin/codex_hbus");
const newHbus = Buffer.from("#!/bin/sh\necho new-hbus\n");
root("mkdir -p /data/codex-backups && for s in 20261027-120000 20261026-120000 20261028-090000 20261025-120000; do mkdir -p /data/codex-backups/webui-handoff-$s; done");
let r = apply(stage("a", [{ dest: "/data/codex/bin/codex_hbus", body: newHbus }]));
check("RESULT ok restarted", r.result === "RESULT ok restarted", r.log);
check("post-install repair flag written", root("[ -f /data/codex/repair_remote_maps ] && echo y || echo n").trim() === "y");
root("rm -f /data/codex/repair_remote_maps");
check("codex_hbus replaced and executable", fileMd5("/data/codex/bin/codex_hbus") === md5(newHbus) &&
  root("[ -x /data/codex/bin/codex_hbus ] && echo x").trim() === "x");
check("no .codex-new left", root("ls /data/codex/bin | grep -c codex-new || true").trim() === "0");
const handoffs = root("ls /data/codex-backups").trim().split(/\s+/).filter((n) => n.startsWith("webui-handoff-")).sort();
check("handoff written in the installer's format and pruned to the newest 3",
  handoffs.length === 3 && handoffs[0] === "webui-handoff-20261027-120000" && handoffs[1] === "webui-handoff-20261028-090000" &&
  r.log.includes(`STEP handoff /data/codex-backups/${handoffs[2]}`), handoffs.join(" "));
check("staged files and RAM copies removed after success", root("ls /var/volatile/codex-update-a").trim().split(/\s+/).sort().join(" ") === "done log plan");

console.log("\n== damaged staged file");
const before = fileMd5("/data/codex/bin/codex_hbus");
r = apply(stage("b", [{ dest: "/data/codex/bin/codex_hbus", body: Buffer.from("x"), md5: "0".repeat(32) }]));
check("RESULT nothing-changed", r.result.startsWith("RESULT nothing-changed"), r.log);
check("codex_hbus untouched", fileMd5("/data/codex/bin/codex_hbus") === before);
check("a refused update keeps its plan and log, not the staged files",
  root("ls /var/volatile/codex-update-b").trim().split(/\s+/).sort().join(" ") === "log plan");

console.log("\n== flash write fails half way (sequential install rolls back)");
root("rm -rf /data/codex/notadir; : > /data/codex/notadir");
r = apply(stage("c", [
  { dest: "/data/codex/bin/codex_hbus", body: Buffer.from("#!/bin/sh\necho c\n") },
  { dest: "/data/codex/notadir/x", body: Buffer.from("y") },
]));
check("RESULT rolled-back with freeing steps", r.result.startsWith("RESULT rolled-back") && r.log.includes("Free space on the hub"), r.log);
check("first file restored and its .codex-new removed",
  fileMd5("/data/codex/bin/codex_hbus") === before && root("ls /data/codex/bin | grep -c codex-new || true").trim() === "0");
root("rm -f /data/codex/notadir");

console.log("\n== low flash: prune to newest, free the big file, install proceeds (#411)");
// A cp stub in the hub PATH reports ENOSPC for the big file's .codex-new
// while its old copy exists, and delegates otherwise: tier 1 fails, the
// retry after pruning still fails, tier 2 frees the old copy first.
const realCp = root("command -v cp").trim();
// rm the symlink first: writing through it would overwrite the real cp.
const cpStub = (body) => root(`rm -f /tmp/hubpath/cp && cat > /tmp/hubpath/cp <<'EOF'\n#!/bin/sh\n${body}\nexec ${realCp} "$@"\nEOF\nchmod +x /tmp/hubpath/cp`);
const restoreCp = () => root(`rm -f /tmp/hubpath/cp && ln -s ${realCp} /tmp/hubpath/cp`);
root("mkdir -p /data/codex/bin");
root("printf old-small > /data/codex/bin/codex_small; printf old-big > /data/codex/bin/codex_big");
for (const s of ["20260101_000000", "20260102_000000", "20260103_000000"]) {
  root(`mkdir -p /data/codex/resource-backups/${s} && printf '{}' > /data/codex/resource-backups/${s}/MapList.json`);
  root(`mkdir -p /data/codex-backups/webui-handoff-${s.replace("_", "-")} && printf x > /data/codex-backups/webui-handoff-${s.replace("_", "-")}/part`);
}
cpStub(`if [ "$2" = "/data/codex/bin/codex_big.codex-new" ] && [ -e "/data/codex/bin/codex_big" ]; then echo "cp: write error: No space left on device" >&2; exit 1; fi`);
r = apply(stage("g", [
  { dest: "/data/codex/bin/codex_small", body: Buffer.from("#!/bin/sh\necho small2\n") },
  { dest: "/data/codex/bin/codex_big", body: Buffer.from("#!/bin/sh\necho big2\n") },
]));
restoreCp();
check("RESULT ok restarted", r.result === "RESULT ok restarted", r.log);
check("both files installed", fileMd5("/data/codex/bin/codex_big") === md5(Buffer.from("#!/bin/sh\necho big2\n")) &&
  fileMd5("/data/codex/bin/codex_small") === md5(Buffer.from("#!/bin/sh\necho small2\n")));
check("log shows prune then free-first", r.log.includes("STEP pruning backup generations to the newest one") &&
  r.log.includes("STEP freed /data/codex/bin/codex_big (previous copy in RAM)"), r.log);
check("resource backups pruned to the newest generation",
  root("[ -e /data/codex/resource-backups/20260103_000000 ] && [ ! -e /data/codex/resource-backups/20260101_000000 ] && echo y || echo n").trim() === "y");
const lowFlashHandoffs = root("ls /data/codex-backups").trim().split(/\s+/).filter((n) => n.startsWith("webui-handoff-"));
check("handoff persisted and pruned to the newest one", lowFlashHandoffs.length === 1 && r.log.includes("STEP handoff /data/codex-backups/"), lowFlashHandoffs.join(" "));

console.log("\n== power loss mid tier-2 write: file absent, never partial, rerun recovers");
root("printf old-small > /data/codex/bin/codex_small; printf old-big > /data/codex/bin/codex_big");
cpStub(`if [ "$2" = "/data/codex/bin/codex_big.codex-new" ] && [ -e "/data/codex/bin/codex_big" ]; then echo "cp: write error: No space left on device" >&2; exit 1; fi
if [ "$2" = "/data/codex/bin/codex_big.codex-new" ]; then kill -9 $PPID 2>/dev/null; exit 137; fi`);
const crashStage = stage("h", [
  { dest: "/data/codex/bin/codex_small", body: Buffer.from("#!/bin/sh\necho small3\n") },
  { dest: "/data/codex/bin/codex_big", body: Buffer.from("#!/bin/sh\necho big3\n") },
]);
r = apply(crashStage);
restoreCp();
check("apply died mid-write (no RESULT)", r.result === "(none)", r.log);
check("big file absent, never partial", root("[ -e /data/codex/bin/codex_big ] && echo y || echo n").trim() === "n" &&
  root("ls /data/codex/bin | grep -c codex_big.codex-new || true").trim() === "0");
const smallMd5 = fileMd5("/data/codex/bin/codex_small");
check("small file complete-old or complete-new",
  smallMd5 === md5(Buffer.from("old-small")) || smallMd5 === md5(Buffer.from("#!/bin/sh\necho small3\n")), smallMd5);
// Volatile staging (the RAM rollback copies) is gone with the power.
root(`rm -rf ${crashStage}`);
r = apply(stage("i", [
  { dest: "/data/codex/bin/codex_small", body: Buffer.from("#!/bin/sh\necho small3\n") },
  { dest: "/data/codex/bin/codex_big", body: Buffer.from("#!/bin/sh\necho big3\n") },
]));
check("rerun installs cleanly", r.result === "RESULT ok restarted" &&
  fileMd5("/data/codex/bin/codex_big") === md5(Buffer.from("#!/bin/sh\necho big3\n")), r.log);
root("rm -f /data/codex/bin/codex_small /data/codex/bin/codex_big");

console.log("\n== new software doesn't come up: roll back");
r = apply(stage("d", [
  { dest: "/data/codex/bin/codex_hbus", body: Buffer.from("#!/bin/sh\necho broken\n") },
  { dest: "/data/codex/bin/codex_brand_new", body: Buffer.from("#!/bin/sh\n") },
]), "HEALTH_PORT_HEX=FFFF HEALTH_WAIT=2");
check("RESULT rolled-back", r.result.startsWith("RESULT rolled-back"), r.log);
check("codex_hbus restored, the new file removed",
  fileMd5("/data/codex/bin/codex_hbus") === before && root("[ -e /data/codex/bin/codex_brand_new ] && echo y || echo n").trim() === "n");
check("a successful rollback releases both new and rollback copies",
  root("ls /var/volatile/codex-update-d").trim().split(/\s+/).sort().join(" ") === "done log plan");

console.log("\n== plugin change: reboot instead of restart");
const rebootsBefore = JSON.parse(execFileSync("curl", ["-s", `${CTRL}/status`], { encoding: "utf8" })).rebootCount ?? 0;
r = apply(stage("e", [{ dest: "/pkg/codexactivity/codexactivity.lua", mode: "644", reboot: true, body: Buffer.from("-- plugin\n") }]));
check("RESULT ok reboot", r.result === "RESULT ok reboot", r.log);
check("post-install repair flag written before reboot", root("[ -f /data/codex/repair_remote_maps ] && echo y || echo n").trim() === "y");
root("rm -f /data/codex/repair_remote_maps");
let rebootsAfter = rebootsBefore;
for (let i = 0; i < 10 && rebootsAfter === rebootsBefore; i++) {
  execFileSync("sleep", ["1"]);
  rebootsAfter = JSON.parse(execFileSync("curl", ["-s", `${CTRL}/status`], { encoding: "utf8" })).rebootCount ?? 0;
}
check("the reboot was requested", rebootsAfter === rebootsBefore + 1, `${rebootsBefore} -> ${rebootsAfter}`);
check("plugin installed with mode 644", root("ls -l /pkg/codexactivity/codexactivity.lua | cut -c1-10").trim() === "-rw-r--r--");

console.log("\n== hub without a Melodious setup");
root("mv /data/codex/hub_id /data/codex/hub_id.qa");
r = apply(stage("f", [{ dest: "/data/codex/bin/codex_hbus", body: newHbus }]));
root("mv /data/codex/hub_id.qa /data/codex/hub_id");
check("RESULT refused", r.result.startsWith("RESULT refused"), r.log);

console.log("\n== wiring runs out of flash: links survive, RESULT prints, rerun finishes (Hub 1 rc2)");
root("mkdir -p /data/codex/bin && printf dropbearmulti > /data/codex/bin/dropbearmulti && chmod 755 /data/codex/bin/dropbearmulti");
root("ln -sf dropbearmulti /data/codex/bin/dropbear && ln -sf /nonexistent /data/codex/bin/dropbearkey");
const realLn = root("command -v ln").trim();
const realMv = root("command -v mv").trim();
const lnStub = (body) => root(`rm -f /tmp/hubpath/ln && cat > /tmp/hubpath/ln <<'EOF'\n#!/bin/sh\n${body}\nexec ${realLn} "$@"\nEOF\nchmod +x /tmp/hubpath/ln`);
const mvStub = (body) => root(`rm -f /tmp/hubpath/mv && cat > /tmp/hubpath/mv <<'EOF'\n#!/bin/sh\n${body}\nexec ${realMv} "$@"\nEOF\nchmod +x /tmp/hubpath/mv`);
const restoreLnMv = () => { root(`rm -f /tmp/hubpath/ln && ln -s ${realLn} /tmp/hubpath/ln`); root(`rm -f /tmp/hubpath/mv && ln -s ${realMv} /tmp/hubpath/mv`); };
const linkTarget = (n) => root(`ls -l /data/codex/bin/${n} 2>/dev/null | sed 's/.* -> //'`).trim();
root("printf wiring-old > /data/codex/bin/codex_small");
// The temp link for dropbearkey cannot be created (flash full): the
// reserve step must refuse before anything is installed, the existing
// (wrong) link must survive untouched, and a RESULT must be printed.
lnStub(`if [ "$3" = "/data/codex/bin/dropbearkey.codex-new-link" ]; then echo "ln: creating symlink: No space left on device" >&2; exit 1; fi`);
r = apply(stage("w1", [{ dest: "/data/codex/bin/codex_small", body: Buffer.from("wiring-new") }]));
restoreLnMv();
check("RESULT nothing-changed, nothing installed, when the wiring cannot be reserved",
  r.result.startsWith("RESULT nothing-changed") && r.log.includes("setup files"), r.log);
check("existing links untouched by the failed reserve",
  linkTarget("dropbear") === "dropbearmulti" && linkTarget("dropbearkey") === "/nonexistent" &&
  fileMd5("/data/codex/bin/codex_small") === md5(Buffer.from("wiring-old")));
// Rerunning repair finishes the wiring and installs.
r = apply(stage("w2", [{ dest: "/data/codex/bin/codex_small", body: Buffer.from("wiring-new") }]));
check("rerun finishes the wiring", r.result === "RESULT ok restarted" &&
  linkTarget("dropbearkey") === "dropbearmulti" && linkTarget("dropbear") === "dropbearmulti" &&
  fileMd5("/data/codex/bin/codex_small") === md5(Buffer.from("wiring-new")), r.log);
check("status reports wiring ok, then broken when a link goes",
  /^wiring ok$/m.test(dx("sh /tmp/qa/hub_update.sh status /data/codex/bin/codex_small")) &&
  (root("rm -f /data/codex/bin/dropbearkey"), /^wiring broken$/m.test(dx("sh /tmp/qa/hub_update.sh status /data/codex/bin/codex_small"))));
// The rename into place fails: rollback with a RESULT, links intact.
root("ln -sf /nonexistent /data/codex/bin/dropbearkey; printf wiring-old > /data/codex/bin/codex_small");
mvStub(`if [ "$2" = "/data/codex/bin/dropbearkey.codex-new-link" ]; then echo "mv: rename: No space left on device" >&2; exit 1; fi`);
r = apply(stage("w3", [{ dest: "/data/codex/bin/codex_small", body: Buffer.from("wiring-new3") }]));
restoreLnMv();
check("wiring rename failure rolls back with a RESULT",
  r.result.startsWith("RESULT rolled-back") && r.log.includes("Dropbear SSH links"), r.log);
check("both links and the old file survive the failed wiring",
  linkTarget("dropbear") === "dropbearmulti" && linkTarget("dropbearkey") === "/nonexistent" &&
  fileMd5("/data/codex/bin/codex_small") === md5(Buffer.from("wiring-old")));
r = apply(stage("w4", [{ dest: "/data/codex/bin/codex_small", body: Buffer.from("wiring-new3") }]));
check("rerun after the rolled-back wiring installs and links correctly",
  r.result === "RESULT ok restarted" && linkTarget("dropbearkey") === "dropbearmulti" &&
  fileMd5("/data/codex/bin/codex_small") === md5(Buffer.from("wiring-new3")), r.log);
root("rm -f /data/codex/bin/codex_small");

execFileSync("curl", ["-s", "-X", "POST", `${CTRL}/reset`]);
root("rm -rf /var/volatile/codex-update-* /data/codex-backups/webui-handoff-* /pkg/codexactivity /tmp/qa /tmp/hubpath");
console.log(failed ? `\n${failed} FAILED` : "\nall passed");
process.exit(failed ? 1 : 0);
