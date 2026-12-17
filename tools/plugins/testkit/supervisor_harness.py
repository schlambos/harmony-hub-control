"""The common part of a plugin's test under the real supervisor: install the shipped MPK
through plugin-service, start the supervisor, wait for it to run the worker, hand over to
the plugin's own cases (pair against a fake device, send through the control socket, fire
the engine ingress, check the vault) and clean up.

Run in Linux as root inside a disposable container (the supervisor drops privileges and the
plugin root is /data/codex/plugins); tools/denon/supervisor_test.sh and
tools/roku/supervisor_test.sh do the whole thing in Docker. Only loopback and a disposable
plugin root are touched.
"""

import http.client
import json
import os
import shutil
import socket
import struct
import subprocess
import tempfile
import time
from pathlib import Path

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


def ingress(body):
    conn = http.client.HTTPConnection("127.0.0.1", 8097, timeout=3)
    try:
        conn.request("POST", "/cmd", json.dumps(body), {"Content-Type": "application/json"})
        with conn.getresponse() as reply:
            return reply.status, reply.read()
    finally:
        conn.close()


def run_supervisor_contract(plugin_id, service, mpk_path, fake_device_factory, cases, *, name,
                            fake_settle=0, install_note=None, service_log=False):
    """Run `cases(fake)` against the plugin's worker under the supervisor.

    service is the plugin-service command (a list), fake_device_factory() makes the fake
    device (started here, stopped at the end) and name is the plugin's name in the output.
    fake_settle is a pause after the fake starts, install_note a line printed once the MPK
    is accepted, and service_log keeps the supervisor's stderr and prints its tail at the end.
    """
    fake = fake_device_factory()
    fake.start()
    if fake_settle:
        time.sleep(fake_settle)
    tmp = Path(tempfile.mkdtemp(prefix=f"{name.lower()}-supervisor-"))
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
        install = subprocess.run(service + ["--install", mpk_path],
                                 capture_output=True, text=True, timeout=120, env=env)
        print("install:", install.stdout.strip()[:200], install.stderr.strip()[:200])
        assert install.returncode == 0, install.stdout + install.stderr
        assert json.loads(install.stdout).get("ok") is True, install.stdout
        if install_note:
            print(install_note)

        errlog = open(tmp / "service.log", "wb") if service_log else subprocess.DEVNULL
        daemon = subprocess.Popen(service, env=env,
                                  stdout=subprocess.DEVNULL, stderr=errlog)
        eventually(lambda: CTL.exists() and ctl({"op": "state"}).get("ok") is True)

        def worker_ready():
            state = ctl({"op": "state"})
            for item in state.get("workers", []):
                if item.get("id") == plugin_id and item.get("health") == "ready":
                    return item
            return None

        ready = eventually(worker_ready, seconds=90)
        assert ready.get("minor") == 1, ready
        print(f"ok   supervisor runs the {name} worker (minor 1)")

        cases(fake)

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
        if service_log:
            try:
                print("--- service log tail ---")
                print((tmp / "service.log").read_text(errors="replace")[-3000:])
            except OSError:
                pass
        shutil.rmtree(ROOT, ignore_errors=True)
        shutil.rmtree(tmp, ignore_errors=True)
