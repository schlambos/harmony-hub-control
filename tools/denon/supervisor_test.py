#!/usr/bin/env python3
"""The Denon plugin under the real supervisor: install the shipped MPK
through plugin-service (manifest validation via plugin_id_valid, slot
staging, install-time health probe of the MIPS worker), pair AVR + HEOS
and send through its control socket, fire the engine ingress, and check
the vault the worker wrote.

Run in Linux as root inside a disposable root-owned container (the
supervisor drops privileges; the fake binds the real ports 23/80/1255 on
loopback), for example through tools/denon/supervisor_test.sh. Only
loopback and a disposable plugin root are touched.
"""

import http.client
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from fake_denon import FakeDenon  # noqa: E402

PLUGIN = "com.melodious.denon"
ROOT = Path("/data/codex/plugins")
CTL = Path("/var/volatile/melodious-plugins-ctl.sock")
STATUS = Path("/var/volatile/melodious-plugins.sock")


def eventually(fn, seconds=60):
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
        time.sleep(0.1)
    raise AssertionError(f"condition not met within deadline (last={last!r})")


def recv_exact(sock, size):
    chunks = b""
    while len(chunks) < size:
        chunk = sock.recv(size - len(chunks))
        if not chunk:
            raise OSError("short read")
        chunks += chunk
    return chunks


def ctl(request, timeout=10):
    payload = json.dumps(request, separators=(",", ":")).encode()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout)
        sock.connect(str(CTL))
        sock.sendall(struct.pack(">I", len(payload)) + payload)
        size = struct.unpack(">I", recv_exact(sock, 4))[0]
        return json.loads(recv_exact(sock, size))


def rpc(method, params, timeout=30):
    def attempt():
        r = ctl({"op": "rpc", "plugin": PLUGIN, "method": method, "params": params,
                 "timeoutMs": timeout * 1000}, timeout + 5)
        if not r.get("ok"):
            print("rpc reply:", method, json.dumps(r)[:300])
        return r if r.get("ok") else None
    return eventually(attempt)


def ingress(body):
    conn = http.client.HTTPConnection("127.0.0.1", 8097, timeout=3)
    try:
        conn.request("POST", "/cmd", json.dumps(body), {"Content-Type": "application/json"})
        with conn.getresponse() as reply:
            return reply.status, reply.read()
    finally:
        conn.close()


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    service = sys.argv[1:-1]
    mpk = sys.argv[-1]
    if os.getuid() != 0:
        print("root is needed for the supervisor's privilege drop and ports 23/80")
        return 2

    fake = FakeDenon(telnet_port=23, http_port=80, heos_port=1255)
    fake.start()
    time.sleep(0.3)
    tmp = Path(tempfile.mkdtemp(prefix="denon-supervisor-"))
    for stale in (STATUS, CTL):
        stale.unlink(missing_ok=True)
    Path("/var/volatile").mkdir(parents=True, exist_ok=True)
    shutil.rmtree(ROOT, ignore_errors=True)
    ROOT.mkdir(parents=True, mode=0o700)
    (ROOT / "registry").mkdir(mode=0o700)
    (ROOT / "slots").mkdir(mode=0o700)
    env = dict(os.environ)
    env.setdefault("MELODIOUS_TEST_EXEC_WRAPPER", "/usr/bin/qemu-mips-static")

    daemon = None
    try:
        install = subprocess.run(service + ["--install", mpk],
                                 capture_output=True, text=True, timeout=120, env=env)
        print("install:", install.stdout.strip()[:200], install.stderr.strip()[:200])
        assert install.returncode == 0, install.stdout + install.stderr
        assert json.loads(install.stdout).get("ok") is True, install.stdout
        print("ok   production plugin-service accepted the MPK (plugin_id_valid)")

        errlog = open(tmp / "service.log", "wb")
        daemon = subprocess.Popen(service, env=env,
                                  stdout=subprocess.DEVNULL, stderr=errlog)
        eventually(lambda: CTL.exists() and ctl({"op": "state"}).get("ok") is True)

        def worker_ready():
            state = ctl({"op": "state"})
            for item in state.get("workers", []):
                if item.get("id") == PLUGIN and item.get("health") == "ready":
                    return item
            return None

        ready = eventually(worker_ready, seconds=90)
        assert ready.get("minor") == 1, ready
        print("ok   supervisor runs the Denon worker (minor 1)")

        rpc("pair.start", {"typeId": "avr", "host": "127.0.0.1", "name": "Cinema"})
        ps = eventually(lambda: (lambda r: r.get("result") if r.get("result", {}).get("state") in ("paired", "failed") else None)(rpc("pair.status", {})), seconds=60)
        assert ps.get("state") == "paired", ps
        avr_id = ps.get("deviceId") or ""
        assert avr_id.startswith("denonavr"), ps
        inputs = {i.get("code"): i.get("name") for i in ps.get("inputs", [])}
        assert inputs.get("HDMI1") == "Apple TV", inputs
        print(f"ok   pair.start paired {avr_id} with renamed inputs")

        rpc("pair.start", {"typeId": "heos", "host": "127.0.0.1"})
        ps = eventually(lambda: (lambda r: r.get("result") if r.get("result", {}).get("state") in ("paired", "failed") else None)(rpc("pair.status", {})), seconds=60)
        assert ps.get("state") == "paired", ps
        heos_id = ps.get("deviceId") or ""
        assert heos_id.startswith("heos") and ps.get("pid") == "123456789", ps
        print(f"ok   pair.start paired HEOS {heos_id} with favourites")

        sent = rpc("send", {"deviceId": avr_id, "commandId": "inputhdmi1", "phase": "fire",
                            "deadlineMs": 5000, "configuration": {}})
        assert sent.get("result", {}).get("outcome") in ("sent", "queued"), sent
        eventually(lambda: "SIHDMI1" in fake.telnet_commands)
        print("ok   send reached the receiver as SIHDMI1")

        sent = rpc("send", {"deviceId": heos_id, "commandId": "preset2", "phase": "fire",
                            "deadlineMs": 5000, "configuration": {}})
        assert sent.get("result", {}).get("outcome") in ("sent", "queued"), sent
        eventually(lambda: fake.heos_cmds("play_preset"))
        print("ok   HEOS preset send reached the player")

        state = rpc("state.get", {"deviceId": avr_id})
        result = state.get("result", {})
        assert result.get("power") == "on" and result.get("input_code") == "HDMI1", result
        print("ok   state.get reports the receiver")

        t0 = time.monotonic()
        status, _ = ingress({"plugin": PLUGIN, "device": avr_id, "command": "PowerOff"})
        assert status == 200 and (time.monotonic() - t0) < 2, status
        eventually(lambda: fake.power == "STANDBY")
        print("ok   engine ingress reached the receiver (PowerOff)")

        vault = ROOT / "state" / PLUGIN / "vault"
        devices = eventually(lambda: vault / "devices.v1" if (vault / "devices.v1").exists() else None)
        text = devices.read_text()
        assert avr_id in text and heos_id in text and "127.0.0.1" in text, text
        assert (devices.stat().st_mode & 0o777) == 0o600, oct(devices.stat().st_mode)
        print("ok   vault holds both device records (0600)")

        print("supervisor E2E: OK")
    finally:
        if daemon is not None:
            daemon.terminate()
            try:
                daemon.wait(timeout=5)
            except subprocess.TimeoutExpired:
                daemon.kill()
                daemon.wait()
        fake.stop()
        try:
            print("--- service log tail ---")
            print((tmp / "service.log").read_text(errors="replace")[-3000:])
        except OSError:
            pass
        shutil.rmtree(ROOT, ignore_errors=True)
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
