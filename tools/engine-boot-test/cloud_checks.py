#!/usr/bin/env python3
"""Ten minutes against a dead Logitech cloud (run.sh --cloud hang|refuse).

Runs inside the engine-boot container, in the same namespaces as the engine,
so codex_hbus reaches the engine's local API port 8088 on loopback. Every
call is timed; the run fails when the engine stops answering, when a call
takes longer than CALL_TIMEOUT, or when the engine log shows a stall.

What it establishes, for the owner's requirement that Logitech's servers being
slow, hanging or gone must never affect a hub running Melodious:

  alive       the engine answers on 8088 on every tick for the whole window;
  activity    an activity start and a stop both complete;
  button map  a mapped IR button command (press and release) completes;
  no stall    the engine log shows no blocked/waiting/timeout line from the
              cloud path.
"""
import json
import os
import re
import subprocess
import sys
import time

HUB = os.environ.get("HUB", "/hub")
HUB_ID = open(HUB + "/data/codex/hub_id").read().strip()
REPORT = "/out/cloud-report.txt"
ENGINE_LOG = "/out/engine.log"
DURATION = int(os.environ.get("CLOUD_SECONDS", "600"))
TICK = int(os.environ.get("CLOUD_TICK", "20"))
CALL_TIMEOUT = int(os.environ.get("CLOUD_CALL_TIMEOUT", "30"))
# The stock firmware check is the one call here that asks the cloud resolver.
# With the DNS guard it is refused before a lookup is queued, so it must be
# as fast as any other call; a dead resolver costs it the whole uClibc retry
# budget (about 15 s), which is what this threshold is here to catch.
FAST_TIMEOUT = float(os.environ.get("CLOUD_FAST_TIMEOUT", "5"))

ACTIVITY = "48113644"
IR_DEVICE = "74521691"
IR_COMMAND = "VolumeUp"
IR_ACTION = json.dumps({"type": "IRCommand", "deviceId": IR_DEVICE, "command": IR_COMMAND})

results = []


def check(name, ok, evidence):
    results.append((ok, name, evidence))
    line = "%s %s: %s" % ("PASS" if ok else "FAIL", name, evidence)
    print(line, flush=True)
    return ok


def hbus(cmd, params, timeout=CALL_TIMEOUT):
    """One engine call through the shipped helper; returns (seconds, reply)."""
    start = time.time()
    try:
        out = subprocess.run(
            ["chroot", HUB, "/data/codex/bin/codex_hbus", HUB_ID, cmd, json.dumps(params)],
            capture_output=True, text=True, timeout=timeout).stdout
    except subprocess.TimeoutExpired:
        return time.time() - start, None
    return time.time() - start, out.strip()


def code(reply):
    """The last code in the reply.

    A pressrelease holdaction answers twice (a 500 for the press, then the
    200 for the release), and codex_hbus hands back both frames.
    """
    if not reply:
        return None
    found = re.findall(r'"code"\s*:\s*"?(\d+)"?', reply)
    return found[-1] if found else None


def log_size():
    try:
        return os.path.getsize(ENGINE_LOG)
    except OSError:
        return 0


def log_from(offset):
    try:
        with open(ENGINE_LOG, errors="replace") as f:
            f.seek(offset)
            return f.read()
    except OSError:
        return ""


# A stall is the engine itself saying it waited on something: its own ERROR
# level, a Lua error, or one of the waits the cloud path can make. The
# blocker's own refusals are the opposite (the guard working), and the
# firmware's "execute: Error cmd:" notices are ordinary NOTICE lines about
# modules a chroot has no use for, so neither is counted here.
STALL = re.compile(
    r"^[A-Z][a-z]{2} [0-9]{2} [0-9:]{8}\s+ERROR\s"
    r"|stack traceback:|attempt to "
    r"|timeout resolving host|Failed to resolve "
    r"|Yield socket Rev returns timeout", re.M)
REFUSED = re.compile(r"codex cloud blocker refused")

print("cloud-check: mode=%s duration=%ds tick=%ds" % (
    os.environ.get("CLOUD", "?"), DURATION, TICK), flush=True)

started = time.time()
ticks = 0
slowest = 0.0
missed = []
activity_start = activity_stop = button = firmware = touch_fw = log_run = None

# Scale action timestamps proportionally when CLOUD_SECONDS < 600 (e.g. 120 s)
# while keeping the exact 60/120/180/300 s schedule for the default 600 s run.
t_start = min(60.0, DURATION * 0.15)
t_fw = min(120.0, DURATION * 0.30)
t_stop = min(180.0, DURATION * 0.50)
t_btn = min(300.0, DURATION * 0.65)

while time.time() - started < DURATION:
    elapsed = time.time() - started
    took, reply = hbus("harmony.engine?getCurrentActivity", {})
    ticks += 1
    slowest = max(slowest, took)
    if code(reply) != "200":
        missed.append("t=%ds code=%s" % (elapsed, code(reply)))
        print("MISS at %ds: %s" % (elapsed, (reply or "<no reply>")[:200]), flush=True)

    if activity_start is None and elapsed >= t_start:
        activity_start = hbus("harmony.engine?startactivity", {"activityId": ACTIVITY})
        print("activity start at %ds: %.2fs %s" % (elapsed, activity_start[0],
                                                  code(activity_start[1])), flush=True)
    if firmware is None and elapsed >= t_fw:
        # Both setup.firmware?check paths: packagemgr package check (200) and
        # the Touch/Elite/950 base check (must fail 506 offline to avoid the
        # bare-304 myharmony.com trap, #219), plus harmony.log?run which calls
        # common.isInternetAvailable() directly against hal + the hanging DNS.
        firmware = hbus("setup.firmware?check",
                        {"caller": "packagemgr", "retryCount": 1,
                         "package": ["rootcertificates"]})
        print("firmware check at %ds: %.2fs %s" % (elapsed, firmware[0],
                                                   code(firmware[1])), flush=True)
        touch_fw = hbus("setup.firmware?check", {"package": ["base"]})
        print("touch firmware check at %ds: %.2fs %s" % (elapsed, touch_fw[0],
                                                         code(touch_fw[1])), flush=True)
        log_run = hbus("harmony.log?run", {})
        print("log run (isInternetAvailable) at %ds: %.2fs %s" % (
            elapsed, log_run[0], code(log_run[1])), flush=True)
    if activity_stop is None and elapsed >= t_stop:
        activity_stop = hbus("harmony.engine?startactivity", {"activityId": "-1"})
        print("activity stop at %ds: %.2fs %s" % (elapsed, activity_stop[0],
                                                 code(activity_stop[1])), flush=True)
    if button is None and elapsed >= t_btn:
        # A tap, the way the web UI sends one: the engine answers it even with
        # hal absent. (A hold's press/release is the holder's protocol and the
        # engine has nothing to answer a release with while hal is down.)
        button = hbus("harmony.engine?holdaction",
                      {"status": "pressrelease", "count": 1, "action": IR_ACTION})
        print("button map at %ds: %.2fs %s" % (elapsed, button[0], code(button[1])), flush=True)

    time.sleep(TICK)

ran = time.time() - started
text = log_from(0)
stalls = [line for line in text.splitlines() if STALL.search(line)]
refused = [line for line in text.splitlines() if REFUSED.search(line)]
dns_refused = [line for line in refused if "dns lookup" in line]
check("the engine answered on 8088 for the whole window",
      not missed and ticks > 0,
      "%d ticks over %.0fs, slowest answer %.2fs, misses: %s" % (
          ticks, ran, slowest, missed or "none"))
check("an activity start completed",
      activity_start is not None and code(activity_start[1]) is not None,
      "%.2fs, code %s" % (activity_start[0], code(activity_start[1])) if activity_start else "not run")
check("an activity stop completed",
      activity_stop is not None and code(activity_stop[1]) is not None,
      "%.2fs, code %s" % (activity_stop[0], code(activity_stop[1])) if activity_stop else "not run")
if firmware:
    check("the stock firmware check, which asks the cloud DNS, answered without waiting",
          firmware[0] < FAST_TIMEOUT and code(firmware[1]) is not None,
          "%.2fs (limit %.1fs), code %s" % (firmware[0], FAST_TIMEOUT, code(firmware[1])))
else:
    check("the stock firmware check, which asks the cloud DNS, answered without waiting",
          False, "not run")
if touch_fw:
    check("Touch/Elite/950 setup.firmware?check fails fast with stock 506",
          touch_fw[0] < FAST_TIMEOUT and code(touch_fw[1]) == "506",
          "%.2fs (limit %.1fs), code %s" % (touch_fw[0], FAST_TIMEOUT, code(touch_fw[1])))
else:
    check("Touch/Elite/950 setup.firmware?check fails fast with stock 506",
          False, "not run")
if log_run:
    check("harmony.log?run (calls common.isInternetAvailable) answered without waiting",
          log_run[0] < FAST_TIMEOUT and code(log_run[1]) is not None,
          "%.2fs (limit %.1fs), code %s" % (log_run[0], FAST_TIMEOUT, code(log_run[1])))
else:
    check("harmony.log?run (calls common.isInternetAvailable) answered without waiting",
          False, "not run")
if button:
    check("a button-map command completed",
          code(button[1]) is not None and button[0] < CALL_TIMEOUT,
          "%.2fs, code %s" % (button[0], code(button[1])))
else:
    check("a button-map command completed", False, "not run")
check("the engine log shows no stall", not stalls,
      "%d matching lines%s" % (len(stalls), (": " + stalls[0][:200]) if stalls else ""))

# The fake cloud's own log is the direct evidence: with the blocker on the
# engine must not ask the resolver for a Logitech or PubNub name, and must not
# open a connection to the cloud ports.
cloud_dns, cloud_tcp, other_dns = [], [], []
try:
    with open("/out/fake-cloud.log", errors="replace") as f:
        for line in f:
            m = re.search(r"DNS query for (\S+)", line)
            if m:
                (cloud_dns if re.search(
                    r"myharmony\.com|logitech\.com|logitechharmony\.com|pubnub\.(com|net)$",
                    m.group(1), re.I) else other_dns).append(m.group(1))
            if "ACCEPT" in line:
                cloud_tcp.append(line.strip())
except OSError:
    pass
check("the engine asked the resolver for no cloud name",
      not cloud_dns,
      "cloud names asked: %s; other names asked: %s" % (
          sorted(set(cloud_dns)) or "none", sorted(set(other_dns)) or "none"))
check("the engine opened no connection to the cloud ports",
      not cloud_tcp,
      "%d accepted connections%s" % (len(cloud_tcp), (": " + cloud_tcp[0][:120]) if cloud_tcp else ""))

print("INFO cloud refusals: %d in total, %d of them DNS lookups" % (
    len(refused), len(dns_refused)), flush=True)
if dns_refused:
    print("INFO first DNS refusal: %s" % dns_refused[0][:200], flush=True)

with open(REPORT, "w") as f:
    for ok, name, evidence in results:
        f.write("%s %s: %s\n" % ("PASS" if ok else "FAIL", name, evidence))
    f.write("INFO cloud refusals: %d in total, %d of them DNS lookups\n" % (
        len(refused), len(dns_refused)))

print("cloud-check: %d/%d passed" % (sum(1 for r in results if r[0]), len(results)), flush=True)
sys.exit(0 if all(r[0] for r in results) else 1)
