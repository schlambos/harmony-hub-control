"""Offline fixture for the independent ingress and supervised workers.

Run inside Linux as root, against the pinned hub service, or invoke from
tools/hub-emu/run.sh's container. Only loopback is used.
"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import http.client
import json
import os
from pathlib import Path
import shutil
import socket
import statistics
import subprocess
import tempfile
import time


def eventually(fn, seconds=6):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        try:
            result = fn()
            if result:
                return result
        except (OSError, KeyError):
            pass
        time.sleep(0.02)
    raise AssertionError("condition not met within deadline")


def worker_status(path):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(1)
        sock.connect(str(path))
        with sock.makefile() as stream:
            decoded = json.load(stream)
    return {worker["id"]: worker for worker in decoded["workers"]}


def engine_send(port, command="toggle", plugin="example.dimmer", origin=None):
    body = json.dumps({"plugin": plugin, "device": "dev1", "command": command})
    headers = {"Content-Type": "application/json"}
    if origin:
        headers["Origin"] = origin
    start = time.monotonic()
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        conn.request("POST", "/cmd", body, headers)
        with conn.getresponse() as reply:
            assert reply.status == 200 and reply.read() == b"", reply.status
    finally:
        conn.close()
    return (time.monotonic() - start) * 1000


def register(root, fixture, index, plugin, generation=1):
    jail = root / "slots" / plugin / str(generation)
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(fixture, jail / "worker")
    (jail / "worker").chmod(0o555)
    entry = root / "registry" / str(index)
    stage = entry.with_suffix(".tmp")
    stage.write_text(f"{plugin} {generation}\n")
    stage.replace(entry)


def private_kib(pid):
    result = {}
    for line in Path(f"/proc/{pid}/smaps_rollup").read_text().splitlines():
        fields = line.split()
        if len(fields) > 1 and fields[0] in {"Pss:", "Rss:", "Private_Dirty:", "Private_Clean:"}:
            result[fields[0][:-1]] = int(fields[1])
    return result


def check(args, root, status_path, port, daemon):
    def status(plugin="example.dimmer"):
        return worker_status(status_path)[plugin]

    timings = [eventually(lambda: engine_send(port))]
    assert worker_status(status_path) == {}
    register(root, args.worker, 0, "example.dimmer")
    ready = eventually(lambda: status()["health"] == "ready" and status())
    if args.memory:
        children = Path(f"/proc/{daemon.pid}/task/{daemon.pid}/children").read_text().split()
        print("Linux host accounting (QEMU host overhead if applicable):",
              [private_kib(pid) for pid in [daemon.pid, *children, ready["pid"]]])
    timings.append(engine_send(port))
    eventually(lambda: status()["sent"] == 1)
    timings.append(engine_send(port, origin="http://example.invalid"))
    time.sleep(0.1)
    assert status()["sent"] == 1
    register(root, args.worker, 1, "example.other")
    eventually(lambda: status("example.other")["health"] == "ready")
    for failure in ("hang", "crash", "malformed", "oversize", "hang"):
        before = status()["pid"]
        timings.append(engine_send(port, failure))
        with ThreadPoolExecutor(max_workers=12) as pool:
            timings.extend(pool.map(lambda _: engine_send(port), range(120)))
        timings.append(engine_send(port, plugin="example.other"))
        eventually(lambda: status()["pid"] != before)
        if failure == "hang" and status()["health"] == "quarantined":
            break
        eventually(lambda: status()["health"] == "ready")
        # Any queued toggles from the failing process were discarded.
        assert status()["sent"] == 1, status()
    assert status()["health"] == "quarantined", status()
    eventually(lambda: status("example.other")["sent"] == 5)
    # Disabled plugin and a new generation still use the very same ingress.
    (root / "registry" / "0").unlink()
    eventually(lambda: "example.dimmer" not in worker_status(status_path))
    timings.append(engine_send(port))
    register(root, args.worker, 0, "example.dimmer", generation=2)
    eventually(lambda: status()["generation"] == 2 and status()["health"] == "ready")
    timings.append(engine_send(port))
    eventually(lambda: status()["sent"] == 1)
    p95 = statistics.quantiles(timings, n=20)[18]
    print(f"POST ACK: {len(timings)} samples, p95={p95:.1f} ms, max={max(timings):.1f} ms")
    assert p95 <= 50 and max(timings) <= 500


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("--memory", action="store_true")
    parser.add_argument("--production-layout", action="store_true")
    parser.add_argument("service", nargs="+")
    args = parser.parse_args()
    if os.getuid() != 0:
        parser.error("root is needed for the production privilege drop and jail")
    with tempfile.TemporaryDirectory(prefix="plugins-test-") as tmp:
        if args.production_layout:
            root = Path("/data/codex/plugins")
            status_path = Path("/var/volatile/melodious-plugins.sock")
            port = 8097
        else:
            root = Path(tmp) / "plugins"
            status_path = Path(tmp) / "status"
            with socket.socket() as sock:
                sock.bind(("127.0.0.1", 0))
                port = sock.getsockname()[1]
            args.service.extend([str(root), str(status_path), str(port)])
        root.parent.mkdir(parents=True, exist_ok=True)
        # A pre-existing root means this isn't a fresh disposable fixture.
        root.mkdir(mode=0o700)
        (root / "registry").mkdir(mode=0o700)
        (root / "slots").mkdir(mode=0o700)
        status_path.parent.mkdir(parents=True, exist_ok=True)
        daemon = subprocess.Popen(args.service)
        try:
            check(args, root, status_path, port, daemon)
        finally:
            daemon.terminate()
            try:
                daemon.wait(timeout=5)
            except subprocess.TimeoutExpired:
                daemon.kill()
                daemon.wait()
            shutil.rmtree(root)


if __name__ == "__main__":
    main()
