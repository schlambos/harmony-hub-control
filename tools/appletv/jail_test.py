#!/usr/bin/env python3
"""The Apple TV worker under the PRODUCTION jail: chroot, no /proc, no /dev,
an unprivileged UID, 8 MiB of address space and 24 descriptors, run by the
shipped plugin-service.

The worker is built natively and static for the host running this test
(qemu-user cannot execve a MIPS program inside a chroot, so the MIPS half
is the qemu-user suite in worker_test.py). This is the other half: it proves
what only the jail can:

  * the worker runs as a UID >= 20000, in a chroot, with the production
    limits, and still pairs (hello entropy seeds the PRNG: no /dev/urandom)
  * the HAP credentials live in the hub's vault (0600) and in no reply
  * a restart reloads the vault and reconnects with the stored pairing
  * requests sent while the pairing math runs are answered, and the hub's
    450 ms health limit never kills the worker. Build the worker with
    -DATV_TEST_MONTYMUL_US=700 to run that math at hub speed (test builds
    only; tools/appletv/worker_test.py proves the shipped one lacks it).

Run in Linux as root, for example in the CI container:

    cc -static -Os -w -I<bearssl>/inc -I<bearssl>/src \\
      -Ithird_party/monocypher -Ipayload/source -o /tmp/appletv-worker \\
      payload/source/appletv_worker.c payload/source/appletv/*.c \\
      payload/source/plugins/sdk/worker_{util,json,runtime}.c \\
      third_party/monocypher/*.c <BearSSL sources>
    python3 tools/appletv/jail_test.py --worker /tmp/appletv-worker \\
      qemu-mips payload/bin/plugin-service

Only loopback (the fake Apple TV on :7000, per production defaults) and a
disposable plugin root are used; no hub, TV or LAN device is contacted.

MIT License, Copyright (c) 2026 Melodious contributors.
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
from fake_appletv import FakeAppleTV  # noqa: E402

PLUGIN = "com.melodious.appletv"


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


def check(args, root, ctl_path, vault):
    # Production workers get no arguments: the fake listens on :7000.
    tv = FakeAppleTV(port=7000)
    try:
        jail = root / "slots" / PLUGIN / "1"
        jail.mkdir(parents=True, mode=0o755)
        shutil.copyfile(args.worker, jail / "worker")
        (jail / "worker").chmod(0o555)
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
        # qemu-user ignores a guest setrlimit(RLIMIT_AS) (it would limit the
        # emulator itself), so when the supervisor runs under it the
        # address-space limit is not applied and VmPeak, checked below
        # against the same 8 MiB, proves the worker fits.
        as_line = next(l for l in limits.splitlines() if l.startswith("Max address space"))
        assert "unlimited" in as_line or "8388608" in as_line, as_line
        assert "24" in next(l for l in limits.splitlines() if l.startswith("Max open files")), limits
        assert "1" in next(l for l in limits.splitlines() if l.startswith("Max processes")), limits
        assert "0" in next(l for l in limits.splitlines() if l.startswith("Max file size")).split()[3:5][0], limits
        assert not os.path.exists("/worker"), "the host root has a /worker: the check above would prove nothing"
        print(f"jail: uid={uid}, chrooted (it execs /worker), NOFILE 24, NPROC 1, FSIZE 0 (AS {as_line.split(None, 3)[3].split()[0]})")

        # Pairing inside the jail: needs PRNG entropy from hello only. Other
        # requests keep being answered while it runs.
        def during(method, busy):
            seen = 0
            until = time.monotonic() + 30
            while time.monotonic() < until:
                r = rpc(ctl_path, "state.get", {"deviceId": "none"}, timeout_ms=2000)
                assert "ok" in r and (r["ok"] or r["error"]["code"] != "timeout"), r
                state = rpc(ctl_path, "pair.status", timeout_ms=2000)["result"]["state"]
                if state != busy:
                    return state, seen
                seen += 1
            raise AssertionError(f"{method}: still '{busy}' after 30 s")

        started = rpc(ctl_path, "pair.start", {"host": "127.0.0.1", "name": "Jail TV"})
        assert started["ok"], started
        state, seen = during("pair.start", "connecting")
        assert state == "code", state
        assert tv.pin_shown >= 1, "the fake never showed a PIN"
        submitted = rpc(ctl_path, "pair.submit", {"code": "3939"})
        assert submitted["ok"], submitted
        state, seen2 = during("pair.submit", "checking")
        done = rpc(ctl_path, "pair.status")
        assert done["result"]["state"] == "paired" and done["result"]["paired"] is True, done
        assert worker_pid(ctl_path) == pid, "the hub restarted the worker during pairing"
        tv_id = done["result"]["tvId"]
        print(f"pairing inside the jail: ok (entropy from hello, no /dev/urandom); "
              f"answered {seen} + {seen2} request pairs mid-pairing, same worker")

        record = vault / "atv.tsv"
        assert record.exists(), "vault record missing after pairing"
        assert (record.stat().st_mode & 0o777) == 0o600, "the vault record must be 0600"
        fields = record.read_text().split("\t")
        assert len(fields) >= 7 and len(fields[3]) == 64, "vault record shape"

        def at_state():
            r = rpc(ctl_path, "state.get", {"deviceId": tv_id})
            return r["result"] if r["result"].get("connected") else None

        state = eventually(at_state)
        key_material = fields[3] + fields[4]
        assert key_material not in json.dumps(state), "credentials must be in no reply"
        assert state.get("power") == "on", state
        print("connected with the MRP tunnel inside the jail: ok")

        # A command reaches the fake TV through the tunnel.
        mark = len(tv.hid_events)
        sent = rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "select",
                                      "phase": "press", "deadlineMs": 1500,
                                      "configuration": {}})
        assert sent["ok"], sent
        sent = rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "select",
                                      "phase": "release", "deadlineMs": 1500,
                                      "configuration": {}})
        assert sent["ok"], sent
        eventually(lambda: len(tv.hid_events) >= mark + 2)
        assert tv.hid_events[mark][2] == 1 and tv.hid_events[mark + 1][2] == 0, tv.hid_events[mark:mark + 2]
        print("command through the tunnel inside the jail: ok")

        # Still the same process, still inside its limits, after pairing.
        assert worker_pid(ctl_path) == pid, "the worker must not have restarted"
        rss_kib = int(next(l for l in Path(f"/proc/{pid}/status").read_text().splitlines()
                           if l.startswith("VmPeak")).split()[1])
        print(f"worker VmPeak after pairing and commands: {rss_kib} KiB of 8192 KiB")
        assert rss_kib <= 8192

        # A restart reloads the vault and reconnects with no new PIN.
        os.kill(pid, 9)
        pins_before = tv.pin_shown
        eventually(lambda: worker_pid(ctl_path) not in (0, pid), seconds=20)

        def reconnected():
            r = rpc(ctl_path, "state.get", {"deviceId": tv_id})
            return r["result"] if r["result"].get("connected") else None

        eventually(reconnected, seconds=30)
        assert tv.pin_shown == pins_before, "a restart must not ask for a new PIN"
        print("worker restart: vault reloaded, reconnected with stored credentials, no PIN")
    finally:
        tv.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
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
    daemon = subprocess.Popen(args.service, env=dict(os.environ))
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
    print("Apple TV worker under the production jail: OK")


if __name__ == "__main__":
    main()
