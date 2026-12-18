#!/usr/bin/env python3
"""Wii worker IPC/vault tests against the automatic fake radio.

    python3 tools/wii/worker_test.py --worker /path/to/wii_worker_fake

The fake implements wii_linux_ops() in tools/wii/fake_linux.c. No adapter,
network, hub or console is contacted.
"""
from __future__ import annotations

import argparse
import json
import os
import stat
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "plugins" / "testkit"))
from worker_hub import HubError, WorkerHub  # noqa: E402

DEVICE = "wii-test1"
MAC = "AA:BB:CC:11:22:33"
FAILED: list[str] = []
PASSED = 0


def check(name: str, condition: bool, detail="") -> None:
    global PASSED
    if condition:
        PASSED += 1
        print(f"ok   {name}")
    else:
        FAILED.append(name)
        print(f"FAIL {name} {detail}")


def wait_until(fn, timeout=12.0, what="condition"):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        try:
            last = fn()
            if last:
                return last
        except (HubError, OSError, KeyError, IndexError, ValueError):
            pass
        time.sleep(0.05)
    raise AssertionError(f"timed out waiting for {what}: {last!r}")


def pair(hub: WorkerHub, device=DEVICE, name="Living Room", mac=""):
    started = hub.request("pair.start", {
        "deviceId": device, "typeId": "wii", "name": name,
        "values": {"mac": mac} if mac else {},
    })
    assert started.get("result", {}).get("sessionId"), started

    def done():
        reply = hub.request("pair.status", {"sessionId": started["result"]["sessionId"]})
        result = reply.get("result", {})
        return result if result.get("state") in ("success", "error") else None

    return wait_until(done, 15, "pairing to settle")


def state(hub: WorkerHub, device=DEVICE):
    return hub.request("state.get", {"deviceId": device}).get("result", {})


def wait_power(hub: WorkerHub, power: str, keys=None, device=DEVICE):
    def ready():
        current = state(hub, device)
        return current if current.get("power") == power and (keys is None or current.get("keys_sent", 0) >= keys) else None
    return wait_until(ready, 15, f"power {power}")


def send(hub: WorkerHub, command: str, phase="fire", device=DEVICE):
    return hub.request("send", {
        "deviceId": device, "commandId": command, "phase": phase, "deadlineMs": 10000,
        "configuration": {"typeId": "wii", "values": {"mac": MAC, "name": "Living Room"}},
    })


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--worker", required=True)
    args = parser.parse_args()
    temp = tempfile.mkdtemp(prefix="wii-worker-")
    vault = os.path.join(temp, "vault")
    hub = WorkerHub(os.path.abspath(args.worker), vault, log_path=os.path.join(temp, "worker.log"))
    try:
        hub.start()
        check("worker healthy with an empty vault", hub.ready)

        missing = hub.request("state.get", {"deviceId": "wii-missing"})
        check("unknown console is plain and does not crash the worker",
              missing.get("error", {}).get("code") == "unavailable" and hub.alive(), str(missing))
        bad = hub.request("pair.start", {"deviceId": DEVICE, "typeId": "wii", "values": {"mac": "bad"}})
        check("invalid pairing address is refused", bad.get("error", {}).get("code") == "invalid", str(bad))
        no_adapter = hub.request("pair.start", {"deviceId": DEVICE, "typeId": "wii", "values": {"mac": "00:00:00:00:00:01"}})
        check("no adapter is a plain error",
              no_adapter.get("error", {}).get("code") == "unavailable" and
              "No Bluetooth adapter" in no_adapter.get("error", {}).get("message", ""), str(no_adapter))
        busy = hub.request("pair.start", {"deviceId": DEVICE, "typeId": "wii", "values": {"mac": "00:00:00:00:00:02"}})
        check("radio busy is a plain error", busy.get("error", {}).get("code") == "busy", str(busy))

        paired = pair(hub)
        check("inquiry and pairing reach success", paired.get("state") == "success", str(paired))
        check("pair result supplies console settings",
              paired.get("settings", {}).get("values", {}).get("mac") == MAC, str(paired))
        record = Path(vault) / f"device-{DEVICE}"
        raw = record.read_bytes() if record.exists() else b""
        check("link key is a 100-byte binary vault record",
              len(raw) == 100 and raw[:4] == b"WII1" and raw[10:26] == bytes(range(0x80, 0x90)),
              f"len={len(raw)}")
        check("vault record is mode 0600", stat.S_IMODE(record.stat().st_mode) == 0o600,
              oct(stat.S_IMODE(record.stat().st_mode)))
        check("pair reply never exposes the link key", "808182838485868788898a8b8c8d8e8f" not in json.dumps(paired))

        initial = wait_power(hub, "on")
        check("state probe reports a running console on", initial.get("paired") is True and initial.get("mac") == MAC,
              str(initial))

        check("Power Off is queued", send(hub, "poweroff").get("result", {}).get("outcome") == "queued")
        off = wait_power(hub, "off", 1)
        check("discrete Power Off checks state and sends one 0x15",
              off.get("keys_sent") == 1 and off.get("connects", 0) >= 2, str(off))
        check("Power On is queued", send(hub, "poweron").get("result", {}).get("outcome") == "queued")
        on = wait_power(hub, "on", 2)
        check("discrete Power On wakes standby and sends one 0x15", on.get("keys_sent") == 2, str(on))
        send(hub, "powertoggle")
        toggle = wait_power(hub, "off", 3)
        check("Power Toggle sends one 0x15", toggle.get("keys_sent") == 3, str(toggle))

        before = toggle.get("keys_sent", 0)
        send(hub, "powertoggle", phase="press")
        release = send(hub, "powertoggle", phase="release")
        check("release is a no-op for the one-shot protocol", release.get("result", {}).get("outcome") == "queued")
        held = wait_power(hub, "on", before + 1)
        time.sleep(0.3)
        check("hold has no repeated toggle stream", state(hub).get("keys_sent") == before + 1,
              str(state(hub)))
        check("state counters remain present", held.get("connects", 0) >= 1)

        # A restart must reload the binary record, not pair again.
        hub.restart()
        reused = wait_power(hub, "on")
        check("restart reloads pairing from the vault", reused.get("paired") is True and reused.get("mac") == MAC,
              str(reused))
        check("vault load uses the broker", "vault.get" in hub.brokered, str(hub.brokered))
        send(hub, "poweroff")
        check("command after restart reuses the stored key", wait_power(hub, "off").get("power") == "off")

        # Revoke the record while the worker is stopped: the next load must refuse it.
        hub.stop()
        record.unlink()
        hub.start()
        revoked = hub.request("state.get", {"deviceId": DEVICE})
        check("revoked vault record needs pairing again",
              revoked.get("error", {}).get("code") == "unavailable", str(revoked))

        paired_again = pair(hub, name="Living Room")
        check("re-pairing after revocation succeeds", paired_again.get("state") == "success", str(paired_again))
        forgotten = hub.request("unpair", {"deviceId": DEVICE})
        check("unpair succeeds", forgotten.get("result", {}).get("ok") is True, str(forgotten))
        check("unpair deletes the vault record", not record.exists())
        forgotten_again = hub.request("unpair", {"deviceId": DEVICE})
        check("unpair is idempotent", forgotten_again.get("result", {}).get("ok") is True, str(forgotten_again))

        # A command that misses its dispatch deadline while pairing owns the
        # radio must expire instead of starting later.
        deadline_device = "wii-deadline"
        started = hub.request("pair.start", {"deviceId": deadline_device, "typeId": "wii", "name": "Deadline", "values": {}})
        assert started.get("result", {}).get("sessionId"), started
        queued = hub.request("send", {
            "deviceId": deadline_device, "commandId": "poweroff", "phase": "fire", "deadlineMs": 1,
            "configuration": {"typeId": "wii", "values": {}},
        })
        check("deadline-limited command is accepted as queued", queued.get("result", {}).get("outcome") == "queued", str(queued))

        def deadline_paired():
            reply = hub.request("pair.status", {"sessionId": started["result"]["sessionId"]})
            result = reply.get("result", {})
            return result if result.get("state") in ("success", "error") else None
        wait_until(deadline_paired, 15, "deadline pairing to settle")

        def expired():
            return next((event for event in hub.events if event.get("event") == "command.outcome" and
                         event.get("params", {}).get("deviceId") == deadline_device and
                         event.get("params", {}).get("outcome") == "expired"), None)
        wait_until(expired, 5, "queued command expiry")
        time.sleep(0.3)
        outcomes = [event.get("params", {}).get("outcome") for event in hub.events
                    if event.get("event") == "command.outcome" and
                    event.get("params", {}).get("deviceId") == deadline_device]
        check("expired command never starts later", "sent" not in outcomes, str(outcomes))

        # A failed staging write must not leave a new paired device behind.
        hub.fail_vault_set = 1
        failed = pair(hub, device="wii-failed", name="Failed")
        check("vault failure is reported in pair status", failed.get("state") == "error", str(failed))
        check("failed pairing leaves no vault record", not (Path(vault) / "device-wii-failed").exists())
        missing_failed = hub.request("state.get", {"deviceId": "wii-failed"})
        check("failed pairing leaves no usable device", "error" in missing_failed, str(missing_failed))

        check("worker stays alive after all fault cases", hub.alive())
        check("no link key appears in any event", "808182838485868788898a8b8c8d8e8f" not in json.dumps(hub.events))
    finally:
        hub.stop()

    print(f"{PASSED} checks passed; {len(FAILED)} failed")
    if FAILED:
        print("failed: " + ", ".join(FAILED))
        print(f"worker log: {os.path.join(temp, 'worker.log')}")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
