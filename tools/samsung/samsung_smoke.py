#!/usr/bin/env python3
"""Behaviour tests for the Samsung plugin worker against fake_samsung_tv.py.

Drives payload/source/samsung_worker.c (built for the host by
samsung_worker_test.sh) through the fd-3 hub protocol: a stand-in hub answers
the brokered vault/ARP/Wake-on-LAN calls and records Wake-on-LAN MACs instead
of sending packets. No hub, no TV, loopback only.

Covers: first pairing of both protocols + token reuse; MAC learning; WS keys
and a hold (Press/Release); discrete inputs/volume/mute over IP Control;
Power Off discrete and Power On via WoL with commands held while waking;
revoked WS and IP tokens; unsupported-method (-32001/-32601) fallback to WS
keys; IP timeout fallback; a TV without IP Control; persistence across a
worker restart.

Usage:
    python3 tools/samsung/samsung_smoke.py --samsung-worker /path/to/worker
"""
from __future__ import annotations

import argparse
import base64
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(1, os.path.dirname(os.path.dirname(HERE)))
from fake_samsung_tv import FakeSamsungTV  # noqa: E402
from tools.plugins.testkit.worker_hub import recv_exact  # noqa: E402

FAKE_MAC = "AA:BB:CC:11:22:33"


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Hub:
    """Stand-in plugin-service: fd-3 protocol + brokered vault/WoL/ARP."""

    def __init__(self, worker: str, args: list[str], vault: dict | None = None) -> None:
        self.worker = worker
        self.args = args
        self.vault: dict[str, str] = vault if vault is not None else {}
        self.wol: list[str] = []
        self.events: list[dict] = []
        self._pending: dict[int, dict] = {}
        self._next = 0
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self.proc: subprocess.Popen | None = None
        self.sock: socket.socket | None = None
        self._tmp = tempfile.mkdtemp(prefix="samsung-hub-")
        self.log_path = os.path.join(self._tmp, "worker.log")

    def start(self) -> None:
        parent, child = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        child_fd = child.fileno()
        log = open(self.log_path, "ab")
        self._logf = log
        # The worker expects its channel on fd 3; let the shell dup it (the
        # same trick tools/webos/worker_hub.py uses).
        self.proc = subprocess.Popen(
            ["/bin/sh", "-c", f'exec "$0" "$@" 3<&{child_fd}', self.worker, "-v"] + self.args,
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=log,
            pass_fds=(child_fd,), close_fds=True,
        )
        child.close()
        self.sock = parent
        threading.Thread(target=self._read_loop, daemon=True).start()
        reply = self.request("hello", {"major": 1, "minMinor": 0, "maxMinor": 1,
                                       "entropy": os.urandom(32).hex()})
        assert "result" in reply, f"hello refused: {reply}"
        deadline = time.time() + 10
        while time.time() < deadline:
            r = self.request("health", {}, timeout=2.0)
            if r.get("result", {}).get("ready"):
                return
            time.sleep(0.1)
        raise AssertionError("worker never became ready; log:\n" + self.log_text())

    def log_text(self) -> str:
        try:
            with open(self.log_path) as f:
                return f.read()
        except OSError:
            return ""

    def stop(self) -> None:
        self._stop.set()
        if self.proc and self.proc.poll() is None:
            try:
                self.request("stop", {}, timeout=1.0)
            except Exception:
                pass
            try:
                self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass

    def _read_loop(self) -> None:
        assert self.sock is not None
        while not self._stop.is_set():
            try:
                head = recv_exact(self.sock, 4)
                if head is None:
                    return
                (length,) = struct.unpack(">I", head)
                body = recv_exact(self.sock, length)
                if body is None:
                    return
            except OSError:
                return
            try:
                msg = json.loads(body.decode())
            except ValueError:
                print(f"HUB: malformed frame ({length} bytes): {body!r}", file=sys.stderr)
                raise
            if "method" in msg and "id" in msg:
                self._broker_reply(msg)
            elif "event" in msg:
                self.events.append(msg)
            elif "id" in msg:
                with self._lock:
                    ev = self._pending.pop(msg["id"], None)
                if ev:
                    ev["reply"] = msg
                    ev["done"].set()

    def _broker_reply(self, msg: dict) -> None:
        method = msg.get("method", "")
        params = msg.get("params") or {}
        result: dict | None = None
        error: str | None = None
        if method == "vault.get":
            key = params.get("key", "")
            if key in self.vault:
                result = {"found": True, "encoding": "base64", "data": self.vault[key]}
            else:
                result = {"found": False}
        elif method == "vault.set":
            self.vault[params.get("key", "")] = params.get("data", "")
            result = {"ok": True}
        elif method == "vault.delete":
            self.vault.pop(params.get("key", ""), None)
            result = {"ok": True}
        elif method == "vault.list":
            prefix = params.get("prefix", "")
            result = {"keys": [k for k in self.vault if k.startswith(prefix)]}
        elif method == "system.wol":
            self.wol.append(params.get("mac", ""))
            result = {"ok": True, "sent": 1}
        elif method == "system.arp":
            result = {"found": True, "mac": FAKE_MAC}
        else:
            error = "unsupported"
        if error:
            reply = {"id": msg["id"], "error": {"code": error, "message": "unsupported"}}
        else:
            reply = {"id": msg["id"], "result": result}
        data = json.dumps(reply).encode()
        assert self.sock is not None
        self.sock.sendall(struct.pack(">I", len(data)) + data)

    def request(self, method: str, params: dict, timeout: float = 15.0) -> dict:
        with self._lock:
            self._next += 1
            rid = self._next
            ev = threading.Event()
            entry = {"done": ev, "reply": None}
            self._pending[rid] = entry
        data = json.dumps({"id": rid, "method": method, "params": params}).encode()
        assert self.sock is not None
        self.sock.sendall(struct.pack(">I", len(data)) + data)
        if not ev.wait(timeout):
            with self._lock:
                self._pending.pop(rid, None)
            raise TimeoutError(f"{method} got no reply in {timeout}s; log:\n{self.log_text()}")
        return entry["reply"]

    def call_ok(self, method: str, params: dict, timeout: float = 15.0) -> dict:
        reply = self.request(method, params, timeout=timeout)
        assert "result" in reply, f"{method} failed: {reply}\nlog:\n{self.log_text()}"
        return reply["result"]


def wait_until(predicate, timeout: float = 10.0, what: str = "condition") -> None:
    end = time.time() + timeout
    while time.time() < end:
        if predicate():
            return
        time.sleep(0.05)
    raise AssertionError(f"timed out waiting for {what}")


class Rig:
    """One fake TV + one worker + one hub, on fresh loopback ports."""

    def __init__(self, worker: str, tv_kwargs: dict | None = None) -> None:
        tv_kwargs = tv_kwargs or {}
        self.ws_port = free_port()
        self.ws1_port = free_port()
        self.ip_port = free_port()     # stands in for :1516
        self.ip_port_2019 = free_port()  # stands in for :1515
        self.rest_port = free_port()
        self.upnp_port = free_port()
        kwargs = dict(
            ws_port=self.ws_port,
            ws1_port=self.ws1_port,
            ip_ports=(self.ip_port,),
            rest_port=self.rest_port,
            upnp_port=self.upnp_port,
        )
        kwargs.update(tv_kwargs)
        self.tv = FakeSamsungTV(**kwargs)
        self.worker = worker
        self.hub: Hub | None = None
        self.tv_id: str | None = None

    def args(self) -> list[str]:
        return [
            "--ws-port", str(self.ws_port),
            "--ws1-port", str(self.ws1_port),
            "--ip2019-port", str(self.ip_port_2019),
            "--ip2020-port", str(self.ip_port),
            "--rest-port", str(self.rest_port),
            "--upnp-port", str(self.upnp_port),
        ]

    def start_tv(self) -> None:
        self.tv.start()

    def start_worker(self, vault: dict | None = None) -> Hub:
        self.hub = Hub(self.worker, self.args(), vault=vault)
        self.hub.start()
        return self.hub

    def stop(self) -> None:
        if self.hub:
            self.hub.stop()
        self.tv.stop()

    def pair(self, timeout: float = 20.0) -> dict:
        assert self.hub is not None
        started = self.hub.call_ok("pair.start", {"host": "127.0.0.1", "name": "Living Room"}, timeout=5)
        deadline = time.time() + timeout
        state = started
        while time.time() < deadline:
            state = self.hub.call_ok("pair.status", {}, timeout=5)
            if state.get("state") == "paired":
                break
            if state.get("state") in ("failed", "denied"):
                raise AssertionError(f"pairing failed: {state}\nlog:\n{self.hub.log_text()}")
            time.sleep(0.15)
        assert state.get("state") == "paired", f"pairing never finished: {state}\n{self.hub.log_text()}"
        self.tv_id = state.get("tvId")
        assert self.tv_id, state
        # "paired" is reported before the worker connects with the saved token, which sends need.
        wait_until(lambda: self.state().get("connected") is True, what="connected state after pairing")
        return state

    def send(self, command: str, phase: str = "fire", timeout: float = 15.0) -> dict:
        assert self.hub is not None and self.tv_id
        return self.hub.call_ok("send", {
            "deviceId": self.tv_id, "commandId": command, "phase": phase,
            "deadlineMs": 8000, "configuration": {},
        }, timeout=timeout)

    def send_raw(self, command: str, phase: str = "fire", timeout: float = 15.0) -> dict:
        assert self.hub is not None and self.tv_id
        return self.hub.request("send", {
            "deviceId": self.tv_id, "commandId": command, "phase": phase,
            "deadlineMs": 8000, "configuration": {},
        }, timeout=timeout)

    def state(self) -> dict:
        assert self.hub is not None and self.tv_id
        result = self.hub.call_ok("state.get", {"deviceId": self.tv_id}, timeout=5)
        return result["tv"] if "tv" in result else result

    def vault_tsv(self) -> str:
        assert self.hub is not None
        raw = self.hub.vault.get("tvs.tsv", "")
        return base64.b64decode(raw).decode() if raw else ""


def check(name: str, fn) -> None:
    try:
        fn()
    except Exception as exc:
        print(f"FAIL {name}: {exc}")
        raise
    print(f"PASS {name}")


def test_pairing_and_keys(worker: str) -> None:
    rig = Rig(worker)
    rig.start_tv()
    rig.start_worker()
    try:
        state = rig.pair()
        assert state["paired"] and state["ipPaired"], state
        assert state["ipSupported"] is True, state
        tsv = rig.vault_tsv()
        assert rig.tv.ws_token and rig.tv.ws_token in tsv, "WS token not vaulted"
        assert rig.tv.ip_token and rig.tv.ip_token in tsv, "IP token not vaulted"
        assert FAKE_MAC in tsv, f"MAC not learned/vaulted: {tsv!r}"

        # WS keys land as Clicks; a hold is Press then Release.
        rig.send("directionup")
        assert rig.tv.wait_for_key("KEY_UP", "Click"), rig.tv.keys
        rig.send("select", phase="press")
        assert rig.tv.wait_for_key("KEY_ENTER", "Press"), rig.tv.keys
        rig.send("select", phase="release")
        assert rig.tv.wait_for_key("KEY_ENTER", "Release"), rig.tv.keys

        # Inputs over IP Control (each HDMI + tuner).
        for cmd, src in [("inputhdmi1", "HDMI1"), ("inputhdmi2", "HDMI2"),
                         ("inputhdmi3", "HDMI3"), ("inputhdmi4", "HDMI4"), ("inputtv", "TV")]:
            rig.send(cmd)
            assert rig.tv.wait_for_ip_call("inputSourceControl", inputSource=src), (cmd, rig.tv.ip_calls)
            assert rig.tv.input_source == src

        # Exact-ish volume steps and mute over IP Control.
        rig.send("volumeup")
        assert rig.tv.wait_for_ip_call("volumeUpDnControl", control="volumeUp")
        rig.send("mute")
        wait_until(lambda: rig.tv.ip_call_count("muteControl", mute="muteOn") >= 1, what="IP muteOn")
        assert rig.tv.muted is True
        rig.send("mute")
        wait_until(lambda: rig.tv.ip_call_count("muteControl", mute="muteOff") >= 1, what="IP muteOff")

        # Refresh shows live state, including volume/input/power.
        refreshed = rig.hub.call_ok("action", {"deviceId": rig.tv_id, "action": "refresh_choices"})
        assert refreshed["tv"]["power"] in ("on", "unknown"), refreshed
        rig.send("volumeup")
        rig.send("volumeup")
        time.sleep(0.3)
        result = rig.hub.call_ok("action", {"deviceId": rig.tv_id, "action": "refresh_choices"})
        # IP poll is kicked by action; give it a moment via state.get polling.
        deadline = time.time() + 8
        vol = -1
        while time.time() < deadline:
            vol = rig.state().get("volume", -1)
            if vol == rig.tv.volume:
                break
            time.sleep(0.2)
        assert vol == rig.tv.volume, f"state volume {vol} != fake {rig.tv.volume}"
    finally:
        rig.stop()


def test_power_and_waking_queue(worker: str) -> None:
    rig = Rig(worker)
    rig.start_tv()
    rig.start_worker()
    try:
        rig.pair()
        # Discrete off over IP Control.
        rig.send("poweroff")
        assert rig.tv.wait_for_ip_call("powerControl", power="powerOff")
        assert rig.tv.power == "standby"

        # Drop the WS remote like a TV in standby would, then Power On (WoL)
        # with an input right behind it: the input must be held, then sent.
        rig.tv.drop_ws_clients()
        rig.tv.power = "standby"
        rig.send("poweron")
        assert rig.hub.wol and rig.hub.wol[-1].upper() == FAKE_MAC, rig.hub.wol
        reply = rig.send("inputhdmi3")
        assert reply.get("outcome") == "queued", reply
        # Simulate the TV finishing its wake: network back, WS reconnects with
        # the saved token (no new Allow prompt / token issue).
        issued = rig.tv.ws_tokens_issued
        rig.tv.power = "on"
        wait_until(lambda: rig.tv.ip_call_count("inputSourceControl", inputSource="HDMI3") >= 1,
                   timeout=15, what="held input after wake")
        assert rig.tv.ws_tokens_issued == issued, "wake reconnect re-paired instead of reusing the token"
    finally:
        rig.stop()


def test_revoked_tokens(worker: str) -> None:
    rig = Rig(worker)
    rig.start_tv()
    rig.start_worker()
    try:
        rig.pair()
        # Revoke the WS token TV-side; the worker must say so, then re-pair.
        rig.tv.rotate_ws_token()
        rig.tv.drop_ws_clients()
        deadline = time.time() + 35
        err = ""
        while time.time() < deadline:
            err = rig.state().get("error", "")
            if "rejected" in err:
                break
            time.sleep(0.3)
        assert "rejected" in err, f"expected rejected-pairing error, got state={rig.state()}\n{rig.hub.log_text()}"
        # Re-pairing recovers (fresh Allow prompts accepted by the fake).
        state = rig.hub.call_ok("pair.start", {"id": rig.tv_id, "host": "127.0.0.1", "name": "Living Room"})
        deadline = time.time() + 20
        while time.time() < deadline:
            state = rig.hub.call_ok("pair.status", {}, timeout=5)
            if state.get("state") == "paired":
                break
            time.sleep(0.15)
        assert state.get("state") == "paired", state
        wait_until(lambda: rig.state().get("connected") is True, what="connected state after re-pairing")
        rig.send("directiondown")
        assert rig.tv.wait_for_key("KEY_DOWN", "Click")

        # Revoke the IP token: an input must fall back to the WS key.
        rig.tv.rotate_ip_token()
        rig.send("inputhdmi4")
        assert rig.tv.wait_for_key("KEY_HDMI4", "Click"), rig.tv.keys
    finally:
        rig.stop()


def test_unsupported_and_timeout_fallbacks(worker: str) -> None:
    rig = Rig(worker)
    rig.start_tv()
    rig.start_worker()
    try:
        rig.pair()
        # -32601 on inputSourceControl -> WS KEY_HDMI2.
        rig.tv.temp_not_found.add("inputSourceControl")
        rig.send("inputhdmi2")
        assert rig.tv.wait_for_key("KEY_HDMI2", "Click"), rig.tv.keys
        rig.tv.temp_not_found.discard("inputSourceControl")
        # -32001 on volumeUpDnControl -> WS KEY_VOLUP.
        rig.tv.perm_unsupported.add("volumeUpDnControl")
        rig.send("volumeup")
        assert rig.tv.wait_for_key("KEY_VOLUP", "Click"), rig.tv.keys
        rig.tv.perm_unsupported.discard("volumeUpDnControl")
        # A hanging IP method times out (~5 s) and falls back to the WS key.
        rig.tv.hang_methods.add("volumeUpDnControl")
        before = list(rig.tv.keys)
        started = time.time()
        rig.send("volumedown", timeout=20)
        elapsed = time.time() - started
        assert rig.tv.wait_for_key("KEY_VOLDOWN", "Click"), rig.tv.keys[len(before):]
        assert elapsed < 15, elapsed
        rig.tv.hang_methods.discard("volumeUpDnControl")
        # Unknown command is a clear error, not a silent success.
        reply = rig.send_raw("frobnicate")
        assert "error" in reply, reply
    finally:
        rig.stop()


def test_no_ip_control_tv(worker: str) -> None:
    rig = Rig(worker, tv_kwargs={"ip_ports": ()})
    rig.start_tv()
    rig.start_worker()
    try:
        state = rig.pair()
        assert state["paired"], state
        assert state["ipSupported"] is False, state
        rig.send("inputhdmi2")
        assert rig.tv.wait_for_key("KEY_HDMI2", "Click"), rig.tv.keys
        rig.send("volumeup")
        assert rig.tv.wait_for_key("KEY_VOLUP", "Click"), rig.tv.keys
    finally:
        rig.stop()


def test_restart_persistence(worker: str) -> None:
    rig = Rig(worker)
    rig.start_tv()
    hub = rig.start_worker()
    try:
        rig.pair()
        vault = dict(hub.vault)
        issued = rig.tv.ws_tokens_issued
        connects_before = rig.tv.ws_connects
        hub.stop()
        rig.hub = None
        rig.start_worker(vault=vault)
        # Paired state comes back from the vault; the TV sees the saved token
        # reconnect (no new token issued, no Allow prompt).
        wait_until(lambda: rig.tv.ws_connects > connects_before, timeout=10, what="reconnect with saved token")
        wait_until(lambda: rig.state().get("connected") is True, timeout=10, what="connected state after restart")
        assert rig.tv.ws_tokens_issued == issued
        st = rig.state()
        assert st.get("paired") is True, st
        rig.send("home")
        assert rig.tv.wait_for_key("KEY_HOME", "Click")
    finally:
        rig.stop()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--samsung-worker", required=True)
    args = ap.parse_args()
    tests = [
        ("pairing, keys, hold, IP inputs/volume/mute", test_pairing_and_keys),
        ("discrete off, WoL on, held input while waking", test_power_and_waking_queue),
        ("revoked WS + IP tokens, re-pair, WS fallback", test_revoked_tokens),
        ("unsupported -32001/-32601 and timeout fallbacks", test_unsupported_and_timeout_fallbacks),
        ("TV without IP Control", test_no_ip_control_tv),
        ("restart persistence (saved tokens)", test_restart_persistence),
    ]
    for name, fn in tests:
        check(name, lambda fn=fn: fn(args.samsung_worker))
    print("samsung_smoke: all tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
