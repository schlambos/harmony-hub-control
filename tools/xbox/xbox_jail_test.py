#!/usr/bin/env python3
"""The Xbox worker under the PRODUCTION jail: chroot, no /proc, no /dev, an unprivileged UID,
8 MiB of address space and 24 descriptors, run by the shipped plugin-service.

The supervisor starts the worker with no arguments, so the fake console from
tools/xbox/fake_xbox.py listens on the real SmartGlass port (5050); the worker
binds an ephemeral port for replies, so the two never collide.

Run in Linux as root (the production privilege drop needs it), for example:

    cc -static -O1 -o /tmp/xbox-worker payload/source/xbox_worker.c
    python3 tools/xbox/xbox_jail_test.py --worker /tmp/xbox-worker qemu-mips payload/bin/plugin-service

Only loopback and a disposable plugin root are used; no hub, console or LAN
device is contacted beyond loopback UDP.
"""
from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PLUGIN = "com.melodious.xbox"
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent.parent))
from fake_xbox import LIVEID, FakeXbox  # noqa: E402
from tools.plugins.testkit.jail_harness import (  # noqa: E402
    check_jail, check_vault_record, check_vm_peak, ctl, eventually, install_worker, run_jail_test, worker_pid)


def rpc(path, method, params=None, timeout_ms=4000):
    return ctl(path, {"op": "rpc", "plugin": PLUGIN, "method": method, "params": params or {}, "timeoutMs": timeout_ms})


def check(args, root, ctl_path, vault, fake):
    install_worker(root, ctl_path, PLUGIN, args.worker)
    pid = check_jail(ctl_path, PLUGIN)

    # Pairing over UDP inside the jail: the probe reaches the fake console on
    # loopback :5050 and the Live ID lands in the vault, never on the wire out.
    started = rpc(ctl_path, "pair.start", {"host": "127.0.0.1"})
    assert started["ok"], started
    done = eventually(lambda: (lambda r: r if r["result"]["state"] in ("paired", "failed") else None)(rpc(ctl_path, "pair.status")))
    assert done["result"]["state"] == "paired", done
    console_id = done["result"]["consoleId"]
    assert console_id.startswith("xbox"), done
    print("pairing inside the jail: ok")

    record = vault / "consoles.tsv"
    check_vault_record(record)
    assert LIVEID in record.read_text() and "127.0.0.1" in record.read_text()
    print("vault record 0600 with the Live ID: ok")

    state = rpc(ctl_path, "state.get", {"deviceId": console_id})["result"]
    assert state["power"] == "on" and state["connected"] is True, state

    # A Power On sent through the supervisor wakes the sleepy console. (The
    # generic engine ingress on :8097 is framework code covered by
    # tools/plugins/test_compat.py; on a hub the web UI registers the device
    # with the supervisor before the engine can address it.)
    fake.awake = False
    # Let a status poll mark it asleep first; until then the worker rightly
    # sends no wake packets to a console it knows is on.
    eventually(lambda: rpc(ctl_path, "state.get", {"deviceId": console_id})["result"].get("power") == "standby",
               seconds=25)
    before = len(fake.poweron_packets)
    sent = rpc(ctl_path, "send", {"deviceId": console_id, "commandId": "PowerOn", "phase": "fire",
                                  "deadlineMs": 1500, "configuration": {}})
    assert sent["ok"], sent
    eventually(lambda: fake.awake and len(fake.poweron_packets) > before)
    print("supervisor send -> jailed worker -> console wake: ok")

    # Power Off refuses plainly through the same RPC the apps use.
    refused = rpc(ctl_path, "send", {"deviceId": console_id, "commandId": "PowerOff", "phase": "fire",
                                    "deadlineMs": 1500, "configuration": {}})
    assert refused["ok"] is False and refused["error"]["code"] == "unavailable", refused
    assert worker_pid(ctl_path, PLUGIN) == pid, "the worker must not have restarted"
    check_vm_peak(pid)

    # A restart reloads the console from the vault: still wakeable, no re-pairing.
    os.kill(pid, 9)
    eventually(lambda: worker_pid(ctl_path, PLUGIN) not in (0, pid))
    fake.awake = False
    eventually(lambda: rpc(ctl_path, "state.get", {"deviceId": console_id})["result"].get("power") == "standby",
               seconds=25)
    before = len(fake.poweron_packets)
    assert rpc(ctl_path, "send", {"deviceId": console_id, "commandId": "PowerOn", "phase": "fire",
                                  "deadlineMs": 1500, "configuration": {}})["ok"]
    eventually(lambda: fake.awake and len(fake.poweron_packets) > before)
    print("worker restart: console reloaded from the vault, wake still works")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("service", nargs="+")
    args = parser.parse_args()
    if os.getuid() != 0:
        parser.error("root is needed for the production privilege drop and jail")
    run_jail_test(PLUGIN, args.service, lambda: FakeXbox(5050),
                  lambda root, ctl_path, vault, fake: check(args, root, ctl_path, vault, fake), name="Xbox")


if __name__ == "__main__":
    main()
