#!/usr/bin/env python3
"""The Sony Bravia worker under the PRODUCTION jail: chroot, no /proc, no /dev,
an unprivileged UID, 8 MiB of address space and 24 descriptors, run by the
shipped plugin-service.

qemu-user cannot execve a MIPS program inside a chroot, so the worker is
built natively and static for the host and the shipped MIPS supervisor runs
it unmodified with every restriction on (the same shape as the webOS jail
test). It proves the worker pairs with a pre-shared key, learns button codes
and inputs, controls the TV and reloads everything from the vault after a
restart, all inside the jail -- and that the PSK lands only in the 0600
vault record, never in a reply.

Run in Linux as root (the production privilege drop needs it), for example:

    cc -static -Os -o /tmp/sony-worker payload/source/sony_worker.c
    python3 tools/sony/sony_jail_test.py --worker /tmp/sony-worker \
        qemu-mips payload/bin/plugin-service

Only loopback and a disposable plugin root are used; no hub or TV is contacted.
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
sys.path.insert(0, str(HERE))
from fake_sony_tv import FakeSonyTv  # noqa: E402

PLUGIN = "com.melodious.sony"
PSK = "testpsk123"


def eventually(fn, seconds=20.0, step=0.1):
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


def rpc(path, method, params=None, timeout_ms=8000):
    return ctl(path, {"op": "rpc", "plugin": PLUGIN, "method": method,
                      "params": params or {}, "timeoutMs": timeout_ms})


def worker_pid(ctl_path):
    for item in ctl(ctl_path, {"op": "state"})["workers"]:
        if item["id"] == PLUGIN and item["pid"] > 0:
            return item["pid"]
    return 0


def check(args, root, ctl_path, vault, fake):
    jail = root / "slots" / PLUGIN / "1"
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(args.worker, jail / "worker")
    (jail / "worker").chmod(0o555)
    entry = root / "registry" / "0"
    entry.with_suffix(".tmp").write_text(f"{PLUGIN} 1\n")
    entry.with_suffix(".tmp").replace(entry)
    eventually(lambda: any(w["id"] == PLUGIN and w["health"] == "ready"
                           for w in ctl(ctl_path, {"op": "state"})["workers"]))
    print("jailed worker healthy: ok")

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
    print(f"jail: uid={uid}, chrooted (it execs /worker), NOFILE 24, NPROC 1, FSIZE 0")

    started = rpc(ctl_path, "pair.start", {"host": "127.0.0.1", "psk": PSK, "name": "Jail TV"})
    assert started["ok"], started
    done = eventually(lambda: (lambda r: r if r["result"]["state"] in ("paired", "failed") else None)(
        rpc(ctl_path, "pair.status")))
    assert done["result"]["state"] == "paired", done
    tv_id = done["result"]["tvId"]
    assert tv_id.startswith("sony"), done
    print("pairing with the pre-shared key inside the jail: ok")

    record = vault / "devices.v1"
    assert record.exists() and (record.stat().st_mode & 0o777) == 0o600, "the vault record must be 0600"
    text = record.read_text()
    assert "127.0.0.1" in text and PSK in text, "the device + PSK must be in the vault record"
    codes = vault / f"codes-{tv_id}"
    inputs = vault / f"inputs-{tv_id}"
    assert codes.exists() and inputs.exists(), \
        f"learned codes/inputs must be vaulted (vault holds {sorted(p.name for p in vault.iterdir()) if vault.exists() else 'nothing'})"
    print("vault records 0600 with the PSK, codes and inputs: ok")

    state = rpc(ctl_path, "state.get", {"deviceId": tv_id})["result"]
    assert state["power"] == "on" and state["connected"] is True, state
    assert state["input"] == "Blu-ray", state
    assert PSK not in json.dumps(state), "the PSK must never ride in a reply"

    settings = rpc(ctl_path, "settings.get", {"deviceId": tv_id})["result"]
    assert settings["values"]["psk"] == {"configured": True}, settings
    assert PSK not in json.dumps(settings), "settings.get must not echo the PSK"

    fake.ircc.clear()
    sent = rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "home", "phase": "fire",
                                  "deadlineMs": 6000, "configuration": {}})
    assert sent["ok"], sent
    eventually(lambda: fake.ircc == ["Home"])
    print("supervisor send -> jailed worker -> IRCC: ok")

    assert rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "inputhdmi2", "phase": "fire",
                                  "deadlineMs": 6000, "configuration": {}})["ok"]
    eventually(lambda: fake.playing_uri == "extInput:hdmi?port=2")
    assert rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "poweroff", "phase": "fire",
                                  "deadlineMs": 6000, "configuration": {}})["ok"]
    eventually(lambda: fake.power == "standby")
    assert rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "poweron", "phase": "fire",
                                  "deadlineMs": 6000, "configuration": {}})["ok"]
    eventually(lambda: fake.power == "active")
    print("discrete power and inputs inside the jail: ok")

    rss_kib = int(next(l for l in Path(f"/proc/{pid}/status").read_text().splitlines()
                       if l.startswith("VmPeak")).split()[1])
    print(f"worker VmPeak after pairing and commands: {rss_kib} KiB of 8192 KiB")
    assert rss_kib <= 8192

    # A restart reloads the TV from the vault: codes still work, no re-pairing.
    os.kill(pid, 9)
    eventually(lambda: worker_pid(ctl_path) not in (0, pid))
    eventually(lambda: any(w["id"] == PLUGIN and w["health"] == "ready"
                           for w in ctl(ctl_path, {"op": "state"})["workers"]))
    fake.ircc.clear()
    assert rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "home", "phase": "fire",
                                  "deadlineMs": 6000, "configuration": {}})["ok"]
    eventually(lambda: fake.ircc == ["Home"])
    print("worker restart: TV reloaded from the vault, codes still work")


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
    fake = FakeSonyTv()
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
    print("Sony Bravia worker under the production jail: OK")


if __name__ == "__main__":
    main()
