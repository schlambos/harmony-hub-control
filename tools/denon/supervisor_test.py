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

import json
import os
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent.parent))
from fake_denon import FakeDenon  # noqa: E402
from tools.plugins.testkit.supervisor_harness import (  # noqa: E402
    ROOT, ctl, eventually, ingress, run_supervisor_contract)

PLUGIN = "com.melodious.denon"


def rpc(method, params, timeout=30):
    def attempt():
        r = ctl({"op": "rpc", "plugin": PLUGIN, "method": method, "params": params,
                 "timeoutMs": timeout * 1000}, timeout + 5)
        if not r.get("ok"):
            print("rpc reply:", method, json.dumps(r)[:300])
        return r if r.get("ok") else None
    return eventually(attempt)


def cases(fake):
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


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    service = sys.argv[1:-1]
    mpk = sys.argv[-1]
    if os.getuid() != 0:
        print("root is needed for the supervisor's privilege drop and ports 23/80")
        return 2

    run_supervisor_contract(
        PLUGIN, service, mpk, lambda: FakeDenon(telnet_port=23, http_port=80, heos_port=1255), cases,
        name="Denon", fake_settle=0.3, service_log=True,
        install_note="ok   production plugin-service accepted the MPK (plugin_id_valid)")


if __name__ == "__main__":
    raise SystemExit(main())
