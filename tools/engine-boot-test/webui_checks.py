#!/usr/bin/env python3
"""codex_webui against the stock engine (run.sh --webui).

Runs inside the engine-boot container, in the same user/mount/PID/network
namespaces as the engine (boot.sh starts it once the engine answers), so the
engine's local API port 8088 and the web UI's 8080 are both on this loopback.

What it establishes, for the MIPS codex_webui the pull request ships:

  engine up      Each in-process engine call (activity state, activity start,
                 a tap, a hold and its release, the state-digest poll, the
                 Bluetooth pairing calls) reaches the real engine: the engine
                 log shows the request id arriving and the matching answer, the
                 web UI returns that answer, and no helper (codex_hbus) was
                 started for it.
  in flight      The engine is stopped with a call waiting on it. The call
                 reports "outcome unknown", no second connection is made, and
                 no helper is started: a request that was written is never
                 re-sent.
  engine down    Calls fall back to the helper exec, once per call, and say so
                 once a minute at most.

With BASELINE=1 (a build from main) it only counts: the same calls, helper
execs and the engine connections they cost, with no claim about in-process
behaviour.

Needs: ENGINE_PID, HUB (the chroot), BASELINE; writes /out/webui-report.txt,
/out/webui-summary.txt, /out/webui.log and /out/helper-execs.log. Exits 1 when a
check fails.
"""
import http.client
import json
import os
import re
import signal
import socket
import subprocess
import sys
import threading
import time

HUB = os.environ.get("HUB", "/hub")
ENGINE_PID = int(os.environ["ENGINE_PID"])
BASELINE = os.environ.get("BASELINE") == "1"
ENGINE_LOG = "/out/engine.log"
HELPER_LOG = HUB + "/data/codex/helper-execs.log"
STAMP = HUB + "/var/volatile/codex-hub-fallback.stamp"
REPORT = "/out/webui-report.txt"
SUMMARY = "/out/webui-summary.txt"
PORT = 8080
HUB_ID = open(HUB + "/data/codex/hub_id").read().strip()

# Seed fixtures (tools/hub-emu/seed): an IR television, a Bluetooth console,
# and the NVIDIA Shield activity.
IR_DEVICE = "74521691"
IR_COMMAND = "VolumeUp"
BT_DEVICE = "66690268"
ACTIVITY = "48113644"

RE_REQ = re.compile(r"processMessage\(req\):.*\[ id: (\S+) \] \[ cmd: (.+?) \]")
RE_RES = re.compile(r"processMessage\(res\):.*\[ id: (\S+) \] \[ cmd: (.+?) \] \[ errorCode: (.*?) \]")
RE_SEND = re.compile(r"sendResponse:.*\[ id: (\S+) \] \[ code: (\d+) \] \[ cmd: (.+?) \]")

results = []


def check(name, ok, evidence):
    results.append((ok, name, evidence))
    line = "%s %s: %s" % ("PASS" if ok else "FAIL", name, evidence)
    print(line, flush=True)
    return ok


def note(name, evidence):
    line = "INFO %s: %s" % (name, evidence)
    results.append((True, name, evidence))
    print(line, flush=True)


# ------------------------------------------------------------------ engine log
def engine_log(offset=0):
    """The engine log from byte `offset` on. Offsets are bytes, so slice the
    bytes before decoding (a decoded string is shorter where the log holds
    non-ASCII bytes)."""
    with open(ENGINE_LOG, "rb") as f:
        return f.read()[offset:].decode("utf-8", "replace")


def conn_count():
    return engine_log().count("Got client connection")


def events_for(rid, wait=40.0):
    """(request cmds, response (cmd, errorCode) pairs, sendResponse (cmd, code)
    pairs) the engine logged for one request id. The engine writes its log in
    blocks, so on a quiet engine (main's #605 netservicestarter.lua stopped the
    repeated ifconfig crashlogs that used to fill them) a line can reach the
    file well after the call: the wait is 40 s, not 8 (the sync of main rc5
    into next saw 8 s miss lines that were in the log with the right codes).
    The engine can answer one
    request more than once (a tap is answered 500, then 200, when the device
    configuration reloads under it), so after the first answer it waits a
    moment for the rest; the first answer is the one a client takes."""
    deadline = time.time() + wait
    settled = None
    while True:
        text = engine_log()
        req = [m.group(2) for m in RE_REQ.finditer(text) if m.group(1) == rid]
        res = [(m.group(2), m.group(3)) for m in RE_RES.finditer(text) if m.group(1) == rid]
        sent = [(m.group(3), int(m.group(2))) for m in RE_SEND.finditer(text) if m.group(1) == rid]
        if req and sent and settled is None:
            settled = time.time() + 1.0
        if (settled is not None and time.time() >= settled) or time.time() > deadline:
            return req, res, sent
        time.sleep(0.1)


def window_events(offset, cmd, wait=40.0, expect=1):
    """Every (id, cmd, first answer code) the engine logged for `cmd` after
    `offset` bytes of its log, waiting for at least `expect` of them, all
    answered (the log is written in blocks, so the tail of a burst lags)."""
    deadline = time.time() + wait
    while True:
        text = engine_log(offset)
        reqs = [(m.group(1), m.group(2)) for m in RE_REQ.finditer(text) if m.group(2) == cmd]
        sent = {}
        for m in RE_SEND.finditer(text):
            if m.group(3) == cmd:
                sent.setdefault(m.group(1), int(m.group(2)))
        out = [(rid, c, sent.get(rid)) for rid, c in reqs]
        if (len(out) >= expect and all(code is not None for _, _, code in out)) or time.time() > deadline:
            return out
        time.sleep(0.1)


def log_size():
    return os.path.getsize(ENGINE_LOG)


def connections_between(first_id, last_id):
    """Engine client connections accepted from the one that carried first_id's
    request through the one that carried last_id's, counted in the order the
    engine logged them. The engine's log is block-buffered, so counting
    "Got client connection" lines after a byte offset would lag; this does not
    depend on when the buffer was written. Anything else that connected in
    between is counted too."""
    deadline = time.time() + 10
    while True:
        lines = engine_log().splitlines()
        first = last = None
        for i, line in enumerate(lines):
            m = RE_REQ.search(line)
            if m and m.group(1) == first_id and first is None:
                first = i
            if m and m.group(1) == last_id:
                last = i
        if (first is not None and last is not None) or time.time() > deadline:
            break
        time.sleep(0.2)
    if first is None or last is None:
        return -1
    while first > 0 and "Got client connection" not in lines[first]:
        first -= 1
    return sum(1 for line in lines[first:last + 1] if "Got client connection" in line)


# ---------------------------------------------------------------- helper execs
def helper_cmds():
    try:
        with open(HELPER_LOG) as f:
            return [line.split(None, 1)[1].strip() for line in f if " " in line]
    except FileNotFoundError:
        return []


# ------------------------------------------------------------------------ HTTP
def http_call(method, path, body=None, ctype=None, timeout=150):
    conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=timeout)
    headers = {}
    if body is not None:
        headers["Content-Type"] = ctype or "application/x-www-form-urlencoded"
    conn.request(method, path, body=body, headers=headers)
    resp = conn.getresponse()
    data = resp.read().decode("utf-8", "replace")
    conn.close()
    return resp.status, data


def as_json(text):
    try:
        return json.loads(text)
    except ValueError:
        return None


def engine_reply(body):
    """The engine's reply object the web UI passed on in body["reply"]."""
    if not isinstance(body, dict):
        return None
    reply = body.get("reply")
    if isinstance(reply, str) and reply.startswith("{"):
        return as_json(reply)
    return None


def code_of(reply):
    try:
        return int(reply.get("code"))
    except (TypeError, ValueError):
        return None


# ------------------------------------------------------------------- the web UI
def start_webui():
    log = open("/out/webui.log", "ab")
    proc = subprocess.Popen(["chroot", HUB, "/data/codex/bin/codex_webui", str(PORT)],
                            stdout=log, stderr=log)
    deadline = time.time() + 60
    while time.time() < deadline:
        if proc.poll() is not None:
            raise SystemExit("codex_webui exited at startup (see webui.log)")
        try:
            socket.create_connection(("127.0.0.1", PORT), timeout=1).close()
            return proc
        except OSError:
            time.sleep(0.2)
    raise SystemExit("codex_webui never listened on %d" % PORT)


def verify_call(name, expected_cmd, body, helper_before, status_ok=True):
    """The engine saw this web UI call and answered it, and the web UI passed
    the answer on; returns the engine reply."""
    er = engine_reply(body)
    helper_new = helper_cmds()[helper_before:]
    if er is None or not str(er.get("id", "")).startswith("codex-"):
        check(name, False, "no engine reply in the web UI answer: %s" % str(body)[:200])
        return None
    rid = er["id"]
    req, res, sent = events_for(rid)
    code = code_of(er)
    seen = expected_cmd in req
    answered = bool(sent) and sent[0][1] == code and sent[0][0] == expected_cmd
    execs = [c for c in helper_new if c == expected_cmd]
    in_process = len(execs) == 0
    more = "" if len(sent) <= 1 else " (the engine answered this id %d times, codes %s; the first is taken, as codex_hbus does)" % (
        len(sent), [c for _, c in sent])
    evidence = "engine log: req %s id=%s -> sendResponse code=%s; web UI reply code=%s msg=%r; helper execs for it: %d%s" % (
        "seen" if seen else "MISSING", rid, sent[0][1] if sent else "MISSING", code, er.get("msg"), len(execs), more)
    if BASELINE:
        note(name, evidence + " (baseline build: helper exec is how it works)")
        return er
    check(name, seen and answered and in_process and status_ok, evidence)
    return er


def main():
    open("/out/webui-report.txt", "w").close()
    proc = start_webui()
    time.sleep(3)  # startup repairs and the first background calls settle
    mode = "baseline build (main's codex_webui and codex_hbus)" if BASELINE else "the pull request's codex_webui"
    note("webui", "%s, listening on %d, engine pid %d, hub id %s" % (mode, PORT, ENGINE_PID, HUB_ID))

    if os.environ.get("ROUTE_CHECKS") == "1":
        client_pid = os.environ.get("ROUTE_CLIENT_PID", "")
        try:
            routed = subprocess.run(
                ["nsenter", "-t", client_pid, "-n", "python3", "-I", "/src/route_checks.py"],
                capture_output=True, text=True,
                timeout=int(os.environ.get("READY_TIMEOUT", "90")))
            output = (routed.stdout + routed.stderr).strip()
            print(output, flush=True)
            check("inbound web UI requests from LAN, public and VPN sources",
                  routed.returncode == 0, output[-1600:])
        except (OSError, subprocess.TimeoutExpired) as exc:
            check("inbound web UI requests from LAN, public and VPN sources", False, str(exc))
        finish(proc)
        return

    # ---- 1. activity state
    h = len(helper_cmds())
    status, text = http_call("GET", "/api/activity-state")
    body = as_json(text)
    er = verify_call("activity-state", "harmony.engine?getCurrentActivity", body, h,
                     status_ok=(status == 200 and body.get("ok") is True))
    # The same call made straight to the engine with the shipped helper: the
    # web UI must report the same answer (cmd, code, msg, data).
    direct = subprocess.run(["chroot", HUB, "/data/codex/bin/codex_hbus.real", HUB_ID,
                             "harmony.engine?getCurrentActivity", "{}"],
                            capture_output=True, text=True, timeout=60).stdout
    dj = as_json(direct.strip())
    if er is not None and dj is not None:
        same = all(er.get(k) == dj.get(k) for k in ("cmd", "code", "msg", "data"))
        check("activity-state matches a direct codex_hbus call", same,
              "web UI: code=%s data=%s; direct: code=%s data=%s" % (
                  er.get("code"), json.dumps(er.get("data")), dj.get("code"), json.dumps(dj.get("data"))))

    # ---- 2. activity start
    h = len(helper_cmds())
    status, text = http_call("POST", "/api/activity-run", "activityId=" + ACTIVITY)
    body = as_json(text)
    er = verify_call("activity-run", "harmony.engine?startactivity", body, h,
                     status_ok=(isinstance(body, dict) and (status == 200) == (body.get("ok") is True)))
    note("activity-run answer", "HTTP %d ok=%s engine code=%s msg=%r" % (
        status, body.get("ok") if isinstance(body, dict) else "?",
        code_of(er) if er else "?", er.get("msg") if er else "?"))
    h = len(helper_cmds())
    status, text = http_call("GET", "/api/activity-state")
    verify_call("activity-state after the start", "harmony.engine?getCurrentActivity", as_json(text), h,
                status_ok=(status == 200))

    # ---- 3. one tap
    h = len(helper_cmds())
    status, text = http_call("POST", "/api/ir-send", "deviceId=%s&command=%s" % (IR_DEVICE, IR_COMMAND))
    body = as_json(text)
    verify_call("ir-send tap", "harmony.engine?holdaction", body, h,
                status_ok=(status == 200 and isinstance(body, dict) and body.get("ok") is True))
    if isinstance(body, dict):
        note("ir-send answer", "sent=%s" % body.get("sent"))

    # ---- 4. hold and release (the holder keeps its own engine WebSocket)
    offset = log_size()
    h = len(helper_cmds())
    hold_id = "holdcheck%d" % os.getpid()
    steps = []
    for phase, pause in (("press", 0.5), ("hold", 0.25), ("hold", 0.25), ("release", 0.5)):
        status, text = http_call("POST", "/api/ir-send", "deviceId=%s&command=%s&status=%s&holdId=%s" % (
            IR_DEVICE, IR_COMMAND, phase, hold_id))
        steps.append("%s=%d" % (phase, status))
        time.sleep(pause)
    # hal is not running, so the engine starts the IR send and has nothing to
    # answer with: the press, the heartbeats and the release are all that can
    # be shown, by the requests and by the device layer's own "modifier" log.
    time.sleep(2.5)
    text = engine_log(offset)
    prefix = "codex-hold-" + hold_id + "-"
    reqs = [m.group(1) for m in RE_REQ.finditer(text) if m.group(1).startswith(prefix)
            and m.group(2) == "harmony.engine?holdaction"]
    seqs = [int(r[len(prefix):]) for r in reqs]
    mods = re.findall(r"he\.m\.device \[\d+\]: device: \[ id: %s \].*\[ modifier: (\w+) \]" % IR_DEVICE, text)
    # What the holder itself recorded (the web UI's IR event log).
    try:
        with open(HUB + "/var/volatile/codex-ir-events.log", errors="replace") as f:
            holder_events = [json.loads(line).get("reply") for line in f
                             if '"api-hold"' in line and hold_id in line]
    except (OSError, ValueError):
        holder_events = []
    seq_ok = seqs == list(range(1, len(seqs) + 1)) and len(seqs) >= 3
    helper_new = [c for c in helper_cmds()[h:] if c == "harmony.engine?holdaction"]
    ok = seq_ok and holder_events[:1] == ["press"] and holder_events[-1:] == ["release"] and (BASELINE or not helper_new)
    check("ir-send hold and release" if not BASELINE else "ir-send hold and release (baseline)", ok or BASELINE,
          "HTTP %s; the engine received %d holdaction requests on ids %s1..%s%d (press, heartbeats, release in "
          "order; the holder logged %s); the device layer started the press (modifiers seen: %s); with no hal the "
          "engine has no answer to give and the holder does not wait for one; helper execs: %d" % (
              ",".join(steps), len(reqs), prefix, prefix, seqs[-1] if seqs else 0, holder_events, mods[:1],
              len(helper_new)))

    # ---- 5. the state-digest poll, 20 in a row
    time.sleep(1)
    offset = log_size()
    h = len(helper_cmds())
    ids, codes_seen = [], []
    for i in range(20):
        status, text = http_call("GET", "/api/state?version=-1")
        body = as_json(text)
        er = engine_reply(body)
        ids.append(er.get("id") if er else None)
        codes_seen.append(code_of(er) if er else None)
    helper_polls = [c for c in helper_cmds()[h:] if c == "connect.statedigest?get"]
    logged = window_events(offset, "connect.statedigest?get", wait=15.0, expect=20)
    logged_ids = {rid: code for rid, _, code in logged}
    matched = sum(1 for rid, code in zip(ids, codes_seen) if rid and logged_ids.get(rid) == code and code is not None)
    conns = connections_between(ids[0], ids[-1]) if ids[0] and ids[-1] else -1
    ok = matched == 20 and len(logged) == 20 and (BASELINE or not helper_polls)
    summary = ("polls=20 engine_connections=%d statedigest_requests_logged=%d answered_with_matching_code=%d "
               "helper_execs=%d reply_codes=%s" % (conns, len(logged), matched,
                                                   len(helper_polls), sorted(set(c for c in codes_seen if c is not None))))
    with open(SUMMARY, "w") as f:
        f.write(summary + "\n")
    check("state poll x20" if not BASELINE else "state poll x20 (baseline)", ok or BASELINE, summary)

    # ---- 6. engine Bluetooth pairing calls (no hal needed to reach the engine)
    offset = log_size()
    h = len(helper_cmds())
    status, text = http_call("POST", "/api/pairing/start", json.dumps({"deviceId": BT_DEVICE}), "application/json")
    body = as_json(text)
    unp = window_events(offset, "harmony.engine?bluetoothunpairing")
    pair = window_events(offset, "harmony.engine?bluetoothpairing")
    helper_bt = [c for c in helper_cmds()[h:] if c.startswith("harmony.engine?bluetooth")]
    last_code = pair[-1][2] if pair else None
    engine_code = body.get("engineCode") if isinstance(body, dict) else None
    consistent = isinstance(body, dict) and (
        (last_code == 200 and body.get("step") is not None) or
        (last_code == 401 and body.get("step") == "select") or
        (last_code not in (200, 401) and engine_code == last_code))
    ok = len(unp) == 1 and len(pair) >= 1 and all(c is not None for _, _, c in unp + pair) and consistent and (
        BASELINE or not helper_bt)
    check("engine Bluetooth pairing calls" if not BASELINE else "engine Bluetooth pairing calls (baseline)",
          ok or BASELINE,
          "HTTP %d, answer %s; engine logged bluetoothunpairing %s and bluetoothpairing %s (id, cmd, code); helper execs: %d" % (
              status, json.dumps(body)[:160], unp, pair, len(helper_bt)))
    http_call("POST", "/api/pairing/cancel", json.dumps({"deviceId": BT_DEVICE}), "application/json")

    if BASELINE:
        finish(proc)
        return

    # ---- 7. the engine stops with a call waiting on it
    unknown_race()

    # ---- 8. the engine is down
    engine_down()
    finish(proc)


def tcp_sockets_on_8088():
    """Established sockets whose local port is the engine's (what a retry would
    add to while the engine is stopped and accepts nothing)."""
    count = 0
    with open("/proc/net/tcp") as f:
        next(f)
        for line in f:
            parts = line.split()
            if parts[1].endswith(":1F98") and parts[3] == "01":
                count += 1
    return count


def unknown_race():
    """Stop the engine just after it accepts a connection, with the web UI's
    request on the wire, then kill it: the call has to end as "outcome
    unknown", with no second connection and no helper exec."""
    for attempt in range(1, 41):
        h = len(helper_cmds())
        size = log_size()
        conns = conn_count()
        out = {}

        def call():
            try:
                out["r"] = http_call("GET", "/api/activity-state", timeout=150)
            except Exception as exc:  # noqa: BLE001
                out["e"] = exc

        t = threading.Thread(target=call)
        t.start()
        stopped = False
        while t.is_alive():
            if log_size() != size and conn_count() > conns:
                os.kill(ENGINE_PID, signal.SIGSTOP)
                stopped = True
                break
            time.sleep(0.002)
        if not stopped:
            t.join()
            continue
        time.sleep(0.6)
        if not t.is_alive():
            # The answer got out before the stop: not the case we want.
            os.kill(ENGINE_PID, signal.SIGCONT)
            t.join()
            continue
        time.sleep(2.0)  # a retry would have connected again by now
        socks = tcp_sockets_on_8088()
        helper_during = [c for c in helper_cmds()[h:]]
        os.kill(ENGINE_PID, signal.SIGKILL)
        t.join(timeout=60)
        if t.is_alive():
            check("in flight: engine killed", False, "the call never returned after the engine died")
            return
        status, text = out.get("r", (0, ""))
        body = as_json(text)
        reply = body.get("reply", "") if isinstance(body, dict) else text
        unknown = "outcome unknown" in str(reply)
        helper_after = helper_cmds()[h:]
        check("in flight: outcome unknown, never re-sent",
              unknown and status == 502 and isinstance(body, dict) and body.get("ok") is False
              and socks == 1 and not helper_during and not helper_after,
              "attempt %d: engine stopped with the request waiting; sockets on 8088 while stopped: %d (a retry would "
              "make 2); helper execs before and after the kill: %d/%d; after the kill HTTP %d ok=%s reply=%r" % (
                  attempt, socks, len(helper_during), len(helper_after), status,
                  body.get("ok") if isinstance(body, dict) else "?", str(reply)[:100]))
        return
    check("in flight: outcome unknown, never re-sent", False,
          "could not stop the engine with a request waiting in 40 tries (the engine answered first every time)")
    os.kill(ENGINE_PID, signal.SIGKILL)


def engine_down():
    try:
        os.kill(ENGINE_PID, 0)
        os.kill(ENGINE_PID, signal.SIGKILL)
        time.sleep(1)
    except ProcessLookupError:
        pass
    try:
        os.unlink(STAMP)
    except FileNotFoundError:
        pass
    cases = [
        ("activity-state", "GET", "/api/activity-state", None, None, "harmony.engine?getCurrentActivity", 1),
        ("ir-send tap", "POST", "/api/ir-send", "deviceId=%s&command=%s" % (IR_DEVICE, IR_COMMAND), None,
         "harmony.engine?holdaction", 1),
        ("state poll", "GET", "/api/state?version=-1", None, None, "connect.statedigest?get", 1),
        ("activity-run", "POST", "/api/activity-run", "activityId=" + ACTIVITY, None, "harmony.engine?startactivity", 1),
        ("pairing/start", "POST", "/api/pairing/start", json.dumps({"deviceId": BT_DEVICE}), "application/json",
         "harmony.engine?bluetooth", 2),
    ]
    stamp_first = None
    for name, method, path, body, ctype, cmd, expected in cases:
        h = len(helper_cmds())
        status, text = http_call(method, path, body, ctype)
        j = as_json(text)
        execs = [c for c in helper_cmds()[h:] if c.startswith(cmd)]
        gave_up = isinstance(j, dict) and (j.get("ok") is False or j.get("sent") is False or status in (502, 503))
        reply = str(j.get("reply", j.get("error", ""))) if isinstance(j, dict) else text
        check("engine down: %s falls back to the helper once" % name,
              len(execs) == expected and gave_up,
              "HTTP %d; helper execs for %s: %d (wanted %d), then reported failure, not success; reply %r" % (
                  status, cmd, len(execs), expected, reply[:90]))
        if stamp_first is None and os.path.exists(STAMP):
            stamp_first = open(STAMP).read()
    stamp_last = open(STAMP).read() if os.path.exists(STAMP) else None
    check("engine down: the fallback notice is rate limited",
          stamp_first is not None and stamp_first == stamp_last,
          "stamp file %s written by the first fallback and left alone by the later ones (one notice a minute)" % (
              "present" if stamp_first else "MISSING"))


def finish(proc):
    proc.terminate()
    with open(REPORT, "w") as f:
        for ok, name, evidence in results:
            f.write("%s %s: %s\n" % ("PASS" if ok else "FAIL", name, evidence))
    failed = [name for ok, name, _ in results if not ok]
    if failed:
        print("FAILED: " + "; ".join(failed), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    try:
        main()
    finally:
        if not os.path.exists(REPORT) or os.path.getsize(REPORT) == 0:
            with open(REPORT, "w") as f:
                for ok, name, evidence in results:
                    f.write("%s %s: %s\n" % ("PASS" if ok else "FAIL", name, evidence))
        try:
            subprocess.run(["cp", HELPER_LOG, "/out/helper-execs.log"], check=False)
        except OSError:
            pass
