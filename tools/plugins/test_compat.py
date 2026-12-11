"""Offline fixture for the supervisor's v1.1 surfaces: compatibility ingress,
the control socket, brokered vault/system syscalls and phased sends with lease
expiry.

Run inside Linux as root against the pinned hub service (the same container
tools/plugins/test_ingress.py uses). Only loopback and a disposable plugin root
are touched; no hub, TV or LAN device is contacted.
"""

import argparse
import http.client
import json
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import time

PLUGIN = "com.melodious.webos"


def eventually(fn, seconds=30):
    until = time.monotonic() + seconds
    last = None
    while time.monotonic() < until:
        try:
            result = fn()
            if result:
                return result
            last = result
        except (OSError, KeyError, IndexError, ValueError, json.JSONDecodeError):
            pass
        time.sleep(0.05)
    raise AssertionError(f"condition not met within deadline (last={last!r})")


def recv_exact(sock, size):
    chunks = b""
    while len(chunks) < size:
        chunk = sock.recv(size - len(chunks))
        if not chunk:
            raise OSError("short read")
        chunks += chunk
    return chunks


def ctl(path, request, timeout=6):
    """One framed request/reply over the supervisor's control socket."""
    payload = json.dumps(request, separators=(",", ":")).encode()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout)
        sock.connect(str(path))
        sock.sendall(struct.pack(">I", len(payload)) + payload)
        size = struct.unpack(">I", recv_exact(sock, 4))[0]
        return json.loads(recv_exact(sock, size))


def ctl_retry(path, request, seconds=30, accept=None):
    """A control request whose reply can be lost to a loaded supervisor.

    Transport failures are retried until the deadline; a well-formed reply is
    returned as soon as accept(reply) holds (or immediately when accept is
    None), so the caller's assertion on the reply still decides the test.
    """
    until = time.monotonic() + seconds
    last = None
    while time.monotonic() < until:
        try:
            reply = ctl(path, request)
            if accept is None or accept(reply):
                return reply
            last = reply
        except (OSError, KeyError, IndexError, ValueError, json.JSONDecodeError):
            pass
        time.sleep(0.05)
    raise AssertionError(f"control request not answered within deadline (last={last!r})")


def legacy_post(port, body, timeout=3):
    start = time.monotonic()
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        conn.request("POST", "/cmd", json.dumps(body), {"Content-Type": "application/json"})
        with conn.getresponse() as reply:
            return reply.status, reply.read(), (time.monotonic() - start) * 1000
    finally:
        conn.close()


def register(root, worker, index, plugin, generation=1):
    jail = root / "slots" / plugin / str(generation)
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(worker, jail / "worker")
    (jail / "worker").chmod(0o555)
    entry = root / "registry" / str(index)
    stage = entry.with_suffix(".tmp")
    stage.write_text(f"{plugin} {generation}\n")
    stage.replace(entry)


def check(args, root, status_path, ctl_path, webos_port):
    def worker():
        state = ctl(ctl_path, {"op": "state"})
        for item in state["workers"]:
            if item["id"] == PLUGIN:
                return item
        return None

    # Nothing is installed yet: the compatibility port must not be bound and
    # the main ingress still answers the engine.
    assert not port_open(webos_port), "compat port bound before the plugin was installed"
    status, body, _ = eventually(
        lambda: legacy_post(args.port, {"plugin": PLUGIN, "device": "dev1", "command": "toggle"}))
    assert status == 200 and body == b"", (status, body)

    register(root, args.worker, 0, PLUGIN)

    def ready_worker():
        item = worker()
        return item if item and item["health"] == "ready" else None

    # A worker that is merely slow to start (a loaded QEMU) is killed at its
    # hello deadline and, after five such kills, quarantined for 60 s before
    # the next start attempt (QUARANTINE_RETRY_MS in supervisor.c). The wait
    # must outlast that retry or a healthy worker flakes the test.
    ready = eventually(ready_worker, seconds=90)
    assert ready["minor"] == 1, ready

    # Compatibility ingress: the engine's legacy ControlSection record keeps its
    # fast 200 answer, and the work is brokered to the plugin worker.
    eventually(lambda: port_open(webos_port))

    def vault_ack():
        result = legacy_post(webos_port, {"device": "dev1", "command": "vault"})
        return result if result[0] == 200 else None

    status, body, ms = eventually(vault_ack)
    assert status == 200 and json.loads(body) == {"ok": True}, (status, body)
    assert ms <= 500, ms

    # The worker round-tripped its credentials through the brokered vault.
    record = root / "state" / PLUGIN / "vault" / "probe.last"
    eventually(lambda: record.exists() and record.read_text() == "melodious-vault-probe")
    assert (record.stat().st_mode & 0o777) == 0o600, oct(record.stat().st_mode)

    # The supervisor committed the legacy migration marker once the worker was
    # healthy (nothing was staged here: no legacy store exists in this fixture).
    eventually(lambda: (root / "state" / PLUGIN / "migrated.v1").exists())

    # The device's snapshot is published by the worker's state.changed event,
    # after its vault reply. Until that event is processed the supervisor
    # legitimately reports state=null/stale for the queued device, so poll
    # for the snapshot rather than asserting it in one read.
    def observed_device():
        state = ctl(ctl_path, {"op": "state"})["workers"][0]
        device = state["devices"][0]
        snapshot = device["state"]
        if (device["id"] == "dev1" and snapshot and snapshot.get("reachable") is True
                and snapshot.get("input") == "fire" and device["stale"] is False):
            return device
        return None

    device = eventually(observed_device)
    assert device["id"] == "dev1" and device["state"]["reachable"] is True, device
    assert device["state"]["input"] == "fire" and device["stale"] is False, device

    # Brokered system calls and a direct RPC through the control socket.
    def sent(reply):
        return bool(reply.get("ok")) and reply.get("result", {}).get("outcome") == "sent"

    wol = ctl_retry(ctl_path, {"op": "rpc", "plugin": PLUGIN, "method": "send",
                               "params": {"deviceId": "dev1", "commandId": "wol", "phase": "fire"}},
                    accept=sent)
    assert wol["ok"] and wol["result"]["outcome"] == "sent", wol
    arp = ctl_retry(ctl_path, {"op": "rpc", "plugin": PLUGIN, "method": "send",
                               "params": {"deviceId": "dev1", "commandId": "arp", "phase": "fire"}},
                    accept=sent)
    assert arp["ok"] and arp["result"]["outcome"] == "sent", arp

    # A held key is released by the supervisor when its lease expires, even
    # though nobody sends a release.
    held = ctl_retry(ctl_path, {"op": "rpc", "plugin": PLUGIN, "method": "send",
                                "params": {"deviceId": "dev1", "commandId": "hold-key", "phase": "press"}},
                     accept=lambda reply: bool(reply.get("ok")))
    assert held["ok"], held

    def released():
        for item in ctl(ctl_path, {"op": "state"})["workers"]:
            for dev in item["devices"]:
                if dev["id"] == "dev1" and dev["state"] and dev["state"]["input"] == "release":
                    return True
        return False

    eventually(released, seconds=30)

    # Unknown plugin and malformed control requests are refused, never fatal.
    assert ctl_retry(ctl_path, {"op": "rpc", "plugin": "com.example.absent", "method": "send",
                                "params": {}})["ok"] is False
    assert ctl_retry(ctl_path, {"op": "nonsense"})["ok"] is False
    assert ctl_retry(ctl_path, {"op": "reload"})["ok"] is True

    # Removing the plugin takes its compatibility listener with it.
    (root / "registry" / "0").unlink()
    eventually(lambda: ctl(ctl_path, {"op": "state"})["workers"] == [])
    eventually(lambda: not port_open(webos_port))
    status, body, _ = eventually(
        lambda: legacy_post(args.port, {"plugin": PLUGIN, "device": "dev1", "command": "toggle"}))
    assert status == 200 and body == b"", (status, body)


def port_open(port):
    with socket.socket() as sock:
        sock.settimeout(0.3)
        return sock.connect_ex(("127.0.0.1", port)) == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("--port", type=int, default=8097)
    parser.add_argument("--webos-port", type=int, default=18096)
    parser.add_argument("service", nargs="+")
    args = parser.parse_args()
    if os.getuid() != 0:
        parser.error("root is needed for the production privilege drop and jail")
    root = Path("/data/codex/plugins")
    status_path = Path("/var/volatile/melodious-plugins.sock")
    ctl_path = Path("/var/volatile/melodious-plugins-ctl.sock")
    for stale in (status_path, ctl_path):
        stale.unlink(missing_ok=True)
    status_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(root, ignore_errors=True)
    root.parent.mkdir(parents=True, exist_ok=True)
    root.mkdir(mode=0o700)
    (root / "registry").mkdir(mode=0o700)
    (root / "slots").mkdir(mode=0o700)
    env = dict(os.environ, MELODIOUS_WEBOS_PORT=str(args.webos_port),
               MELODIOUS_ANDROIDTV_PORT=str(args.webos_port + 1))
    daemon = subprocess.Popen(args.service, env=env)
    try:
        check(args, root, status_path, ctl_path, args.webos_port)
    finally:
        daemon.terminate()
        try:
            daemon.wait(timeout=5)
        except subprocess.TimeoutExpired:
            daemon.kill()
            daemon.wait()
        shutil.rmtree(root, ignore_errors=True)
    print("compat ingress, control socket, vault broker and hold leases: OK")


if __name__ == "__main__":
    main()
