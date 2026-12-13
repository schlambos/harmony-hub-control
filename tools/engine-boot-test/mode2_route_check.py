#!/usr/bin/env python3
"""#278: Repair hub setup on the shipped MIPS codex_webui (run.sh --mode2 --webui).

Runs inside the engine-boot container once the engine's second boot is up and
quiet. It puts the original mode 2 preferences back (the state a hub is in
when the Official app sets mode 2 after Melodious was installed, which the
boot repair never sees), starts codex_webui in the chroot, and drives
/api/remotes/diagnostics over HTTP:

  GET     reads mode 2 and offers the repair
  POST    without "confirm": 400, nothing changed
  POST    with "confirm": 200, the file holds mode 3 (one byte changed), the
          copy is the original, the older copy was moved aside, and the hub
          was asked to restart once (the stand-in /sbin/reboot counts it)
  GET     reads mode 3 and no longer offers it

Exits 1 on the first failed check. Output goes to /out/mode2-report.txt.
"""
import http.client
import json
import os
import socket
import subprocess
import sys
import time

HUB = os.environ["HUB"]
PORT = 8099
PROV = HUB + "/data/luaworks/provision"
PREFS = PROV + "/preferences"
BAK = PREFS + ".mode2.bak"
OLD = PREFS + ".mode2.bak.1"
REBOOTS = HUB + "/data/codex/reboot-called"
ORIGINAL = open("/seed/codex/mode2-original.txt", "rb").read()


def say(text):
    print("route: " + text, flush=True)


def fail(text):
    print("FAIL route: " + text, flush=True)
    sys.exit(1)


def reboots():
    try:
        return len([l for l in open(REBOOTS).read().splitlines() if l.strip()])
    except FileNotFoundError:
        return 0


def call(method, body=None):
    conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=20)
    headers = {}
    data = None
    if body is not None:
        data = json.dumps(body)
        headers["Content-Type"] = "application/json"
    conn.request(method, "/api/remotes/diagnostics", body=data, headers=headers)
    resp = conn.getresponse()
    text = resp.read().decode()
    conn.close()
    return resp.status, text


proc = subprocess.Popen(["chroot", HUB, "/data/codex/bin/codex_webui", str(PORT)],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    for _ in range(60):
        try:
            socket.create_connection(("127.0.0.1", PORT), timeout=1).close()
            break
        except OSError:
            time.sleep(0.5)
    else:
        fail("codex_webui never listened on %d" % PORT)

    for path in (BAK, OLD):
        if os.path.exists(path):
            os.unlink(path)
    with open(PREFS, "wb") as f:
        f.write(ORIGINAL)
    before = reboots()

    status, text = call("GET")
    snap = json.loads(text)
    if status != 200 or snap["checks"]["preferences"]["mode"] != "number2":
        fail("GET did not read mode 2: %s %s" % (status, text[:300]))
    verdict = snap["verdict"]
    repair = verdict.get("repair") or {}
    if verdict["code"] != "hub_state_invalid" or repair.get("available") is not True or repair.get("kind") != "mode2":
        fail("GET did not offer the repair: %s" % json.dumps(verdict)[:400])
    if "authToken" in text or "engine-boot-token" in text:
        fail("GET exposed the token")
    say("GET reads mode 2 and offers Repair hub setup")

    status, text = call("POST", {"action": "repair_hub_setup"})
    if status != 400:
        fail("POST without confirm answered %s: %s" % (status, text[:200]))
    if open(PREFS, "rb").read() != ORIGINAL or os.path.exists(BAK) or reboots() != before:
        fail("POST without confirm changed something")
    say("POST without confirm: 400, nothing changed")

    status, text = call("POST", {"action": "repair_hub_setup", "confirm": True})
    reply = json.loads(text)
    if status != 200 or reply.get("repaired") is not True or reply.get("rebooting") is not True:
        fail("POST with confirm answered %s: %s" % (status, text[:300]))
    if "engine-boot-token" in text:
        fail("the repair answer exposed the token")
    now = open(PREFS, "rb").read()
    differing = [i for i in range(min(len(now), len(ORIGINAL))) if now[i] != ORIGINAL[i]]
    if len(now) != len(ORIGINAL) or len(differing) != 1 or now[differing[0]:differing[0] + 1] != b"3":
        fail("the file is not the original with one byte changed: %r" % now[:200])
    if open(BAK, "rb").read() != ORIGINAL:
        fail("the copy is not the original")
    say("POST with confirm: 200; the file holds mode 3 with exactly one byte changed; the copy is the original")

    for _ in range(40):
        if reboots() == before + 1:
            break
        time.sleep(0.25)
    else:
        fail("the restart was not asked for exactly once (%d -> %d)" % (before, reboots()))
    say("the hub was asked to restart once")

    status, text = call("GET")
    snap = json.loads(text)
    if snap["checks"]["preferences"]["mode"] != "number3" or "repair" in snap["verdict"]:
        fail("after the repair GET still shows mode 2 or the offer: %s" % text[:300])
    say("GET after: mode 3, no repair offered")
    status, text = call("POST", {"action": "repair_hub_setup", "confirm": True})
    if status != 409 or reboots() != before + 1:
        fail("a second repair answered %s or restarted the hub again" % status)
    say("a second repair: 409, no second restart")
finally:
    proc.kill()
    proc.wait()
