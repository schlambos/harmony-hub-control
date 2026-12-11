#!/usr/bin/env python3
"""The engine-facing compatibility port (127.0.0.1:8096) under a crashing, hanging, malformed or oversize
webOS worker, run by the shipped plugin-service in the production jail.

The webOS worker is registered under its real plugin id, but the fixture worker (tools/plugins/
fixture_worker.c) stands in for it, because it can be told to misbehave on demand through the command the
engine posts: `crash`, `hang`, `malformed`, `oversize`. The engine's legacy record is the 2.x one,
{"device","command"} to /cmd on the compatibility port, and every POST must be answered 200 {"ok":true} at once,
whatever the worker is doing. The bar is the framework's own: p95 <= 10 ms of ACK latency, and no ACK slower
than 500 ms. A second worker (a quiet one under another plugin id) must be unaffected.

Run in Linux as root, in the CI container or any container with qemu-user:

    cc -static -Os -o /tmp/plugin-fixture tools/plugins/fixture_worker.c
    python3 tools/plugins/test_compat_faults.py --worker /tmp/plugin-fixture qemu-mips payload/bin/plugin-service
"""
from __future__ import annotations

import argparse
import http.client
import json
import os
import shutil
import socket
import statistics
import struct
import subprocess
import time
from pathlib import Path

PLUGIN = "com.melodious.webos"
PORT = 18096


def eventually(fn, seconds=8.0):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        try:
            result = fn()
            if result:
                return result
        except (OSError, KeyError, ValueError, IndexError, json.JSONDecodeError):
            pass
        time.sleep(0.02)
    raise AssertionError("condition not met within deadline")


def recv_exact(sock, size):
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise OSError("short read")
        data += chunk
    return data


def state(ctl_path):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(3)
        sock.connect(str(ctl_path))
        payload = b'{"op":"state"}'
        sock.sendall(struct.pack(">I", len(payload)) + payload)
        size = struct.unpack(">I", recv_exact(sock, 4))[0]
        return {w["id"]: w for w in json.loads(recv_exact(sock, size))["workers"]}


def engine_post(command, device="webosfeedface"):
    """One legacy engine record. Returns (status, body, milliseconds)."""
    body = json.dumps({"device": device, "command": command})
    start = time.monotonic()
    conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=2)
    try:
        conn.request("POST", "/cmd", body, {"Content-Type": "application/json"})
        with conn.getresponse() as reply:
            data = reply.read()
            return reply.status, data, (time.monotonic() - start) * 1000
    finally:
        conn.close()


def register(root, worker, index, plugin):
    jail = root / "slots" / plugin / "1"
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(worker, jail / "worker")
    (jail / "worker").chmod(0o555)
    entry = root / "registry" / str(index)
    entry.with_suffix(".tmp").write_text(f"{plugin} 1\n")
    entry.with_suffix(".tmp").replace(entry)


def fresh_service(args, root, status_path, ctl_path):
    """A new plugin-service over a clean plugin root, so one fault's crash count never carries into the next."""
    for stale in (status_path, ctl_path):
        stale.unlink(missing_ok=True)
    status_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(root, ignore_errors=True)
    root.parent.mkdir(parents=True, exist_ok=True)
    root.mkdir(mode=0o700)
    (root / "registry").mkdir(mode=0o700)
    (root / "slots").mkdir(mode=0o700)
    env = dict(os.environ, MELODIOUS_WEBOS_PORT=str(PORT), MELODIOUS_ANDROIDTV_PORT=str(PORT + 1))
    daemon = subprocess.Popen(args.service, env=env)
    register(root, args.worker, 0, PLUGIN)
    register(root, args.worker, 1, "example.quiet")
    eventually(lambda: state(ctl_path)[PLUGIN]["health"] == "ready", seconds=15)
    eventually(lambda: state(ctl_path)["example.quiet"]["health"] == "ready")
    # The compatibility listener binds once the plugin is in the registry (and the previous run's socket is gone).
    eventually(lambda: engine_post("volumeup")[0] == 200, seconds=15)
    return daemon


def stop_service(daemon):
    daemon.terminate()
    try:
        daemon.wait(timeout=5)
    except subprocess.TimeoutExpired:
        daemon.kill()
        daemon.wait()


def run_phase(fault, ctl_path):
    before = state(ctl_path)[PLUGIN]
    lost_before = before["dropped"] + before["expired"] + before["failed"]
    pids = {before["pid"]}
    times = []
    for i in range(60):
        # Every tenth record is the fault (a crash or a hang takes the worker down for a moment, which is
        # exactly when the engine's following records must still be answered at once).
        command = fault if fault != "steady" and i % 10 == 0 else "volumeup"
        status, body, ms = engine_post(command)
        assert status == 200 and json.loads(body) == {"ok": True}, (fault, command, status, body)
        times.append(ms)
        time.sleep(0.02)
        pids.add(state(ctl_path)[PLUGIN]["pid"])
    after = state(ctl_path)[PLUGIN]
    lost = after["dropped"] + after["expired"] + after["failed"] - lost_before
    print(f"  {fault}: records the worker did not take = {lost}, worker pids seen = {sorted(pids - {0})}, health = {after['health']}")
    # Proof the fault reached the worker and the engine was answered anyway: a crash or an oversize frame gets
    # the worker replaced; a hang or a malformed reply makes the hub lose records it could not deliver
    # (dropped, expired or failed), yet every POST above was a 200 within the bar.
    if fault in ("crash", "oversize"):
        assert len(pids - {0}) > 1, f"{fault}: the worker was never replaced, so the fault never arrived ({pids})"
    elif fault != "steady":
        assert lost > 0, f"{fault}: no record was lost, so the fault never arrived ({after})"
    # The other plugin was never disturbed by any of it.
    quiet = state(ctl_path)["example.quiet"]
    assert quiet["health"] == "ready" and quiet["pid"] > 0, quiet
    return statistics.quantiles(times, n=20)[18], max(times), len(times)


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
    results = {}
    try:
        for fault in ("steady", "crash", "hang", "malformed", "oversize"):
            daemon = fresh_service(args, root, status_path, ctl_path)
            try:
                results[fault] = run_phase(fault, ctl_path)
                if fault == "oversize":
                    # Malformed JSON and a non-record body are still ACKed at once (the ingress never judges the engine).
                    for raw in (b"{", b"not json", b"[]"):
                        conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=2)
                        start = time.monotonic()
                        conn.request("POST", "/cmd", raw, {"Content-Type": "application/json"})
                        reply = conn.getresponse()
                        reply.read()
                        ms = (time.monotonic() - start) * 1000
                        conn.close()
                        assert reply.status == 200 and ms <= 100, (raw, reply.status, ms)
            finally:
                stop_service(daemon)
        for fault, (p95, worst, count) in results.items():
            print(f"compat ACK, worker {fault}: {count} POSTs, p95={p95:.1f} ms, max={worst:.1f} ms")
            assert p95 <= 10, f"{fault}: p95 {p95:.1f} ms is over the 10 ms bar"
            assert worst <= 500, f"{fault}: slowest ACK {worst:.1f} ms is over 500 ms"
        print("compat ingress under a crashing, hanging, malformed or oversize worker: OK")
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    main()
