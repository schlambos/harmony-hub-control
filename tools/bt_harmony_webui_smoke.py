#!/usr/bin/env python3
"""Host-side test for codex_webui's Bluetooth Harmony device support.

Compiles tools/bt_harmony_webui_harness.c (which includes the real
payload/source/codex_webui.c) and checks:

* consumer-page (0x0C) key names, ac* and tv* alike and whatever their usage
  number, become report 0x03 presses, keyboard keys
  are unchanged, and modifiers or out-of-range usages are refused;
* every command of the fixed Harmony command set resolves to a report;
* the CommitBtDevices set lists only published btkeyboard devices, is valid
  JSON, escapes what it copies, and meets codexactivity's rules.

Usage: python3 tools/bt_harmony_webui_smoke.py [CC]
"""

import fcntl
import importlib.util
import json
import os
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

EXPECTED = {
    # name: (press, release)
    "tvhome": ("A10323020000", "A10300000000"),
    "TV Home": ("A10323020000", "A10300000000"),
    "tvback": ("A10324020000", "A10300000000"),
    "select": ("A10341000000", "A10300000000"),
    "tvmenu": ("A10340000000", "A10300000000"),
    "playpause": ("A103CD000000", "A10300000000"),
    "stop": ("A103B7000000", "A10300000000"),
    "nexttrack": ("A103B5000000", "A10300000000"),
    "previoustrack": ("A103B6000000", "A10300000000"),
    "fastforward": ("A103B3000000", "A10300000000"),
    "rewind": ("A103B4000000", "A10300000000"),
    "channelup": ("A1039C000000", "A10300000000"),
    "channeldown": ("A1039D000000", "A10300000000"),
    "mute": ("A103E2000000", "A10300000000"),
    "volumeup": ("A103E9000000", "A10300000000"),
    "volumedown": ("A103EA000000", "A10300000000"),
    "consumer:0x2FF": ("A103FF020000", "A10300000000"),
    # Power: Sleep 0x032 (KEY_SLEEP), Power 0x030 (KEY_POWER); waking is AC
    # Home, since HAL's system-control report has no System Wake Up.
    "tvwake": ("A10323020000", "A10300000000"),
    "tvsleep": ("A10332000000", "A10300000000"),
    "sleep": ("A10332000000", "A10300000000"),
    "tvpower": ("A10330000000", "A10300000000"),
    "power": ("A10330000000", "A10300000000"),
    # Upstream's ac* names. Those below 0x200 (acmenu, acguide, acsettings,
    # acvoice, acinfo) once went out as keyboard keys.
    "achome": ("A10323020000", "A10300000000"),
    "acback": ("A10324020000", "A10300000000"),
    "acmenu": ("A10340000000", "A10300000000"),
    "acsearch": ("A10321020000", "A10300000000"),
    "acguide": ("A1038D000000", "A10300000000"),
    "acinfo": ("A103BD010000", "A10300000000"),
    "acsettings": ("A10396000000", "A10300000000"),
    "acexit": ("A10304020000", "A10300000000"),
    "acvoice": ("A103CF000000", "A10300000000"),
    "acpanel": ("A103A2020000", "A10300000000"),
    "consumer221": ("A10321020000", "A10300000000"),
    # keyboard keys keep their meaning
    "home": ("A10100004A0000000000", "A1010000000000000000"),
    "back": ("A1010000290000000000", "A1010000000000000000"),
    "directionup": ("A1010000520000000000", "A1010000000000000000"),
    "number0": ("A1010000270000000000", "A1010000000000000000"),
}
REFUSED = ["consumer300", "consumer0", "consumerzz", "ctrlmute", "shifttvhome"]


def check(condition, message):
    if not condition:
        raise SystemExit("FAIL " + message)


def saved_value(name):
    raw = name.encode("utf-8")
    if len(raw) <= 45:
        return "saved" + raw.hex()
    h = 0xCBF29CE484222325
    for b in raw:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return "savedh%016x%04x" % (h, len(raw) & 0xFFFF)


def write_exec(path, content):
    with open(path, "w") as f:
        f.write(content)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def wait_for_webhook_idle(lock_path, timeout=30.0):
    """Wait until no bt-webhook worker holds the script flock and no
    script is still queued.

    Workers serialize on BT_WEBHOOK_LOCK_FILE for their whole run and
    queue first-come-first-served on tickets in <lock>.queue/, taken by
    the webhook handler before the worker forks. Idle therefore means
    both conditions: the flock is free AND the ticket queue is empty.
    Checking the flock alone mistook the handoff gap between queued
    workers (and the startup gap before a worker first runs) for idle
    on a loaded host and read a half-written event log; polling the log
    against a fixed deadline (the old 3s) raced the worker's own
    startup path the same way. The bound here only fails a worker that
    never finishes at all (or a ticket file its dead owner left behind,
    which the next waiter would have pruned)."""
    def lock_free():
        fd = os.open(lock_path, os.O_RDWR | os.O_CREAT, 0o600)
        try:
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                return False
            fcntl.flock(fd, fcntl.LOCK_UN)
            return True
        finally:
            os.close(fd)

    def queue_empty():
        try:
            return not os.listdir(lock_path + ".queue")
        except FileNotFoundError:
            return True

    def idle():
        return queue_empty() and lock_free()

    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        # Twice, so a handoff gap between two queued workers is not
        # mistaken for idle.
        if idle():
            time.sleep(0.05)
            if idle():
                return True
        time.sleep(0.02)
    return False


def read_events(event_log):
    if not os.path.exists(event_log):
        return []
    with open(event_log) as f:
        return [line.strip() for line in f if line.strip()]


def check_reconnect_queue(cc, work, fake_bin):
    head = "AA:BB:CC:DD:EE:10"
    ready = ["AA:BB:CC:DD:EE:11", "AA:BB:CC:DD:EE:12"]
    followers = ready + ["AA:BB:CC:DD:EE:13"]
    addresses = [head] + followers
    store = os.path.join(work, "queue-devices.json")
    lock = os.path.join(work, "queue-webhook.lock")
    event_log = os.path.join(work, "queue-events.log")
    exe = os.path.join(work, "queue-harness")
    started = os.path.join(work, "queue-reconnect.started")
    release = os.path.join(work, "queue-reconnect.release")
    output = os.path.join(work, "queue-output.log")
    error = os.path.join(work, "queue-error.log")
    fake_hcitool = os.path.join(fake_bin, "hcitool")
    fake_hal = os.path.join(fake_bin, "codex_hal_ltcp")
    for path in (started, release, event_log, output, error):
        if os.path.exists(path):
            os.unlink(path)
    with open(store, "w") as f:
        json.dump({
            "version": 1,
            "devices": [{
                "id": "bt_173000010%d_1" % i,
                "name": "Queue device %d" % i,
                "type": "btkeyboard",
                "bdaddr": address,
                "harmony": True,
                "commands": [],
            } for i, address in enumerate(addresses)],
        }, f)
    write_exec(fake_hcitool, """#!/bin/sh
echo "Connections:"
if [ -f "$QUEUE_RELEASE" ]; then
  echo "  > ACL AA:BB:CC:DD:EE:10 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
  echo "  > ACL AA:BB:CC:DD:EE:13 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
fi
echo "  > ACL AA:BB:CC:DD:EE:11 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
echo "  > ACL AA:BB:CC:DD:EE:12 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
""")
    write_exec(fake_hal, """#!/usr/bin/env python3
import json, sys, time
params = json.loads(sys.argv[2])
seq = ""
for arg in sys.argv[1:]:
    if arg.startswith("--seq-file="):
        with open(arg.split("=", 1)[1], "r") as f:
            seq = f.read().strip().replace("\\n", ";")
with open(%r, "a") as log:
    log.write(f"{time.monotonic():.6f} {params.get('bdaddr', '')} {sys.argv[1]} {seq}\\n")
print('{"id":1,"code":200}')
""" % event_log)
    subprocess.run(cc + [
        "-std=gnu99", "-O1", "-w",
        "-I", os.path.join(ROOT, "payload/source"),
        "-I", os.path.join(ROOT, "payload/source/webui"),
        "-DBT_WEBHOOK_TEST_HOOKS=1",
        '-DTEST_DIR="%s"' % work,
        '-DBT_DEVICE_STORE="%s"' % store,
        '-DBT_WEBHOOK_LOCK_FILE="%s"' % lock,
        '-DBT_TEXT_FIFO="%s"' % os.path.join(work, "queue-bthid-input"),
        '-DBT_TEXT_STATUS="%s"' % os.path.join(work, "queue-bthid-status"),
        '-DBT_TARGET_FILE="%s"' % os.path.join(work, "queue-bthid-target"),
        '-DBT_PROFILE_FILE="%s"' % os.path.join(work, "queue-bthid-profile"),
        '-DHUB_FALLBACK_STAMP="%s"' % os.path.join(work, "queue-fallback.stamp"),
        '-DBTHID_LOCK_PATH="%s"' % os.path.join(work, "queue-bthid.lock"),
        '-DBTHID_STAMP_PATH="%s"' % os.path.join(work, "queue-bthid.last"),
        '-DCODEX_HAL_LTCP_BIN="%s"' % fake_hal,
        "-o", exe, os.path.join(ROOT, "tools/bt_harmony_webui_harness.c"),
    ], check=True)
    bodies = [json.dumps({"device": "bt_173000010%d_1" % i, "command": "tvhome"})
              for i in range(len(addresses))]
    env = os.environ.copy()
    env["PATH"] = fake_bin + os.pathsep + env.get("PATH", "")
    env["QUEUE_RELEASE"] = release
    marker_seen = False
    early = []
    with open(output, "w") as out, open(error, "w") as err:
        proc = subprocess.Popen([exe, "webhook-saved"] + bodies,
                                stdout=out, stderr=err, env=env)
        try:
            proc.wait(timeout=10)
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and not os.path.exists(started):
                time.sleep(0.02)
            marker_seen = os.path.exists(started)
            if marker_seen:
                started_at = time.monotonic()
                while time.monotonic() - started_at < 10:
                    time.sleep(0.05)
                early = read_events(event_log)
                remaining = 31 - (time.monotonic() - started_at)
                if remaining > 0:
                    time.sleep(remaining)
        finally:
            with open(release, "w"):
                pass
            if proc.poll() is None:
                proc.kill()
                proc.wait()
    check(wait_for_webhook_idle(lock, timeout=10),
          "reconnect queue workers never went idle: %s" % open(error).read())
    final = read_events(event_log)

    def event_addresses(events):
        result = []
        for line in events:
            parts = line.split(" ")
            if len(parts) >= 3 and parts[2] == "bthid.report":
                result.append(parts[1])
        return result

    early_addresses = event_addresses(early)
    final_addresses = event_addresses(final)
    problems = []
    if not marker_seen:
        problems.append("the reconnect head never started")
    if early_addresses != ready:
        problems.append("ready followers did not send in arrival order during the reconnect: %r" % early_addresses)
    if sorted(final_addresses) != sorted(addresses):
        problems.append("a follower behind the 31 s head was lost: %r" % final_addresses)
    if [a for a in final_addresses if a in followers] != followers:
        problems.append("queued followers swapped order: %r" % final_addresses)
    check(not problems, "; ".join(problems) + "; workers: " + open(error).read())

    # A reconnecting head must rejoin behind presses that became ready while
    # it waited, not reclaim its old ticket and overtake them.
    for path in (started, release, event_log, output, error):
        if os.path.exists(path):
            os.unlink(path)
    with open(store, "w") as f:
        json.dump({
            "version": 1,
            "devices": [{
                "id": "bt_173000010%d_1" % i,
                "name": "Queue device %d" % i,
                "type": "btkeyboard",
                "bdaddr": address,
                "harmony": True,
                "commands": ([{"name": "Block", "delayMs": 20, "script": "KEY f5\nWAIT 12000"}]
                             if i == 1 else []),
            } for i, address in enumerate(addresses)],
        }, f)
    bodies = [json.dumps({"device": "bt_173000010%d_1" % i,
                          "command": saved_value("Block") if i == 1 else "tvhome"})
              for i in range(len(ready) + 1)]
    first_ready_seen = False
    with open(output, "w") as out, open(error, "w") as err:
        proc = subprocess.Popen([exe, "webhook-saved"] + bodies,
                                stdout=out, stderr=err, env=env)
        try:
            proc.wait(timeout=10)
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                if event_addresses(read_events(event_log)) == ready[:1]:
                    first_ready_seen = True
                    break
                time.sleep(0.02)
        finally:
            with open(release, "w"):
                pass
            if proc.poll() is None:
                proc.kill()
                proc.wait()
    check(wait_for_webhook_idle(lock, timeout=20),
          "FCFS reconnect workers never went idle: %s" % open(error).read())
    final_addresses = event_addresses(read_events(event_log))
    check(first_ready_seen, "the ready script did not start during the reconnect: %s" % open(error).read())
    check(final_addresses == [ready[0], ready[1], head],
          "the reconnected head did not rejoin behind ready presses: %r; workers: %s" %
          (final_addresses, open(error).read()))
    print("PASS Bluetooth reconnect queue: 31 s head, no loss, and FCFS requeue")

    # 1. Link drops during queue wait: rechecked at send time, reconnects
    # under the separate reconnect lock, lets ready followers pass, and
    # rejoins at the back.
    drop_ee22 = os.path.join(work, "drop-ee22")
    reconnected_ee22 = os.path.join(work, "reconnected-ee22")
    for path in (started, release, event_log, output, error, drop_ee22, reconnected_ee22):
        if os.path.exists(path):
            os.unlink(path)
    write_exec(fake_hcitool, """#!/bin/sh
echo "Connections:"
if [ -f "$QUEUE_RELEASE" ]; then
  echo "  > ACL AA:BB:CC:DD:EE:10 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
fi
echo "  > ACL AA:BB:CC:DD:EE:11 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
echo "  > ACL AA:BB:CC:DD:EE:21 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
echo "  > ACL AA:BB:CC:DD:EE:23 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
if [ ! -f "$DROP_EE22" ] || [ -f "$RECONNECTED_EE22" ]; then
  echo "  > ACL AA:BB:CC:DD:EE:22 handle 1 state 1 lm SLAVE AUTH ENCRYPT"
fi
""")
    env["DROP_EE22"] = drop_ee22
    env["RECONNECTED_EE22"] = reconnected_ee22
    with open(store, "w") as f:
        json.dump({
            "version": 1,
            "devices": [
                {
                    "id": "bt_1730000201_1",
                    "name": "Drop wait head",
                    "type": "btkeyboard",
                    "bdaddr": "AA:BB:CC:DD:EE:21",
                    "harmony": True,
                    "commands": [{"name": "Hold", "delayMs": 20, "script": "WAIT 2000\nKEY f5"}],
                },
                {
                    "id": "bt_1730000202_1",
                    "name": "Drop wait target",
                    "type": "btkeyboard",
                    "bdaddr": "AA:BB:CC:DD:EE:22",
                    "harmony": True,
                    "commands": [],
                },
                {
                    "id": "bt_1730000203_1",
                    "name": "Drop wait bypass",
                    "type": "btkeyboard",
                    "bdaddr": "AA:BB:CC:DD:EE:23",
                    "harmony": True,
                    "commands": [],
                },
            ],
        }, f)
    drop_bodies = [
        json.dumps({"device": "bt_1730000201_1", "command": saved_value("Hold")}),
        json.dumps({"device": "bt_1730000202_1", "command": "tvhome"}),
    ]
    with open(output, "w") as out, open(error, "w") as err:
        subprocess.run([exe, "webhook-saved"] + drop_bodies, stdout=out, stderr=err,
                       env=env, check=True, timeout=10)
        qdir = lock + ".queue"
        seen_ready = False
        deadline = time.monotonic() + 1.5
        while time.monotonic() < deadline:
            names = sorted(n for n in os.listdir(qdir) if n.startswith("t")) if os.path.isdir(qdir) else []
            if len(names) >= 2:
                try:
                    with open(os.path.join(qdir, names[1]), "r") as tf:
                        if tf.read(1) == "S":
                            seen_ready = True
                            break
                except OSError:
                    pass
            time.sleep(0.01)
        check(seen_ready, "queued follower EE:22 never entered S state while head waited")
        with open(drop_ee22, "w"):
            pass
        subprocess.run([exe, "webhook-saved",
                        json.dumps({"device": "bt_1730000203_1", "command": "tvhome"})],
                       stdout=out, stderr=err, env=env, check=True, timeout=10)
    check(wait_for_webhook_idle(lock, timeout=15),
          "link-drop recheck workers never went idle: %s" % open(error).read())
    drop_addresses = event_addresses(read_events(event_log))
    check(drop_addresses == ["AA:BB:CC:DD:EE:21", "AA:BB:CC:DD:EE:23", "AA:BB:CC:DD:EE:22"],
          "link-drop follower must reconnect at send time and rejoin behind ready follower: %r; workers: %s" %
          (drop_addresses, open(error).read()))

    # 2. A dead ticket behind a live reconnecting (R) head must not block
    # ready followers.
    for path in (started, release, event_log, output, error):
        if os.path.exists(path):
            os.unlink(path)
    with open(store, "w") as f:
        json.dump({
            "version": 1,
            "devices": [{
                "id": "bt_173000010%d_1" % i,
                "name": "Queue device %d" % i,
                "type": "btkeyboard",
                "bdaddr": address,
                "harmony": True,
                "commands": [],
            } for i, address in enumerate(addresses)],
        }, f)
    ready_before_release = False
    with open(output, "w") as out, open(error, "w") as err:
        try:
            subprocess.run([exe, "webhook-saved",
                            json.dumps({"device": "bt_1730000100_1", "command": "tvhome"})],
                           stdout=out, stderr=err, env=env, check=True, timeout=10)
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and not os.path.exists(started):
                time.sleep(0.02)
            check(os.path.exists(started), "dead-ticket test head never started reconnecting")
            qdir = lock + ".queue"
            head_names = sorted(n for n in os.listdir(qdir) if n.startswith("t"))
            check(len(head_names) == 1, "expected only head ticket in queue: %r" % head_names)
            dead_seq = int(head_names[0][1:]) + 1
            with open(os.path.join(qdir, "t%010d" % dead_seq), "w") as df:
                df.write("P999999\n")
            subprocess.run([exe, "webhook-saved",
                            json.dumps({"device": "bt_1730000101_1", "command": "tvhome"})],
                           stdout=out, stderr=err, env=env, check=True, timeout=10)
            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline:
                if "AA:BB:CC:DD:EE:11" in event_addresses(read_events(event_log)):
                    ready_before_release = True
                    break
                time.sleep(0.02)
        finally:
            with open(release, "w"):
                pass
    check(wait_for_webhook_idle(lock, timeout=10),
          "dead-ticket test workers never went idle: %s" % open(error).read())
    check(ready_before_release,
          "dead ticket behind live R head blocked ready follower EE:11: %r; workers: %s" %
          (event_addresses(read_events(event_log)), open(error).read()))

    # 3. A down-link follower behind a stuck/slow down-link head fails within
    # the bounded reconnect deadline instead of hanging forever.
    for path in (started, release, event_log, output, error):
        if os.path.exists(path):
            os.unlink(path)
    follower_failed = False
    follower_elapsed = None
    with open(output, "w") as out, open(error, "w") as err:
        try:
            subprocess.run([exe, "webhook-saved",
                            json.dumps({"device": "bt_1730000100_1", "command": "tvhome"})],
                           stdout=out, stderr=err, env=env, check=True, timeout=10)
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and not os.path.exists(started):
                time.sleep(0.02)
            check(os.path.exists(started), "bounded-wait test head never started reconnecting")
            t_follow = time.monotonic()
            subprocess.run([exe, "webhook-saved",
                            json.dumps({"device": "bt_1730000103_1", "command": "tvhome"})],
                           stdout=out, stderr=err, env=env, check=True, timeout=10)
            deadline = time.monotonic() + 38.0
            while time.monotonic() < deadline:
                err_text = open(error).read()
                qdir = lock + ".queue"
                tickets = sorted(n for n in os.listdir(qdir) if n.startswith("t")) if os.path.isdir(qdir) else []
                if "device=bt_1730000103_1" in err_text and "result=failed" in err_text and len(tickets) == 1:
                    follower_failed = True
                    follower_elapsed = time.monotonic() - t_follow
                    break
                time.sleep(0.1)
        finally:
            with open(release, "w"):
                pass
    check(wait_for_webhook_idle(lock, timeout=10),
          "bounded-wait test workers never went idle: %s" % open(error).read())
    check(follower_failed and follower_elapsed is not None and follower_elapsed < 38.0,
          "down-link follower behind slow head did not fail within bounded deadline: elapsed=%r errors=%s" %
          (follower_elapsed, open(error).read()))
    print("PASS Bluetooth reconnect edge cases: send-time recheck, dead ticket, and %.1fs bounded wait" % follower_elapsed)


def main():
    cc = shlex.split(sys.argv[1] if len(sys.argv) > 1 else os.environ.get("CC", "cc"))
    with tempfile.TemporaryDirectory(prefix="codex-bt-harmony.") as work:
        exe = os.path.join(work, "harness")
        auth_conf = os.path.join(work, "webui_auth.conf")
        bt_store = os.path.join(work, "bt-devices.json")
        bt_lock = os.path.join(work, "bt-webhook.lock")
        bt_fifo = os.path.join(work, "bthid_input")
        bt_status = os.path.join(work, "bthid_status")
        bt_target = os.path.join(work, "bthid_target")
        bt_profile = os.path.join(work, "bthid_profile")
        # Saving a device backs up the resources and settings first; without
        # this the harness writes (and rotates) the build machine's real
        # /data/codex/resource-backups.
        backup_dir = os.path.join(work, "resource-backups")
        fake_bin = os.path.join(work, "bin")
        os.makedirs(fake_bin, exist_ok=True)
        fake_hal = os.path.join(fake_bin, "codex_hal_ltcp")
        fake_hcitool = os.path.join(fake_bin, "hcitool")
        event_log = os.path.join(work, "events.log")
        with open(auth_conf, "w") as f:
            f.write("enabled=1\nusername=admin\npassword=secret123\n")
        subprocess.run(cc + ["-std=gnu99", "-O1", "-w", "-I", os.path.join(ROOT, "payload/source"), "-I", os.path.join(ROOT, "payload/source/webui"),
                             '-DWEBUI_AUTH_CONFIG="%s"' % auth_conf,
                             '-DBT_DEVICE_STORE="%s"' % bt_store,
                             '-DBT_WEBHOOK_LOCK_FILE="%s"' % bt_lock,
                             '-DBT_TEXT_FIFO="%s"' % bt_fifo,
                             '-DBT_TEXT_STATUS="%s"' % bt_status,
                             '-DBT_TARGET_FILE="%s"' % bt_target,
                             '-DBT_PROFILE_FILE="%s"' % bt_profile,
                             '-DRESOURCE_BACKUP_DIR="%s"' % backup_dir,
                             '-DCODEX_HAL_LTCP_BIN="%s"' % fake_hal,
                             "-o", exe, os.path.join(ROOT, "tools/bt_harmony_webui_harness.c")],
                       check=True)
        out = subprocess.run([exe] + list(EXPECTED) + REFUSED, capture_output=True,
                             text=True, check=True).stdout.splitlines()
        got = {}
        for line in out:
            parts = line.split(" ")
            key = " ".join(parts[1:-2]) if parts[-1] != "error" else " ".join(parts[1:-1])
            got[key] = "error" if parts[-1] == "error" else (parts[-2], parts[-1])
        # "TV Home" has a space; the harness prints the argument as given.
        for key, value in EXPECTED.items():
            check(got.get(key) == value, "%s: %r" % (key, got.get(key)))
        for key in REFUSED:
            check(got.get(key) == "error", "%s should be refused: %r" % (key, got.get(key)))

        hooks = subprocess.run([exe, "webhook"], capture_output=True, text=True,
                               check=True).stdout.splitlines()
        check(hooks == ["webhook HTTP/1.1 400 Bad Request"] * 3 +
              ["webhook HTTP/1.1 404 Not Found"],
              "webhook answers: %r" % hooks)

        # With Web UI sign-in on, the Harmony engine still reaches
        # /api/bt-webhook from 127.0.0.1 without credentials (it stops at
        # "no Harmony device" here: the host has no saved-device store), as
        # it does /api/switch2/cmd and /api/webos/cmd. Nothing else is opened.
        auth = subprocess.run([exe, "auth"], capture_output=True, text=True,
                              check=True).stdout.splitlines()
        check(auth == ["loopback /api/bt-webhook HTTP/1.1 404 Not Found",
                       "loopback /api/bt-harmony-device HTTP/1.1 401 Unauthorized"],
              "sign-in answers: %r" % auth)

        text = subprocess.run([exe, "set"], capture_output=True, text=True,
                              check=True).stdout
        data = json.loads(text)
        devices = data["devices"]
        check([d["name"] for d in devices] == ["Homatics Box R 4k", 'Odd "id"'],
              "only published btkeyboard devices: %r" % [d["name"] for d in devices])
        check(devices[1]["entity"] == 'bt_1730000003_9"x', "id is escaped, not injected")
        box = devices[0]
        check(box["entity"] == "bt_1730000000_42" and box["model"] == "Android TV keyboard",
              "box fields: %r" % box)
        names = [c["name"] for c in box["commands"]]
        check(len(names) == 44 and len(set(n.lower() for n in names)) == 44,
              "34 fixed + 10 publishable saved commands: %d %r" % (len(names), names))
        values = {c["name"]: c["value"] for c in box["commands"]}
        check(values.get("PowerOn") == "tvwake" and values.get("PowerOff") == "tvsleep" and
              values.get("PowerToggle") == "tvpower", "power command values: %r" % values)
        check(box.get("power") == {"on": "PowerOn", "off": "PowerOff"},
              "discrete power: %r" % box.get("power"))
        for required in ["PowerOn", "PowerOff", "PowerToggle",
                         "Home", "Back", "Select", "Menu", "PlayPause", "Stop", "NextTrack",
                         "PreviousTrack", "FastForward", "Rewind", "ChannelUp", "ChannelDown",
                         "Mute", "VolumeUp", "VolumeDown", "DirectionUp", "0", "9"]:
            check(required in names, "missing command " + required)
        overlong1 = "Wake Laptop And Enter Sign In Password On Lock Screen Now"
        overlong2 = "Wake Laptop And Enter Sign In Password On Lock Screen Later"
        expected_saved = {
            "Wake and Sign In": saved_value("Wake and Sign In"),
            "Deverrouiller Cafe": saved_value("Déverrouiller Café"),
            "Detente": saved_value("De\u0301tente"),
            "Strasse Coeur": saved_value("Straße & Cœur"),
            "Home Saved": saved_value("Home"),
            "poweron Saved": saved_value("poweron"),
            "Wake Laptop And Enter Sign In Password On Lock S": saved_value(overlong1),
            "Wake Laptop And Enter Sign In Password On Lock 2": saved_value(overlong2),
            "Cafe": saved_value("Café"),
            "Cafe 2": saved_value("Cafe"),
        }
        for sname, sval in expected_saved.items():
            check(values.get(sname) == sval,
                  "saved command %r expected %r, got %r" % (sname, sval, values.get(sname)))
        # Unpublishable punctuation-only command must not appear.
        check("!!!" not in values, "punctuation-only name must be skipped")
        # codexactivity's rules for names and values (haDeviceSpecFrom).
        for command in box["commands"]:
            check(re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9 _.+\-]*", command["name"]) and
                  len(command["name"]) <= 48, "name rule: " + command["name"])
            check(re.fullmatch(r'[^\x00-\x1f"\\%{}]{1,96}', command["value"]),
                  "value rule: " + command["value"])
            if command["value"].startswith("saved"):
                check(command["value"].isalnum(), "saved value must be isalnum: " + command["value"])
        fixed_values = sorted(set(c["value"] for c in box["commands"] if not c["value"].startswith("saved")))
        out = subprocess.run([exe] + fixed_values, capture_output=True, text=True,
                             check=True).stdout
        check("error" not in out, "every fixed command value must make a report:\n" + out)
        # The real writer accepts what codex_webui sends (valid devices only;
        # the odd id above is for the escaping check and the writer refuses it).
        luajit = shutil.which("luajit")
        if luajit:
            set_file = os.path.join(work, "set.json")
            with open(set_file, "w") as handle:
                json.dump({"devices": [box]}, handle)
            result = subprocess.run(
                [luajit, os.path.join(ROOT, "tools/touch-validator/codexactivity-bt-devices-test.lua"),
                 set_file], capture_output=True, text=True, cwd=ROOT)
            check(result.returncode == 0 and "PASS the writer accepts codex_webui's set" in result.stdout and
                  "PASS codex_webui's set gives the device discrete power" in result.stdout,
                  "codexactivity rejected the set:\n" + result.stdout[-2000:])
        else:
            print("SKIP the codexactivity cross-check: luajit is not installed")

        # Cross-check C bt_harmony_set_json against Web UI bluetooth-model.js
        # on the exact same saved-command names so C and JS can never drift.
        node = shutil.which("node")
        if node:
            js_check = (
                "import { planBtHarmonyCommands } from './tools/webui-sim/public/js/views/bluetooth-model.js';"
                "const names = %s;"
                "const plan = planBtHarmonyCommands({ type: 'btkeyboard', harmony: true, commands: names.map((name) => ({ name, delayMs: 35, script: 'KEY escape' })) });"
                "console.log(JSON.stringify({ published: plan.published.map((p) => [p.harmonyName, p.value]), unpublished: plan.unpublished.map((u) => u.name) }));"
            ) % json.dumps([
                "Wake and Sign In",
                "Déverrouiller Café",
                "De\u0301tente",
                "Straße & Cœur",
                "Home",
                "poweron",
                overlong1,
                overlong2,
                "Café",
                "Cafe",
                "!!!",
            ])
            js_out = subprocess.run([node, "--input-type=module", "-e", js_check],
                                    capture_output=True, text=True, check=True, cwd=ROOT).stdout
            js_plan = json.loads(js_out)
            c_saved = [[c["name"], c["value"]] for c in box["commands"] if c["value"].startswith("saved")]
            check(js_plan["published"] == c_saved and js_plan["unpublished"] == ["!!!"],
                  "C vs JS saved-command plan mismatch: C=%r JS=%r" % (c_saved, js_plan))

        # Webhook execution for saved scripts: must run through run_bt_saved_script
        # (including WAIT + TEXT), return immediately without blocking a second
        # request, and serialize concurrent scripts without interleaving.
        os.mkfifo(bt_fifo, 0o600)
        write_exec(fake_hcitool, """#!/bin/sh
echo "Connections:"
echo "  > ACL AA:BB:CC:DD:EE:FF handle 1 state 1 lm SLAVE AUTH ENCRYPT"
""")
        write_exec(fake_hal, """#!/usr/bin/env python3
import os, sys, time
seq = ""
press = "none"
for arg in sys.argv[1:]:
    if arg.startswith("--seq-file="):
        with open(arg.split("=", 1)[1], "r") as f:
            seq = f.read().strip().replace("\\n", ";")
    if arg.startswith("--press-ms="):
        press = arg.split("=", 1)[1]
with open(%r, "a") as log:
    log.write(f"{time.monotonic():.6f} KEY {seq} press={press}\\n")
print('{"id":1,"code":200}')
""" % event_log)
        fifo_stop = threading.Event()

        def fifo_reader():
            with open(bt_status, "w") as f:
                json.dump({
                    "ok": True,
                    "runtime": True,
                    "pid": os.getpid(),
                    "state": "listening",
                    "target": "AA:BB:CC:DD:EE:FF",
                    "sent": 0,
                    "skipped": 0,
                    "error": "",
                }, f)
            fd = os.open(bt_fifo, os.O_RDWR | os.O_NONBLOCK)
            try:
                while not fifo_stop.is_set():
                    try:
                        chunk = os.read(fd, 4096)
                        if chunk:
                            with open(event_log, "a") as log:
                                log.write("%.6f TEXT %s\n" % (time.monotonic(), chunk.decode("utf-8", "replace")))
                    except BlockingIOError:
                        time.sleep(0.01)
            finally:
                os.close(fd)

        reader_thread = threading.Thread(target=fifo_reader, daemon=True)
        reader_thread.start()
        try:
            with open(bt_store, "w") as f:
                json.dump({
                    "version": 1,
                    "devices": [{
                        "id": "bt_1730000000_42",
                        "name": "Work Laptop",
                        "type": "btkeyboard",
                        "bdaddr": "AA:BB:CC:DD:EE:FF",
                        "harmony": True,
                        "commands": [
                            {
                                "name": "Wake and Sign In",
                                "delayMs": 20,
                                "script": "KEY escape\nWAIT 400\nTEXT hello\nKEY enter",
                            },
                            {
                                "name": "Quick Tab",
                                "delayMs": 20,
                                "script": "KEY tab\nKEY enter",
                            },
                            {
                                "name": overlong1,
                                "delayMs": 20,
                                "script": "KEY f5",
                            },
                        ],
                    }],
                }, f)
            env = os.environ.copy()
            env["PATH"] = fake_bin + os.pathsep + env.get("PATH", "")
            bodies = [
                json.dumps({"device": "bt_1730000000_42", "command": saved_value("Wake and Sign In")}),
                json.dumps({"device": "bt_1730000000_42", "command": saved_value("Quick Tab")}),
                json.dumps({"device": "bt_1730000000_42", "command": saved_value(overlong1)}),
                json.dumps({"device": "bt_1730000000_42", "command": saved_value("Deleted Cmd")}),
                json.dumps({"device": "bt_1730000000_42", "command": "savedzz"}),
            ]
            res_full = subprocess.run([exe, "webhook-saved"] + bodies, capture_output=True, text=True,
                                      check=True, env=env)
            res = res_full.stdout.splitlines()
            statuses = [line for line in res if line.startswith("webhook ")]
            timings = [int(line.split()[1]) for line in res if line.startswith("elapsed_ms ")]
            check(statuses == [
                "webhook HTTP/1.1 200 OK",
                "webhook HTTP/1.1 200 OK",
                "webhook HTTP/1.1 200 OK",
                "webhook HTTP/1.1 404 Not Found",
                "webhook HTTP/1.1 400 Bad Request",
            ], "saved webhook statuses: %r" % statuses)
            check(len(timings) == 5 and all(ms < 250 for ms in timings[:3]),
                  "saved webhook must return asynchronously without waiting for WAIT 400: %r ms" % timings)
            # The serialized workers hold the script flock until all 5 steps
            # are done; wait for that condition, then read the final log.
            check(wait_for_webhook_idle(bt_lock),
                  "bt-webhook workers never went idle: %s" % res_full.stderr.strip())
            events = read_events(event_log)
            check(len(events) == 5, "expected 5 serialized script events, got %d: %r (workers: %s)" %
                  (len(events), events, res_full.stderr.strip()))
            parsed = []
            for line in events:
                ts_s, kind, payload = line.split(" ", 2)
                parsed.append((float(ts_s), kind, payload))
            # Script 1: Escape, WAIT 400, TEXT hello, Enter — strictly before Script 2 (Tab+Enter) and Script 3 (F5).
            check(parsed[0][1] == "KEY" and "A1010000290000000000" in parsed[0][2], "step 0 Escape: %r" % (parsed[0],))
            check(parsed[1][1] == "TEXT" and parsed[1][2] == "hello", "step 1 TEXT hello: %r" % (parsed[1],))
            check(parsed[1][0] - parsed[0][0] >= 0.35,
                  "WAIT 400 pause between Escape and TEXT: %.3fs" % (parsed[1][0] - parsed[0][0]))
            check(parsed[2][1] == "KEY" and "A1010000280000000000" in parsed[2][2], "step 2 Enter: %r" % (parsed[2],))
            check(parsed[3][1] == "KEY" and "A10100002B0000000000" in parsed[3][2] and
                  "A1010000280000000000" in parsed[3][2],
                  "step 3 serialized Script 2 Tab+Enter after Script 1 finished: %r" % (parsed[3],))
            check(parsed[4][1] == "KEY" and "A10100003E0000000000" in parsed[4][2],
                  "step 4 serialized Script 3 over-long F5: %r" % (parsed[4],))
            check(all(e[2].endswith("press=5") for e in parsed if e[1] == "KEY"),
                  "a device without pressMs must send at the 5 ms default: %r" % (parsed,))

            # Reviewer finding 1: stable script identity (savedid<id>) survives rename
            # and routes webhook execution to the renamed script.
            with open(bt_store, "w") as f:
                json.dump({
                    "version": 1,
                    "devices": [{
                        "id": "bt_1730000000_42",
                        "name": "Work Laptop",
                        "type": "btkeyboard",
                        "bdaddr": "AA:BB:CC:DD:EE:FF",
                        "harmony": True,
                        "commands": [],
                    }],
                }, f)
            sr_out = subprocess.run([exe, "save-rename-check"], capture_output=True, text=True,
                                    check=True, env=env).stdout.splitlines()
            add_line = next((l for l in sr_out if l.startswith("add ")), "")
            ren_line = next((l for l in sr_out if l.startswith("rename ")), "")
            id_add = add_line.split("id=", 1)[1].strip() if "id=" in add_line else ""
            id_ren = ren_line.split("id=", 1)[1].split()[0].strip() if "id=" in ren_line else ""
            check(bool(id_add) and id_add == id_ren and "name=Espresso" in ren_line,
                  "stable script id must be assigned on add and preserved on rename: %r" % sr_out)
            # Execute via stable savedid<id> token after rename!
            if os.path.exists(event_log):
                os.unlink(event_log)
            id_body = json.dumps({"device": "bt_1730000000_42", "command": "savedid" + id_add})
            id_full = subprocess.run([exe, "webhook-saved", id_body], capture_output=True, text=True,
                                     check=True, env=env)
            id_res = id_full.stdout.splitlines()
            check("webhook HTTP/1.1 200 OK" in id_res, "savedid webhook must succeed: %r" % id_res)
            check(wait_for_webhook_idle(bt_lock),
                  "savedid worker never went idle: %s" % id_full.stderr.strip())
            id_events = read_events(event_log)
            check(len(id_events) == 1 and "A10100003E0000000000" in id_events[0],
                  "savedid webhook must run renamed script F5: %r (worker: %s)" %
                  (id_events, id_full.stderr.strip()))

            # Reviewer finding 2: fork failure (outer OR inner) must NOT report 200 queued!
            for stage in ("outer", "inner"):
                fail_env = env.copy()
                fail_env["BT_WEBHOOK_FAIL_FORK"] = stage
                fail_res = subprocess.run([exe, "webhook-saved", id_body], capture_output=True, text=True,
                                          check=True, env=fail_env).stdout.splitlines()
                check("webhook HTTP/1.1 503 Service Unavailable" in fail_res,
                      "%s fork failure must return 503, not 200 queued: %r" % (stage, fail_res))

            # Reviewer finding 2: lock open failure must fail closed and send 0 keystrokes!
            bad_lock_exe = os.path.join(work, "harness_bad_lock")
            subprocess.run(cc + ["-std=gnu99", "-O1", "-w", "-I", os.path.join(ROOT, "payload/source"), "-I", os.path.join(ROOT, "payload/source/webui"),
                                 '-DWEBUI_AUTH_CONFIG="%s"' % auth_conf,
                                 '-DBT_DEVICE_STORE="%s"' % bt_store,
                                 '-DBT_WEBHOOK_LOCK_FILE="%s/no_such_dir/lock"' % work,
                                 '-DBT_TEXT_FIFO="%s"' % bt_fifo,
                                 '-DBT_TEXT_STATUS="%s"' % bt_status,
                                 '-DBT_TARGET_FILE="%s"' % bt_target,
                                 '-DBT_PROFILE_FILE="%s"' % bt_profile,
                                 '-DRESOURCE_BACKUP_DIR="%s"' % backup_dir,
                                 '-DCODEX_HAL_LTCP_BIN="%s"' % fake_hal,
                                 "-o", bad_lock_exe, os.path.join(ROOT, "tools/bt_harmony_webui_harness.c")],
                           check=True)
            if os.path.exists(event_log):
                os.unlink(event_log)
            lock_out = subprocess.run([bad_lock_exe, "run-saved", "bt_1730000000_42", "Espresso"],
                                      capture_output=True, text=True, check=True, env=env).stdout.strip()
            check(lock_out.startswith("rc -1 ") and "lock" in lock_out.lower() and not os.path.exists(event_log),
                  "run_saved_bt_command must fail closed without sending keystrokes on lock error: %r" % lock_out)

            # Upgrade regression: a pre-stable-ID command's original Harmony
            # token must still execute after rename. A referenced delete keeps
            # a hidden script record until the writer says the token is unused.
            with open(bt_store, "w") as f:
                json.dump({
                    "version": 1,
                    "devices": [{
                        "id": "bt_1730000000_42",
                        "name": "Work Laptop",
                        "type": "btkeyboard",
                        "bdaddr": "AA:BB:CC:DD:EE:FF",
                        "harmony": True,
                        "commands": [{
                            "name": "Cafe",
                            "delayMs": 20,
                            "script": "KEY f6",
                        }],
                    }],
                }, f)
            legacy_out = subprocess.run([exe, "legacy-rename-check"], capture_output=True,
                                        text=True, check=True, env=env).stdout.strip()
            check("id=c" in legacy_out and "name=Espresso" in legacy_out and "count=1" in legacy_out,
                  "legacy rename must retain one script and assign a stable ID: %r" % legacy_out)
            legacy_token = saved_value("Cafe")
            if os.path.exists(event_log):
                os.unlink(event_log)
            legacy_body = json.dumps({"device": "bt_1730000000_42", "command": legacy_token})
            legacy_full = subprocess.run([exe, "webhook-saved", legacy_body], capture_output=True,
                                         text=True, check=True, env=env)
            legacy_res = legacy_full.stdout.splitlines()
            check("webhook HTTP/1.1 200 OK" in legacy_res,
                  "legacy token must survive rename instead of returning 404: %r" % legacy_res)
            check(wait_for_webhook_idle(bt_lock),
                  "legacy worker never went idle: %s" % legacy_full.stderr.strip())
            legacy_events = read_events(event_log)
            check(len(legacy_events) == 1 and "A10100003F0000000000" in legacy_events[0],
                  "legacy token must execute the renamed F6 script: %r (worker: %s)" %
                  (legacy_events, legacy_full.stderr.strip()))

            retained_env = env.copy()
            retained_env["BT_HARMONY_TEST_REPLY"] = json.dumps({
                "ok": True,
                "retainedCommands": [{
                    "entity": "bt_1730000000_42",
                    "device": "Work Laptop",
                    "command": "Cafe",
                    "value": legacy_token,
                }],
            })
            delete_out = subprocess.run([exe, "delete-command-check"], capture_output=True,
                                        text=True, check=True, env=retained_env).stdout.strip()
            with open(bt_store) as f:
                retained_store = json.load(f)
            retained_commands = retained_store["devices"][0]["commands"]
            check(len(retained_commands) == 1 and retained_commands[0].get("retained") is True,
                  "referenced delete must retain a runnable script record: %r / %r" %
                  (delete_out, retained_commands))
            current_set = json.loads(subprocess.run([exe, "current-set"], capture_output=True,
                                                    text=True, check=True, env=env).stdout)
            check(all(not c["value"].startswith("saved") for c in current_set["devices"][0]["commands"]),
                  "a deleted script must not be republished as an active command")
            if os.path.exists(event_log):
                os.unlink(event_log)
            deleted_full = subprocess.run([exe, "webhook-saved", legacy_body], capture_output=True,
                                          text=True, check=True, env=env)
            deleted_res = deleted_full.stdout.splitlines()
            check("webhook HTTP/1.1 200 OK" in deleted_res,
                  "referenced deleted token must execute instead of returning 404: %r" % deleted_res)
            check(wait_for_webhook_idle(bt_lock),
                  "deleted-token worker never went idle: %s" % deleted_full.stderr.strip())
            deleted_events = read_events(event_log)
            check(len(deleted_events) == 1 and "A10100003F0000000000" in deleted_events[0],
                  "referenced deleted token must run the retained F6 script: %r (worker: %s)" %
                  (deleted_events, deleted_full.stderr.strip()))

            cleanup_env = env.copy()
            cleanup_env["BT_HARMONY_TEST_REPLY"] = json.dumps({"ok": True, "changed": True})
            cleanup_out = subprocess.run([exe, "sync-device-check"], capture_output=True,
                                         text=True, check=True, env=cleanup_env).stdout.strip()
            with open(bt_store) as f:
                cleaned_store = json.load(f)
            check(cleaned_store["devices"][0]["commands"] == [],
                  "last-reference cleanup must remove the hidden script record: %r / %r" %
                  (cleanup_out, cleaned_store))
            cleaned_res = subprocess.run([exe, "webhook-saved", legacy_body], capture_output=True,
                                         text=True, check=True, env=env).stdout.splitlines()
            check("webhook HTTP/1.1 404 Not Found" in cleaned_res,
                  "fully cleaned token should no longer resolve: %r" % cleaned_res)
            # The device saves above took their backups in the temp dir.
            check(os.path.isdir(backup_dir) and
                  any(name.startswith("settings_") for name in os.listdir(backup_dir)),
                  "device saves must back up into the harness's own RESOURCE_BACKUP_DIR: %r" %
                  (os.listdir(backup_dir) if os.path.isdir(backup_dir) else None))

            # --- #574: the /api/bt-call report path over the in-process hal
            # client. A faithful stub of stock hal's LTCP server (its parser
            # only accepts unpadded request streams from the second request
            # on a connection) listens on 127.0.0.1:16716, so the in-process
            # client -- not the codex_hal_ltcp fallback -- carries the press.
            hal_module = importlib.util.spec_from_file_location(
                "test_hub_clients",
                os.path.join(ROOT, "tools/hub-client-test/test_hub_clients.py"))
            hal = importlib.util.module_from_spec(hal_module)
            hal_module.loader.exec_module(hal)
            report_body = ("action=report&type=btkeyboard&bdaddr=AA:BB:CC:DD:EE:FF"
                            "&code=directionup&gapMs=15")
            for connected in (True, False):
                stub = hal.FaithfulHalServer(status_connected=connected)
                stub.start()
                stub.ready.wait(2)
                try:
                    res = subprocess.run([exe, "bt-report", report_body], capture_output=True,
                                         text=True, check=True, env=env).stdout.splitlines()
                finally:
                    stub.stop()
                status = next((l for l in res if l.startswith("bt-report-status ")), "")
                body = " ".join(l for l in res if l.startswith("bt-report-body "))
                if connected:
                    check("HTTP/1.1 200 OK" in status and '"ok":true' in body and
                          '"nativeCode":200' in body,
                          "a report must go out when hal says the HID link is up: %r %r" % (status, body))
                    check("pressMs=5" in body,
                          "a target with no saved pressMs must report the 5 ms default: %r" % body)
                    check(stub.accepted == 1 and
                          [cmd for cmd, _ in stub.cmd_bodies()] ==
                          ["bthid.status", "bthid.report", "bthid.status", "bthid.report"],
                          "one connection, byte-exact gate+press+gate+release: %r" % (stub.cmd_bodies(),))
                    check([r.hex() for r in stub.reports] ==
                          ["a1010000520000000000", "a1010000000000000000"],
                          "hal must put the press and the release on the radio: %r" %
                          ([r.hex() for r in stub.reports],))
                    check(all(not events for _, events in stub.cmd_bodies()) and
                          stub.deaths == [4],
                          "hal's parser may not see frame padding or garbled requests: %r" %
                          (stub.cmd_bodies(),))
                else:
                    check("HTTP/1.1 502 Bad Gateway" in status and '"connected":false' in body,
                          "a refused report must answer 502 with connected:false: %r %r" % (status, body))
                    check("native HID link" in body and "not connected" in body,
                          "a refused report must say the real reason, not a generic failure: %r" % body)
                    # The gate asks hal for the live link without naming a
                    # type first (the engine's isConnected shape), and only
                    # then runs today's typed check, which is what connects
                    # a saved pairing.  No report may go out either way.
                    status_reqs = []
                    for r in stub.requests:
                        head = hal.json_head_length(r["body"])
                        try:
                            status_reqs.append(json.loads(r["body"][:head]) if head else None)
                        except ValueError:
                            status_reqs.append(None)
                    check(stub.reports == [] and
                          [r.get("cmd") if isinstance(r, dict) else None
                           for r in status_reqs] == ["bthid.status", "bthid.status"] and
                          "data" not in status_reqs[0] and
                          status_reqs[1].get("data") == {"type": "btkeyboard"},
                          "the gate must send no report when hal reports the link down: %r" %
                          (stub.cmd_bodies(),))
            # --- pressMs: saved record, clamps, and send-path threading ---
            with open(bt_store, "w") as f:
                json.dump({
                    "version": 1,
                    "devices": [
                        {"id": "bt_press_1", "name": "Projector", "type": "btkeyboard",
                         "bdaddr": "AA:BB:CC:DD:EE:01", "pressMs": 120, "commands": []},
                        {"id": "bt_press_2", "name": "Old device", "type": "btkeyboard",
                         "bdaddr": "AA:BB:CC:DD:EE:02", "commands": []},
                        {"id": "bt_press_3", "name": "Wild device", "type": "btkeyboard",
                         "bdaddr": "AA:BB:CC:DD:EE:03", "pressMs": 9999, "commands": []},
                    ],
                }, f)
            press_out = subprocess.run([exe, "press-check"], capture_output=True, text=True,
                                       check=True, env=env).stdout.splitlines()
            check("loaded bt_press_1 press=120" in press_out and
                  "loaded bt_press_2 press=5" in press_out and
                  "loaded bt_press_3 press=500" in press_out,
                  "pressMs load: 120 kept, absent defaults to 5, 9999 clamps to 500: %r" % press_out)
            check("clamp rc=0 press=500" in press_out and
                  "keep rc=0 press=500" in press_out and
                  "floor rc=0 press=5" in press_out,
                  "pressMs save: 9999 clamps to 500, absent field keeps the saved value, 3 floors to 5: %r" % press_out)
            with open(bt_store) as f:
                press_store = f.read()
            check('"pressMs":500' in press_store and '"pressMs":5' in press_store,
                  "the saved store must carry pressMs next to each device: %r" % press_store[:200])

            # A saved command on a pressMs device reaches the hal helper with
            # that duration (the in-process client has no hal here, so the
            # helper fallback carries it, as on a hub whose hal is down).
            with open(bt_store, "w") as f:
                json.dump({
                    "version": 1,
                    "devices": [{
                        "id": "bt_1730000000_42",
                        "name": "Work Laptop",
                        "type": "btkeyboard",
                        "bdaddr": "AA:BB:CC:DD:EE:FF",
                        "harmony": True,
                        "pressMs": 120,
                        "commands": [{"name": "Enter", "delayMs": 20, "script": "KEY enter"}],
                    }],
                }, f)
            if os.path.exists(event_log):
                os.unlink(event_log)
            run_out = subprocess.run([exe, "run-saved", "bt_1730000000_42", "Enter"],
                                     capture_output=True, text=True, check=True, env=env).stdout
            check(run_out.startswith("rc 0"), "saved command on a pressMs device must send: %r" % run_out)
            run_events = read_events(event_log)
            check(len(run_events) == 1 and run_events[0].endswith("press=120"),
                  "the device's pressMs must reach the hal helper: %r" % run_events)

            # A command's own pressMs wins over the device's, may exceed the
            # device cap of 500, and is clamped to 1500.
            for own, sent in ((600, 600), (9999, 1500), (0, 120)):
                with open(bt_store) as f:
                    stored = json.load(f)
                stored["devices"][0]["commands"][0]["pressMs"] = own
                with open(bt_store, "w") as f:
                    json.dump(stored, f)
                if os.path.exists(event_log):
                    os.unlink(event_log)
                subprocess.run([exe, "run-saved", "bt_1730000000_42", "Enter"],
                               capture_output=True, text=True, check=True, env=env)
                run_events = read_events(event_log)
                check(len(run_events) == 1 and run_events[0].endswith("press=%d" % sent),
                      "command pressMs %d must send at %d: %r" % (own, sent, run_events))

            # A long press is refused for a script with more than one key, and
            # an empty field keeps the saved duration.
            for script, press, kept in (("KEY enter", "600", 600),
                                        ("KEY enter", "", 600),
                                        ("KEY enter\nKEY f5", "", 0),
                                        ("KEY enter", "0", 0)):
                subprocess.run([exe, "save-press", "bt_1730000000_42", "Enter", script, press],
                               capture_output=True, text=True, check=True, env=env)
                with open(bt_store) as f:
                    saved = json.load(f)["devices"][0]["commands"][0]
                if "\n" in script:
                    check(saved["script"] == "KEY enter" and saved.get("pressMs") == 600,
                          "a long press with two keys must be refused: %r" % saved)
                else:
                    check(saved.get("pressMs", 0) == kept,
                          "saving pressMs %r must leave %d: %r" % (press, kept, saved))

            # The Bluetooth-page report resolves the saved device by address.
            stub = hal.FaithfulHalServer(status_connected=True)
            stub.start()
            stub.ready.wait(2)
            try:
                res = subprocess.run([exe, "bt-report", report_body], capture_output=True,
                                     text=True, check=True, env=env).stdout.splitlines()
            finally:
                stub.stop()
            body = " ".join(l for l in res if l.startswith("bt-report-body "))
            check("pressMs=120" in body,
                  "a Bluetooth-page report must use the saved device's pressMs: %r" % body)

            check_reconnect_queue(cc, work, fake_bin)
        finally:
            fifo_stop.set()
            reader_thread.join(timeout=1.0)
    print("PASS Bluetooth Harmony device: consumer reports, saved scripts, async webhook and CommitBtDevices set")


if __name__ == "__main__":
    main()
