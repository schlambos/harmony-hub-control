#!/usr/bin/env python3
"""A stand-in for plugin-service, for running the Enigma2 worker on a host.

The real supervisor (payload/source/plugins/supervisor.c) starts the worker
in a jail, speaks the fd-3 protocol to it and brokers its vault calls. This
does the same things for an offline test on any host, with a directory for
the vault. Tests drive it through `request(method, params)` directly.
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


def _recv_exact(sock: socket.socket, size: int) -> bytes | None:
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            return None
        data += chunk
    return data


class WorkerHub:
    def __init__(self, worker: str, vault_dir: str, log_path: str | None = None,
                 health_interval: float = 0.4, extra_args: list[str] | None = None) -> None:
        self.worker = worker
        self.vault_dir = vault_dir
        self.log_path = log_path
        self.health_interval = health_interval
        self.extra_args = extra_args or []
        self.proc: subprocess.Popen | None = None
        self.sock: socket.socket | None = None
        self.events: list[dict] = []
        self.brokered: list[str] = []
        self.fail_vault_set = 0
        self.ready = False
        self.minor = None
        self._lock = threading.Lock()
        self._pending: dict[int, dict] = {}
        self._next_id = 0
        self._stop = threading.Event()
        self._threads: list[threading.Thread] = []
        os.makedirs(vault_dir, mode=0o700, exist_ok=True)

    def start(self) -> None:
        parent, child = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        child_fd = child.fileno()
        log = open(self.log_path, "ab") if self.log_path else subprocess.DEVNULL
        self.proc = subprocess.Popen(
            ["/bin/sh", "-c", f'exec "$0" "$@" 3<&{child_fd}', self.worker, "-v"] + list(self.extra_args),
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
        deadline = time.time() + 8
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

    def _send(self, obj: dict) -> None:
        raw = json.dumps(obj, separators=(",", ":")).encode()
        assert self.sock is not None
        with self._lock:
            self.sock.sendall(struct.pack(">I", len(raw)) + raw)

    def _read_loop(self, sock: socket.socket) -> None:
        while not self._stop.is_set():
            try:
                header = _recv_exact(sock, 4)
                if header is None:
                    return
                size = struct.unpack(">I", header)[0]
                body = _recv_exact(sock, size)
                if body is None:
                    return
            except OSError:
                return
            msg = json.loads(body)
            if "method" in msg:
                try:
                    self._broker(msg)
                except (OSError, AttributeError):
                    return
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

    def request(self, method: str, params: dict, timeout: float = 8.0) -> dict:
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

    def _vault_path(self, key: str) -> str:
        assert "/" not in key and ".." not in key
        return os.path.join(self.vault_dir, key)

    def _broker(self, msg: dict) -> None:
        method, params, rid = msg["method"], msg.get("params", {}), msg["id"]
        self.brokered.append(method)
        if method == "vault.get":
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
        if method == "vault.list":
            prefix = params.get("prefix", "")
            keys = sorted(k for k in os.listdir(self.vault_dir) if k.startswith(prefix))
            return self._send({"id": rid, "result": {"keys": keys}})
        self._send({"id": rid, "error": {"code": "unsupported_method"}})

    def vault_bytes(self, key: str) -> bytes | None:
        path = self._vault_path(key)
        if not os.path.exists(path):
            return None
        with open(path, "rb") as f:
            return f.read()

    def vault_text(self, key: str = "boxes.tsv") -> str | None:
        raw = self.vault_bytes(key)
        return None if raw is None else raw.decode("utf-8", "replace")
