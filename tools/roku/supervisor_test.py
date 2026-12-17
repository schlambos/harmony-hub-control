#!/usr/bin/env python3
"""The Roku plugin under the real supervisor: install the shipped MPK through
plugin-service, pair + send through its control socket, fire the engine
ingress, and check the vault the worker wrote.

Run in Linux as root inside a disposable container (the supervisor drops
privileges and the plugin root is /data/codex/plugins), for example:

    python3 tools/roku/supervisor_test.py qemu-mips-static \
        /tmp/plugin-service-test payload/plugins/com.melodious.roku.mpk

with MELODIOUS_TEST_EXEC_WRAPPER=qemu-mips-static set for the test service
(tools/plugins/build_test_service.sh), which runs the MIPS worker under the
emulator instead of through binfmt_misc. tools/roku/supervisor_test.sh does
the whole thing in Docker. Only loopback (the fake Roku on 8060, the ingress
on 8097) and a disposable plugin root are touched.
"""

import argparse
import os
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent.parent))
from fake_roku import FakeRoku  # noqa: E402
from tools.plugins.testkit.supervisor_harness import (  # noqa: E402
    ROOT, ctl, eventually, ingress, run_supervisor_contract)

PLUGIN = "com.melodious.roku"


def rpc(method, params, timeout=30):
    return eventually(lambda: (lambda r: r if r.get("ok") else None)(
        ctl({"op": "rpc", "plugin": PLUGIN, "method": method, "params": params}, timeout)))


def cases(fake):
    # Pair through the control socket against the fake Roku.
    started = rpc("pair.start", {"host": "127.0.0.1", "name": "Den Roku"})
    assert started.get("ok") is True, started

    def paired():
        r = rpc("pair.status", {})
        return r.get("result") if r.get("result", {}).get("state") == "paired" else None

    ps = eventually(paired, seconds=60)
    roku_id = ps.get("tvId") or ""
    assert roku_id.startswith("roku"), ps
    print(f"ok   pair.start paired {roku_id}")

    sent = rpc("send", {"deviceId": roku_id, "commandId": "home", "phase": "fire",
                        "deadlineMs": 5000, "configuration": {}})
    assert sent.get("result", {}).get("outcome") == "sent", sent
    eventually(lambda: ("keypress", "Home") in fake.keys)
    print("ok   send reached the Roku as /keypress/Home")

    launched = rpc("send", {"deviceId": roku_id, "commandId": "app:99988", "phase": "fire",
                             "deadlineMs": 5000, "configuration": {}})
    assert launched.get("result", {}).get("outcome") == "sent", launched
    eventually(lambda: fake.launches[-1:] == ["99988"])
    print("ok   app command launched the app")

    state = rpc("state.get", {"deviceId": roku_id})
    result = state.get("result", {})
    assert result.get("reachable") is True and result.get("vendor") == "Roku", result
    assert result.get("appId") == "99988", result
    print("ok   state.get reports the device and its app")

    # The engine path: ingress ack first, work brokered to the worker.
    t0 = time.monotonic()
    status, _ = ingress({"plugin": PLUGIN, "device": roku_id, "command": "PowerOff"})
    assert status == 200 and (time.monotonic() - t0) < 2, status
    eventually(lambda: fake.power == "PowerOff")
    print("ok   engine ingress reached the Roku (PowerOff)")

    # The worker's vault: devices + apps, owner-only, through the broker.
    vault = ROOT / "state" / PLUGIN / "vault"
    devices = eventually(lambda: vault / "devices.v1" if (vault / "devices.v1").exists() else None)
    text = devices.read_text()
    assert roku_id in text and "127.0.0.1" in text, text
    assert (devices.stat().st_mode & 0o777) == 0o600, oct(devices.stat().st_mode)
    apps_file = vault / f"apps-{roku_id}"
    assert apps_file.exists() and "Netflix" in apps_file.read_text(), list(vault.iterdir())
    print("ok   vault holds the device table and app list (0600)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("service", nargs="+", help="the test plugin-service command (usually qemu-mips-static <binary>)")
    parser.add_argument("mpk", help="the built com.melodious.roku.mpk")
    args = parser.parse_args()
    if os.getuid() != 0:
        parser.error("root is needed for the supervisor's privilege drop")

    run_supervisor_contract(PLUGIN, args.service, str(args.mpk), FakeRoku, cases, name="Roku")


if __name__ == "__main__":
    main()
