#!/usr/bin/env python3
"""The Apple TV plugin worker's behaviour, against the fake Apple TV.

Covers first pairing, reuse of stored credentials across a worker restart,
revoked credentials giving a plain error, a wrong PIN, the tvOS 27
client-name PIN rule, event ack, data-channel MRP connect/liveness,
the playerPath-client app fallback, malformed and oversized frames,
unknown protobuf fields, saved-TV vault failures and recovery, and timeouts.

    python3 tools/appletv/worker_test.py --worker /path/to/appletv_worker

MIT License, Copyright (c) 2026 Melodious contributors.
"""
from __future__ import annotations

import argparse
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from fake_appletv import FakeAppleTV  # noqa: E402

PASSED = 0
FAILED: list[str] = []


def check(name: str, ok: bool, detail: str = "") -> None:
    global PASSED
    if ok:
        PASSED += 1
        print(f"ok   {name}")
    else:
        FAILED.append(name)
        print(f"FAIL {name} {detail}")


def recv_exact(sock: socket.socket, n: int) -> bytes | None:
    out = b""
    while len(out) < n:
        chunk = sock.recv(n - len(out))
        if not chunk:
            return None
        out += chunk
    return out


class Hub:
    def __init__(self, worker: str, vault_dir: str, log_path: str, control_port: int = 7000,
                 ping_ms: int = 0, entropy: str | None = None, vault_get=None):
        self.worker = worker
        self.vault_dir = vault_dir
        self.log_path = log_path
        self.vault_get = vault_get
        self.vault_get_count = 0
        self.vault_set_count = 0
        self.health_replies = []
        os.makedirs(vault_dir, exist_ok=True)
        parent, child = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        fd = child.fileno()
        self.log = open(log_path, "ab")
        # A tiny python launcher puts the socketpair on fd 3 and execs the
        # worker, as the production supervisor does (dup2(fd, 3)). The
        # "/bin/sh -c ... 3<&N" form breaks on dash once N is two digits,
        # which the silent-device case (a second hub beside the first)
        # reaches: dash has no multi-digit redirect fds.
        launcher = [sys.executable, "-c",
                    "import os, sys; os.dup2(int(sys.argv[1]), 3);"
                    " os.set_inheritable(3, True); os.execv(sys.argv[2], sys.argv[2:])",
                    str(fd), worker, "-v", "--control-port", str(control_port)]
        self.proc = subprocess.Popen(
            launcher + (["--ping-ms", str(ping_ms)] if ping_ms else []),
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=self.log,
            pass_fds=(fd,), close_fds=True)
        child.close()
        self.sock = parent
        self.lock = threading.Lock()
        self.next_id = 0
        self.pending = {}
        self.events = []
        self.brokered = []
        self.stop = threading.Event()
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()
        self.request("hello", {"major": 1, "minMinor": 0, "maxMinor": 1,
                               "entropy": entropy or os.urandom(32).hex()}, timeout=5)
        deadline = time.time() + 8
        while time.time() < deadline:
            r = self.request("health", {}, timeout=2)
            self.health_replies.append(r)
            if r.get("result", {}).get("ready"):
                break
            time.sleep(0.05)

    def _send(self, obj):
        raw = json.dumps(obj, separators=(",", ":")).encode()
        with self.lock:
            self.sock.sendall(struct.pack(">I", len(raw)) + raw)

    def _read_loop(self):
        while not self.stop.is_set():
            try:
                hdr = recv_exact(self.sock, 4)
            except OSError:
                return
            if hdr is None:
                return
            n = struct.unpack(">I", hdr)[0]
            try:
                body = recv_exact(self.sock, n)
            except OSError:
                return
            if body is None:
                return
            msg = json.loads(body)
            if "method" in msg:
                self.brokered.append(msg["method"])
                self._broker(msg)
            elif "event" in msg:
                self.events.append(msg)
            elif "id" in msg:
                slot = self.pending.get(msg["id"])
                if slot:
                    slot["reply"] = msg
                    slot["event"].set()

    def _broker(self, msg):
        method, params, rid = msg["method"], msg.get("params", {}), msg["id"]
        if method == "vault.get":
            self.vault_get_count += 1
            mode = (self.vault_get(self.vault_get_count) if self.vault_get else "read") or "read"
            if mode == "error":
                return self._send({"id": rid, "error": {
                    "code": "storage_error", "message": "injected vault read failure"}})
            if mode == "timeout":
                return
            if mode == "not-found":
                return self._send({"id": rid, "result": {"found": False}})
            if mode == "bad-data":
                return self._send({"id": rid, "result": {
                    "found": True, "encoding": "base64", "data": "not base64!"}})
            path = os.path.join(self.vault_dir, params["key"])
            if not os.path.exists(path):
                return self._send({"id": rid, "result": {"found": False}})
            import base64
            data = base64.b64encode(open(path, "rb").read()).decode()
            return self._send({"id": rid, "result": {"found": True, "encoding": "base64", "data": data}})
        if method == "vault.set":
            self.vault_set_count += 1
            import base64
            path = os.path.join(self.vault_dir, params["key"])
            if hasattr(self, "fail_vault_set") and self.fail_vault_set:
                return self._send({"id": rid, "error": {"code": "storage_error"}})
            with open(path, "wb") as f:
                f.write(base64.b64decode(params["data"]))
            os.chmod(path, 0o600)
            return self._send({"id": rid, "result": {"ok": True}})
        return self._send({"id": rid, "error": {"code": "unsupported"}})

    def request(self, method, params, timeout=8):
        with self.lock:
            self.next_id += 1
            rid = self.next_id
        slot = {"event": threading.Event(), "reply": None}
        self.pending[rid] = slot
        self._send({"id": rid, "method": method, "params": params})
        if not slot["event"].wait(timeout):
            self.pending.pop(rid, None)
            raise RuntimeError(f"{method} timed out")
        self.pending.pop(rid, None)
        return slot["reply"]

    def call_ok(self, method, params, timeout=8):
        r = request_when_vault_known(self, method, params, timeout)
        return r.get("result", r)

    def wait_event(self, pred, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline:
            for e in list(self.events):
                if pred(e):
                    return e
            time.sleep(0.02)
        return None

    def stop_proc(self):
        self.stop.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.proc.terminate()
        try:
            self.proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def wait_for(fn, timeout=15, step=0.02):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            last = fn()
            if last:
                return last
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(step)
    raise AssertionError(f"condition not met (last={last!r})")


def tv_events(tv: FakeAppleTV, name: str):
    with tv.lock:
        return [e for e in tv.events if e.get("event") == name]


ROOT = HERE.parent.parent
SLOW_MARKER = b"MELODIOUS_TEST_ONLY=ATV_TEST_MONTYMUL_US"
SLOW_US = 700  # about one 3072-bit multiplication on the hub's 400 MHz MIPS


def build_slow_worker(out_dir: str) -> str | None:
    """The worker for this host with each pairing multiplication slowed to hub
    speed. -DATV_TEST_MONTYMUL_US exists only for this test build."""
    bearssl = Path(os.environ.get("BEARSSL", ROOT / "build/tmp/bearssl-0.6"))
    if not (bearssl / "inc/bearssl.h").is_file():
        return None
    out = os.path.join(out_dir, "appletv_worker_slow")
    src = ROOT / "payload/source"
    cmd = [os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-w", f"-DATV_TEST_MONTYMUL_US={SLOW_US}",
           f"-I{bearssl}/inc", f"-I{bearssl}/src", f"-I{ROOT}/third_party/monocypher", f"-I{src}",
           "-o", out, str(src / "appletv_worker.c"),
           *(str(src / f"plugins/sdk/worker_{m}.c") for m in ("util", "json", "runtime")),
           *(str(src / f"appletv/appletv_{m}.c") for m in ("proto", "crypto", "srp", "airplay", "mrp")),
           str(ROOT / "third_party/monocypher/monocypher.c"),
           str(ROOT / "third_party/monocypher/monocypher-ed25519.c"),
           *sorted(str(p) for p in (bearssl / "src").rglob("*.c"))]
    subprocess.run(cmd, check=True)
    return out


def timed(hub: Hub, method: str, params: dict) -> tuple[float, dict]:
    t = time.monotonic()
    r = request_when_vault_known(hub, method, params, timeout=3)
    return (time.monotonic() - t) * 1000, r


def check_requests_during_pairing(worker: str, slow: str, tmp: str) -> None:
    """Every request is answered at once while pairing math runs at hub speed
    (bug 7), and the math never holds the worker past the hub's 450 ms."""
    shipped = Path(worker).read_bytes()
    check("the test-only slow-math hook is absent from the worker under test",
          SLOW_MARKER not in shipped and b"ATV_TEST_MONTYMUL_US" not in shipped)
    check("the slow-math test build carries its marker (so the check above means something)",
          SLOW_MARKER in Path(slow).read_bytes())
    tv = FakeAppleTV()
    hub = Hub(slow, os.path.join(tmp, "vault-slow"), os.path.join(tmp, "worker-slow.log"), tv.port)
    try:
        for phase, start, busy, done in (
                ("pair.start", ("pair.start", {"host": "127.0.0.1", "name": "Slow"}), "connecting", "code"),
                ("pair.submit", ("pair.submit", {"code": "3939"}), "checking", "paired")):
            first, r = timed(hub, *start)
            worst, busy_seen, states = first, 0, []
            until = time.monotonic() + 20
            state = busy
            while state == busy and time.monotonic() < until:
                for method, params in (("state.get", {"deviceId": "x"}), ("health", {}), ("pair.status", {})):
                    ms, r = timed(hub, method, params)
                    worst = max(worst, ms)
                    if "result" not in r and "error" not in r:
                        worst = float("inf")
                    if method == "pair.status":
                        state = r.get("result", {}).get("state")
                        states.append(state)
                        busy_seen += state == busy
            check(f"{phase} with hub-speed math: requests sent mid-pairing were answered "
                  f"(worst {worst:.0f} ms, {busy_seen} rounds while '{busy}')",
                  busy_seen >= 3 and worst < 200 and state == done,
                  f"states={states[-5:]}")
        check("the slow worker is still the same process", hub.proc.poll() is None)
    finally:
        hub.stop_proc()
        tv.close()


def check_zero_lead_pairing(worker: str, tmp: str) -> None:
    """About 1 in 256 public values A start with a zero byte; the TV's proof
    hashes A without it (bug 4). This hello entropy makes the first one so."""
    tv = FakeAppleTV()
    hub = Hub(worker, os.path.join(tmp, "vault-lead"), os.path.join(tmp, "worker-lead.log"), tv.port,
              entropy="e601000000000000000000000000000000000000000000000000000000000007")
    try:
        hub.call_ok("pair.start", {"host": "127.0.0.1", "name": "Lead"})
        wait_for(lambda: (lambda r: r if r.get("state") == "code" else None)(hub.call_ok("pair.status", {})))
        hub.call_ok("pair.submit", {"code": "3939"})
        st = wait_for(lambda: (lambda r: r if r.get("state") in ("paired", "failed") else None)(
            hub.call_ok("pair.status", {})))
        a = next((h for h in tv.pair_setup_a), b"")
        check("an A with a zero first byte reached the TV", len(a) == 384 and a[0] == 0, a[:2].hex())
        check("pairing with a zero-lead A succeeds", st.get("state") == "paired", json.dumps(st))
    finally:
        hub.stop_proc()
        tv.close()


def pair_new_tv(hub: Hub, name: str) -> str:
    hub.call_ok("pair.start", {"host": "127.0.0.1", "name": name})
    wait_for(lambda: (lambda r: r if r.get("state") == "code" else None)(hub.call_ok("pair.status", {})))
    hub.call_ok("pair.submit", {"code": "3939"})
    st = wait_for(lambda: (lambda r: r if r.get("state") in ("paired", "failed") else None)(
        hub.call_ok("pair.status", {})))
    return st.get("tvId", "")


def check_quiet_tv(worker: str, tmp: str) -> None:
    """A TV that says nothing for 40 s after connecting stays connected, and
    the reconnect wait goes back to its start after each good session (bug 3)."""
    tv = FakeAppleTV()
    hub = Hub(worker, os.path.join(tmp, "vault-quiet"), os.path.join(tmp, "worker-quiet.log"), tv.port)
    try:
        tv_id = pair_new_tv(hub, "Quiet")
        wait_for(lambda: hub.call_ok("state.get", {"deviceId": tv_id}).get("connected"))
        sessions = tv.session_count
        end = time.monotonic() + 40
        dropped = False
        while time.monotonic() < end:
            if not hub.call_ok("state.get", {"deviceId": tv_id}).get("connected"):
                dropped = True
            time.sleep(0.2)
        check("quiet_for_forty_seconds: the quiet TV stays connected",
              not dropped and tv.session_count == sessions, f"sessions {sessions} -> {tv.session_count}")
        gaps = []
        for _ in range(3):
            wait_for(lambda: hub.call_ok("state.get", {"deviceId": tv_id}).get("connected"))
            sessions = tv.session_count
            t = time.monotonic()
            tv.data_conn.shutdown(socket.SHUT_RDWR)
            try:
                wait_for(lambda: tv.session_count > sessions, timeout=40)
            except AssertionError:
                gaps.append(float("inf"))
                break
            gaps.append(time.monotonic() - t)
        check("the reconnect wait resets after each good session",
              max(gaps) < 9, " ".join(f"{g:.1f}s" for g in gaps))
    finally:
        hub.stop_proc()
        tv.close()


class ClientThenPlayerTV(FakeAppleTV):
    """Names the app in SetNowPlayingClient, then sends a playerPath app."""

    def _handle_mrp(self, conn, writer, msg):
        import fake_appletv as f
        if f.msg_type(msg) != 16:
            return super()._handle_mrp(conn, writer, msg)
        self.mrp_types.append(16)
        conn.sendall(writer.encrypt(f.df_frame(
            b"sync" + b"\x00" * 8, b"comm", 1,
            f.mrp_wrap([f.set_now_playing_client_msg("com.a", "App A"),
                        f.set_now_playing_player_msg("com.b", "App B"),
                        f.set_state_msg(2)]))))


def check_client_app_kept(worker: str, tmp: str) -> None:
    """messages_from_the_tv: a client-named app is not replaced by the player path (bug 8)."""
    tv = ClientThenPlayerTV()
    hub = Hub(worker, os.path.join(tmp, "vault-app"), os.path.join(tmp, "worker-app.log"), tv.port)
    try:
        tv_id = pair_new_tv(hub, "Apps")
        wait_for(lambda: hub.call_ok("state.get", {"deviceId": tv_id}).get("app"))
        time.sleep(0.3)
        app = hub.call_ok("state.get", {"deviceId": tv_id}).get("app")
        check("messages_from_the_tv: the client-named app is kept", app == "com.a", str(app))
    finally:
        hub.stop_proc()
        tv.close()


VAULT_ERROR_TEXT = "Saved Apple TVs could not be read yet"


def is_vault_error(reply: dict | None) -> bool:
    error = (reply or {}).get("error", {})
    return (error.get("code") == "failed" and
            VAULT_ERROR_TEXT in error.get("message", ""))


def request_when_vault_known(hub: Hub, method: str, params: dict, timeout: float = 8) -> dict:
    """Older tests treat ready as vault-loaded; retry only the new temporary error."""
    deadline = time.monotonic() + timeout
    while True:
        reply = hub.request(method, params, timeout=timeout)
        if not is_vault_error(reply) or time.monotonic() >= deadline:
            return reply
        time.sleep(0.02)


def fnv1a(text: str) -> int:
    value = 2166136261
    for byte in text.encode():
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def make_saved_vault(vault_dir: str) -> tuple[Path, list[str]]:
    """Three records accepted by store_parse(), without real credentials."""
    os.makedirs(vault_dir, exist_ok=True)
    ids, lines = [], []
    for i, host in enumerate(("127.0.0.2", "127.0.0.3", "127.0.0.4"), 1):
        dev_id = f"atv{fnv1a(host):08x}"
        ids.append(dev_id)
        lines.append("\t".join((
            dev_id, host, f"Saved TV {i}",
            (bytes([i]) * 32).hex(), (bytes([i + 32]) * 32).hex(),
            f"atv-id-{i}".encode().hex(), f"client-id-{i}".encode().hex())))
    path = Path(vault_dir) / "atv.tsv"
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    os.chmod(path, 0o600)
    return path, ids


def wait_check(name: str, fn, timeout: float = 15):
    try:
        value = wait_for(fn, timeout=timeout)
    except Exception as exc:  # noqa: BLE001
        check(name, False, str(exc))
        return None
    check(name, True)
    return value


def pair_start_when_allowed(hub: Hub) -> dict | None:
    reply = hub.request("pair.start", {"host": "127.0.0.1", "name": "Vault test"})
    return reply if "result" in reply else None


def health_stayed_ready(hub: Hub) -> bool:
    return bool(hub.health_replies) and all(
        reply.get("result", {}).get("ready") is True for reply in hub.health_replies)


def check_vault_fast_error(worker: str, tmp: str) -> None:
    tv = FakeAppleTV()
    vault_dir = os.path.join(tmp, "vault-fast-error")
    record, _ = make_saved_vault(vault_dir)
    before = record.read_bytes()
    hub = Hub(worker, vault_dir, os.path.join(tmp, "worker-vault-fast-error.log"), tv.port,
              vault_get=lambda n: "error")
    try:
        check("health stays ready during a fast vault read error", health_stayed_ready(hub))
        pair = hub.request("pair.start", {"host": "127.0.0.1", "name": "Must not save"})
        check("pair.start returns a plain error while the vault is unread",
              is_vault_error(pair), json.dumps(pair))
        tv_id = "atv00000000"
        if "result" in pair:
            # Regression control: the base worker accepts this request. Finish
            # pairing so the test demonstrates the real vault overwrite too.
            submit = None
            try:
                wait_for(lambda: (lambda r: r if r.get("state") == "code" else None)(
                    hub.call_ok("pair.status", {})), timeout=10)
                submit = hub.request("pair.submit", {"code": "3939"})
                st = wait_for(lambda: (lambda r: r if r.get("state") in ("paired", "failed") else None)(
                    hub.call_ok("pair.status", {})), timeout=15)
                tv_id = st.get("tvId") or tv_id
            except Exception as exc:  # noqa: BLE001
                check("the unguarded pairing path completes for the regression control", False, str(exc))
        else:
            submit = hub.request("pair.submit", {"code": "3939"})
        check("pair.submit returns a plain error while the vault is unread",
              is_vault_error(submit), json.dumps(submit or {}))
        settings = hub.request("settings.apply", {"deviceId": tv_id, "name": "Must not persist"})
        check("settings.apply returns a plain error while the vault is unread",
              is_vault_error(settings), json.dumps(settings))
        unpair = hub.request("unpair", {"deviceId": tv_id})
        check("unpair returns a plain error while the vault is unread",
              is_vault_error(unpair), json.dumps(unpair))
        wait_check("fast vault errors are retried",
                   lambda: hub.vault_get_count >= 2 or None, timeout=5)
        check("all three saved TVs survive attempted pair/settings/unpair",
              record.read_bytes() == before)
        check("an unread vault causes no vault.set attempt", hub.vault_set_count == 0,
              f"writes={hub.vault_set_count}")
        health = hub.request("health", {}, timeout=3)
        check("health remains ready after repeated fast errors",
              health.get("result", {}).get("ready") is True, json.dumps(health))
    finally:
        hub.stop_proc()
        tv.close()


def check_vault_recovery(worker: str, tmp: str) -> None:
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(2)
    vault_dir = os.path.join(tmp, "vault-recovery")
    record, ids = make_saved_vault(vault_dir)
    before = record.read_bytes()
    hub = Hub(worker, vault_dir, os.path.join(tmp, "worker-vault-recovery.log"),
              listener.getsockname()[1],
              vault_get=lambda n: "error" if n == 1 else "bad-data" if n == 2 else "read")
    try:
        def loaded():
            reply = hub.request("state.get", {"deviceId": ids[0]})
            return reply if reply.get("result", {}).get("paired") else None

        wait_check("a valid read after error and bad data restores the saved TVs", loaded, timeout=10)
        check("recovery required repeated vault reads", hub.vault_get_count >= 3,
              f"reads={hub.vault_get_count}")
        pair = wait_check("pairing works automatically after vault recovery",
                          lambda: pair_start_when_allowed(hub), timeout=3)
        if pair:
            hub.request("pair.cancel", {})
        check("vault recovery does not rewrite the saved record", record.read_bytes() == before)
        check("health stays ready throughout vault recovery", health_stayed_ready(hub))
    finally:
        hub.stop_proc()
        listener.close()


def check_vault_not_found(worker: str, tmp: str) -> None:
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(2)
    vault_dir = os.path.join(tmp, "vault-not-found")
    hub = Hub(worker, vault_dir, os.path.join(tmp, "worker-vault-not-found.log"),
              listener.getsockname()[1], vault_get=lambda n: "not-found")
    try:
        pair = wait_check("genuine not found allows first-time pairing",
                          lambda: pair_start_when_allowed(hub), timeout=3)
        if pair:
            hub.request("pair.cancel", {})
        check("not found is treated as one successful empty read", hub.vault_get_count == 1,
              f"reads={hub.vault_get_count}")
        check("not found does not cause a vault write", hub.vault_set_count == 0,
              f"writes={hub.vault_set_count}")
        check("health stays ready for a first-time install", health_stayed_ready(hub))
    finally:
        hub.stop_proc()
        listener.close()


def check_vault_timeout(worker: str, tmp: str) -> None:
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(2)
    vault_dir = os.path.join(tmp, "vault-timeout")
    hub = Hub(worker, vault_dir, os.path.join(tmp, "worker-vault-timeout.log"),
              listener.getsockname()[1],
              vault_get=lambda n: "timeout" if n == 1 else "not-found")
    try:
        check("health never reports not-ready while a vault read times out", health_stayed_ready(hub),
              json.dumps(hub.health_replies))
        wait_check("a vault read timeout triggers another read",
                   lambda: hub.vault_get_count >= 2 or None, timeout=8)
        pair = wait_check("the retry after a timeout can complete first-time setup",
                          lambda: pair_start_when_allowed(hub), timeout=3)
        if pair:
            hub.request("pair.cancel", {})
        check("a vault timeout does not cause a vault write", hub.vault_set_count == 0,
              f"writes={hub.vault_set_count}")
    finally:
        hub.stop_proc()
        listener.close()


def check_vault_safety(worker: str, tmp: str) -> None:
    check_vault_fast_error(worker, tmp)
    check_vault_recovery(worker, tmp)
    check_vault_not_found(worker, tmp)
    check_vault_timeout(worker, tmp)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    ap.add_argument("--skip-pair", action="store_true")
    ap.add_argument("--vault-only", action="store_true")
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="appletv-worker-")
    if args.vault_only:
        check_vault_safety(worker, tmp)
        print(f"{PASSED} passed, {len(FAILED)} failed")
        if FAILED:
            print("failures: " + ", ".join(FAILED))
        return 1 if FAILED else 0
    check_vault_safety(worker, tmp)
    vault = os.path.join(tmp, "vault")
    log_path = os.path.join(tmp, "worker.log")
    tv = FakeAppleTV()
    hub = Hub(worker, vault, log_path, tv.port)
    tv_id = None
    try:
        # ---- first pairing
        check("pair.start accepted", "state" in hub.call_ok("pair.start", {"host": "127.0.0.1", "name": "Living Room"}))
        st = wait_for(lambda: (lambda r: r if r.get("state") == "code" else None)(
            hub.call_ok("pair.status", {})))
        check("pair.start returns the PIN step", st.get("state") == "code")
        check("the fake TV showed a PIN with the client-name header",
              tv.pin_shown >= 1 and any("x-apple-client-name" in h for h in tv.pin_start_headers))
        check("M1/M2 also carried the client name",
              len(tv.pair_setup_headers) >= 1 and all("x-apple-client-name" in h for h in tv.pair_setup_headers))
        st = hub.call_ok("pair.submit", {"code": "3939"})
        st = wait_for(lambda: (lambda r: r if r.get("state") in ("paired", "failed") else None)(
            hub.call_ok("pair.status", {})))
        check("first pairing succeeds", st.get("state") == "paired", json.dumps(st))
        tv_id = st.get("tvId")
        check("paired TV id is present", bool(tv_id), str(st))
        check("vault record is 0600", oct(os.stat(os.path.join(vault, "atv.tsv")).st_mode & 0o777) == "0o600")
        vault_text = open(os.path.join(vault, "atv.tsv")).read()
        check("vault contains ltpk/ltsk/atv id/client id", len(vault_text.split("\t")) >= 7)
        wait_for(lambda: tv_events(tv, "verified") and True)
        wait_for(lambda: tv_events(tv, "event_ack") and True)
        wait_for(lambda: tv_events(tv, "mrp") and True)
        # The fake sends SetNowPlayingClient + SetState; power is on.
        state = wait_for(lambda: (lambda s: s if s.get("power") == "on" else None)(
            hub.call_ok("state.get", {"deviceId": tv_id})))
        check("power state reads on from DeviceInfo", state.get("power") == "on", json.dumps(state))
        check("active app from SetNowPlayingClient", state.get("app") == "com.apple.TVWatchList", json.dumps(state))
        check("setup reached data channel", len(tv_events(tv, "data_connected")) >= 1)
        check("no PIN on reuse yet", tv.pin_shown == 1)

        # ---- select press/release
        mark = len(tv.hid_events)
        hub.call_ok("send", {"deviceId": tv_id, "commandId": "select", "phase": "press"})
        hub.call_ok("send", {"deviceId": tv_id, "commandId": "select", "phase": "release"})
        wait_for(lambda: len(tv.hid_events) >= mark + 2)
        check("select sends down then up",
              tv.hid_events[mark] == (1, 0x89, 1) and tv.hid_events[mark + 1] == (1, 0x89, 0),
              str(tv.hid_events[mark:mark + 2]))
        # power commands
        before = tv.power_count
        hub.call_ok("send", {"deviceId": tv_id, "commandId": "poweroff", "phase": "fire"})
        wait_for(lambda: any(e.get("usage") == 0x82 for e in tv_events(tv, "hid")))
        check("power off uses the discrete Suspend HID key", True)
        hub.call_ok("send", {"deviceId": tv_id, "commandId": "poweron", "phase": "fire"})
        wait_for(lambda: tv.power_count == 1)
        check("power on sends WakeDeviceMessage", True)

        # ---- tvOS 27.2 playerPath fallback on a fresh session
        tv.send_27_2_player_only = True
        tv.power_count = 1
        hub.stop_proc()
        hub = Hub(worker, vault, log_path, tv.port)
        state = wait_for(lambda: (lambda s: s if s.get("app") == "com.netflix.Netflix" else None)(
            hub.call_ok("state.get", {"deviceId": tv_id})))
        check("playerPath-client fallback gives the active app", state.get("app") == "com.netflix.Netflix",
              json.dumps(state))
        check("reuse of stored credentials needs no new PIN", tv.pin_shown == 1, str(tv.pin_shown))
        check("worker restart reused the stored pairing", len(tv_events(tv, "verified")) >= 2)

        # ---- revoked credentials: plain error, no crash loop
        tv.revoked = True
        hub.stop_proc()
        hub = Hub(worker, vault, log_path, tv.port)
        err = wait_for(lambda: (lambda e: e if "no longer accepts" in e else None)(
            hub.call_ok("state.get", {"deviceId": tv_id}).get("error", "")), timeout=20)
        check("revoked credentials give a plain error", "no longer accepts" in err, err)
        check("worker stays alive after revocation", hub.proc.poll() is None)

        # ---- wrong PIN on a fresh pair flow
        tv.revoked = False
        tv.pin_shown = 0
        hub.call_ok("pair.start", {"host": "127.0.0.1", "name": "Bad Pin"})
        wait_for(lambda: (lambda r: r if r.get("state") == "code" else None)(
            hub.call_ok("pair.status", {})))
        hub.call_ok("pair.submit", {"code": "0000"})
        st = wait_for(lambda: (lambda r: r if r.get("state") == "failed" else None)(
            hub.call_ok("pair.status", {})))
        check("wrong PIN is a plain failure", st.get("state") == "failed" and "refused" in st.get("error", ""),
              json.dumps(st))
        check("wrong PIN did not retry automatically", tv.pin_shown == 1, str(tv.pin_shown))

        # ---- unknown protobuf fields are skipped on a new session
        tv.send_unknown_fields = True
        tv.send_27_2_player_only = False
        tv.revoked = False
        tv.pin_shown = 0
        hub.call_ok("pair.start", {"host": "127.0.0.1", "name": "Living Room"})
        wait_for(lambda: (lambda r: r if r.get("state") == "code" else None)(
            hub.call_ok("pair.status", {})))
        hub.call_ok("pair.submit", {"code": "3939"})
        st = wait_for(lambda: (lambda r: r if r.get("state") in ("paired", "failed") else None)(
            hub.call_ok("pair.status", {})))
        check("re-pairing with unknown fields succeeds", st.get("state") == "paired", json.dumps(st))
        tv_id = st.get("tvId") or tv_id
        state = wait_for(lambda: (lambda s: s if s.get("power") == "on" else None)(
            hub.call_ok("state.get", {"deviceId": tv_id})))
        check("unknown fields are skipped by the generic scanner",
              state.get("power") == "on", json.dumps(state))

        # ---- liveness: dead data channel while /feedback still works must
        # reconnect through the MRP ping rule (report \xa71.2).
        hub.stop_proc()
        hub = Hub(worker, vault, log_path, tv.port, ping_ms=1000)
        # Session is up again on the short ping.
        wait_for(lambda: (lambda s2: s2 if s2.get("connected") else None)(
            hub.call_ok("state.get", {"deviceId": tv_id})))
        conns_before = tv.data_conn_count
        feedback_before = tv.feedback_count
        tv.data_channel_down = True
        try:
            wait_for(lambda: tv.data_conn_count > conns_before, timeout=30)
            check("dead data channel reconnects via MRP liveness",
                  tv.data_conn_count > conns_before)
            check("/feedback kept flowing during the MRP outage",
                  tv.feedback_count > feedback_before)
        finally:
            tv.data_channel_down = False
        wait_for(lambda: (lambda s2: s2 if s2.get("connected") else None)(
            hub.call_ok("state.get", {"deviceId": tv_id})))
        check("session recovers after the outage", True)

        # ---- timeouts: a device that accepts TCP and never answers
        silent = socket.socket()
        silent.bind(("127.0.0.1", 0))
        silent.listen(2)
        silent_port = silent.getsockname()[1]
        silent_hub = None
        try:
            silent_hub = Hub(worker, os.path.join(tmp, "vault2"),
                             os.path.join(tmp, "worker2.log"), silent_port)
            silent_hub.call_ok("pair.start", {"host": "127.0.0.1", "name": "Silent"})
            st = wait_for(lambda: (lambda r: r if r.get("state") == "failed" else None)(
                silent_hub.call_ok("pair.status", {})), timeout=25)
            check("silent device times out with a plain error",
                  "did not answer" in st.get("error", "") or "stopped" in st.get("error", ""),
                  json.dumps(st))
            check("worker stays responsive after the timeout",
                  silent_hub.request("health", {}, timeout=3).get("result", {}).get("ready") is True)
        finally:
            silent.close()
            if silent_hub:
                silent_hub.stop_proc()

        # ---- a quiet TV and reconnect waits (bug 3), the client-named app (bug 8)
        check_quiet_tv(worker, tmp)
        check_client_app_kept(worker, tmp)

        # ---- pairing without blocking the worker (bugs 1, 7) and a zero-lead A (bug 4)
        check_zero_lead_pairing(worker, tmp)
        slow = build_slow_worker(tmp)
        if slow:
            check_requests_during_pairing(worker, slow, tmp)
        else:
            print("skip requests during pairing: BearSSL 0.6 not found (set BEARSSL)")

        # ---- malformed / oversized frames (unit-level coverage)
        out = subprocess.run([sys.executable, str(HERE / "proto_test_runner.py")],
                             capture_output=True, text=True)
        check("protocol unit suite", out.returncode == 0, out.stdout[-400:] + out.stderr[-400:])
    finally:
        hub.stop_proc()
        tv.close()
    print(f"{PASSED} passed, {len(FAILED)} failed")
    if FAILED:
        print("failures: " + ", ".join(FAILED))
        print("worker log:")
        print(open(log_path, errors="replace").read()[-4000:])
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())