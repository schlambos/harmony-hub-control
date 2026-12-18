#!/usr/bin/env python3
"""The Sonos plugin under the real supervisor: install the shipped MPK through
plugin-service, pair + send through its control socket, fire the engine
ingress, route a grouped command to its coordinator, and check the vault
the worker wrote.

Run in Linux as root inside a disposable container (the supervisor drops
privileges and the plugin root is /data/codex/plugins), for example:

    python3 tools/sonos/supervisor_test.py qemu-mips-static \
        /tmp/plugin-service-test payload/plugins/com.melodious.sonos.mpk

with MELODIOUS_TEST_EXEC_WRAPPER=qemu-mips-static set for the test service
(tools/plugins/build_test_service.sh), which runs the MIPS worker under the
emulator instead of through binfmt_misc. tools/sonos/supervisor_test.sh does
the whole thing in Docker. Only loopback (the fake speakers on 1400, the
ingress on 8097) and a disposable plugin root are touched. The coordinator
check binds 127.0.0.2 as well, which needs the Linux loopback /8 routing
this container has (macOS lo0 does not by default).
"""

import argparse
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
from fake_sonos import FakeSonos  # noqa: E402

PLUGIN = "com.melodious.sonos"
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
    return eventually(lambda: (lambda r: r if r.get("ok") else None)(
        ctl({"op": "rpc", "plugin": PLUGIN, "method": method, "params": params}, timeout)))


def ingress(body):
    conn = http.client.HTTPConnection("127.0.0.1", 8097, timeout=3)
    try:
        conn.request("POST", "/cmd", json.dumps(body), {"Content-Type": "application/json"})
        with conn.getresponse() as reply:
            return reply.status, reply.read()
    finally:
        conn.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("service", nargs="+", help="the test plugin-service command (usually qemu-mips-static <binary>)")
    parser.add_argument("mpk", help="the built com.melodious.sonos.mpk")
    args = parser.parse_args()
    if os.getuid() != 0:
        parser.error("root is needed for the supervisor's privilege drop")

    fake = FakeSonos()
    fake.start()
    fake2 = FakeSonos(host="127.0.0.2", uid="RINCON_000E5873A1B31500",
                      room="Hall", model="Sonos Five", mac_hex="A0B0C0D0E0F0")
    try:
        fake2.start()
        grouped_ok = True
    except OSError:
        grouped_ok = False
        print("skip grouped coordinator check (cannot bind 127.0.0.2)")
    tmp = Path(tempfile.mkdtemp(prefix="sonos-supervisor-"))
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
        # Install through the real package path (manifest validation, slot
        # staging, install-time health probe of the MIPS worker).
        install = subprocess.run(args.service + ["--install", str(args.mpk)],
                                 capture_output=True, text=True, timeout=120, env=env)
        print("install:", install.stdout.strip()[:200], install.stderr.strip()[:200])
        assert install.returncode == 0, install.stdout + install.stderr
        assert json.loads(install.stdout).get("ok") is True, install.stdout

        daemon = subprocess.Popen(args.service, env=env,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        eventually(lambda: CTL.exists() and ctl({"op": "state"}).get("ok") is True)

        def worker_ready():
            state = ctl({"op": "state"})
            for item in state.get("workers", []):
                if item.get("id") == PLUGIN and item.get("health") == "ready":
                    return item
            return None

        ready = eventually(worker_ready, seconds=90)
        assert ready.get("minor") == 1, ready
        print("ok   supervisor runs the Sonos worker (minor 1)")

        # Pair through the control socket against the fake speaker.
        started = rpc("pair.start", {"host": "127.0.0.1", "name": "Den Sonos"})
        assert started.get("ok") is True, started

        def paired():
            r = rpc("pair.status", {})
            return r.get("result") if r.get("result", {}).get("state") == "paired" else None

        ps = eventually(paired, seconds=60)
        sonos_id = ps.get("tvId") or ""
        assert sonos_id.startswith("sonos"), ps
        print(f"ok   pair.start paired {sonos_id}")

        sent = rpc("send", {"deviceId": sonos_id, "commandId": "fav:1", "phase": "fire",
                            "deadlineMs": 5000, "configuration": {}})
        assert sent.get("result", {}).get("outcome") == "sent", sent
        eventually(lambda: "Play" in fake.actions())
        assert fake.calls_for("SetAVTransportURI")[-1].get("CurrentURI") == "x-sonosapi-stream:s123?sid=254&flags=32"
        print("ok   stream Favourite reached the speaker (SetAVTransportURI + Play)")

        state = rpc("state.get", {"deviceId": sonos_id})
        result = state.get("result", {})
        assert result.get("reachable") is True and str(result.get("vendor", "")).startswith("Sonos"), result
        assert result.get("volume") == 25, result
        print("ok   state.get reports the speaker, favourites and volume")

        # The engine path: ingress ack first, work brokered to the worker.
        t0 = time.monotonic()
        status, _ = ingress({"plugin": PLUGIN, "device": sonos_id, "command": "pause"})
        assert status == 200 and (time.monotonic() - t0) < 2, status
        eventually(lambda: fake.transport == "PAUSED_PLAYBACK")
        print("ok   engine ingress reached the speaker (Pause)")

        if grouped_ok:
            grouped = [(fake2.uid, [(fake.uid, "127.0.0.1", "Kitchen"), (fake2.uid, "127.0.0.2", "Hall")])]
            fake.groups = grouped
            fake2.groups = grouped
            fake2.current_uri = "x-rincon-queue:group#0"
            rpc("pair.start", {"host": "127.0.0.1", "name": "Den Sonos"})
            eventually(paired, seconds=60)
            sent = rpc("send", {"deviceId": sonos_id, "commandId": "next", "phase": "fire",
                                "deadlineMs": 5000, "configuration": {}})
            assert sent.get("result", {}).get("outcome") == "sent", sent
            eventually(lambda: "Next" in fake2.actions())
            print("ok   grouped transport reached the coordinator")

        # The worker's vault: devices + favourites, owner-only, through the broker.
        vault = ROOT / "state" / PLUGIN / "vault"
        devices = eventually(lambda: vault / "devices.v1" if (vault / "devices.v1").exists() else None)
        text = devices.read_text()
        assert sonos_id in text and "127.0.0.1" in text, text
        assert (devices.stat().st_mode & 0o777) == 0o600, oct(devices.stat().st_mode)
        favs_file = vault / f"favs-{sonos_id}"
        assert favs_file.exists() and "BBC Radio 2" in favs_file.read_text(), list(vault.iterdir())
        print("ok   vault holds the device table and favourites list (0600)")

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
        if grouped_ok:
            fake2.stop()
        shutil.rmtree(ROOT, ignore_errors=True)
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
