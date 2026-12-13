#!/usr/bin/env python3
"""The Xbox worker under the PRODUCTION jail: chroot, no /proc, no /dev, an unprivileged UID,
8 MiB of address space and 24 descriptors, run by the shipped plugin-service.

The supervisor starts the worker with no arguments, so the fake console from
tools/xbox/fake_xbox.py listens on the real SmartGlass port (5050); the worker
binds an ephemeral port for replies, so the two never collide.

Run in Linux as root (the production privilege drop needs it), for example:

    cc -static -O1 -o /tmp/xbox-worker payload/source/xbox_worker.c
    python3 tools/xbox/xbox_jail_test.py --worker /tmp/xbox-worker qemu-mips payload/bin/plugin-service

Only loopback and a disposable plugin root are used; no hub, console or LAN
device is contacted beyond loopback UDP.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
PLUGIN = "com.melodious.xbox"
sys.path.insert(0, str(HERE))
from fake_xbox import LIVEID, FakeXbox  # noqa: E402


def eventually(fn, seconds=15.0, step=0.1):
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


def worker_pid(ctl_path):
    for item in ctl(ctl_path, {"op": "state"})["workers"]:
        if item["id"] == PLUGIN and item["pid"] > 0:
            return item["pid"]
    return 0


def check(args, root, ctl_path, vault, fake):
    # Install how the registry does, then wait for the supervisor to bring the worker up.
    jail = root / "slots" / PLUGIN / "1"
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(args.worker, jail / "worker")
    (jail / "worker").chmod(0o555)
    entry = root / "registry" / "0"
    entry.with_suffix(".tmp").write_text(f"{PLUGIN} 1\n")
    entry.with_suffix(".tmp").replace(entry)
    eventually(lambda: any(w["id"] == PLUGIN and w["health"] == "ready" for w in ctl(ctl_path, {"op": "state"})["workers"]))
    print("jailed worker healthy: ok")

    # The jail, as the kernel reports it.
    pid = worker_pid(ctl_path)
    status = Path(f"/proc/{pid}/status").read_text()
    uid = int(next(l for l in status.splitlines() if l.startswith("Uid:")).split()[1])
    limits = Path(f"/proc/{pid}/limits").read_text()
    assert uid >= 20000, f"the worker must run unprivileged, uid={uid}"
    as_line = next(l for l in limits.splitlines() if l.startswith("Max address space"))
    assert "unlimited" in as_line or "8388608" in as_line, as_line
    assert "24" in next(l for l in limits.splitlines() if l.startswith("Max open files")), limits
    assert "1" in next(l for l in limits.splitlines() if l.startswith("Max processes")), limits
    assert "0" in next(l for l in limits.splitlines() if l.startswith("Max file size")).split()[3:5][0], limits
    assert not os.path.exists("/worker"), "the host root has a /worker: the check above would prove nothing"
    print(f"jail: uid={uid}, chrooted (it execs /worker), NOFILE 24, NPROC 1, FSIZE 0")

    # Pairing over UDP inside the jail: the probe reaches the fake console on
    # loopback :5050 and the Live ID lands in the vault, never on the wire out.
    started = rpc(ctl_path, "pair.start", {"host": "127.0.0.1"})
    assert started["ok"], started
    done = eventually(lambda: (lambda r: r if r["result"]["state"] in ("paired", "failed") else None)(rpc(ctl_path, "pair.status")))
    assert done["result"]["state"] == "paired", done
    console_id = done["result"]["consoleId"]
    assert console_id.startswith("xbox"), done
    print("pairing inside the jail: ok")

    record = vault / "consoles.tsv"
    assert record.exists() and (record.stat().st_mode & 0o777) == 0o600, "the vault record must be 0600"
    assert LIVEID in record.read_text() and "127.0.0.1" in record.read_text()
    print("vault record 0600 with the Live ID: ok")

    state = rpc(ctl_path, "state.get", {"deviceId": console_id})["result"]
    assert state["power"] == "on" and state["connected"] is True, state

    # A Power On sent through the supervisor wakes the sleepy console. (The
    # generic engine ingress on :8097 is framework code covered by
    # tools/plugins/test_compat.py; on a hub the web UI registers the device
    # with the supervisor before the engine can address it.)
    fake.awake = False
    # Let a status poll mark it asleep first; until then the worker rightly
    # sends no wake packets to a console it knows is on.
    eventually(lambda: rpc(ctl_path, "state.get", {"deviceId": console_id})["result"].get("power") == "standby",
               seconds=25)
    before = len(fake.poweron_packets)
    sent = rpc(ctl_path, "send", {"deviceId": console_id, "commandId": "PowerOn", "phase": "fire",
                                  "deadlineMs": 1500, "configuration": {}})
    assert sent["ok"], sent
    eventually(lambda: fake.awake and len(fake.poweron_packets) > before)
    print("supervisor send -> jailed worker -> console wake: ok")

    # Power Off refuses plainly through the same RPC the apps use.
    refused = rpc(ctl_path, "send", {"deviceId": console_id, "commandId": "PowerOff", "phase": "fire",
                                    "deadlineMs": 1500, "configuration": {}})
    assert refused["ok"] is False and refused["error"]["code"] == "unavailable", refused
    assert worker_pid(ctl_path) == pid, "the worker must not have restarted"
    rss_kib = int(next(l for l in Path(f"/proc/{pid}/status").read_text().splitlines() if l.startswith("VmPeak")).split()[1])
    print(f"worker VmPeak after pairing and commands: {rss_kib} KiB of 8192 KiB")
    assert rss_kib <= 8192

    # A restart reloads the console from the vault: still wakeable, no re-pairing.
    os.kill(pid, 9)
    eventually(lambda: worker_pid(ctl_path) not in (0, pid))
    fake.awake = False
    eventually(lambda: rpc(ctl_path, "state.get", {"deviceId": console_id})["result"].get("power") == "standby",
               seconds=25)
    before = len(fake.poweron_packets)
    assert rpc(ctl_path, "send", {"deviceId": console_id, "commandId": "PowerOn", "phase": "fire",
                                  "deadlineMs": 1500, "configuration": {}})["ok"]
    eventually(lambda: fake.awake and len(fake.poweron_packets) > before)
    print("worker restart: console reloaded from the vault, wake still works")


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
    fake = FakeXbox(5050)
    fake.start()
    daemon = subprocess.Popen(args.service)
    try:
        check(args, root, ctl_path, vault, fake)
    finally:
        daemon.terminate()
        try:
            daemon.wait(timeout=5)
        except subprocess.TimeoutExpired:
            daemon.kill()
            daemon.wait()
        fake.stop()
        shutil.rmtree(root, ignore_errors=True)
    print("Xbox worker under the production jail: OK")


if __name__ == "__main__":
    main()
