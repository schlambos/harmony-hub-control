#!/usr/bin/env python3
"""The LG webOS worker under the PRODUCTION jail: chroot, no /proc, no /dev, an unprivileged UID,
8 MiB of address space and 24 descriptors, run by the shipped plugin-service.

tools/hub-emu runs the real MIPS worker, but qemu-user cannot execve a MIPS program inside a chroot, so
that stack runs workers un-jailed (PLUGIN_TEST_NO_CHROOT). This is the other half: the same worker source
built natively and static, started by the real, unmodified, shipped supervisor with every restriction on.
It proves what only the jail can:

  * wss:3001 works with no /dev/urandom (the hub's `hello` entropy seeds BearSSL), and ws:3000 too
  * the worker runs as a UID >= 20000, in a chroot, with RLIMIT_AS 8 MiB and RLIMIT_NOFILE 24,
    and still pairs, controls a TV, learns inputs and apps and keeps a pointer socket
  * its TV list and key live in the hub's vault (0600), and the key is in no reply
  * the legacy engine record answers 200 at once and reaches the TV; Wake-on-LAN is brokered

Run in Linux as root (the production privilege drop needs it), for example in the CI container:

    cc -static -Os -o /tmp/webos-worker payload/source/webos_worker.c <BearSSL sources>
    python3 tools/plugins/test_webos_jail.py --worker /tmp/webos-worker qemu-mips payload/bin/plugin-service

Only loopback and a disposable plugin root are used; no hub, TV or LAN device is contacted.
"""
from __future__ import annotations

import argparse
import http.client
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
PLUGIN = "com.melodious.webos"
WEBOS_PORT = 18096  # the compatibility port, moved so a hub-emu container on 8096 is never disturbed


def eventually(fn, seconds=12.0, step=0.1):
    until = time.monotonic() + seconds
    last = None
    while time.monotonic() < until:
        try:
            last = fn()
            if last:
                return last
        except (OSError, KeyError, ValueError, IndexError, json.JSONDecodeError):
            pass
        time.sleep(step)
    raise AssertionError(f"condition not met within {seconds}s (last={last!r})")


def recv_exact(sock, size):
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise OSError("short read")
        data += chunk
    return data


def ctl(path, request, timeout=8):
    payload = json.dumps(request, separators=(",", ":")).encode()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout)
        sock.connect(str(path))
        sock.sendall(struct.pack(">I", len(payload)) + payload)
        size = struct.unpack(">I", recv_exact(sock, 4))[0]
        return json.loads(recv_exact(sock, size))


def rpc(path, method, params=None, timeout_ms=4000):
    return ctl(path, {"op": "rpc", "plugin": PLUGIN, "method": method, "params": params or {}, "timeoutMs": timeout_ms})


def engine_post(port, body):
    start = time.monotonic()
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    try:
        conn.request("POST", "/cmd", json.dumps(body), {"Content-Type": "application/json"})
        with conn.getresponse() as reply:
            return reply.status, reply.read(), (time.monotonic() - start) * 1000
    finally:
        conn.close()


class FakeTv:
    def __init__(self, tmp):
        self.mode_file = Path(tmp) / "mode"
        self.mode_file.write_text("accept")
        self.events = []
        self.proc = subprocess.Popen(
            [sys.executable, "-I", str(HERE.parent / "webos" / "fake_webos_tv.py"), "--host", "127.0.0.1",
             "--ws-port", "3000", "--wss-port", "3001", "--mode-file", str(self.mode_file), "--prompt-delay", "0.05"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.proc.stdout:
            try:
                self.events.append(json.loads(line))
            except ValueError:
                pass

    def mark(self):
        return len(self.events)

    def seen(self, event, since=0, **match):
        return any(e.get("event") == event and all(e.get(k) == v for k, v in match.items()) for e in self.events[since:])

    def stop(self):
        self.proc.terminate()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def worker_pid(ctl_path):
    for item in ctl(ctl_path, {"op": "state"})["workers"]:
        if item["id"] == PLUGIN and item["pid"] > 0:
            return item["pid"]
    return 0


def check(args, root, ctl_path, vault):
    tv = FakeTv(root.parent)
    try:
        eventually(lambda: tv.seen("listening", scheme="wss") and tv.seen("listening", scheme="ws"))
        # Install the way the registry does, then wait for the supervisor to bring the worker up.
        jail = root / "slots" / PLUGIN / "1"
        jail.mkdir(parents=True, mode=0o755)
        shutil.copyfile(args.worker, jail / "worker")
        (jail / "worker").chmod(0o555)
        entry = root / "registry" / "0"
        entry.with_suffix(".tmp").write_text(f"{PLUGIN} 1\n")
        entry.with_suffix(".tmp").replace(entry)
        eventually(lambda: any(w["id"] == PLUGIN and w["health"] == "ready" for w in ctl(ctl_path, {"op": "state"})["workers"]))

        # The jail, as the kernel reports it.
        pid = worker_pid(ctl_path)
        status = Path(f"/proc/{pid}/status").read_text()
        uid = int(next(l for l in status.splitlines() if l.startswith("Uid:")).split()[1])
        limits = Path(f"/proc/{pid}/limits").read_text()
        assert uid >= 20000, f"the worker must run unprivileged, uid={uid}"
        # qemu-user ignores a guest setrlimit(RLIMIT_AS) (it would limit the emulator itself), so when the
        # supervisor runs under it the address-space limit is not applied and only VmPeak, checked below
        # against the same 8 MiB, proves the worker fits. Everything else is applied for real.
        as_line = next(l for l in limits.splitlines() if l.startswith("Max address space"))
        assert "unlimited" in as_line or "8388608" in as_line, as_line
        assert "24" in next(l for l in limits.splitlines() if l.startswith("Max open files")), limits
        assert "1" in next(l for l in limits.splitlines() if l.startswith("Max processes")), limits
        assert "0" in next(l for l in limits.splitlines() if l.startswith("Max file size")).split()[3:5][0], limits
        # The chroot itself cannot be read back (a dropped-privilege process is not dumpable, so even root
        # cannot read /proc/<pid>/root), but it is proven by the worker running at all: the supervisor
        # execs "/worker" after the chroot, and that path exists only inside the slot.
        assert not os.path.exists("/worker"), "the host root has a /worker: the check above would prove nothing"
        print(f"jail: uid={uid}, chrooted (it execs /worker), NOFILE 24, NPROC 1, FSIZE 0 (AS {as_line.split(None, 3)[3].split()[0]})")

        # No /dev/urandom in the jail, and still TLS works: wss first (auto mode), seeded by the hub.
        bad = rpc(ctl_path, "settings.apply", {"host": "not-an-ip"})
        assert bad["ok"] is False and "IPv4" in bad["error"]["message"], bad
        saved = rpc(ctl_path, "settings.apply", {"host": "127.0.0.1", "mac": "aa-bb-cc-11-22-33", "name": "Jail TV"})
        assert saved["ok"], saved
        tv_id = saved["result"]["tv"]["id"]
        mark = tv.mark()
        assert rpc(ctl_path, "pair.start", {"id": tv_id})["ok"]
        done = eventually(lambda: (lambda r: r if r["result"]["state"] in ("paired", "denied", "failed") else None)(rpc(ctl_path, "pair.status")))
        assert done["result"]["state"] == "paired" and done["result"]["paired"] is True, done
        assert tv.seen("registered", since=mark) and any("wss" in json.dumps(e) for e in tv.events[mark:]), tv.events[mark:mark + 8]
        print("pairing over wss in the jail: ok (TLS seeded by the hub, no /dev/urandom)")

        record = vault / "tvs.tsv"
        assert record.exists() and (record.stat().st_mode & 0o777) == 0o600, "the vault record must be 0600"
        key = record.read_text().split("\t")[5].strip()
        assert len(key) > 8
        # Connected, with the pointer socket and the TV's inputs and apps, inside 8 MiB and 24 descriptors.
        state = eventually(lambda: (lambda s: s if s["connected"] and s["pointerReady"] and s["inputs"] and s["apps"] else None)(
            rpc(ctl_path, "state.get", {"deviceId": tv_id})["result"]))
        assert key not in json.dumps(state) and key not in json.dumps(rpc(ctl_path, "state.get")), "the client-key must be in no reply"

        # The engine's unchanged 2.x record: answered at once, delivered to the TV.
        mark = tv.mark()
        status_code, body, ms = engine_post(WEBOS_PORT, {"device": tv_id, "command": "VolumeUp"})
        assert status_code == 200 and json.loads(body) == {"ok": True} and ms < 100, (status_code, body, ms)
        eventually(lambda: tv.seen("volume", since=mark, action="up"))
        mark = tv.mark()
        engine_post(WEBOS_PORT, {"device": tv_id, "command": "DirectionUp"})
        eventually(lambda: tv.seen("pointer_button", since=mark, name="UP"))
        engine_post(WEBOS_PORT, {"device": tv_id, "command": "App Netflix"})
        eventually(lambda: tv.seen("launch_app", since=mark, appId="netflix"))
        # A SoundOutput command's stored value, as the engine posts it.
        engine_post(WEBOS_PORT, {"device": tv_id, "command": "sound:external_arc"})
        eventually(lambda: tv.seen("change_sound_output", since=mark, output="external_arc"))
        print("engine record -> compat ingress -> jailed worker -> TV (SSAP + pointer socket): ok")

        # Wake-on-LAN is a request to the hub, and the worker survived it inside its limits.
        wol = rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "PowerOn", "phase": "fire", "deadlineMs": 1500, "configuration": {}})
        assert wol["ok"], wol
        # The worker is still the same process, still inside its limits, after pairing + discovery + commands.
        assert worker_pid(ctl_path) == pid, "the worker must not have restarted"
        rss_kib = int(next(l for l in Path(f"/proc/{pid}/status").read_text().splitlines() if l.startswith("VmPeak")).split()[1])
        print(f"worker VmPeak after pairing, discovery and commands: {rss_kib} KiB of 8192 KiB")
        assert rss_kib <= 8192

        # A restart reloads the list from the vault and reconnects with the stored key: no prompt.
        os.kill(pid, 9)
        mark = tv.mark()
        eventually(lambda: worker_pid(ctl_path) not in (0, pid))
        eventually(lambda: tv.seen("registered", since=mark, reused=True), seconds=20)
        assert not tv.seen("pair_request", since=mark)
        print("worker restart: list reloaded from the vault, reconnected with the stored key, no prompt")
    finally:
        tv.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("service", nargs="+")
    args = parser.parse_args()
    if os.getuid() != 0:
        parser.error("root is needed for the production privilege drop and jail")
    root = Path("/data/codex/plugins")
    status_path = Path("/var/volatile/melodious-plugins.sock")
    ctl_path = Path("/var/volatile/melodious-plugins-ctl.sock")
    vault = root / "state" / PLUGIN / "vault"
    for stale in (status_path, ctl_path):
        stale.unlink(missing_ok=True)
    status_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(root, ignore_errors=True)
    root.parent.mkdir(parents=True, exist_ok=True)
    root.mkdir(mode=0o700)
    (root / "registry").mkdir(mode=0o700)
    (root / "slots").mkdir(mode=0o700)
    env = dict(os.environ, MELODIOUS_WEBOS_PORT=str(WEBOS_PORT), MELODIOUS_ANDROIDTV_PORT=str(WEBOS_PORT + 1))
    daemon = subprocess.Popen(args.service, env=env)
    try:
        check(args, root, ctl_path, vault)
    finally:
        daemon.terminate()
        try:
            daemon.wait(timeout=5)
        except subprocess.TimeoutExpired:
            daemon.kill()
            daemon.wait()
        shutil.rmtree(root, ignore_errors=True)
    print("webOS worker under the production jail: OK")


if __name__ == "__main__":
    main()
