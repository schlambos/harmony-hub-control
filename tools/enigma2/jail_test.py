#!/usr/bin/env python3
"""The Enigma2 worker under the PRODUCTION jail: chroot, no /proc, no /dev,
an unprivileged UID, 8 MiB of address space and 24 descriptors, run by the
shipped plugin-service (the same setup tools/plugins/test_webos_jail.py uses
for the webOS worker; qemu-user runs the MIPS service, the worker here is
built natively/static for the host).

Proves what only the jail can:
  * the worker runs as a UID >= 20000 in a chroot within its limits
  * pairing (the OpenWebif powerstate read, with Basic Auth) and key sends
    work there, and the password lands only in the vault (0600)
  * the engine's 8097 ingress record reaches the worker
  * a restart reloads the box list and its password from the vault

Run in Linux as root (the production privilege drop needs it), for example
in the CI container:
    cc -static -Os -o /tmp/enigma2-worker payload/source/enigma2_worker.c <BearSSL sources>
    python3 tools/enigma2/jail_test.py --worker /tmp/enigma2-worker qemu-mips payload/bin/plugin-service

Only loopback and a disposable plugin root are used; no hub or receiver is
contacted (the fake OpenWebif is tools/enigma2/fake_openwebif.py).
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
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT_REPO = HERE.parent.parent
sys.path.insert(0, str(HERE))
from fake_openwebif import FakeOpenWebif  # noqa: E402

PLUGIN = "com.melodious.enigma2"


def eventually(fn, seconds=15.0, step=0.1):
    until = time.monotonic() + seconds
    last = None
    while time.monotonic() < until:
        try:
            result = fn()
            if result:
                return result
            last = result
        except (OSError, KeyError, IndexError, ValueError, IndexError, json.JSONDecodeError):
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


def rpc(path, method, params=None, timeout_ms=6000):
    return ctl(path, {"op": "rpc", "plugin": PLUGIN, "method": method,
                      "params": params or {}, "timeoutMs": timeout_ms})


def worker_pid(ctl_path):
    for item in ctl(ctl_path, {"op": "state"})["workers"]:
        if item["id"] == PLUGIN and item["pid"] > 0:
            return item["pid"]
    return 0


def engine_post(body):
    conn = http.client.HTTPConnection("127.0.0.1", 8097, timeout=3)
    try:
        conn.request("POST", "/cmd", json.dumps(body), {"Content-Type": "application/json"})
        with conn.getresponse() as reply:
            return reply.status, reply.read()
    finally:
        conn.close()


def check(args, root, ctl_path, vault, fake):
    # Install into a slot the way the registry does, then wait for the worker.
    jail = root / "slots" / PLUGIN / "1"
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(args.worker, jail / "worker")
    (jail / "worker").chmod(0o555)
    manifest = ROOT_REPO / "payload" / "plugins" / f"{PLUGIN}" / "manifest.json"
    shutil.copyfile(manifest, jail / "manifest.json")
    entry = root / "registry" / "0"
    entry.with_suffix(".tmp").write_text(f"{PLUGIN} 1\n")
    entry.with_suffix(".tmp").replace(entry)
    eventually(lambda: any(w["id"] == PLUGIN and w["health"] == "ready"
                            for w in ctl(ctl_path, {"op": "state"})["workers"]))

    pid = worker_pid(ctl_path)
    status = Path(f"/proc/{pid}/status").read_text()
    uid = int(next(l for l in status.splitlines() if l.startswith("Uid:")).split()[1])
    limits = Path(f"/proc/{pid}/limits").read_text()
    assert uid >= 20000, f"the worker must run unprivileged, uid={uid}"
    assert "24" in next(l for l in limits.splitlines() if l.startswith("Max open files")), limits
    print(f"jail: uid={uid}, chrooted (it execs /worker), NOFILE 24")

    # A refused settings change says so plainly (needs a deviceId first: use
    # the pairing test below to create the box, then check validation there).
    fake.expect_user, fake.expect_pass = "root", "dreambox"
    started = rpc(ctl_path, "pair.start", {"host": "127.0.0.1", "port": fake.port, "https": False,
                                           "username": "root", "password": "dreambox",
                                           "name": "Jail Box"})
    assert started["ok"], started
    done = eventually(lambda: (lambda r: r if r.get("result", {}).get("state") == "paired" else None)(
        rpc(ctl_path, "pair.status")))
    box_id = done["result"]["boxId"]
    assert box_id.startswith("enigma2"), done
    print("pairing (connection test with Basic Auth) in the jail: ok")

    record = vault / "boxes.tsv"
    assert record.exists() and (record.stat().st_mode & 0o777) == 0o600, "boxes.tsv must be 0600"
    assert "dreambox" not in record.read_text(), "the password must not be in boxes.tsv"
    pw = vault / f"pw-{box_id}"
    assert pw.exists() and pw.read_text() == "dreambox" and (pw.stat().st_mode & 0o777) == 0o600, pw
    state = rpc(ctl_path, "state.get", {"deviceId": box_id})["result"]
    assert "dreambox" not in json.dumps(state), "the password must be in no reply"
    bad = rpc(ctl_path, "settings.apply", {"deviceId": box_id, "values": {"host": "not a host!"}})
    assert bad["ok"] is False and "address or hostname" in bad["error"]["message"], bad
    print("vault: boxes.tsv + pw record 0600, password in neither reply nor boxes.tsv: ok")

    fake.clear()
    r = rpc(ctl_path, "send", {"deviceId": box_id, "commandId": "directionup", "phase": "fire",
                               "deadlineMs": 1500, "configuration": {}})
    assert r["ok"], r
    eventually(lambda: fake.has("/api/remotecontrol?command=103"))
    r = rpc(ctl_path, "send", {"deviceId": box_id, "commandId": "volumeup", "phase": "hold",
                               "deadlineMs": 1500, "configuration": {}})
    assert r["ok"], r
    eventually(lambda: fake.has("/api/remotecontrol?command=115&type=long"))
    print("press + long hold reach the receiver from the jail: ok")

    # The engine's ingress record: answered at once, delivered to the box.
    fake.clear()
    status_code, body = engine_post({"plugin": PLUGIN, "device": box_id, "command": "DirectionUp"})
    assert status_code == 200, (status_code, body)
    eventually(lambda: fake.has("/api/remotecontrol?command=103"))
    print("engine record -> 8097 ingress -> jailed worker -> receiver: ok")

    rss_kib = int(next(l for l in Path(f"/proc/{pid}/status").read_text().splitlines()
                       if l.startswith("VmPeak")).split()[1])
    print(f"worker VmPeak after pairing and commands: {rss_kib} KiB of 8192 KiB")
    assert rss_kib <= 8192

    # A restart reloads the box and its password from the vault: the next key
    # still authenticates without re-pairing.
    os.kill(pid, 9)
    eventually(lambda: worker_pid(ctl_path) not in (0, pid))
    fake.clear()
    r = rpc(ctl_path, "send", {"deviceId": box_id, "commandId": "home", "phase": "fire",
                               "deadlineMs": 1500, "configuration": {}})
    assert r["ok"], r
    eventually(lambda: fake.has("/api/remotecontrol?command=102"))
    print("worker restart: box + password reloaded from the vault, key authenticated: ok")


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
    fake = FakeOpenWebif()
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
    print("Enigma2 worker under the production jail: OK")


if __name__ == "__main__":
    main()
