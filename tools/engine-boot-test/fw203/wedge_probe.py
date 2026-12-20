#!/usr/bin/env python3
"""Discovery-wedge + forced-status-5 probe for the engine-boot harness (#402/#377).

Runs inside the harness container as soon as 8088 opens after boot, while:
  - fake_sus.py forces fwStatus.status = 5 at boot (empty responses), and
  - fake_discovery_silent.py wedges the engine once the short discovery cache
    expires (~15s).

Drives the full recovery sequence tightly over 8088 (via codex_hbus):
  1. Read setup.firmware?status (confirm status 5)
  2. Send setup.firmware?check (caller=packagemgr, retryCount=0) and verify settle -> 0
  3. Send harmony.log?put marker write (confirm 200)

After the sequence succeeds, keeps polling setup.firmware?status every 1s
until the engine stops answering so the summary records both the sequence
duration and the total open window length.
"""
import json
import os
import re
import socket
import subprocess
import sys
import time

HUB = os.environ.get("HUB", "/hub")
HUB_ID = os.environ.get("HUB_ID", "12345678")
PROBE_SECONDS = float(os.environ.get("WEDGE_PROBE_SECONDS", "35"))
POLL_EVERY = float(os.environ.get("WEDGE_POLL_EVERY", "0.25"))

START = time.monotonic()
EVENTS = []


def now():
    return round(time.monotonic() - START, 2)


def event(kind, **fields):
    rec = {"t": now(), "kind": kind}
    rec.update(fields)
    EVENTS.append(rec)
    print(f"wedge_probe: {json.dumps(rec)}", flush=True)


def wait_8088(timeout=5.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", 8088), timeout=0.5):
                return True
        except OSError:
            time.sleep(0.1)
    return False


def hbus(cmd, params, timeout=4.0):
    started = time.monotonic()
    try:
        proc = subprocess.run(
            ["chroot", HUB, "/data/codex/bin/codex_hbus", HUB_ID, cmd, params],
            capture_output=True,
            text=True,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired:
        return None, (f"timeout>{timeout:.1f}s", round(time.monotonic() - started, 2))
    elapsed = round(time.monotonic() - started, 2)
    raw = (proc.stdout or "") + (proc.stderr or "")
    m = re.search(r'"code":\s*"?(\d+)', raw)
    return (m.group(1) if m else "?"), (raw.strip()[:8000], elapsed)


def fw_status(timeout=3.0):
    code, info = hbus("setup.firmware?status", "{}", timeout)
    if code is None:
        return None, info
    raw = info[0]
    found = re.findall(r'"status":(\d+)', raw)
    return (int(found[-1]) if found else None), info


def main():
    event("probe_start", window_s=PROBE_SECONDS)
    if not wait_8088():
        event("port_8088_unavailable")
        return 3
    port_open_at = now()
    event("port_8088_open")

    deadline = START + PROBE_SECONDS
    saw_status_5_at = None
    settled_at = None
    marker_ok_at = None
    last_answered_at = None
    wedged_at = None
    seq_started_at = None

    # Wait until Wi-Fi is up and force status 5 via fake_sus.py empty (like --fw203),
    # then immediately time the recovery sequence (status -> settle -> marker)
    # inside the remaining window before fake_discovery_silent.py wedges the engine.
    forced_at = None
    while time.monotonic() < deadline:
        code, info = hbus(
            "setup.firmware?check",
            '{"caller":"packagemgr","retryCount":1,"package":["rootcertificates"]}',
            timeout=4.0,
        )
        st, _ = fw_status(timeout=3.0)
        event("force_status_5_attempt", code=code, status=st)
        if st == 5:
            forced_at = now()
            break
        time.sleep(0.5)

    # Step 1: read status (expect 5)
    while time.monotonic() < deadline:
        status, info = fw_status(timeout=3.0)
        if status is not None:
            last_answered_at = now()
            if seq_started_at is None:
                seq_started_at = last_answered_at
            event("status", status=status, elapsed_s=info[1])
            if status == 5:
                saw_status_5_at = last_answered_at
                break
            if status in (0, 1, 3):
                settled_at = last_answered_at
                break
        else:
            event("status_unanswered", info=str(info)[:120])
        time.sleep(POLL_EVERY)

    # Step 2: settle check + status verify
    if saw_status_5_at is not None and settled_at is None:
        while time.monotonic() < deadline:
            code, info = hbus(
                "setup.firmware?check",
                '{"caller":"packagemgr","retryCount":0,"package":["rootcertificates"]}',
                timeout=4.0,
            )
            event("settle_call", code=code, info=str(info)[:120])
            if code is not None:
                last_answered_at = now()
                st, st_info = fw_status(timeout=3.0)
                event("status_after_settle", status=st, elapsed_s=st_info[1])
                if st is not None:
                    last_answered_at = now()
                if st in (0, 1, 3):
                    settled_at = now()
                    event("settled", status=st)
                    break
            time.sleep(POLL_EVERY)

    # Step 3: marker write (harmony.log?put)
    if settled_at is not None:
        while time.monotonic() < deadline:
            code, info = hbus(
                "harmony.log?put",
                '{"resource":[{"fileName":"../etc/tdeenable","data":"1\\n"}]}',
                timeout=4.0,
            )
            event("marker_write", code=code, info=str(info)[:120])
            if code == "200":
                last_answered_at = now()
                marker_ok_at = last_answered_at
                event("marker_ok")
                break
            time.sleep(POLL_EVERY)

    # Step 4: keep polling to measure when the discovery wedge closes the window
    while time.monotonic() < deadline:
        status, info = fw_status(timeout=2.5)
        if status is not None:
            last_answered_at = now()
            event("window_keepalive", status=status, elapsed_s=info[1])
        else:
            wedged_at = now()
            event("window_closed", info=str(info)[:120])
            break
        time.sleep(1.0)

    seq_duration = (
        round(marker_ok_at - seq_started_at, 2)
        if marker_ok_at is not None and seq_started_at is not None
        else None
    )
    window_duration = (
        round(last_answered_at - port_open_at, 2)
        if last_answered_at is not None
        else None
    )
    summary = {
        "port_open_at_s": port_open_at,
        "forced_status_5_at_s": forced_at,
        "seq_started_at_s": seq_started_at,
        "saw_status_5_at_s": saw_status_5_at,
        "settled_at_s": settled_at,
        "marker_ok_at_s": marker_ok_at,
        "sequence_duration_s": seq_duration,
        "last_answered_at_s": last_answered_at,
        "wedged_at_s": wedged_at,
        "window_duration_s": window_duration,
        "recovered": saw_status_5_at is not None and settled_at is not None and marker_ok_at is not None,
    }
    with open("/out/wedge-timeline.jsonl", "w") as fh:
        for rec in EVENTS:
            fh.write(json.dumps(rec) + "\n")
    with open("/out/wedge-summary.txt", "w") as fh:
        fh.write(json.dumps(summary, indent=2) + "\n")
    print(f"wedge_probe: summary {json.dumps(summary)}", flush=True)
    return 0 if summary["recovered"] else 3


if __name__ == "__main__":
    sys.exit(main())
