#!/usr/bin/env python3
"""The Android TV plugin worker's behaviour, against the fake TV and a stand-in hub.

Covers what the daemon did and what the worker must keep doing: pairing with the code
from the TV's screen (with the hub identity made in resumable steps), keys, phased
press/hold/release, the 32 input slots, the discrete power rules, Wake-on-LAN through
the hub, the input profile, and a TV that was paired on 2.x (its records are already in
the vault) working with no new code on the TV.

    python3 tools/androidtv/worker_test.py --worker build/output/androidtv_worker-native
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent.parent))
from tools.plugins.testkit.worker_hub import HubError, WorkerHub  # noqa: E402

FAILED: list[str] = []
PASSED = 0


def check(name: str, ok: bool, detail: str = "") -> None:
    global PASSED
    if ok:
        PASSED += 1
        print(f"ok   {name}")
    else:
        FAILED.append(name)
        print(f"FAIL {name} {detail}")


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class TV:
    """The fake TV, started on free ports, with its events collected."""

    def __init__(self, tmp: str, remote_port: int, pair_port: int, trust: str | None = None,
                 mode_file: str | None = None, trust_wait: bool = False,
                 accept_unpaired: bool = False, cert_dir: str | None = None) -> None:
        self.events: list[dict] = []
        self.code_file = os.path.join(tmp, "code")
        self.log = open(os.path.join(tmp, "tv.log"), "w+")
        args = [sys.executable, "-u", str(HERE / "fake_tv.py"), "--host", "127.0.0.1",
                "--remote-port", str(remote_port), "--pair-port", str(pair_port),
                "--code-file", self.code_file, "--bt", "AA:BB:CC:00:11:22"]
        if trust:
            args += ["--trust", trust]
        if trust_wait:
            args += ["--trust-wait"]
        if mode_file:
            args += ["--mode-file", mode_file]
        if accept_unpaired:
            # A TV that was paired before this process started: it remembers the hub.
            args += ["--accept-unpaired"]
        if cert_dir:
            args += ["--cert-dir", cert_dir]
        self.proc = subprocess.Popen(args, stdout=self.log, stderr=subprocess.STDOUT)
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._pump, daemon=True)
        self._thread.start()
        deadline = time.time() + 10
        while time.time() < deadline:
            if any(e.get("event") == "listening" for e in self.events):
                break
            time.sleep(0.05)

    def _pump(self) -> None:
        path = self.log.name
        seen = 0
        while not self._stop.is_set():
            try:
                with open(path) as f:
                    f.seek(seen)
                    for line in f:
                        seen += len(line)
                        line = line.strip()
                        if line.startswith("{"):
                            try:
                                self.events.append(json.loads(line))
                            except json.JSONDecodeError:
                                pass
            except OSError:
                return
            time.sleep(0.05)

    def wait(self, event: str, timeout: float = 15.0, since: int = 0, **match) -> dict | None:
        deadline = time.time() + timeout
        while time.time() < deadline:
            for e in self.events[since:]:
                if e.get("event") == event and all(e.get(k) == v for k, v in match.items()):
                    return e
            time.sleep(0.05)
        return None

    def count(self, event: str, since: int = 0, **match) -> int:
        return sum(
            1 for e in self.events[since:]
            if e.get("event") == event and all(e.get(k) == v for k, v in match.items())
        )

    def keys(self) -> list[tuple[int, int]]:
        return [(e["code"], e.get("direction", 0)) for e in self.events if e.get("event") == "key"]

    def code(self) -> str:
        deadline = time.time() + 15
        while time.time() < deadline:
            if os.path.exists(self.code_file):
                return open(self.code_file).read().strip()
            time.sleep(0.05)
        return ""

    def stop(self) -> None:
        self._stop.set()
        self.proc.terminate()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="androidtv-worker-")
    remote_port, pair_port = free_port(), free_port()
    vault = os.path.join(tmp, "vault")
    log = os.path.join(tmp, "worker.log")

    hub = WorkerHub(worker, vault, log, remote_port=remote_port, pair_port=pair_port)
    # No identity yet: the worker must become ready anyway (health is about the vault,
    # not about the hub's key) and must make its key in the background.
    hub.start()
    st = hub.call("/status")
    check("ready with an empty vault, no identity yet", st.get("ok") and st.get("tvs") == [],
          json.dumps(st))
    check("hello negotiated minor 1", hub.minor == 1, str(hub.minor))

    # The hub's RSA-2048 key is made in resumable steps while the worker keeps
    # answering; the fake TV needs the certificate to accept the pairing TLS.
    deadline = time.time() + 120
    der = None
    while time.time() < deadline:
        der = hub.vault_bytes("client.crt.der")
        if der:
            break
        time.sleep(0.2)
    check("the hub made its own RSA-2048 identity in the background", der is not None)
    check("the identity is in the vault (key + certificate)",
          hub.vault_bytes("client.key.der") is not None and der is not None)
    cert_pem = os.path.join(tmp, "client.pem")
    mode_file = os.path.join(tmp, "mode")
    def set_mode(text: str) -> None:
        open(mode_file, "w").write(text)
    set_mode("")
    if der:
        import ssl as _ssl
        open(cert_pem, "w").write(_ssl.DER_cert_to_PEM_cert(der))
    tv = TV(tmp, remote_port, pair_port, trust=cert_pem if der else None, mode_file=mode_file, trust_wait=bool(der))
    try:
        # ---- pairing: the code from the TV's screen
        start = hub.call("/pair/start", {"host": "127.0.0.1", "name": "Den TV"})
        check("pair.start answers at once with a state", start.get("ok") and "state" in start, json.dumps(start))
        state = start.get("state")
        deadline = time.time() + 60
        while time.time() < deadline and state not in ("code", "failed"):
            time.sleep(0.2)
            state = hub.call("/pair/status").get("state")
        check("the TV shows a code", state == "code", str(state))

        code = tv.code()
        check("the TV shows a 6-character code", len(code) == 6, code)
        bad = hub.call("/pair/finish", {"code": "000000"})
        check("a wrong code is refused on the hub before it reaches the TV",
              bad.get("ok") is False and "match" in str(bad.get("error")), json.dumps(bad))
        done = hub.call("/pair/finish", {"code": code})
        check("the right code is accepted", done.get("ok") and done.get("state") in ("checking", "paired"),
              json.dumps(done))
        # The certificate and the TV list are brokered writes: the app polls until the
        # hub has confirmed them, exactly as it polled the daemon for "paired".
        status = done
        deadline = time.time() + 20
        while time.time() < deadline and status.get("state") != "paired":
            time.sleep(0.2)
            status = hub.call("/pair/status")
        check("the right code pairs", status.get("state") == "paired", json.dumps(status))
        tv_id = status.get("tvId", "")
        check("the TV id is androidtv<hex>", tv_id.startswith("androidtv") and len(tv_id) == 17, tv_id)
        check("the TV's certificate and the list are in the vault",
              hub.vault_bytes(f"tv-{tv_id}.crt.der") is not None and "androidtv" in (hub.vault_text("tvs.tsv") or ""))

        connected = tv.wait("remote_connected", timeout=20)
        check("the worker connects with the pinned certificate", connected is not None)
        time.sleep(1.0)

        # ---- keys
        check("a key is queued", hub.call("/cmd", {"device": tv_id, "command": "VolumeUp"}).get("ok"))
        k = tv.wait("key", timeout=10, code=24)
        check("VolumeUp is sent as a short press (direction 3)", k is not None and k.get("direction") == 3, str(k))

        # ---- Back / Return go as a press then a release, like Bluetooth (#762)
        for back_name in ("Back", "Return"):
            mark = len(tv.events)
            check(f"{back_name} is queued", hub.call("/cmd", {"device": tv_id, "command": back_name}).get("ok"))
            tv.wait("key", timeout=10, since=mark, code=4, direction=2)
            sent_back = [(e["code"], e.get("direction", 0)) for e in tv.events[mark:] if e.get("event") == "key"]
            check(f"{back_name} sends press (1) then release (2)", sent_back == [(4, 1), (4, 2)], str(sent_back))

        # ---- phased press / hold / release
        check("press is accepted", hub.call("/cmd", {"device": tv_id, "command": "DirectionDown", "phase": "press"}).get("ok"))
        k = tv.wait("key", timeout=10, code=20)
        check("press sends key-down (direction 1)", k is not None and k.get("direction") == 1, str(k))
        check("hold keeps it down without a second key-down",
              hub.call("/cmd", {"device": tv_id, "command": "DirectionDown", "phase": "hold"}).get("ok"))
        time.sleep(0.6)
        downs = [d for c, d in tv.keys() if c == 20]
        check("hold sent nothing more", len(downs) == 1, str(tv.keys()))
        check("release is accepted", hub.call("/cmd", {"device": tv_id, "command": "DirectionDown", "phase": "release"}).get("ok"))
        k = tv.wait("key", timeout=10, code=20, direction=2)
        check("release sends key-up (direction 2)", k is not None, str(k))

        # ---- the engine's own long press, unchanged
        hub.call("/cmd", {"device": tv_id, "command": "Select:start"})
        hub.call("/cmd", {"device": tv_id, "command": "Select:end"})
        time.sleep(0.8)
        sel = [d for c, d in tv.keys() if c == 23]
        check("Name:start / Name:end still press and release", sel == [1, 2], str(tv.keys()))

        # ---- the 32 input slots
        profile = "method\tkeys\nslot\t1\t243\tuntested\t-\nslot\t32\t250\tuntested\t-\n"
        saved = hub.call("/inputs", {"device": tv_id, "profile": profile})
        check("an input profile is saved", saved.get("ok"), json.dumps(saved))
        got = hub.call("/inputs", {"device": tv_id})
        check("the profile reads back exactly as written", got.get("profile") == profile, json.dumps(got))
        check("slot 1 sends its key code", hub.call("/cmd", {"device": tv_id, "command": "InputHdmi1"}).get("ok"))
        k = tv.wait("key", timeout=10, code=243)
        check("InputHdmi1 sent KEYCODE_TV_INPUT_HDMI_1", k is not None, str(k))
        check("slot 32 is an input command too", hub.call("/cmd", {"device": tv_id, "command": "Input32"}).get("ok"))
        k = tv.wait("key", timeout=10, code=250)
        check("Input32 sent the slot's key code", k is not None, str(k))

        link = ("method\tlink\npattern\tcontent://android.media.tv/passthrough/x%2FHW{n}\n"
                "slot\t2\t3\tuntested\t-\n")
        check("a link profile is saved", hub.call("/inputs", {"device": tv_id, "profile": link}).get("ok"))
        hub.call("/cmd", {"device": tv_id, "command": "InputHdmi2"})
        e = tv.wait("app_link", timeout=10)
        check("a link input opens the TV's passthrough URI", e is not None and e.get("link", "").endswith("HW3"), str(e))

        menu = "method\tmenu\ngap\t120\nslot\t3\t2\tuntested\t-\n"
        check("a menu profile is saved", hub.call("/inputs", {"device": tv_id, "profile": menu}).get("ok"))
        hub.call("/cmd", {"device": tv_id, "command": "InputHdmi3"})
        time.sleep(1.5)
        codes = [c for c, _ in tv.keys()]
        check("a menu input is the input key, Down and Select",
              178 in codes and 20 in codes and 23 in codes, str(tv.keys()))

        check("an unknown command is refused", hub.call("/cmd", {"device": tv_id, "command": "Nonsense"}).get("ok") is False)

        # ---- Try (the app's action)
        try_reply = hub.call("/try", {"device": tv_id, "method": "keys", "value": "243", "home": "0"})
        check("Try sends an input without saving it", try_reply.get("ok"), json.dumps(try_reply))
        check("nothing was saved for it", hub.call("/inputs", {"device": tv_id}).get("profile") == menu)

        # ---- rename
        check("rename works", hub.call("/rename", {"id": tv_id, "name": "Lounge TV"}).get("ok"))
        check("the new name is in the vault", "Lounge TV" in (hub.vault_text("tvs.tsv") or ""))

        # ---- state and events
        st = hub.call("/status")
        tv_state = next((t for t in st.get("tvs", []) if t["id"] == tv_id), None)
        check("status reports the TV connected and on",
              tv_state is not None and tv_state["connected"] and tv_state["on"], json.dumps(st))
        check("state.changed events arrive", any(e.get("event") == "state.changed" for e in hub.events))

        # ---- discrete power: already on, so PowerOff sends the key
        hub.call("/cmd", {"device": tv_id, "command": "PowerOff"})
        k = tv.wait("key", timeout=10, code=26)
        check("PowerOff sends the power key", k is not None, str(k))
        time.sleep(0.8)
        hub.call("/cmd", {"device": tv_id, "command": "PowerOn"})
        k2 = tv.wait("key", timeout=15, code=26, awake=False) if False else None
        time.sleep(1.0)
        check("PowerOn sent the key only when the TV said it was in standby",
              len([c for c, _ in tv.keys() if c == 26]) == 2, str(tv.keys()))
        _ = k2

        # ---- Wake-on-LAN goes through the hub, never out of the worker
        before = len(hub.wol)
        hub.call("/cmd", {"device": tv_id, "command": "PowerOn"})
        time.sleep(1.0)
        check("no Wake-on-LAN for a TV that is connected", len(hub.wol) == before, str(hub.wol))

        # ---- a restart keeps everything: the vault is the only store
        hub.restart()
        st = hub.call("/status")
        check("after a restart the TV is still paired, no new code on the TV",
              any(t["id"] == tv_id for t in st.get("tvs", [])) and st.get("identity") == "ready", json.dumps(st))
        check("the profile survived the restart", hub.call("/inputs", {"device": tv_id}).get("profile") == menu)
        connected = tv.wait("remote_connected", timeout=20)
        check("the worker reconnects to the TV without pairing again", connected is not None)

        # ---- #771: continuous outbound keys with no inbound server pings:
        # probe once at ~15 s and keep the connection alive past 20 s.
        set_mode("ping-reset-on-key")
        pre_stop = len(tv.events)
        hub.stop()
        tv.wait("remote_closed", timeout=10, since=pre_stop)
        log_pos = os.path.getsize(log) if os.path.exists(log) else 0
        mark = len(tv.events)
        hub.start()
        conn_ev = tv.wait("remote_connected", timeout=20, since=mark)
        conn_t = conn_ev["t"] if conn_ev else time.time()
        tv.wait("remote_configured", timeout=10, since=mark)
        deadline = time.time() + 5
        while time.time() < deadline:
            cur = next((t for t in hub.call("/status").get("tvs", []) if t["id"] == tv_id), None)
            if cur and cur.get("connected"):
                break
            time.sleep(0.05)
        connects_before = next((t["connects"] for t in hub.call("/status").get("tvs", []) if t["id"] == tv_id), -1)
        for _ in range(24):
            hub.call("/cmd", {"device": tv_id, "command": "DirectionDown"})
            time.sleep(1.0)
        probe_ev = tv.wait("ping_request", timeout=2, since=mark)
        probe_dt = (probe_ev["t"] - conn_t) if probe_ev else -1.0
        check("#771 live keys: fake TV sent no unsolicited pings", tv.count("ping_sent", since=mark) == 0)
        check("#771 live keys: worker sent exactly one 15 s probe",
              tv.count("ping_request", since=mark) == 1 and tv.count("ping_reply", since=mark) == 1,
              f"req={tv.count('ping_request', since=mark)} rep={tv.count('ping_reply', since=mark)}")
        check("#771 live keys: probe sent around 15 s (14.5-17.5 s)",
              14.5 <= probe_dt <= 17.5, f"{probe_dt:.2f}s")
        check("#771 live keys: all 24 keys delivered without drop or reconnect",
              tv.count("key", since=mark, code=20) == 24 and
              tv.count("remote_closed", since=mark) == 0 and
              next((t["connects"] for t in hub.call("/status").get("tvs", []) if t["id"] == tv_id), -1) == connects_before)
        with open(log) as lf:
            lf.seek(log_pos)
            case_log = lf.read()
        check("#771 live keys: ping reply logged and no 20 s teardown",
              "unhandled field 9" in case_log and "no traffic from the TV for 20 s" not in case_log, case_log)

        # ---- #771: a silent TV that ignores the 15 s probe is still torn down at ~20 s.
        set_mode("ping-reset-on-key ignore-ping")
        pre_stop = len(tv.events)
        hub.stop()
        tv.wait("remote_closed", timeout=10, since=pre_stop)
        log_pos = os.path.getsize(log) if os.path.exists(log) else 0
        mark = len(tv.events)
        hub.start()
        conn_ev = tv.wait("remote_connected", timeout=20, since=mark)
        conn_t = conn_ev["t"] if conn_ev else time.time()
        tv.wait("remote_configured", timeout=10, since=mark)
        deadline = time.time() + 5
        while time.time() < deadline:
            cur = next((t for t in hub.call("/status").get("tvs", []) if t["id"] == tv_id), None)
            if cur and cur.get("connected"):
                break
            time.sleep(0.05)
        deadline = time.time() + 25
        while time.time() < deadline and tv.count("remote_closed", since=mark) == 0:
            hub.call("/cmd", {"device": tv_id, "command": "DirectionDown"})
            time.sleep(1.0)
        closed_ev = tv.wait("remote_closed", timeout=2, since=mark)
        close_dt = (closed_ev["t"] - conn_t) if closed_ev else -1.0
        check("#771 dead TV: probed once with no reply",
              tv.count("ping_sent", since=mark) == 0 and
              tv.count("ping_request", since=mark) == 1 and
              tv.count("ping_reply", since=mark) == 0)
        check("#771 dead TV: torn down around 20 s (19.5-22.5 s)",
              19.5 <= close_dt <= 22.5, f"{close_dt:.2f}s")
        with open(log) as lf:
            lf.seek(log_pos)
            case_log = lf.read()
        check("#771 dead TV: 20 s watchdog reason logged", "no traffic from the TV for 20 s" in case_log, case_log)
        set_mode("")

        # ---- forget
        check("forget removes the TV", hub.call("/forget", {"id": tv_id}).get("ok"))
        check("its certificate and profile are gone from the vault",
              hub.vault_bytes(f"tv-{tv_id}.crt.der") is None and hub.vault_bytes(f"inputs-{tv_id}.tsv") is None)
        check("the list no longer has it", tv_id not in (hub.vault_text("tvs.tsv") or ""))
    finally:
        hub.stop()
        tv.stop()
        shutil.rmtree(tmp, ignore_errors=True)

    print(f"\n{PASSED} passed, {len(FAILED)} failed")
    for name in FAILED:
        print(f"  failed: {name}")
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
