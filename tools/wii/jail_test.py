#!/usr/bin/env python3
"""Production-jail proof for the generic radio capability and Wii worker.

Run as root in the disposable Linux container from tools/wii/jail_test.sh.
The service is the real MIPS plugin-service under qemu-user; the worker is a
native static build of wii_worker.c with tools/wii/fake_linux.c and jail
assertions. No Bluetooth adapter, hub, console or external network is used.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import socket
import stat
import struct
import subprocess
import time

REPO = Path(__file__).resolve().parents[2]
RADIO = "com.melodious.wii"
NORMAL = "com.melodious.xbox"
ROOT = Path("/data/codex/plugins")
STATUS = Path("/var/volatile/melodious-plugins.sock")
CTL = Path("/var/volatile/melodious-plugins-ctl.sock")
SDP = Path("/var/run/sdp")
NET_RAW = 1 << 13


def recv_exact(sock, size):
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise OSError("short read")
        data += chunk
    return data


def ctl(request, timeout=8):
    payload = json.dumps(request, separators=(",", ":")).encode()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout)
        sock.connect(str(CTL))
        sock.sendall(struct.pack(">I", len(payload)) + payload)
        size = struct.unpack(">I", recv_exact(sock, 4))[0]
        return json.loads(recv_exact(sock, size))


def rpc(plugin, method, params=None, timeout_ms=5000):
    return ctl({"op": "rpc", "plugin": plugin, "method": method,
                "params": params or {}, "timeoutMs": timeout_ms}, timeout=8)


def eventually(fn, seconds=20):
    deadline = time.monotonic() + seconds
    last = None
    while time.monotonic() < deadline:
        try:
            last = fn()
            if last:
                return last
        except (OSError, KeyError, IndexError, ValueError, json.JSONDecodeError):
            pass
        time.sleep(0.05)
    raise AssertionError(f"condition not met: {last!r}")


def workers():
    return {worker["id"]: worker for worker in ctl({"op": "state"})["workers"]}


def stage(plugin, manifest, index, radio):
    jail = ROOT / "slots" / plugin / "1"
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(manifest, jail / "manifest.json")
    (jail / "manifest.json").chmod(0o400)
    shutil.copyfile(CURRENT_WORKER, jail / "worker")
    (jail / "worker").chmod(0o555)
    if radio:
        (jail / "var" / "run").mkdir(parents=True, mode=0o555)
        (jail / "var").chmod(0o555)
        (jail / "var" / "run").chmod(0o555)
        (jail / "var" / "run" / "sdp").touch(mode=0o444)
        (jail / "var" / "run" / "sdp").chmod(0o444)
    jail.chmod(0o555)
    record = ROOT / "registry" / str(index)
    stage_record = record.with_suffix(".tmp")
    stage_record.write_text(f"{plugin} 1\n")
    stage_record.replace(record)


def capabilities(pid):
    fields = {}
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith(("Uid:", "CapInh:", "CapPrm:", "CapEff:", "CapAmb:")):
            key, value = line.split(":", 1)
            fields[key] = value.strip()
    return fields


def check_limits(pid):
    limits = Path(f"/proc/{pid}/limits").read_text()
    assert "24" in next(line for line in limits.splitlines() if line.startswith("Max open files")), limits
    assert "1" in next(line for line in limits.splitlines() if line.startswith("Max processes")), limits
    assert "0" in next(line for line in limits.splitlines() if line.startswith("Max file size")), limits
    as_line = next(line for line in limits.splitlines() if line.startswith("Max address space"))
    assert "unlimited" in as_line or "8388608" in as_line, as_line


def pair(plugin, device, mac=""):
    started = rpc(plugin, "pair.start", {
        "deviceId": device, "typeId": "wii", "name": "Jail Wii",
        "values": {"mac": mac} if mac else {},
    })
    assert started.get("ok"), started
    session = started["result"]["sessionId"]

    def done():
        reply = rpc(plugin, "pair.status", {"sessionId": session})
        result = reply.get("result", {})
        return result if result.get("state") in ("success", "error") else None

    return eventually(done, 20)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("service", nargs="+")
    args = parser.parse_args()
    global CURRENT_WORKER
    CURRENT_WORKER = args.worker
    if os.getuid() != 0:
        parser.error("root is required for the production jail")

    for stale in (STATUS, CTL, SDP):
        stale.unlink(missing_ok=True)
    shutil.rmtree(ROOT, ignore_errors=True)
    ROOT.mkdir(parents=True, mode=0o700)
    (ROOT / "registry").mkdir(mode=0o700)
    (ROOT / "slots").mkdir(mode=0o700)
    STATUS.parent.mkdir(parents=True, exist_ok=True)
    sdp = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sdp.bind(str(SDP))
    sdp.listen(4)
    daemon = None
    try:
        stage(RADIO, REPO / "payload/plugins/com.melodious.wii/manifest.json", 0, True)
        stage(NORMAL, REPO / "payload/plugins/com.melodious.xbox/manifest.json", 1, False)
        env = dict(os.environ, MELODIOUS_WEBOS_PORT="18196", MELODIOUS_ANDROIDTV_PORT="18197")
        daemon = subprocess.Popen(args.service, env=env)
        try:
            ready = eventually(lambda: (lambda current: current if all(
                current.get(plugin, {}).get("health") == "ready" for plugin in (RADIO, NORMAL)) else None)(workers()), 30)
        except AssertionError:
            print("service exit status:", daemon.poll())
            if CTL.exists():
                print("worker state at readiness timeout:", json.dumps(workers(), indent=2))
            raise
        radio_pid, normal_pid = ready[RADIO]["pid"], ready[NORMAL]["pid"]
        assert ready[RADIO]["radio"] is True and ready[NORMAL]["radio"] is False, ready
        assert radio_pid > 0 and normal_pid > 0 and radio_pid != normal_pid

        radio_caps = capabilities(radio_pid)
        normal_caps = capabilities(normal_pid)
        radio_ambient = int(radio_caps["CapAmb"].split()[0], 16)
        normal_ambient = int(normal_caps["CapAmb"].split()[0], 16)
        assert radio_ambient == NET_RAW, radio_caps
        assert normal_ambient == 0, normal_caps
        for key in ("CapInh", "CapPrm", "CapEff"):
            assert int(radio_caps[key].split()[0], 16) == NET_RAW, radio_caps
            assert int(normal_caps[key].split()[0], 16) == 0, normal_caps
        assert int(radio_caps["Uid"].split()[0]) >= 20000
        assert int(normal_caps["Uid"].split()[0]) >= 20000
        check_limits(radio_pid)
        check_limits(normal_pid)
        assert not Path("/worker").exists(), "host /worker would make the chroot proof meaningless"
        print(f"radio worker: uid={radio_caps['Uid'].split()[0]}, CapAmb={radio_caps['CapAmb']}, jail limits ok")
        print(f"normal worker: uid={normal_caps['Uid'].split()[0]}, CapAmb={normal_caps['CapAmb']}, no radio mount/capability")

        missing = rpc(RADIO, "pair.start", {"deviceId": "wii-jail", "typeId": "wii", "values": {"mac": "00:00:00:00:00:01"}})
        assert missing["ok"] is False and missing["error"]["code"] == "unavailable", missing
        busy = rpc(RADIO, "pair.start", {"deviceId": "wii-jail", "typeId": "wii", "values": {"mac": "00:00:00:00:00:02"}})
        assert busy["ok"] is False and busy["error"]["code"] == "busy", busy
        assert workers()[RADIO]["pid"] == radio_pid, "plain open errors must not restart the worker"

        # fake_linux.c was built with WII_FAKE_JAIL_CHECK and
        # WII_FAKE_REQUIRE_RO_SDP. Success therefore proves no /proc or /dev,
        # and a read-only /var/run/sdp mount inside this chroot.
        paired = pair(RADIO, "wii-jail")
        assert paired.get("state") == "success", paired
        record = ROOT / "state" / RADIO / "vault" / "device-wii-jail"
        assert record.exists() and record.stat().st_size == 100
        assert stat.S_IMODE(record.stat().st_mode) == 0o600
        assert record.read_bytes()[:4] == b"WII1"
        print("radio jail pairing with no /proc//dev and read-only SDP: ok; vault record 0600")

        sent = rpc(RADIO, "send", {
            "deviceId": "wii-jail", "commandId": "poweroff", "phase": "fire",
            "deadlineMs": 10000,
            "configuration": {"typeId": "wii", "values": {"mac": paired["settings"]["values"]["mac"]}},
        })
        assert sent.get("ok"), sent

        def powered_off():
            reply = rpc(RADIO, "state.get", {"deviceId": "wii-jail"})
            result = reply.get("result", {})
            return result if result.get("power") == "off" else None

        state = eventually(powered_off, 20)
        assert state["keys_sent"] >= 1 and state["paired"] is True, state
        assert workers()[RADIO]["pid"] == radio_pid, "worker restarted inside its limits"
        print("jailed power command and brokered vault: ok")
        print("PRODUCTION RADIO JAIL: OK")
    finally:
        if daemon is not None:
            daemon.terminate()
            try:
                daemon.wait(timeout=5)
            except subprocess.TimeoutExpired:
                daemon.kill()
                daemon.wait()
        sdp.close()
        SDP.unlink(missing_ok=True)
        shutil.rmtree(ROOT, ignore_errors=True)


if __name__ == "__main__":
    main()
