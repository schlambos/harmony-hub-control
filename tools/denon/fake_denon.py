#!/usr/bin/env python3
"""Fake Denon/Marantz receiver and HEOS player for the worker tests.

Three loops on 127.0.0.1 ephemeral ports (the worker test passes them as
--telnet-port/--http-port/--heos-port):
  * telnet: the TCP 23 line protocol, CR-terminated;
  * HTTP:   /goform/Deviceinfo.xml and the MainZone status page;
  * HEOS:   the TCP 1255 heos:// CLI, newline JSON.

Only protocol facts are modelled here (command names, reply shapes); no
receiver code. State is inspectable from the test via attributes.
"""
from __future__ import annotations

import json
import socket
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def _free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class _TelnetServer(threading.Thread):
    def __init__(self, fake: "FakeDenon"):
        super().__init__(daemon=True)
        self.fake = fake
        self.sock = None
        self.ok = False

    def listen(self):
        if self.fake.telnet_down:
            return
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind(("127.0.0.1", self.fake.telnet_port))
        s.listen(8)
        s.settimeout(0.5)
        self.sock = s
        self.ok = True

    def stop_listening(self):
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        self.ok = False

    def run(self):
        self.listen()
        while True:
            if self.sock is None:
                import time
                time.sleep(0.2)
                if not self.fake.telnet_down:
                    self.listen()
                continue
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                self.stop_listening()
                continue
            threading.Thread(target=self._handle, args=(conn,), daemon=True).start()

    def _handle(self, conn: socket.socket):
        f = self.fake
        buf = b""
        try:
            conn.settimeout(5)
            while True:
                try:
                    data = conn.recv(4096)
                except OSError:
                    return
                if not data:
                    return
                buf += data
                while b"\r" in buf or b"\n" in buf:
                    idx = min([i for i in (buf.find(b"\r"), buf.find(b"\n")) if i >= 0])
                    line = buf[:idx].decode(errors="replace").strip()
                    buf = buf[idx + 1:]
                    if line:
                        f.telnet_commands.append(line)
                        for reply in f.handle_telnet(line):
                            conn.sendall(reply.encode() + b"\r\n")
        except OSError:
            return
        finally:
            try:
                conn.close()
            except OSError:
                pass


class _HeosServer(threading.Thread):
    def __init__(self, fake: "FakeDenon"):
        super().__init__(daemon=True)
        self.fake = fake

    def run(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind(("127.0.0.1", self.fake.heos_port))
        s.listen(8)
        s.settimeout(0.5)
        self.fake._heos_sock = s
        while True:
            try:
                conn, _ = s.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            threading.Thread(target=self._handle, args=(conn,), daemon=True).start()

    def _handle(self, conn: socket.socket):
        f = self.fake
        buf = b""
        try:
            conn.settimeout(5)
            while True:
                try:
                    data = conn.recv(4096)
                except OSError:
                    return
                if not data:
                    return
                buf += data
                while b"\n" in buf:
                    idx = buf.find(b"\n")
                    line = buf[:idx].decode(errors="replace").strip()
                    buf = buf[idx + 1:]
                    if line:
                        f.heos_commands.append(line)
                        replies = f.handle_heos(line)
                        for reply in replies:
                            conn.sendall(reply.encode() + b"\n")
        except OSError:
            return
        finally:
            try:
                conn.close()
            except OSError:
                pass


class FakeDenon:
    def __init__(self, telnet_port=None, http_port=None, heos_port=None):
        self.telnet_port = telnet_port if telnet_port is not None else _free_port()
        self.http_port = http_port if http_port is not None else _free_port()
        self.heos_port = heos_port if heos_port is not None else _free_port()
        self.host = "127.0.0.1"
        # AVR state
        self.power = "ON"
        self.input = "HDMI1"
        self.volume = 46.0  # MV steps (dB = steps - 80)
        self.muted = False
        self.soundmode = "DIRECT"
        self.zone2 = False
        self.zone3 = False
        self.z2muted = False
        self.z3muted = False
        self.silent = False       # accept telnet, never answer
        self.garbage = False      # telnet answers nonsense
        self.http_down = False
        self.telnet_down = False  # listener closed: connection refused
        self.telnet_commands: list[str] = []
        # HEOS state
        self.heos_pid = "123456789"
        self.heos_name = "Living Room"
        self.heos_model = "HEOS 7"
        self.playstate = "stop"
        self.heos_volume = 20
        self.heos_muted = False
        self.signed_in = True
        self.send_event_first = False
        self.heos_commands: list[str] = []
        self._lock = threading.Lock()
        self._httpd = None
        self._telnet = _TelnetServer(self)
        self._heos = _HeosServer(self)
        self._heos_sock = None

    # -- lifecycle ---------------------------------------------------------
    def start(self):
        fake = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                if fake.http_down:
                    self.send_response(500)
                    self.end_headers()
                    return
                path = self.path.split("?")[0]
                if path.endswith("Deviceinfo.xml"):
                    body = fake.deviceinfo_xml()
                elif "formMainZone" in path:
                    body = fake.status_xml()
                else:
                    self.send_response(404)
                    self.end_headers()
                    return
                raw = body.encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/xml")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

        self._httpd = ThreadingHTTPServer(("127.0.0.1", self.http_port), Handler)
        threading.Thread(target=self._httpd.serve_forever, daemon=True).start()
        self._telnet.start()
        self._heos.start()

    def stop(self):
        if self._httpd is not None:
            self._httpd.shutdown()
        self.set_telnet_down(True)

    def set_telnet_down(self, down: bool):
        self.telnet_down = down
        if down:
            self._telnet.stop_listening()
            # new connects must be refused, so keep no listener at all
            if self._telnet.sock is not None:
                self._telnet.stop_listening()

    def clear_commands(self):
        with self._lock:
            self.telnet_commands.clear()
            self.heos_commands.clear()

    # -- HTTP payloads -------------------------------------------------------
    def deviceinfo_xml(self) -> str:
        sources = "".join(
            f"<Source><FuncName>{code}</FuncName><DefaultName>{name}</DefaultName></Source>"
            for code, name in [
                ("HDMI1", "HDMI 1"), ("HDMI2", "HDMI 2"), ("HDMI3", "HDMI 3"),
                ("SAT/CBL", "CBL/SAT"), ("BD", "Blu-ray"), ("TV", "TV AUDIO"),
                ("TUNER", "Tuner"), ("NET", "NETWORK"), ("USB/IPOD", "iPod/USB"),
                ("CD", "CD"),
            ]
        )
        return (
            '<?xml version="1.0" encoding="utf-8" ?>\n<Device_Info>\n'
            "<ModelName>AVR-X3800H</ModelName>\n<ManualModelName>AVR-X3800H</ManualModelName>\n"
            "<MacAddress>001122334455</MacAddress>\n"
            f"<InputSource>{sources}</InputSource>\n<InputSource>{sources}</InputSource>\n"
            "</Device_Info>\n"
        )

    def status_xml(self) -> str:
        # Parallel lists: funcs / renames (HDMI 1 renamed, Blu-ray deleted) / use flags.
        funcs = ["HDMI 1", "HDMI 2", "HDMI 3", "CBL/SAT", "Blu-ray", "TV AUDIO",
                 "Tuner", "NETWORK", "iPod/USB", "CD"]
        renames = ["Apple TV", "HDMI 2", "HDMI 3", "CBL/SAT", "Blu-ray", "TV AUDIO",
                   "Tuner", "NETWORK", "iPod/USB", "CD"]
        deletes = ["USE"] * 4 + ["DEL"] + ["USE"] * 5
        def vals(items, nested=False):
            if nested:
                return "".join(f"<value><value>{v}</value></value>" for v in items)
            return "".join(f"<value>{v}</value>" for v in items)
        return (
            '<?xml version="1.0" encoding="utf-8" ?>\n<item>\n'
            f"<InputFuncList>{vals(funcs)}</InputFuncList>\n"
            f"<RenameSource>{vals(renames, nested=True)}</RenameSource>\n"
            f"<SourceDelete>{vals(deletes)}</SourceDelete>\n"
            "<Model><value>AVR-X3800H</value></Model>\n</item>\n"
        )

    # -- telnet --------------------------------------------------------------
    def _mv(self, v: float) -> str:
        if v == int(v):
            return f"MV{int(v):02d}"
        return f"MV{int(v * 10):03d}"

    def handle_telnet(self, cmd: str) -> list[str]:
        with self._lock:
            if self.silent:
                return []
            if self.garbage:
                return ["XYZNOTARECEIVER"]
            if cmd in ("PW?", "ZM?"):
                return ["PWON" if self.power == "ON" else "PWSTANDBY"]
            if cmd == "PWON":
                self.power = "ON"
                return ["PWON"]
            if cmd == "PWSTANDBY":
                self.power = "STANDBY"
                return ["PWSTANDBY"]
            if cmd == "ZMON":
                self.power = "ON"
                return ["ZMON"]
            if cmd == "ZMOFF":
                self.power = "STANDBY"
                return ["ZMOFF"]
            if cmd == "SI?":
                return [f"SI{self.input}"]
            if cmd.startswith("SI") and len(cmd) > 2:
                self.input = cmd[2:]
                return [f"SI{self.input}"]
            if cmd == "MV?":
                return [self._mv(self.volume)]
            if cmd == "MVUP":
                self.volume = min(98.0, self.volume + 1)
                return [self._mv(self.volume)]
            if cmd == "MVDOWN":
                self.volume = max(0.0, self.volume - 1)
                return [self._mv(self.volume)]
            if cmd.startswith("MV") and cmd[2:].isdigit():
                v = int(cmd[2:])
                self.volume = float(v) if v <= 98 else v / 10.0
                return [self._mv(self.volume)]
            if cmd == "MU?":
                return ["MUON" if self.muted else "MUOFF"]
            if cmd == "MUON":
                self.muted = True
                return ["MUON"]
            if cmd == "MUOFF":
                self.muted = False
                return ["MUOFF"]
            if cmd == "MS?":
                return [f"MS{self.soundmode}"]
            if cmd.startswith("MS") and len(cmd) > 2:
                self.soundmode = cmd[2:]
                return [f"MS{self.soundmode}"]
            if cmd in ("Z2?",):
                return ["Z2ON" if self.zone2 else "Z2OFF"]
            if cmd == "Z2ON":
                self.zone2 = True
                return ["Z2ON"]
            if cmd == "Z2OFF":
                self.zone2 = False
                return ["Z2OFF"]
            if cmd == "Z3?":
                return ["Z3ON" if self.zone3 else "Z3OFF"]
            if cmd == "Z3ON":
                self.zone3 = True
                return ["Z3ON"]
            if cmd == "Z3OFF":
                self.zone3 = False
                return ["Z3OFF"]
            if cmd == "Z2MU?":
                return ["Z2MUON" if self.z2muted else "Z2MUOFF"]
            if cmd == "Z2MUON":
                self.z2muted = True
                return ["Z2MUON"]
            if cmd == "Z2MUOFF":
                self.z2muted = False
                return ["Z2MUOFF"]
            if cmd == "Z3MU?":
                return ["Z3MUON" if self.z3muted else "Z3MUOFF"]
            if cmd == "Z3MUON":
                self.z3muted = True
                return ["Z3MUON"]
            if cmd == "Z3MUOFF":
                self.z3muted = False
                return ["Z3MUOFF"]
            if cmd in ("Z2UP", "Z2DOWN", "Z3UP", "Z3DOWN"):
                return [cmd[:2] + "50"]
            if cmd.startswith("Z2") and len(cmd) > 2:
                return [cmd]
            if cmd.startswith("Z3") and len(cmd) > 2:
                return [cmd]
            return []

    # -- HEOS ------------------------------------------------------------------
    def _heos_reply(self, command: str, payload, ok: bool = True) -> str:
        return json.dumps({
            "heos": {"command": command, "result": "success" if ok else "fail"},
            "payload": payload,
        }, separators=(",", ":"))

    def handle_heos(self, line: str) -> list[str]:
        with self._lock:
            out: list[str] = []
            cmd = line[len("heos://"):] if line.startswith("heos://") else line
            path, _, query = cmd.partition("?")
            params = {}
            for kv in query.split("&"):
                if "=" in kv:
                    k, v = kv.split("=", 1)
                    params[k] = v
            if self.send_event_first:
                out.append(json.dumps({
                    "heos": {"command": "player/state_changed", "result": "success",
                             "pid": int(self.heos_pid)},
                    "payload": {"pid": int(self.heos_pid), "state": self.playstate},
                }, separators=(",", ":")))
            if path == "player/get_players":
                out.append(self._heos_reply(path, [{
                    "name": self.heos_name, "pid": int(self.heos_pid),
                    "mid": "HEOS7MODEL", "model": self.heos_model,
                }]))
            elif path == "player/get_play_state":
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0)), "state": self.playstate}))
            elif path == "player/get_volume":
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0)), "level": self.heos_volume}))
            elif path == "player/get_mute":
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0)), "state": "on" if self.heos_muted else "off"}))
            elif path == "player/get_now_playing_media":
                out.append(self._heos_reply(path, {"song": "Blue in Green", "artist": "Miles Davis", "album": "Kind of Blue"}))
            elif path == "player/set_play_state":
                self.playstate = params.get("state", self.playstate)
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0)), "state": self.playstate}))
            elif path == "player/play_pause":
                self.playstate = "pause" if self.playstate == "play" else "play"
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0)), "state": self.playstate}))
            elif path in ("player/play_next", "player/play_previous"):
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0))}))
            elif path in ("player/volume_up", "player/volume_down"):
                step = int(params.get("step", "1") or "1")
                self.heos_volume = max(0, min(100, self.heos_volume + (step if "up" in path else -step)))
                out.append(self._heos_reply("player/set_volume", {"pid": int(params.get("pid", 0)), "level": self.heos_volume}))
            elif path == "player/set_mute":
                st = params.get("state", "toggle")
                if st == "toggle":
                    self.heos_muted = not self.heos_muted
                else:
                    self.heos_muted = st == "on"
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0)), "state": "on" if self.heos_muted else "off"}))
            elif path == "player/play_preset":
                self.playstate = "play"
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0)), "preset": int(params.get("preset", "1"))}))
            elif path == "browse/get_music_sources":
                out.append(self._heos_reply(path, [
                    {"name": "HEOS Music", "sid": "sid-music"},
                    {"name": "Favorites", "sid": "sid-fav"},
                ]))
            elif path == "browse/browse":
                if not self.signed_in:
                    out.append(json.dumps({"heos": {"command": path, "result": "fail", "eid": "8"},
                                           "payload": {}}, separators=(",", ":")))
                else:
                    out.append(self._heos_reply(path, [
                        {"name": "Radio Paradise", "mid": "mid-radio-paradise", "type": "station"},
                        {"name": "Jazz FM", "mid": "mid-jazz-fm", "type": "station"},
                    ]))
            elif path == "browse/play_stream":
                self.playstate = "play"
                out.append(self._heos_reply(path, {"pid": int(params.get("pid", 0)), "mid": params.get("mid", "")}))
            else:
                out.append(self._heos_reply(path, {}, ok=False))
            return out

    def heos_cmds(self, needle: str) -> list[str]:
        with self._lock:
            return [c for c in self.heos_commands if needle in c]
