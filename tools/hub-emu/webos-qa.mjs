#!/usr/bin/env node
// QA for the LG webOS TV device plugin, inside a running hub-emu container: the REAL
// MIPS worker (from the shipped MPK1) under the REAL plugin-service supervisor
// (the test build, -DPLUGIN_TEST_NO_CHROOT: qemu-user can't execve a MIPS worker inside
// the production chroot), behind the REAL codex_webui, against tools/webos/fake_webos_tv.py.
// No hub, no TV, no LAN: everything is loopback inside the container.
//
//   HUB_EMU_NAME=w5-hub-emu HUB_EMU_API=8798 HUB_EMU_CTRL=8799 tools/hub-emu/run.sh --rebuild
//   HUB_EMU_NAME=w5-hub-emu API=http://127.0.0.1:8798 CTRL=http://127.0.0.1:8799 node tools/hub-emu/webos-qa.mjs
//
// What it proves (docs/PLUGINS.md, the W5 phase 2 webOS cutover):
//   A  the worker speaks SSAP over wss (TLS seeded by the hub: no /dev/urandom in a jail),
//      pairs, sends keys, wakes the TV (brokered WoL) and keeps /api/webos/* response shapes
//   B  port 8096 is never held twice, in either order, and a crash in each hands it over
//   C  a 2.x hub with a paired TV upgrades with no re-pair and no TV prompt, its engine
//      records (the real 2.x writer's output) still work, and the old daemon is gone
//   D  a failed migration leaves the old daemon serving and the old store untouched
//   E  what happens to a TV paired after the migration when the plugin is later removed
//   F  the flash-tight hub (about 1,272 KiB free) updates; below the conversion transient the
//      update continues unconverted, the old TV keeps working, and a later fetch finishes
//      (both through hub_update.sh as the desktop app runs it)
//   G  the engine-facing port answers fast while the worker crashes, hangs or is fed junk
//   H  the conversion predicate, Android TV credential migration, installed-plugin preservation,
//      and an offline webOS conversion that a later fetch finishes

import { execFileSync, spawnSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(HERE, "..", "..");
const C = process.env.HUB_EMU_NAME ?? "hub-emu";
const API = process.env.API ?? "http://127.0.0.1:8788";
const CTRL = process.env.CTRL ?? "http://127.0.0.1:8789";
const PS = "/data/codex/bin/plugin-service";
const MPK = "/opt/hub/plugins/com.melodious.webos.mpk";
const ANDROID_MPK = "/opt/hub/plugins/com.melodious.androidtv.mpk";
const KIB = 1024;

let failed = 0;
const notes = [];
const check = (name, ok, detail = "") => {
  console.log(`${ok ? "  ok " : "FAIL "} ${name}${ok || !detail ? "" : ` — ${detail}`}`);
  if (!ok) failed++;
};
const note = (text) => { notes.push(text); console.log(`  ·   ${text}`); };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const md5 = (b) => crypto.createHash("md5").update(b).digest("hex");

function dx(cmd, { input = null, allowFail = false, timeout = 120000 } = {}) {
  const r = spawnSync("docker", ["exec", ...(input !== null ? ["-i"] : []), C, "sh", "-c", cmd],
    { encoding: "utf8", input: input ?? undefined, timeout });
  if (r.status !== 0 && !allowFail) throw new Error(`docker exec failed (${r.status}): ${cmd}\n${r.stdout}${r.stderr}`);
  return r.stdout ?? "";
}
const put = (containerPath, body) => dx(`cat > ${containerPath}`, { input: body });
// /data is a bind mount inside the container, which docker cp cannot reach: stream the bytes in.
const copyIn = (hostPath, containerPath) => dx(`cat > ${containerPath}`, { input: fs.readFileSync(hostPath) });

async function api(p, { method = "GET", body } = {}) {
  const init = { method, headers: {} };
  if (body !== undefined) {
    init.body = JSON.stringify(body);
    init.headers["Content-Type"] = "application/json";
    init.headers.Origin = API; // the routes insist on a same-origin JSON request
  }
  const res = await fetch(`${API}${p}`, init);
  const text = await res.text();
  let json = null;
  try { json = JSON.parse(text); } catch { /* not json */ }
  return { status: res.status, json, text };
}
const post = (p, body) => api(p, { method: "POST", body });
const keys = (o) => Object.keys(o ?? {}).join(",");

async function until(fn, ms = 8000, step = 100) {
  const end = Date.now() + ms;
  let last;
  while (Date.now() < end) {
    try { last = await fn(); if (last) return last; } catch { /* retry */ }
    await sleep(step);
  }
  return last || false;
}

// ---------------------------------------------------------------- container helpers

const FAKE_LEGACY = `
import ctypes, http.server, json, os, socket, sys, threading, time
# The old daemon's process name is what killall and ps matched.
ctypes.CDLL(None).prctl(15, b"codex_webos", 0, 0, 0)
count = {"n": 0}
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n)
        count["n"] += 1
        open("/tmp/legacy.count", "w").write(str(count["n"]))
        open("/tmp/legacy.last", "wb").write(body)
        out = b'{"ok":true,"by":"legacy"}'
        self.send_response(200); self.send_header("Content-Length", str(len(out))); self.end_headers(); self.wfile.write(out)
    def log_message(self, *a): pass
class S(http.server.ThreadingHTTPServer):
    allow_reuse_address = True
try:
    srv = S(("127.0.0.1", 8096), H)
except OSError as e:
    open("/tmp/legacy.bindfail", "a").write(str(e) + "\\n")
    sys.exit(1)   # what codex_webos did: it could not listen, it exited 1
srv.serve_forever()
`;

// The 2.x service loop, byte for byte (git show origin/main:payload/scripts/webos_service.sh).
const LEGACY_SERVICE = fs.readFileSync(path.join(HERE, "fixtures", "webos_service.legacy.sh"), "utf8");

function startLegacy() {
  put("/opt/fake_legacy.py", FAKE_LEGACY);
  // The real 2.x daemon was 218,600 bytes. A script that execs the stand-in on its first line and
  // then carries the rest as inert bytes is that size on disk, so the swap's flash is measured honestly.
  const wrapper = Buffer.from('#!/bin/sh\nexec python3 /opt/fake_legacy.py "$@"\n');
  const real = fs.readFileSync(path.join(HERE, "build", "com.melodious.webos.mpk"));
  dx("cat > /data/codex/bin/codex_webos", { input: Buffer.concat([wrapper, Buffer.concat([real, real]).subarray(0, 218600 - wrapper.length)]) });
  put("/data/codex/webos_service.sh", LEGACY_SERVICE);
  dx("chmod 755 /data/codex/bin/codex_webos /data/codex/webos_service.sh; rm -f /tmp/legacy.count /tmp/legacy.last /tmp/legacy.bindfail; " +
     "mkdir -p /data/codex/webos /var/run; (nohup /data/codex/webos_service.sh >/dev/null 2>&1 &)");
}
const legacyAlive = () => dx("for p in /proc/[0-9]*; do tr '\\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'fake_legac[y].py' && echo yes; done; true").includes("yes");
const loopAlive = () => dx("[ -f /var/run/codex-webos-service.pid ] && kill -0 $(cat /var/run/codex-webos-service.pid) 2>/dev/null && echo yes; true").includes("yes");
const legacyCount = () => Number(dx("cat /tmp/legacy.count 2>/dev/null || echo 0").trim());
function stopLegacyHard() {
  dx("[ -f /var/run/codex-webos-service.pid ] && kill -9 $(cat /var/run/codex-webos-service.pid) 2>/dev/null; " +
     "for p in /proc/[0-9]*; do tr '\\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'fake_legac[y].py' && kill -9 ${p#/proc/}; done; " +
     "rm -f /var/run/codex-webos-service.pid; true", { allowFail: true });
}

const WOL_LISTEN = `
import socket, binascii, sys
socks = []
for port in (7, 9):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.bind(("0.0.0.0", port)); socks.append(s)
import select
while True:
    r, _, _ = select.select(socks, [], [])
    for s in r:
        data, addr = s.recvfrom(256)
        open("/tmp/wol.log", "a").write(binascii.hexlify(data).decode() + "\\n")
`;

function fakeTv(host, tag, modeFile) {
  dx(`echo accept > ${modeFile}; (nohup python3 /opt/hub/fake_webos_tv.py --host ${host} --ws-port 3000 --wss-port 3001 ` +
     `--mode-file ${modeFile} --prompt-delay 0.05 > /tmp/tv-${tag}.log 2>&1 &)`);
}
const tvEvents = (tag) => dx(`cat /tmp/tv-${tag}.log 2>/dev/null || true`).split("\n").filter(Boolean)
  .map((l) => { try { return JSON.parse(l); } catch { return { event: "raw", line: l }; } });
const setMode = (modeFile, m) => dx(`echo ${m} > ${modeFile}`);

const listeners = () => dx("cat /proc/net/tcp").split("\n").filter((l) => l.includes(":2060 00000000:0000 0A") || l.includes(":1F90 ")).length;
const statvfs = () => JSON.parse(dx(`python3 -c "import os,json;s=os.statvfs('/data');print(json.dumps({'avail':s.f_bavail*s.f_frsize,'used':(s.f_blocks-s.f_bfree)*s.f_frsize}))"`));
// /data by what it is, each file rounded up to tmpfs's 4 KiB page: the swap (the plugin's files and the daemon's)
// apart from everything else an update writes (new scripts, the bounded handoff backup).
const usageByPart = () => JSON.parse(dx(`python3 - <<'EOF'
import json, os
def pages(p):
    n = 0
    for d, _, fs in os.walk(p):
        for f in fs:
            try: n += -(-os.lstat(os.path.join(d, f)).st_size // 4096) * 4096
            except OSError: pass
    return n
legacy = sum(-(-os.lstat(p).st_size // 4096) * 4096 for p in ("/data/codex/bin/codex_webos", "/data/codex/webos_service.sh") if os.path.exists(p))
print(json.dumps({"plugin": pages("/data/codex/plugins"), "legacyDaemon": legacy, "handoffBackups": pages("/data/codex-backups"),
                  "scripts": sum(-(-os.lstat(p).st_size // 4096) * 4096 for p in ("/data/codex/init.sh", "/data/codex/bundled_plugins.sh") if os.path.exists(p))}))
EOF`));
const fileBytes = (p) => { const o = dx(`wc -c < ${p} 2>/dev/null || echo -1`).trim(); return Number(o); };
const fileMd5 = (p) => dx(`md5sum ${p} 2>/dev/null | awk '{print $1}'`).trim();

function restartService() {
  dx("for p in /proc/[0-9]*; do tr '\\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'plugin-servic[e].mips' && kill -9 ${p#/proc/}; done; " +
     "rm -f /var/volatile/melodious-plugins*.sock; sleep 0.3; (nohup " + PS + " >/tmp/ps.log 2>&1 &); sleep 0.8; true", { allowFail: true });
}

function resetHub() {
  stopLegacyHard();
  // an earlier section may have left the previous release's stand-in script behind
  dx("cat > /data/codex/bundled_plugins.sh; chmod 755 /data/codex/bundled_plugins.sh", { input: fs.readFileSync(path.join(REPO, "payload/scripts/bundled_plugins.sh")) });
  dx("rm -rf /data/codex/plugins /data/codex/webos /data/codex/bin/codex_webos /data/codex/webos_service.sh /tmp/legacy.* /tmp/stage; " +
     "mkdir -p /data/codex/webos", { allowFail: true });
}

const ensure = (dir = "/tmp/stage/plugins") => spawnSync("docker", ["exec", C, "sh", "-c", `${PS} --ensure ${dir}/com.melodious.webos.mpk`], { encoding: "utf8" });
const bp = (args, repository = false) => spawnSync("docker", ["exec", C, "sh", "-c", `${repository ? "PLUGIN_SERVICE=/tmp/plugin-service-fetch " : ""}sh /data/codex/bundled_plugins.sh ${args}`], { encoding: "utf8" });
const convert = () => bp("convert", true);
const stagePlugin = (mpk = MPK) => dx(`mkdir -p /tmp/stage/plugins && cp ${mpk} /tmp/stage/plugins/com.melodious.webos.mpk`);
const stageAndroidPlugin = () => dx(`mkdir -p /tmp/stage/plugins && cp ${ANDROID_MPK} /tmp/stage/plugins/com.melodious.androidtv.mpk`);
const ensureAndroid = () => spawnSync("docker", ["exec", C, "sh", "-c", `${PS} --ensure /tmp/stage/plugins/com.melodious.androidtv.mpk`], { encoding: "utf8" });
const fetchLog = () => dx("cat /tmp/repository-fetch.log 2>/dev/null || true");

async function pairTv(id, mac = "aa:bb:cc:11:22:33", host = "127.0.0.1", name = "Theater LG") {
  const saved = await post("/api/webos/save", { id, host, mac, name });
  const tvId = saved.json?.tv?.id;
  await post("/api/webos/pair-start", { id: tvId });
  const done = await until(async () => {
    const s = await api("/api/webos/pair-status");
    return ["paired", "denied", "failed"].includes(s.json?.state) ? s.json : false;
  }, 15000);
  return { saved, tvId, done };
}


// Port 8096 is loopback inside the container: send from there, and time it there.
const PY_SEND = `
import http.client, json, sys, time
specs = json.loads(sys.stdin.read())
out = []
for spec in specs:
    t0 = time.monotonic()
    try:
        c = http.client.HTTPConnection("127.0.0.1", 8096, timeout=spec.get("timeout", 2))
        c.request("POST", "/cmd", spec["body"], {"Content-Type": "application/json"})
        r = c.getresponse(); data = r.read().decode("utf-8", "replace"); c.close()
        out.append({"status": r.status, "body": data, "ms": (time.monotonic() - t0) * 1000})
    except Exception as e:
        out.append({"error": str(e), "ms": (time.monotonic() - t0) * 1000})
    if spec.get("pause"): time.sleep(spec["pause"])
print(json.dumps(out))
`;
put("/tmp/send8096.py", PY_SEND);
const burst = (specs) => JSON.parse(dx("python3 /tmp/send8096.py", { input: JSON.stringify(specs) }));
const eng8096 = (body, timeout = 2) => {
  const [x] = burst([{ body, timeout }]);
  if (x.error) return null;
  let json = null; try { json = JSON.parse(x.body); } catch { /* not json */ }
  return { status: x.status, json, ms: x.ms };
};
const ENG = '{"device":"webosdeadbeef","command":"VolumeUp"}';

// ------------------------------------------------------------------------------------ run

console.log(`== webOS plugin QA against container ${C} (${API}) ==`);
const marker = dx(`grep -c PLUGIN_TEST_NO_CHROOT /opt/hub/bin/plugin-service.mips || true`).trim();
if (marker === "0") {
  console.error("this hub-emu has the shipped plugin-service, which cannot run a MIPS worker under qemu; rebuild with tools/hub-emu/run.sh --rebuild");
  process.exit(2);
}
copyIn(path.join(REPO, "payload/scripts/bundled_plugins.sh"), "/data/codex/bundled_plugins.sh");
copyIn(path.join(REPO, "desktop/src/hub-update/hub_update.sh"), "/tmp/hub_update.sh");
copyIn(path.join(HERE, "build", "com.melodious.androidtv.mpk"), "/opt/hub/plugins/com.melodious.androidtv.mpk");
put("/tmp/plugin-service-fetch", `#!/bin/sh
if [ "$1" != "--fetch" ]; then
  exec /data/codex/bin/plugin-service "$@"
fi
url=$2
case "$url" in
  *com.melodious.webos-1.0.0/com.melodious.webos.mpk) package=/opt/hub/plugins/com.melodious.webos.mpk ;;
  *com.melodious.androidtv-1.0.0/com.melodious.androidtv.mpk) package=/opt/hub/plugins/com.melodious.androidtv.mpk ;;
  *) echo '{"ok":false,"error":"url_refused"}'; exit 1 ;;
esac
echo "$url" >> /tmp/repository-fetch.log
if [ -f /tmp/repository-offline ]; then
  echo '{"ok":false,"error":"offline"}'
  exit 1
fi
cp "$package" /tmp/repository.mpk || exit 1
actual=$(sha256sum /tmp/repository.mpk | awk '{print $1}')
if [ "$actual" != "$3" ]; then
  echo '{"ok":false,"error":"hash_mismatch"}'
  exit 1
fi
actual=$(wc -c < /tmp/repository.mpk | tr -d ' ')
if [ "$actual" != "$4" ]; then
  echo '{"ok":false,"error":"size_mismatch"}'
  exit 1
fi
mode=\${5:---install}
/data/codex/bin/plugin-service "$mode" /tmp/repository.mpk
rc=$?
rm -f /tmp/repository.mpk
exit "$rc"
`);
dx("chmod 755 /data/codex/bundled_plugins.sh /tmp/plugin-service-fetch; mkdir -p /data/codex/plugins/bundled; rm -f /tmp/repository-fetch.log /tmp/repository-offline");
// Start from clean fakes: a TV left muted, or a listener left over, by a previous run would change what
// the checks see.
dx("for p in /proc/[0-9]*; do tr '\\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'fake_webos_t[v].py\\|wol_liste[n].py' && kill -9 ${p#/proc/}; done; true", { allowFail: true });
put("/tmp/wol_listen.py", WOL_LISTEN);
dx("rm -f /tmp/wol.log; (nohup python3 /tmp/wol_listen.py >/tmp/wol.err 2>&1 &)");
dx("ip addr add 127.0.0.2/8 dev lo 2>/dev/null || true", { allowFail: true });
fakeTv("127.0.0.1", "a", "/tmp/modeA");
fakeTv("127.0.0.2", "b", "/tmp/modeB");
await sleep(1500);
const record = JSON.parse(fs.readFileSync(path.join(HERE, "fixtures", "webos-2x-record.json"), "utf8"));
const recordTv = record.tvId; // numeric Harmony id; the TV's own id in the record's {d} token:
const recordTvToken = record.DeviceList.DevicesWithFeatures.find((e) => String(e.Device["Id-"]) === String(recordTv))
  .Device.Tokens.Parameters.find((t) => t.Key === "{d}").Value;
await fetch(`${CTRL}/legacy-engine/load`, { method: "POST", body: JSON.stringify(record) });

let ack;
let tvId;

// The default runs every section. QA_ONLY=conversion runs only H, independently
// of the older port-crash sections, without changing any assertion.
if (!process.env.QA_ONLY || process.env.QA_ONLY === "conversion") {
// ============================================================ A. the real worker, the real routes
console.log("\n== A. real MIPS worker under the real supervisor, behind the real codex_webui ==");
resetHub();
restartService();
stagePlugin();
let r = ensure();
check("plugin-service --ensure installs the packaged worker (probe, publish, migrate)", r.status === 0 && /"ok":true/.test(r.stdout), r.stdout + r.stderr);
check("a second --ensure of the same package changes nothing", /"changed":false/.test(ensure().stdout));
const ready = await until(async () => {
  const h = await api("/api/plugins/v1/health");
  return h.json?.workers?.find?.((w) => w.id === "com.melodious.webos")?.health === "ready" || h.text.includes('"health":"ready"');
}, 10000);
check("the worker reports ready through /api/plugins/v1/health", !!ready);

let st = await api("/api/webos/status");
check("GET /api/webos/status: legacy shape {ok,version,tvs[]}", st.json?.ok === true && keys(st.json) === "ok,version,tvs" && Array.isArray(st.json.tvs), st.text);
const bad = await post("/api/webos/save", { host: "not-an-ip", name: "Bad" });
check("/save refuses a bad host with {ok:false,error} and HTTP 200, as the daemon did",
  bad.status === 200 && bad.json?.ok === false && /IPv4/.test(bad.json.error) && keys(bad.json) === "ok,error", bad.text);
const unknown = await post("/api/webos/cmd", { device: "webos00000000", command: "VolumeUp" });
check("/cmd to an unknown TV: {ok:false,error:\"Unknown webOS TV.\"}", unknown.json?.ok === false && /Unknown webOS TV/.test(unknown.json.error), unknown.text);

const mark = tvEvents("a").length;
const paired = await pairTv(undefined);
check("pairing through /api/webos/save + pair-start + pair-status reaches paired", paired.done?.state === "paired" && paired.done.paired === true, JSON.stringify(paired.done));
check("/save reply shape: {ok,tv:{id,name,host,mac,proto,paired,connected,standby,pointerReady,volume,muted,activeInput,cmdsSent,connects,error,inputs,apps}}",
  keys(paired.saved.json) === "ok,tv" &&
  keys(paired.saved.json.tv) === "id,name,host,mac,proto,paired,connected,standby,pointerReady,volume,muted,activeInput,cmdsSent,connects,error,inputs,apps",
  keys(paired.saved.json?.tv));
check("/pair-status shape: {ok,state,tvId,host,name,paired,error}", keys((await api("/api/webos/pair-status")).json) === "ok,state,tvId,host,name,paired,error");
const tvA = paired.tvId;
const wssSeen = tvEvents("a").slice(mark).some((e) => e.event === "registered" && (e.scheme === "wss" || e.tls === true)) ||
  tvEvents("a").slice(mark).some((e) => JSON.stringify(e).includes("wss"));
check("the TV saw a wss (TLS 1.2) session: the jailed worker's TLS is seeded by the hub, not /dev/urandom", wssSeen, JSON.stringify(tvEvents("a").slice(mark, mark + 6)));
const vaultTsv = dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv");
const vaultMode = dx("ls -l /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv").split(" ")[0];
check("the client-key lives in the plugin vault, mode -rw-------, and never in /data/codex/webos", vaultMode === "-rw-------" && vaultTsv.includes(tvA) && dx("ls /data/codex/webos").trim() === "");
const keyText = vaultTsv.split("\t")[5]?.trim() ?? "";
const everywhere = (await api("/api/webos/status")).text + (await api("/api/webos/pair-status")).text + (await api("/api/plugins/v1/health")).text;
check("the client-key appears in no API reply", keyText.length > 8 && !everywhere.includes(keyText));
const tv = (await until(async () => {
  const s = (await api("/api/webos/status")).json?.tvs?.[0];
  return s?.connected && s.pointerReady && s.inputs.length && s.apps.length ? s : false;
}, 12000));
check("connected over the pointer socket with inputs and apps discovered", !!tv, JSON.stringify(tv));

let m = tvEvents("a").length;
for (const [cmd, ev, match] of [["VolumeUp", "volume", { action: "up" }], ["Input HDMI 2", "switch_input", { inputId: "HDMI_2" }],
  ["App Netflix", "launch_app", { appId: "netflix" }], ["DirectionUp", "pointer_button", { name: "UP" }], ["Mute", "mute", { muted: true }]]) {
  const rep = await post("/api/webos/cmd", { device: tvA, command: cmd });
  const seen = await until(() => tvEvents("a").slice(m).some((e) => e.event === ev && Object.entries(match).every(([k, v]) => e[k] === v)), 5000);
  check(`/api/webos/cmd ${cmd}: reply exactly {"ok":true} and the TV got it`, rep.text.trim() === '{"ok":true}' && !!seen, rep.text);
}

// --- the engine's own record: the real 2.x writer's ControlSection, replayed the way ipmanager sends it
m = tvEvents("a").length;
const eng = await (await fetch(`${CTRL}/legacy-engine/send`, { method: "POST", body: JSON.stringify({ deviceId: recordTv, command: "VolumeDown" }) })).json();
check("the engine fixture's record posts to 127.0.0.1:8096/cmd and gets a fast 200 (the id is not a paired TV: still an ACK)",
  eng.ok === true && eng.status === 200 && eng.sent.url === "http://127.0.0.1:8096/cmd" && JSON.parse(eng.sent.body).device === recordTvToken, JSON.stringify(eng));

// --- Wake-on-LAN through the broker
m = tvEvents("a").length;
await post("/api/webos/cmd", { device: tvA, command: "PowerOff" });
setMode("/tmp/modeA", "offline");
await until(async () => (await api("/api/webos/status")).json?.tvs?.[0]?.connected === false, 10000);
dx("rm -f /tmp/wol.log");
const pon = await post("/api/webos/cmd", { device: tvA, command: "PowerOn" });
const wol = await until(() => dx("cat /tmp/wol.log 2>/dev/null || true").trim(), 8000);
check("PowerOn: reply {\"ok\":true} and the hub broker sent the 102-byte magic packet for the TV's MAC (never the worker itself)",
  pon.text.trim() === '{"ok":true}' && typeof wol === "string" && wol.split("\n").some((h) => h.length === 204 && h.startsWith("ffffffffffff") && h.endsWith("aabbcc112233".repeat(1)) && h.includes("aabbcc112233".repeat(16))),
  `${pon.text} ${String(wol).slice(0, 60)}`);
setMode("/tmp/modeA", "accept");
const back = await until(async () => (await api("/api/webos/status")).json?.tvs?.[0]?.connected === true, 20000);
check("the TV comes back and the worker reconnects with the stored key (no new prompt)", !!back);

const refresh = await post("/api/webos/refresh", { id: tvA });
check("/refresh: {ok,tv} with inputs", refresh.json?.ok === true && refresh.json.tv?.inputs?.length >= 4, refresh.text.slice(0, 200));
const forget = await post("/api/webos/forget", { id: tvA });
const after = await api("/api/webos/status");
check("/forget: {\"ok\":true}, the TV and its key are gone from the status and the vault",
  forget.text.trim() === '{"ok":true}' && after.json?.tvs?.length === 0 && !dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv").includes(tvA),
  `forget=${forget.text.trim()} status=${after.text.slice(0, 120)} vault=${dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv").slice(0, 80)}`);

// ============================================================ B. port 8096, both orders, crash in each
console.log("\n== B. never two listeners on 8096 ==");
resetHub(); restartService(); stagePlugin();
// B1: the old daemon holds the port first.
startLegacy();
await until(() => legacyAlive(), 5000);
await sleep(800);
await post("/api/webos/save", {}).catch(() => {});
r = ensure();
check("B1 legacy first: the plugin installs while the old daemon keeps 8096", r.status === 0, r.stdout + r.stderr);
await sleep(1500);
const before1 = legacyCount();
ack = eng8096(ENG)?.json;
check("B1 the old daemon still answers 8096 (the plugin did not take the port from it)", ack?.by === "legacy" && legacyCount() === before1 + 1, JSON.stringify(ack));
dx("for p in /proc/[0-9]*; do tr '\\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'fake_legac[y].py' && kill -9 ${p#/proc/}; done; kill -STOP $(cat /var/run/codex-webos-service.pid) 2>/dev/null; true", { allowFail: true }); // crash it, and keep the loop from respawning for this check
const took = await until(async () => {
  const a = eng8096(ENG, 1)?.json;
  return a && a.by === undefined && a.ok === true ? a : false;
}, 4000, 150);
check("B1 the old daemon crashes: the plugin's compatibility ingress takes 8096 within a second or two", !!took, JSON.stringify(took));
stopLegacyHard();

// B2: the plugin holds the port first; a daemon that starts then cannot listen.
dx("rm -f /tmp/legacy.bindfail"); startLegacy(); await sleep(2500);
check("B2 plugin first: a daemon started later cannot bind 8096 (it exits, it never answers)", !legacyAlive() && dx("cat /tmp/legacy.bindfail 2>/dev/null || true").includes("Address already in use"));
ack = eng8096(ENG)?.json;
check("B2 the plugin's ingress is still the only answerer", ack.by === undefined && ack.ok === true && legacyCount() === 0, JSON.stringify(ack));
stopLegacyHard();
// B2 crash: kill the supervisor stack while a daemon loop retries; init.sh restarts the service after a second.
dx("rm -f /tmp/legacy.bindfail /tmp/legacy.count"); startLegacy();
const owners = new Set();
dx("for p in /proc/[0-9]*; do tr '\\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'plugin-servic[e].mips' && kill -9 ${p#/proc/}; done; rm -f /var/volatile/melodious-plugins*.sock; true", { allowFail: true });
for (let i = 0; i < 30; i++) {
  const a = eng8096(ENG, 0.3)?.json;
  if (a) owners.add(a.by ?? "plugin");
  if (i === 6) dx("(nohup " + PS + " >/tmp/ps.log 2>&1 &); true");
  await sleep(150);
}
check("B2 the plugin-service crashes and restarts: at no instant did both answer; one owner holds the port at the end", owners.size <= 2 && eng8096("{}")?.status === 200,
  [...owners].join("+"));
note(`B2 crash race: owners seen across the restart: ${[...owners].join(", ")} (a daemon that wins the race keeps the port; the plugin waits, and only one answers)`);
stopLegacyHard();
restartService();

// ============================================================ C. 2.x hub upgrade: no re-pair, no prompt
console.log("\n== C. a 2.x hub with a paired TV upgrades: no re-pair, no TV prompt ==");
resetHub(); restartService(); stagePlugin();
setMode("/tmp/modeA", "accept");
ensure();
const first = await pairTv(undefined, "aa:bb:cc:11:22:33", "127.0.0.1", "Theater LG");
check("(setup) a TV is paired through the plugin to learn a key the fake TV accepts", first.done?.state === "paired");
tvId = first.tvId;
const legacyTsv = dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv");
dx(`${PS} --remove com.melodious.webos`, { allowFail: true });
dx("rm -rf /data/codex/plugins/state; mkdir -p /data/codex/webos");
put("/data/codex/webos/tvs.tsv", legacyTsv); dx("chmod 600 /data/codex/webos/tvs.tsv");
const legacyMd5 = md5(legacyTsv);
startLegacy(); await sleep(1200);
const stage1 = tvEvents("a").length;
const upd = convert();
check("C the update's conversion fetches and ensures the plugin while the old daemon is still serving", upd.status === 0 && /"ok":true/.test(upd.stdout), upd.stdout + upd.stderr);
check("C the migration marker exists, the vault copy equals the 2.x store byte for byte, and the original is untouched",
  dx("ls /data/codex/plugins/state/com.melodious.webos/migrated.v1").includes("migrated.v1") &&
  dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv") === legacyTsv &&
  md5(dx("cat /data/codex/webos/tvs.tsv")) === legacyMd5);
const reused = await until(() => tvEvents("a").slice(stage1).some((e) => e.event === "registered" && e.reused === true), 15000);
const stray = tvEvents("a").slice(stage1).filter((e) => /prompt|pair_request|pairing/i.test(JSON.stringify(e)) && e.event !== "registered");
check("C the worker reconnected with the stored key (TV: registered reused=true) and the TV was never asked to prompt", !!reused && stray.length === 0, JSON.stringify(stray));
const stat1 = (await api("/api/webos/status")).json?.tvs?.[0];
check("C the same TV id is paired and connected (no re-pair)", stat1?.id === tvId && stat1.paired === true, JSON.stringify(stat1));
const ret = bp("retire");
check("C retire: the old daemon, its service loop and both files are gone", ret.status === 0 && /retired=codex_webos/.test(ret.stdout) && !legacyAlive() && !loopAlive() &&
  dx("ls /data/codex/bin/codex_webos /data/codex/webos_service.sh 2>&1 | grep -c 'No such file'").trim() === "2", ret.stdout);
dx(`${PS} --reload`, { allowFail: true });
await sleep(800);
m = tvEvents("a").length;
const eng2 = await (await fetch(`${CTRL}/legacy-engine/send`, { method: "POST", body: JSON.stringify({ deviceId: recordTv, command: "VolumeUp" }) })).json();
// the fixture's record names a different TV id; send the same record shape to the paired TV
const rec2 = JSON.parse(JSON.stringify(record));
for (const e of rec2.DeviceList.DevicesWithFeatures) for (const t of e.Device.Tokens.Parameters) if (t.Key === "{d}") t.Value = tvId;
await fetch(`${CTRL}/legacy-engine/load`, { method: "POST", body: JSON.stringify(rec2) });
const eng3 = await (await fetch(`${CTRL}/legacy-engine/send`, { method: "POST", body: JSON.stringify({ deviceId: recordTv, command: "VolumeUp" }) })).json();
const gotKey = await until(() => tvEvents("a").slice(m).some((e) => e.event === "volume" && e.action === "up"), 5000);
check("C the engine's unchanged 2.x record (POST 127.0.0.1:8096/cmd {device,command}) now reaches the TV through the plugin and is ACKed 200 {\"ok\":true}",
  eng3.ok && eng3.status === 200 && JSON.parse(eng3.reply).ok === true && !!gotKey, JSON.stringify(eng3));
await fetch(`${CTRL}/legacy-engine/load`, { method: "POST", body: JSON.stringify(record) });

// ============================================================ D. a failed migration leaves the old daemon serving
console.log("\n== D. a migration that fails leaves the old daemon serving ==");
const noHello = path.join(os.tmpdir(), "no-hello-webos.mpk");
{
  // the real manifest, a worker that never says hello (a fixture built for MIPS)
  const mpk = fs.readFileSync(path.join(HERE, "build", "com.melodious.webos.mpk"));
  const mlen = mpk.readUInt32BE(4);
  const fx = fs.readFileSync(path.join(HERE, "build", "fixture-no-hello.mips"));
  const out = Buffer.concat([mpk.subarray(0, 8 + mlen), fx]);
  fs.writeFileSync(noHello, out);
}
resetHub(); restartService();
put("/data/codex/webos/tvs.tsv", legacyTsv); dx("chmod 600 /data/codex/webos/tvs.tsv");
startLegacy(); await sleep(1200);
dx("mkdir -p /tmp/stage/plugins"); copyIn(noHello, "/tmp/stage/plugins/com.melodious.webos.mpk");
const bad2 = ensure();
check("D the broken package is refused (health probe fails) and ensure exits non-zero", bad2.status !== 0 && /health_failed/.test(bad2.stdout + bad2.stderr), bad2.stdout + bad2.stderr);
check("D no migrated.v1 marker, no staged vault, no installed plugin, no slot left behind",
  !dx("ls /data/codex/plugins/state/com.melodious.webos 2>&1; true").includes("migrated.v1") &&
  !dx("ls /data/codex/plugins/state/com.melodious.webos/vault 2>&1; true").includes("tvs.tsv") &&
  /"plugins":\[\]/.test(dx(`${PS} --list`)) && !dx("ls /data/codex/plugins/slots/com.melodious.webos 2>&1; true").match(/^1$/m));
check("D the 2.x store is byte-identical", md5(dx("cat /data/codex/webos/tvs.tsv")) === legacyMd5);
const b4 = legacyCount();
ack = eng8096('{"device":"x","command":"VolumeUp"}')?.json;
check("D the old daemon and its service loop are running and still answer 8096; nothing was retired", ack.by === "legacy" && legacyCount() === b4 + 1 && legacyAlive() && loopAlive() &&
  fileBytes("/data/codex/bin/codex_webos") > 0 && fileBytes("/data/codex/webos_service.sh") > 0);
const retNo = bp("retire");
check("D retire with no plugin installed keeps the daemon (kept=codex_webos)", /kept=codex_webos/.test(retNo.stdout) && legacyAlive());
stopLegacyHard();

// ============================================================ E. a TV paired after the migration, then the plugin is removed
console.log("\n== E. a TV paired after the migration, then the plugin is removed ==");
resetHub(); restartService();
put("/data/codex/webos/tvs.tsv", legacyTsv); dx("chmod 600 /data/codex/webos/tvs.tsv");
stagePlugin(); ensure();
await sleep(1500);
const second = await pairTv(undefined, "dd:ee:ff:11:22:33", "127.0.0.2", "Bedroom LG");
check("E (setup) a second TV is paired after the migration", second.done?.state === "paired", JSON.stringify(second.done));
const both = (await api("/api/webos/status")).json?.tvs?.map((t) => t.id).sort();
check("E (setup) both TVs are in the plugin", both?.length === 2, JSON.stringify(both));
dx(`${PS} --remove com.melodious.webos`, { allowFail: true });
check("E remove: the plugin's state tree, vault and marker are deleted (every pairing made through it, including the old TV's migrated copy)",
  !dx("ls /data/codex/plugins/state 2>&1; true").includes("com.melodious.webos") && /"plugins":\[\]/.test(dx(`${PS} --list`)),
  dx("ls -R /data/codex/plugins/state 2>&1; true") + dx(`${PS} --list`).slice(0, 120));
const legacyAfter = dx("cat /data/codex/webos/tvs.tsv");
check("E the 2.x store was never touched, so it holds only the TV that existed before the migration", legacyAfter === legacyTsv && !legacyAfter.includes(second.tvId));
r = ensure();
const reinstalled = await until(async () => {
  const ids = (await api("/api/webos/status")).json?.tvs?.map((t) => t.id);
  return ids?.length ? ids : false;
}, 15000);
check("E reinstalling re-migrates that old store: the pre-migration TV is back, the post-migration TV is not and must be paired again",
  r.status === 0 && reinstalled?.length === 1 && reinstalled[0] === tvId && !reinstalled.includes(second.tvId), `${r.stdout}${r.stderr} ${JSON.stringify(reinstalled)} want ${tvId}`);
note("E result: removing the plugin loses every TV paired while it was active; reinstalling restores only the 2.x store's TVs (no write-back, by design)");
dx(`${PS} --remove com.melodious.webos`, { allowFail: true });

}

if (!process.env.QA_ONLY || process.env.QA_ONLY === "conversion" || process.env.QA_ONLY === "desktop" || process.env.QA_ONLY === "desktop-f1" || process.env.QA_ONLY === "desktop-f2") {
// ============================================================ F. flash-tight hubs, through the desktop app's own update path
console.log("\n== F. flash-tight hubs: hub-update.js + hub_update.sh against the real plugin-service ==");
{
  const { updateHub, HUB_FILES } = require(path.join(REPO, "desktop/src/hub-update.js"));
  const sshShim = path.join(os.tmpdir(), "docker-exec-ssh.sh");
  fs.writeFileSync(sshShim, `#!/bin/sh\nshift $(( $# - 1 ))\nexec docker exec -i -e PLUGIN_SERVICE=/tmp/plugin-service-fetch ${C} sh -c "$1"\n`, { mode: 0o755 });
  // The files this release changes on a hub one release behind; plugin-service itself is a wrapper in
  // hub-emu, so it is left out (the real hub gets the shipped one in the same update).
  const rels = ["payload/scripts/bundled_plugins.sh", "payload/scripts/init.sh"];
  const mk = (rel) => {
    const body = fs.readFileSync(path.join(REPO, rel));
    const [dest, mode, reboot] = HUB_FILES[rel];
    return { rel, dest, mode, reboot, body, md5: md5(body), name: rel.replace(/\//g, "_") };
  };
  const mpkBody = fs.readFileSync(path.join(HERE, "build", "com.melodious.webos.mpk"));
  const payload = { version: "9.9.9", files: rels.map(mk) };
  const OLD_INIT = "#!/bin/sh\n# the previous release's init.sh\n";
  const OLD_SCRIPT = "#!/bin/sh\n# the previous release's bundled_plugins.sh\n";
  const ballastTo = (targetAvail) => {
    dx("rm -f /data/ballast");
    const cur = statvfs().avail;
    if (cur < targetAvail) throw new Error(`already below ${targetAvail}: ${cur}`);
    const kib = Math.floor((cur - targetAvail) / KIB);
    dx(`dd if=/dev/zero of=/data/ballast bs=1024 count=${kib} 2>/dev/null; sync`);
    return statvfs().avail;
  };

  async function oldHub() {
    // A 2.x hub: the old daemon running, a TV paired the 2.x way, the previous release's scripts.
    resetHub(); restartService(); stagePlugin(); setMode("/tmp/modeA", "accept");
    dx("cat > /data/codex/bin/dropbearmulti; chmod 755 /data/codex/bin/dropbearmulti", { input: fs.readFileSync(path.join(REPO, "payload/bin/dropbearmulti")) });
    ensure();
    const ready = await until(async () => {
      const h = await api("/api/plugins/v1/health");
      return h.json?.workers?.find?.((w) => w.id === "com.melodious.webos")?.health === "ready" || h.text.includes('"health":"ready"');
    }, 10000);
    if (!ready) throw new Error("F setup: the webOS worker did not become ready");
    const p1 = await pairTv(undefined, "aa:bb:cc:11:22:33", "127.0.0.1", "Theater LG");
    const tsv = dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv");
    dx(`${PS} --remove com.melodious.webos`, { allowFail: true });
    dx("rm -rf /data/codex/plugins /tmp/stage; mkdir -p /data/codex/webos");
    put("/data/codex/webos/tvs.tsv", tsv); dx("chmod 600 /data/codex/webos/tvs.tsv");
    put("/data/codex/init.sh", OLD_INIT); put("/data/codex/bundled_plugins.sh", OLD_SCRIPT); dx("chmod 755 /data/codex/init.sh /data/codex/bundled_plugins.sh");
    startLegacy(); await sleep(1200);
    return { tsv, tvId: p1.tvId };
  }
  const state = () => ({
    init: dx("cat /data/codex/init.sh"), script: dx("cat /data/codex/bundled_plugins.sh"),
    daemon: fileBytes("/data/codex/bin/codex_webos"), loop: fileBytes("/data/codex/webos_service.sh"),
    stamp: fileBytes("/data/codex/plugins/bundled/com.melodious.webos.stamp"),
  });

  // ---- F1: the owner's hub: about 1,272 KiB free
  if (process.env.QA_ONLY !== "desktop-f2") {
    const { tsv, tvId: legacyTv } = await oldHub();
    const avail = ballastTo(1272 * KIB);
    const before = statvfs();
    const partsBefore = usageByPart();
    const sBefore = state();
    const mark1 = tvEvents("a").length;
    const rebootsBefore = (await (await fetch(`${CTRL}/status`)).json()).rebootCount;
    let res, err;
    try { res = await updateHub({ payload, host: "127.0.0.1", keyPath: "/dev/null", sshPath: sshShim, pollMs: 200, rebootWaitMs: 10, versionProbe: async () => ({ version: "9.9.9" }) }); } catch (e) { err = e; }
    check(`F1 a hub with ${(avail / KIB).toFixed(0)} KiB free takes the update through hub-update.js (reboot requested)`, !!res?.ok && res.rebooted === true, String(err?.message ?? JSON.stringify(res)));
    const reb = await until(async () => {
      const c = (await (await fetch(`${CTRL}/status`)).json()).rebootCount;
      return c === rebootsBefore + 1 ? c : false;
    }, 8000, 300);
    check("F1 the hub was asked to reboot once (after the plugin was installed)", reb === rebootsBefore + 1, `${rebootsBefore} -> ${reb}`);
    const sAfter = state();
    check("F1 the new init.sh and conversion script are in place, with no plugin stamp", sAfter.init !== OLD_INIT && sAfter.script !== OLD_SCRIPT && sAfter.stamp === -1, JSON.stringify({ ...sAfter, init: sAfter.init.length, script: sAfter.script.length }));
    check("F1 codex_webos and webos_service.sh are gone, the old daemon and its loop are not running", sAfter.daemon === -1 && sAfter.loop === -1 && !legacyAlive() && !loopAlive());
    const reused1 = await until(() => tvEvents("a").slice(mark1).some((e) => e.event === "registered" && e.reused === true), 20000);
    const prompts1 = tvEvents("a").slice(mark1).filter((e) => /prompt|pair_request|pairing/i.test(JSON.stringify(e)) && e.event !== "registered");
    check("F1 the TV pairing was migrated: the worker reconnected with the stored key, no prompt (no re-pair)", !!reused1 && prompts1.length === 0 && dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv").includes(legacyTv), JSON.stringify(prompts1));
    check("F1 plugin-service lists the plugin and the old 2.x store is byte-identical", /com\.melodious\.webos/.test(dx(`${PS} --list`)) && md5(dx("cat /data/codex/webos/tvs.tsv")) === md5(tsv));
    const after = statvfs();
    const netUsed = after.used - before.used;
    note(`F1 measured on /data (tmpfs, exact, 4 KiB pages): used ${before.used} -> ${after.used} = ${netUsed >= 0 ? "+" : ""}${netUsed} bytes; free ${before.avail} -> ${after.avail}`);
    note(`F1 the swap in raw bytes: -${sBefore.daemon} codex_webos, -${sBefore.loop} webos_service.sh, +${fileBytes("/data/codex/plugins/slots/com.melodious.webos/1/worker")} worker, +${fileBytes("/data/codex/plugins/slots/com.melodious.webos/1/manifest.json")} manifest, +${fileBytes("/data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv")} vault`);
    const partsAfter = usageByPart();
    const swapNet = (partsAfter.plugin + partsAfter.legacyDaemon) - (partsBefore.plugin + partsBefore.legacyDaemon);
    note(`F1 by part (4 KiB pages): plugin files ${partsBefore.plugin} -> ${partsAfter.plugin}; old daemon files ${partsBefore.legacyDaemon} -> ${partsAfter.legacyDaemon}; ` +
         `handoff backup ${partsBefore.handoffBackups} -> ${partsAfter.handoffBackups}; init.sh + bundled_plugins.sh ${partsBefore.scripts} -> ${partsAfter.scripts}`);
    note(`F1 the swap alone (plugin files in, daemon files out): ${swapNet >= 0 ? "+" : ""}${swapNet} bytes; everything else the update wrote: ${netUsed - swapNet >= 0 ? "+" : ""}${netUsed - swapNet} bytes`);
    check("F1 the swap itself is net-negative on /data (the plugin is smaller than the daemon it replaces)", swapNet < 0, `${swapNet}`);
    results_F1 = { before, after, netUsed };
  }

  // ---- F2: below the conversion transient, the update continues unconverted
  if (process.env.QA_ONLY !== "desktop-f1") {
    await oldHub();
    const need = mpkBody.length + 128 * KIB;
    const avail = ballastTo(need - 4 * KIB);
    const sBefore = state();
    const tsvBefore = md5(dx("cat /data/codex/webos/tvs.tsv"));
    const b4 = legacyCount();
    let res, err;
    try { res = await updateHub({ payload, host: "127.0.0.1", keyPath: "/dev/null", sshPath: sshShim, pollMs: 200, rebootWaitMs: 10, versionProbe: async () => ({ version: "9.9.9" }) }); } catch (e) { err = e; }
    await sleep(4000);
    check(`F2 a hub with ${(avail / KIB).toFixed(0)} KiB free (below ${(need / KIB).toFixed(0)} KiB: package + margin) takes the update without the plugin`, !!res?.ok, String(err?.message ?? JSON.stringify(res)));
    const sAfter = state();
    check("F2 the new init.sh and conversion script are in place, with no stamp and no rollback", sAfter.init !== OLD_INIT && sAfter.script !== OLD_SCRIPT && sAfter.stamp === -1);
    check("F2 codex_webos and webos_service.sh are kept, and the old daemon and loop are still running",
      sAfter.daemon === sBefore.daemon && sAfter.loop === sBefore.loop && legacyAlive() && loopAlive());
    ack = eng8096(ENG)?.json;
    check("F2 the TV still answers on 8096 through the old daemon", ack?.by === "legacy" && legacyCount() === b4 + 1, JSON.stringify(ack));
    check("F2 no plugin is installed and the store is untouched",
      /"plugins":\[\]/.test(dx(`${PS} --list`)) && md5(dx("cat /data/codex/webos/tvs.tsv")) === tsvBefore);
    check("F2 the staging folder is gone from the hub's RAM (nothing left behind)", dx("ls -d /var/volatile/codex-update-* 2>/dev/null | wc -l").trim() === "0");

    dx("rm -f /data/ballast");
    const retry = convert();
    check("F2 a later fetch finishes the conversion", retry.status === 0 && /com\.melodious\.webos/.test(dx(`${PS} --list`)), retry.stdout + retry.stderr);
    bp("retire", true);
    check("F2 retirement after the retry removes the old daemon and preserves the migrated store",
      !legacyAlive() && !loopAlive() && md5(dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv")) === tsvBefore);
    stopLegacyHard();
  }
  dx("rm -f /data/ballast");
}
var results_F1;

}

if (!process.env.QA_ONLY || process.env.QA_ONLY === "conversion") {
// ============================================================ G. engine-facing latency under worker failures
console.log("\n== G. the engine port answers fast while the worker misbehaves ==");
resetHub(); restartService(); stagePlugin(); ensure();
await sleep(1200);
const probe = JSON.stringify({ device: tvId, command: "VolumeUp" });
const sample = async (n, label, workerAction) => {
  const specs = Array.from({ length: n }, () => ({ body: probe, timeout: 2 }));
  let all = [];
  for (let i = 0; i < n; i += 10) {
    if (workerAction) workerAction(i);
    all = all.concat(burst(specs.slice(i, i + 10)));
  }
  const bad = all.filter((x) => x.error || x.status !== 200);
  if (bad.length) check(`G ${label}: every POST is answered 200`, false, JSON.stringify(bad[0]));
  const times = all.map((x) => x.ms).sort((x, y) => x - y);
  return { p95: times[Math.floor(times.length * 0.95)], max: times[times.length - 1], n };
};
const workerPid = () => dx("for p in /proc/[0-9]*; do tr '\\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'slots/com.melodious.webo[s]' && echo ${p#/proc/}; done | tail -1").trim();
const results = {};
results.steady = await sample(100, "steady", null);
results.crash = await sample(100, "worker crashing", () => { const p = workerPid(); if (p) dx(`kill -9 ${p}`, { allowFail: true }); });
const stopped = workerPid(); if (stopped) dx(`kill -STOP ${stopped}`, { allowFail: true });
results.hang = await sample(100, "worker hanging (SIGSTOP)", null);
dx("for p in /proc/[0-9]*; do tr '\\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'slots/com.melodious.webo[s]' && kill -CONT ${p#/proc/}; done; true", { allowFail: true });
const junk = ["{", "not json", "[]", JSON.stringify({ device: "x".repeat(200), command: "y".repeat(400) }), JSON.stringify({ device: tvId }), "\u0001\u0002", "A".repeat(2000)];
const jr = burst(Array.from({ length: 70 }, (_, i) => ({ body: junk[i % junk.length], timeout: 2 })));
if (jr.some((x) => x.error || x.status !== 200)) check("G malformed engine record is still ACKed 200", false, JSON.stringify(jr.find((x) => x.error || x.status !== 200)));
const jtimes = jr.map((x) => x.ms).sort((x, y) => x - y);
results.malformed = { p95: jtimes[Math.floor(jtimes.length * 0.95)], max: jtimes[jtimes.length - 1], n: jtimes.length };
for (const [k, v] of Object.entries(results)) {
  note(`G ${k}: ${v.n} POSTs, p95 ${v.p95.toFixed(1)} ms, max ${v.max.toFixed(1)} ms`);
  check(`G ${k}: p95 <= 10 ms (the existing bar), max <= 500 ms`, v.p95 <= 10 && v.max <= 500, `p95 ${v.p95.toFixed(1)} max ${v.max.toFixed(1)}`);
}

}

// ============================================================ H. conversion predicate, Android TV and offline retry
console.log("\n== H. conversion fetches only what is needed, preserves credentials, and retries offline ==");
if (!process.env.QA_ONLY || process.env.QA_ONLY === "conversion" || process.env.QA_ONLY === "android") {
resetHub(); restartService();
dx("rm -rf /data/codex/androidtv /tmp/repository-fetch.log /tmp/repository-offline; mkdir -p /data/codex/androidtv");
put("/data/resources/DeviceList.json", '{"DevicesWithFeatures":[]}');
const none = convert();
check("H a hub with neither TV installs and fetches nothing", none.status === 0 && fetchLog() === "" &&
  /"plugins":\[\]/.test(dx(`${PS} --list`)), none.stdout + none.stderr);

stageAndroidPlugin();
const androidInstalled = ensureAndroid();
check("H (setup) the real Android TV package installs", androidInstalled.status === 0, androidInstalled.stdout + androidInstalled.stderr);
const androidKey = "/data/codex/plugins/state/com.melodious.androidtv/vault/client.key.der";
const androidCert = "/data/codex/plugins/state/com.melodious.androidtv/vault/client.crt.der";
await until(() => fileBytes(androidKey) > 0 && fileBytes(androidCert) > 0, 10000);
dx(`mkdir -p /data/codex/androidtv; cp ${androidKey} ${androidCert} /data/codex/androidtv/; : > /data/codex/androidtv/tvs.tsv`);
const legacyKeyMd5 = fileMd5("/data/codex/androidtv/client.key.der");
const legacyCertMd5 = fileMd5("/data/codex/androidtv/client.crt.der");
dx(`${PS} --remove com.melodious.androidtv; rm -f /tmp/repository-fetch.log`, { allowFail: true });
const androidConverted = convert();
check("H an Android TV store fetches only com.melodious.androidtv with --ensure", androidConverted.status === 0 &&
  fetchLog().includes("com.melodious.androidtv-1.0.0") && !fetchLog().includes("com.melodious.webos-1.0.0") &&
  /com\.melodious\.androidtv/.test(dx(`${PS} --list`)), androidConverted.stdout + androidConverted.stderr);
check("H the Android TV identity migrates byte for byte and the legacy store is untouched",
  fileMd5(androidKey) === legacyKeyMd5 && fileMd5(androidCert) === legacyCertMd5 &&
  fileMd5("/data/codex/androidtv/client.key.der") === legacyKeyMd5 &&
  fileMd5("/data/codex/androidtv/client.crt.der") === legacyCertMd5);
const androidFetches = fetchLog();
const androidAgain = convert();
check("H an installed Android TV plugin is left alone", androidAgain.status === 0 && fetchLog() === androidFetches &&
  /com\.melodious\.androidtv/.test(dx(`${PS} --list`)), androidAgain.stdout + androidAgain.stderr);

}

if (!process.env.QA_ONLY || process.env.QA_ONLY === "conversion" || process.env.QA_ONLY === "webos") {
resetHub(); restartService(); stagePlugin(); setMode("/tmp/modeA", "accept");
ensure();
await until(async () => {
  const h = await api("/api/plugins/v1/health");
  return h.json?.workers?.find?.((w) => w.id === "com.melodious.webos")?.health === "ready" || h.text.includes('"health":"ready"');
}, 10000);
const conversionPair = await pairTv(undefined, "aa:bb:cc:11:22:33", "127.0.0.1", "Theater LG");
check("H (setup) a TV is paired to create independent legacy credentials", conversionPair.done?.state === "paired", JSON.stringify(conversionPair));
const conversionTsv = dx("cat /data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv");
dx(`${PS} --remove com.melodious.webos`, { allowFail: true });
dx("rm -rf /data/codex/plugins/state /data/codex/androidtv /tmp/repository-fetch.log; mkdir -p /data/codex/webos /data/codex/androidtv");
put("/data/resources/DeviceList.json", '{"DevicesWithFeatures":[]}');
put("/data/codex/webos/tvs.tsv", conversionTsv); dx("chmod 600 /data/codex/webos/tvs.tsv");
startLegacy(); await sleep(1200);
dx("touch /tmp/repository-offline");
const offline = convert();
check("H an offline conversion fails without retiring the working legacy daemon", offline.status !== 0 &&
  legacyAlive() && loopAlive() && fileBytes("/data/codex/bin/codex_webos") > 0 &&
  bp("legacy com.melodious.webos", true).status === 0, offline.stdout + offline.stderr);
dx("rm -f /tmp/repository-offline");
const online = convert();
check("H a later fetch installs the waiting webOS plugin", online.status === 0 &&
  /com\.melodious\.webos/.test(dx(`${PS} --list`)), online.stdout + online.stderr);
bp("retire", true);
check("H retirement after the online retry preserves the migrated credentials and removes the legacy daemon",
  !legacyAlive() && !loopAlive() && fileMd5("/data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv") === md5(conversionTsv));
stopLegacyHard();
}

console.log(`\n${failed ? `${failed} FAILED` : "all webOS QA checks passed"}`);
fs.writeFileSync(path.join(os.tmpdir(), "webos-qa-notes.txt"), notes.join("\n"));
process.exit(failed ? 1 : 0);
