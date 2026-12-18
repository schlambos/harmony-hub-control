"""A stand-in for plugin-service, for running a plugin worker on a host.

The real supervisor (payload/source/plugins/supervisor.c) starts the worker in a jail,
speaks the fd-3 protocol to it and brokers its vault, ARP and Wake-on-LAN calls. This does
the same things for an offline test on any host, with a directory for the vault and a list
that records the Wake-on-LAN requests (so nothing is ever sent on a network).

Tests drive it through `request(method, params)` (the fd-3 protocol) directly.

`WorkerHub.call(path, body)` takes the old daemons' HTTP paths (/cmd, /status, /discover,
/save, /pair/start, /pair/status, /pair/finish, /pair/cancel, /inputs, /try, /refresh,
/rename, /forget) and returns the JSON that codex_webui's /api/androidtv/* and /api/webos/*
routes return, translating through the same RPC methods routes_tv_lan.c uses.

One class serves every plugin's tests; what differs per plugin is an argument:
  extra_args       appended to the worker's command line
  verbose=False    leaves out the worker's -v
  vault_key        the vault record vault_text() reads when it is given no key
  ready_timeout    seconds start() waits for the worker to report ready
  request_timeout  seconds request() waits when it is given no timeout
Any other keyword is one of the worker's test switches: remote_port=4100 becomes
`--remote-port 4100` (and is left out when it is 0).
"""
from __future__ import annotations

import base64
import json
import os
import socket
import struct
import subprocess
import threading
import time


class HubError(Exception):
    pass


def recv_exact(sock: socket.socket, size: int) -> bytes | None:
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            return None
        data += chunk
    return data


class WorkerHub:
    def __init__(self, worker: str, vault_dir: str, log_path: str | None = None,
                 health_interval: float = 0.4, *, extra_args=(), verbose: bool = True,
                 vault_key: str = "tvs.tsv", ready_timeout: float = 8,
                 request_timeout: float = 8.0, **switches: int) -> None:
        self.worker = worker
        self.worker_args = (["-v"] if verbose else []) + list(extra_args)
        for name, value in switches.items():
            if value:
                self.worker_args += ["--" + name.replace("_", "-"), str(value)]
        self.vault_dir = vault_dir
        self.vault_key = vault_key
        self.log_path = log_path
        self.health_interval = health_interval
        self.ready_timeout = ready_timeout
        self.request_timeout = request_timeout
        self.proc: subprocess.Popen | None = None
        self.sock: socket.socket | None = None
        self.wol: list[str] = []
        self.arp: dict[str, str] = {}
        self.events: list[dict] = []
        self.brokered: list[str] = []
        self.fail_vault_set = 0          # fail this many vault.set calls with storage_error
        self.vault_get_error = 0         # fail this many vault.get calls
        self.ready = False
        self.minor = None
        self._lock = threading.Lock()
        self._pending: dict[int, dict] = {}
        self._next_id = 0
        self._stop = threading.Event()
        self._threads: list[threading.Thread] = []
        os.makedirs(vault_dir, mode=0o700, exist_ok=True)

    # -- lifecycle ---------------------------------------------------------------

    def start(self) -> None:
        parent, child = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        child_fd = child.fileno()
        log = open(self.log_path, "ab") if self.log_path else subprocess.DEVNULL

        # The worker expects its channel on fd 3. subprocess closes every other
        # descriptor after any preexec hook, so let the shell do the dup.
        self.proc = subprocess.Popen(
            ["/bin/sh", "-c", f'exec "$0" "$@" 3<&{child_fd}', self.worker] + self.worker_args,
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=log,
            pass_fds=(child_fd,), close_fds=True)
        child.close()
        self.sock = parent
        self.ready = False
        self._stop.clear()
        self._pending.clear()
        reader = threading.Thread(target=self._read_loop, args=(parent,), daemon=True)
        reader.start()
        entropy = os.urandom(32).hex()
        reply = self.request("hello", {"major": 1, "minMinor": 0, "maxMinor": 1, "entropy": entropy})
        if "result" not in reply:
            raise HubError(f"hello refused: {reply}")
        self.minor = reply["result"]["minor"]
        health = threading.Thread(target=self._health_loop, args=(parent,), daemon=True)
        health.start()
        self._threads = [reader, health]
        deadline = time.time() + self.ready_timeout
        while not self.ready and time.time() < deadline:
            time.sleep(0.02)
        if not self.ready:
            raise HubError("worker never became ready")

    def stop(self, graceful: bool = True) -> None:
        if self.proc is None:
            return
        if graceful and self.proc.poll() is None:
            try:
                self.request("stop", {}, timeout=1.0)
            except HubError:
                pass
        self._stop.set()
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass
        try:
            self.proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.proc = None
        self.sock = None
        for t in self._threads:
            t.join(timeout=1)

    def restart(self) -> None:
        self.stop()
        self.start()

    def alive(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    # -- framing -----------------------------------------------------------------

    def _send(self, obj: dict) -> None:
        raw = json.dumps(obj, separators=(",", ":")).encode()
        assert self.sock is not None
        with self._lock:
            self.sock.sendall(struct.pack(">I", len(raw)) + raw)

    def _read_loop(self, sock: socket.socket) -> None:
        while not self._stop.is_set():
            try:
                header = recv_exact(sock, 4)
                if header is None:
                    return
                size = struct.unpack(">I", header)[0]
                body = recv_exact(sock, size)
                if body is None:
                    return
            except OSError:
                return
            msg = json.loads(body)
            if "method" in msg:
                try:
                    self._broker(msg)
                except (OSError, AttributeError):
                    return  # the test is stopping the worker: nobody is left to answer
            elif "event" in msg:
                self.events.append(msg)
            elif "id" in msg:
                slot = self._pending.get(msg["id"])
                if slot is not None:
                    slot["reply"] = msg
                    slot["event"].set()

    def _health_loop(self, sock: socket.socket) -> None:
        while not self._stop.is_set():
            try:
                reply = self.request("health", {}, timeout=1.0)
                self.ready = bool(reply.get("result", {}).get("ready"))
            except HubError:
                self.ready = False
            self._stop.wait(self.health_interval)

    def request(self, method: str, params: dict, timeout: float | None = None) -> dict:
        if timeout is None:
            timeout = self.request_timeout
        with self._lock:
            self._next_id += 1
            rid = self._next_id
        slot = {"event": threading.Event(), "reply": None}
        self._pending[rid] = slot
        try:
            self._send({"id": rid, "method": method, "params": params})
        except (OSError, AssertionError) as exc:
            self._pending.pop(rid, None)
            raise HubError(f"{method}: {exc}") from exc
        if not slot["event"].wait(timeout):
            self._pending.pop(rid, None)
            raise HubError(f"{method}: no reply within {timeout}s")
        self._pending.pop(rid, None)
        return slot["reply"]

    # -- brokered calls (what the supervisor does for the worker) ------------------

    def _vault_path(self, key: str) -> str:
        assert "/" not in key and ".." not in key
        return os.path.join(self.vault_dir, key)

    def _broker(self, msg: dict) -> None:
        method, params, rid = msg["method"], msg.get("params", {}), msg["id"]
        self.brokered.append(method)
        if method == "vault.get":
            if self.vault_get_error > 0:
                self.vault_get_error -= 1
                return self._send({"id": rid, "error": {"code": "storage_error"}})
            path = self._vault_path(params["key"])
            if not os.path.exists(path):
                return self._send({"id": rid, "result": {"found": False}})
            with open(path, "rb") as f:
                data = base64.b64encode(f.read()).decode()
            return self._send({"id": rid, "result": {"found": True, "encoding": "base64", "data": data}})
        if method == "vault.set":
            if self.fail_vault_set > 0:
                self.fail_vault_set -= 1
                return self._send({"id": rid, "error": {"code": "storage_error"}})
            path = self._vault_path(params["key"])
            raw = base64.b64decode(params["data"]) if params.get("encoding") == "base64" \
                else params["data"].encode()
            tmp = path + ".tmp"
            fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(fd, "wb") as f:
                f.write(raw)
            os.replace(tmp, path)
            return self._send({"id": rid, "result": {"ok": True}})
        if method == "vault.delete":
            path = self._vault_path(params["key"])
            if os.path.exists(path):
                os.unlink(path)
            return self._send({"id": rid, "result": {"ok": True}})
        if method == "system.wol":
            self.wol.append(params["mac"])
            return self._send({"id": rid, "result": {"ok": True, "sent": 1}})
        if method == "system.arp":
            mac = self.arp.get(params["ip"])
            result = {"found": True, "mac": mac} if mac else {"found": False}
            return self._send({"id": rid, "result": result})
        self._send({"id": rid, "error": {"code": "unsupported_method"}})

    # -- the legacy HTTP surface as codex_webui's /api/androidtv/* and /api/webos/* routes return it --

    @staticmethod
    def _legacy(reply: dict) -> dict:
        if "result" in reply:
            return {"ok": True, **reply["result"]}
        err = reply.get("error", {})
        return {"ok": False, "error": err.get("message") or err.get("code", "failed")}

    def call(self, path: str, body: dict | None = None) -> dict:
        body = body or {}
        if path == "/cmd":
            reply = self.request("send", {"deviceId": body.get("device", ""), "commandId": body.get("command", ""),
                                          "phase": body.get("phase", "fire"), "deadlineMs": 1500, "configuration": {}})
            if "result" in reply:
                return {"ok": True}
            return self._legacy(reply)
        if path == "/status":
            return self._legacy(self.request("state.get", {}))
        if path == "/discover":
            return self._legacy(self.request("discover.start", {}))
        if path == "/save":
            return self._legacy(self.request("settings.apply", body))
        if path == "/pair/start":
            return self._legacy(self.request("pair.start", body))
        if path == "/pair/status":
            return self._legacy(self.request("pair.status", {}))
        if path == "/pair/finish":
            return self._legacy(self.request("pair.submit", {"code": body.get("code", "")}))
        if path == "/pair/cancel":
            return self._legacy(self.request("pair.cancel", {}))
        if path == "/refresh":
            return self._legacy(self.request("action", {"action": "refresh_choices", "deviceId": body.get("id", "")}))
        if path == "/rename":
            return self._legacy(self.request("settings.apply", {"deviceId": body.get("id", ""),
                                                                "name": body.get("name", "")}))
        if path == "/forget":
            return self._legacy(self.request("unpair", {"deviceId": body.get("id", "")}))
        if path == "/try":
            params = dict(body)
            params["action"] = "try_input"
            params["deviceId"] = params.pop("device", "")
            return self._legacy(self.request("action", params))
        if path == "/inputs":
            if body.get("profile") is None:
                return self._legacy(self.request("settings.get", {"deviceId": body.get("device", "")}))
            return self._legacy(self.request("settings.apply", {"deviceId": body.get("device", ""),
                                                                "profile": body.get("profile", "")}))
        raise HubError(f"unknown path {path}")

    def vault_bytes(self, key: str) -> bytes | None:
        path = self._vault_path(key)
        if not os.path.exists(path):
            return None
        with open(path, "rb") as f:
            return f.read()

    def vault_text(self, key: str | None = None) -> str | None:
        raw = self.vault_bytes(self.vault_key if key is None else key)
        return None if raw is None else raw.decode("utf-8", "replace")
