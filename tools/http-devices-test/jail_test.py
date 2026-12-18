#!/usr/bin/env python3
"""Run the HTTP worker against a fake plug through the real plugin supervisor.

Default mode uses the shipped production service and proves chroot, UID and
resource limits with a native static worker. --test-service uses the test-only
service and MELODIOUS_TEST_EXEC_WRAPPER to run the packaged MIPS worker under
QEMU without chroot. tools/http-devices-test/namespace.sh supplies the fake at
10.200.1.2; the hub side of the veth is 10.200.1.1. No external network is used.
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

PLUGIN = "com.melodious.http"
PLUG_HOST = "10.200.1.2"
HUB_HOST = "10.200.1.1"
PLUG_PORT = 8080


def eventually(fn, seconds=20, step=0.05):
    deadline = time.monotonic() + seconds
    last = None
    while time.monotonic() < deadline:
        try:
            last = fn()
            if last:
                return last
        except (OSError, KeyError, IndexError, ValueError, json.JSONDecodeError):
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


def rpc(path, method, params=None, timeout_ms=5000):
    return ctl(path, {"op": "rpc", "plugin": PLUGIN, "method": method,
                      "params": params or {}, "timeoutMs": timeout_ms})


def configuration(host=PLUG_HOST, port=PLUG_PORT):
    return {
        "typeId": "httpdevice",
        "values": {
            "host": host,
            "port": port,
            "poweronmethod": "get",
            "poweronpath": "/rpc/Switch.Set?id=0&on=true",
            "poweroffmethod": "get",
            "poweroffpath": "/rpc/Switch.Set?id=0&on=false",
            "commands": [
                {"label": "Custom Off", "slot": "cmd1", "method": "get",
                 "path": "/rpc/Switch.Set?id=0&on=false"},
                {"label": "Missing", "slot": "cmd2", "method": "get", "path": "/not-found"},
            ],
        },
    }


def plug_power():
    conn = http.client.HTTPConnection(PLUG_HOST, PLUG_PORT, timeout=1)
    try:
        conn.request("GET", "/rpc/Switch.GetStatus?id=0")
        reply = conn.getresponse()
        return json.loads(reply.read())["output"]
    finally:
        conn.close()


def engine_post(port, body):
    started = time.monotonic()
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    try:
        conn.request("POST", "/cmd", json.dumps(body), {"Content-Type": "application/json"})
        with conn.getresponse() as reply:
            return reply.status, reply.read(), time.monotonic() - started
    finally:
        conn.close()


def worker_pid(ctl_path):
    for item in ctl(ctl_path, {"op": "state"})["workers"]:
        if item["id"] == PLUGIN and item["pid"] > 0:
            return item["pid"]
    return 0


def register(root, worker):
    jail = root / "slots" / PLUGIN / "1"
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(worker, jail / "worker")
    (jail / "worker").chmod(0o555)
    entry = root / "registry" / "0"
    entry.with_suffix(".tmp").write_text(f"{PLUGIN} 1\n")
    entry.with_suffix(".tmp").replace(entry)


def wait_worker_state(ctl_path, device, predicate):
    def read():
        for worker in ctl(ctl_path, {"op": "state"})["workers"]:
            if worker["id"] != PLUGIN:
                continue
            for item in worker["devices"]:
                if item["id"] == device and item.get("state") and predicate(item):
                    return item
        return None
    return eventually(read)


def check(args, root, ctl_path, port):
    register(root, args.worker)
    eventually(lambda: any(w["id"] == PLUGIN and w["health"] == "ready" and w["minor"] == 2
                           for w in ctl(ctl_path, {"op": "state"})["workers"]), seconds=40)
    pid = worker_pid(ctl_path)
    assert pid > 0

    if not args.test_service:
        status = Path(f"/proc/{pid}/status").read_text()
        uid = int(next(line for line in status.splitlines() if line.startswith("Uid:")).split()[1])
        limits = Path(f"/proc/{pid}/limits").read_text()
        assert uid >= 20000, uid
        address_space = next(line for line in limits.splitlines() if line.startswith("Max address space"))
        assert "unlimited" in address_space or "8388608" in address_space, address_space
        assert "24" in next(line for line in limits.splitlines() if line.startswith("Max open files"))
        assert "1" in next(line for line in limits.splitlines() if line.startswith("Max processes"))
        assert "0" in next(line for line in limits.splitlines() if line.startswith("Max file size")).split()[3:5][0]
        assert not os.path.exists("/worker")
        print(f"production jail: uid={uid}, NOFILE=24, NPROC=1, FSIZE=0, chroot: OK")

    config = configuration()
    applied = rpc(ctl_path, "settings.apply", {
        "deviceId": "plug1", "revision": "r1", "configuration": config,
    })
    assert applied["ok"], applied

    # A row-backed custom slot reaches the fake through the real supervisor.
    sent = rpc(ctl_path, "send", {
        "deviceId": "plug1", "commandId": "cmd1", "phase": "fire",
        "deadlineMs": 2000, "configuration": config,
    })
    assert sent["ok"] and sent["result"]["outcome"] == "queued", sent
    state = eventually(lambda: (lambda reply: reply["result"] if reply.get("ok") and
                                reply["result"].get("error") == "cmd1: HTTP 200; success" else None)(
                                    rpc(ctl_path, "state.get", {"deviceId": "plug1"})))
    assert state["reachable"] is True and state["keys_sent"] == 1 and state["connects"] == 1, state

    sent = rpc(ctl_path, "send", {
        "deviceId": "plug1", "commandId": "poweron", "phase": "fire",
        "deadlineMs": 2000, "configuration": config,
    })
    assert sent["ok"], sent
    eventually(lambda: plug_power() is True)
    eventually(lambda: rpc(ctl_path, "state.get", {"deviceId": "plug1"})["result"].get("error") ==
               "poweron: HTTP 200; success")

    # A non-2xx answer is reachable but not a successful command.
    sent = rpc(ctl_path, "send", {
        "deviceId": "plug1", "commandId": "cmd2", "phase": "fire",
        "deadlineMs": 2000, "configuration": config,
    })
    assert sent["ok"], sent
    state = eventually(lambda: (lambda reply: reply["result"] if reply.get("ok") and
                                reply["result"].get("error") == "cmd2: HTTP 404; failed" else None)(
                                    rpc(ctl_path, "state.get", {"deviceId": "plug1"})))
    assert state["reachable"] is True and state["keys_sent"] == 2 and state["connects"] == 3, state

    sent = rpc(ctl_path, "send", {
        "deviceId": "plug1", "commandId": "poweroff", "phase": "fire",
        "deadlineMs": 2000, "configuration": config,
    })
    assert sent["ok"], sent
    eventually(lambda: plug_power() is False)
    state = eventually(lambda: (lambda reply: reply["result"] if reply.get("ok") and
                                reply["result"].get("error") == "poweroff: HTTP 200; success" else None)(
                                    rpc(ctl_path, "state.get", {"deviceId": "plug1"})))
    assert state["keys_sent"] == 3 and state["connects"] == 4, state
    print("custom slot, discrete power, HTTP 200 and non-2xx outcomes: OK")

    # Public, loopback and the hub's own private address are refused before I/O.
    for index, host in enumerate(("8.8.8.8", "127.0.0.1", HUB_HOST)):
        refused = rpc(ctl_path, "send", {
            "deviceId": f"guard{index}", "commandId": "poweron", "phase": "fire",
            "deadlineMs": 2000, "configuration": configuration(host=host),
        })
        assert not refused["ok"] and refused["error"]["code"] == "invalid", refused
    print("public, loopback and own-interface guards: OK")

    refused = rpc(ctl_path, "send", {
        "deviceId": "refused", "commandId": "poweron", "phase": "fire",
        "deadlineMs": 2000, "configuration": configuration(port=8081),
    })
    assert refused["ok"] and refused["result"]["outcome"] == "queued", refused
    eventually(lambda: "Connection failed" in rpc(ctl_path, "state.get", {"deviceId": "refused"})["result"].get("error", ""))
    assert worker_pid(ctl_path) == pid, "a refused connection restarted the worker"

    # The engine's normal ingress reads the revisioned settings, ACKs first,
    # and the packaged worker subsequently operates the fake plug.
    device_root = root / "state" / PLUGIN / "engine1"
    device_root.mkdir(parents=True, mode=0o700, exist_ok=True)
    for directory in (root / "state", root / "state" / PLUGIN, device_root):
        directory.chmod(0o700)
    settings = device_root / "r1"
    settings.write_text(json.dumps(config, separators=(",", ":")))
    settings.chmod(0o600)
    sent = rpc(ctl_path, "send", {
        "deviceId": "engine1", "commandId": "poweroff", "phase": "fire",
        "deadlineMs": 2000, "configuration": config,
    })
    assert sent["ok"], sent
    eventually(lambda: plug_power() is False)
    status, body, elapsed = engine_post(port, {
        "plugin": PLUGIN, "device": "engine1", "command": "poweron", "revision": "r1",
    })
    assert status == 200 and body == b"" and elapsed < 0.5, (status, body, elapsed)
    eventually(lambda: plug_power() is True)
    observed = wait_worker_state(ctl_path, "engine1",
                                 lambda item: item.get("outcome") == "observed" and
                                 item["state"].get("error") == "poweron: HTTP 200; success")
    assert observed["state"]["reachable"] is True
    print(f"compat ingress ACK ({elapsed * 1000:.1f} ms) -> revisioned settings -> fake plug: OK")

    # A bad command is a plain error, not a crash or a malformed response.
    bad = rpc(ctl_path, "send", {
        "deviceId": "engine1", "commandId": "cmd30", "phase": "fire",
        "deadlineMs": 2000, "configuration": config,
    })
    assert not bad["ok"] and bad["error"]["code"] == "invalid", bad
    assert worker_pid(ctl_path) == pid

    vault = root / "state" / PLUGIN / "vault"
    assert not vault.exists() or not any(vault.iterdir()), "this no-secret plugin created vault data"
    if not args.test_service:
        status = Path(f"/proc/{pid}/status").read_text()
        peak = int(next(line for line in status.splitlines() if line.startswith("VmPeak")).split()[1])
        print(f"worker VmPeak after commands: {peak} KiB of 8192 KiB")
        assert peak <= 8192, peak
    print("invalid-command fault handling and no-vault behavior: OK")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("--test-service", action="store_true")
    parser.add_argument("service", nargs="+")
    args = parser.parse_args()
    if os.getuid() != 0:
        parser.error("root is needed for the production privilege drop and network namespace")

    root = Path("/data/codex/plugins")
    status_path = Path("/var/volatile/melodious-plugins.sock")
    ctl_path = Path("/var/volatile/melodious-plugins-ctl.sock")
    port = 8097
    for stale in (status_path, ctl_path):
        stale.unlink(missing_ok=True)
    status_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(root, ignore_errors=True)
    root.mkdir(parents=True, mode=0o700)
    (root / "registry").mkdir(mode=0o700)
    (root / "slots").mkdir(mode=0o700)
    daemon = subprocess.Popen(args.service, env=dict(os.environ))
    try:
        check(args, root, ctl_path, port)
    finally:
        daemon.terminate()
        try:
            daemon.wait(timeout=5)
        except subprocess.TimeoutExpired:
            daemon.kill()
            daemon.wait()
        shutil.rmtree(root, ignore_errors=True)
    print(("QEMU MIPS worker" if args.test_service else "production jail worker") + ": OK")


if __name__ == "__main__":
    main()
