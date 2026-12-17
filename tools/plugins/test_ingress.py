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


def eventually(fn, seconds=30):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        try:
            result = fn()
            if result:
                return result
        except (OSError, KeyError, IndexError, ValueError):
            pass
        time.sleep(0.02)
    raise AssertionError("condition not met within deadline")


def worker_status(path):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(10)
        sock.connect(str(path))
        with sock.makefile() as stream:
            decoded = json.load(stream)
    return {worker["id"]: worker for worker in decoded["workers"]}


def engine_send(port, command="toggle", plugin="example.dimmer", origin=None,
                device="dev1", revision=None):
    request = {"plugin": plugin, "device": device, "command": command}
    if revision is not None:
        request["revision"] = revision
    body = json.dumps(request)
    headers = {"Content-Type": "application/json"}
    if origin:
        headers["Origin"] = origin
    start = time.monotonic()
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        conn.request("POST", "/cmd", body, headers)
        with conn.getresponse() as reply:
            assert reply.status == 200 and reply.read() == b"", reply.status
    finally:
        conn.close()
    return (time.monotonic() - start) * 1000


def engine_send_retry(port, command="toggle", plugin="example.dimmer", origin=None, seconds=30,
                      device="dev1", revision=None):
    """engine_send that survives a connection shed under load.

    The ingress closes a connection without a reply when its client slots
    are full or its 150 ms client deadline passes before it is scheduled;
    in both cases the request was not forwarded (forwarding and the reply
    happen in the same step), so re-sending the same POST is safe. A wrong
    status still fails immediately: the assertion inside engine_send is
    not caught here. The returned timing is the successful attempt's.
    """
    until = time.monotonic() + seconds
    while True:
        try:
            return engine_send(port, command, plugin, origin, device, revision)
        except (OSError, http.client.HTTPException):
            if time.monotonic() >= until:
                raise
            time.sleep(0.02)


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

    def other_sent():
        try:
            return status("example.other")["sent"]
        except (OSError, KeyError, IndexError, ValueError):
            return None

    def send_other_confirmed():
        """One toggle to example.other, confirmed in its sent count.

        The ingress ACK is best-effort by design: a command can expire at
        its 350 ms deadline, or drop when the supervisor socket is full
        after the 120-toggle blast, and the ACK does not say so. Re-send
        only after a 2 s grace (any earlier attempt has passed its deadline
        and can no longer deliver), so confirmation cannot double-deliver.
        """
        before = None
        until = time.monotonic() + 30
        while before is None and time.monotonic() < until:
            before = other_sent()
            time.sleep(0.02)
        if before is None:
            raise AssertionError("example.other status never answered")
        # 90s, not 30s: if example.other itself was quarantined after
        # repeated slow hellos under load, it is not restarted for 60s and
        # every toggle until then is dropped by design.
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            if (other_sent() or 0) > before:
                return
            timings.append(engine_send_retry(port, plugin="example.other"))
            grace_until = time.monotonic() + 2
            while time.monotonic() < grace_until:
                if (other_sent() or 0) > before:
                    return
                time.sleep(0.02)
        raise AssertionError("example.other never took a toggle")

    timings = [eventually(lambda: engine_send(port))]
    # The status socket is bound by the supervisor child asynchronously;
    # the ingress ACK above can win that race under load.
    eventually(lambda: worker_status(status_path) == {})
    register(root, args.worker, 0, "example.dimmer")
    # Ready waits must outlast the supervisor's 60 s quarantine retry (see
    # test_compat.py): a slow-starting worker is not a failed one.
    ready = eventually(lambda: status()["health"] == "ready" and status(), seconds=90)
    if args.memory:
        children = Path(f"/proc/{daemon.pid}/task/{daemon.pid}/children").read_text().split()
        print("Linux host accounting (QEMU host overhead if applicable):",
              [private_kib(pid) for pid in [daemon.pid, *children, ready["pid"]]])
    timings.append(engine_send_retry(port))
    eventually(lambda: status()["sent"] == 1)
    timings.append(engine_send_retry(port, origin="http://example.invalid"))
    # No sleep: the ACK arrives only after the ingress has read the headers
    # and declined to forward this request, so the count cannot still move.
    assert status()["sent"] == 1
    register(root, args.worker, 1, "example.other")
    eventually(lambda: status("example.other")["health"] == "ready", seconds=90)
    completed = 0
    for failure in ("hang", "crash", "malformed", "oversize", "hang"):
        before = status()["pid"]
        timings.append(engine_send_retry(port, failure))
        with ThreadPoolExecutor(max_workers=12) as pool:
            timings.extend(pool.map(lambda _: engine_send_retry(port), range(120)))
        send_other_confirmed()
        completed += 1
        eventually(lambda: status()["pid"] != before)
        if failure == "hang" and status()["health"] == "quarantined":
            break
        eventually(lambda: status()["health"] == "ready", seconds=90)
        # Any queued toggles from the failing process were discarded.
        assert status()["sent"] == 1, status()
    assert status()["health"] == "quarantined", status()
    # A quarantine reached early (extra slow-start kills under load) breaks
    # the loop before every fault ran; example.other must still prove it
    # took one toggle per fault, so drive the remaining ones now.
    while completed < 5:
        send_other_confirmed()
        completed += 1
    eventually(lambda: status("example.other")["sent"] == 5)
    # Disabled plugin and a new generation still use the very same ingress.
    (root / "registry" / "0").unlink()
    eventually(lambda: "example.dimmer" not in worker_status(status_path))
    timings.append(engine_send_retry(port))
    register(root, args.worker, 0, "example.dimmer", generation=2)
    eventually(lambda: status()["generation"] == 2 and status()["health"] == "ready", seconds=90)
    timings.append(engine_send_retry(port))
    eventually(lambda: status()["sent"] == 1)
    p95 = statistics.quantiles(timings, n=20)[18]
    print(f"POST ACK: {len(timings)} samples, p95={p95:.1f} ms, max={max(timings):.1f} ms")
    assert p95 <= 50 and max(timings) <= 500


def check_row_commands(args, root, status_path, port):
    if not args.row_worker:
        return
    plugin = "example.rowcommands"
    register(root, args.row_worker, 2, plugin)

    def status():
        return worker_status(status_path)[plugin]

    eventually(lambda: status()["health"] == "ready" and status(), seconds=90)
    assert status()["minor"] == 2, status()
    state = root / "state" / plugin / "dev1"
    for directory in (root / "state", root / "state" / plugin, state):
        directory.mkdir(mode=0o700, exist_ok=True)
        directory.chmod(0o700)

    def settings(size):
        value = {
            "typeId": "rowfixture",
            "values": {
                "rows": [{"label": "One", "slot": "cmd1", "value": "x"}],
                "rowMarker": "row-settings-ok",
                "pad": "",
            },
        }
        raw = json.dumps(value, separators=(",", ":"))
        assert len(raw) <= size
        value["values"]["pad"] = "x" * (size - len(raw))
        encoded = json.dumps(value, separators=(",", ":"))
        assert len(encoded) == size
        return encoded

    revision = "rowrev1"
    (state / revision).write_text(settings(8192))
    (state / revision).chmod(0o600)
    engine_send_retry(port, "cmd1", plugin=plugin, revision=revision)
    eventually(lambda: status()["sent"] == 1)
    engine_send_retry(port, "cmd99", plugin=plugin, revision=revision)
    eventually(lambda: status()["failed"] == 1)
    assert status()["sent"] == 1, status()

    over = "rowrev2"
    (state / over).write_text(settings(8193))
    (state / over).chmod(0o600)
    engine_send_retry(port, "cmd1", plugin=plugin, revision=over)
    eventually(lambda: status()["failed"] == 2)
    assert status()["sent"] == 1 and status()["health"] == "ready", status()
    print("row commands: slot ID, 8192-byte settings and 8193-byte refusal verified")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("--row-worker", type=Path)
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
            check_row_commands(args, root, status_path, port)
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
