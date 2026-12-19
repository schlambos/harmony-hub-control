#!/usr/bin/env python3
"""Hub-less remotes, Phase 0/1: stock-HID probe and backup CLI.

Read-only. This tool never writes to a remote: it opens files for read
only, and has no write, sync, provision, unpair or reboot command.

The stock route is LTCP over 64-byte USB HID reports (VID 046D, PID C12B),
using the generic filesystem handler through the corrected paths under
``/proc/../data/...``. The ``/proc/data/...`` spelling does not exist on the
remote; the handler passes the caller's full path to the filesystem, so the
``..`` form is the one that resolves.

Safety gates, from the hub-less triage:

- Small reads only. Every read has a hard byte cap and a timeout. A file
  larger than the cap is refused, never bulk-read: the handler loads the
  whole file when it is opened, and a 363 KB HID read on the 950 was
  followed by a ``hal`` crash and a watchdog reboot.
- No mid-file resume is promised, for the same reason. Backup checkpoints
  per file and retries the whole file on the next run.
- Plain errors. A silent remote is reported as asleep, a refused path as
  refused; wake the remote by tapping its screen and run the command again.

An ``ssh`` transport is included for validation on a rooted remote only.
It runs ``cat`` and ``ls`` over the existing read-only SSH login and is not
stock-HID proof. Provision account and remote IDs are never printed and
never copied into the manifest; the manifest holds sizes and hashes only.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.util
import hashlib
import json
import shlex
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

if sys.version_info < (3, 10):
    raise SystemExit("Python 3.10 or newer is required.")

VID = 0x046D
PID = 0xC12B

SYSINFO_PATH = "/sys/sysinfo"
POWERSTATE_PATH = "/tde/powerstate"
RESOURCES_DIR = "/proc/../data/resources"
INDEX_PATH = RESOURCES_DIR + "/index.json"
LUADRAWS_DIR = "/proc/../data/luadraws"
PROVISION_PATH = "/proc/../data/luaworks/provision/preferences"
OFFLINE_QUEUE_PATH = "/proc/../data/luaworks/eventqueue/offlineQueue"
STATEDIGEST_PATH = "/proc/../data/luaworks/tasks/harmonywebservices/core/statedigest"
HUBSYSINFO_PATH = "/proc/../data/luaworks/tasks/harmonywebservices/main/hubsysinfo.json"
SYNC_COUNTER_PATH = "/proc/../data/loggly/SyncCounter.json"

# Probe reads are small on purpose: the 950 index.json is about 3.4 KB and a
# directory listing is under 1 KB. 16 KB leaves headroom and still refuses
# anything bulk-sized.
PROBE_READ_CAP = 16384
# Backup refuses any single file over this size rather than bulk-reading it.
# The 950 DeviceList (about 170 KB) and MapList (about 290 KB) therefore
# land in the manifest as too_large and the backup reports incomplete until
# a bounded large-read test passes. Small files back up normally.
BACKUP_READ_CAP = 65536

MODELS = {99: "Touch", 100: "Ultimate", 102: "Ultimate One", 111: "Elite", 112: "950"}

ASLEEP_MESSAGE = (
    "the remote did not answer; it may be asleep. "
    "Tap its screen to wake it, then run the command again."
)


class HublessError(Exception):
    """A plain, user-facing failure."""


class RefusedError(HublessError):
    """The remote refused the open, or the path does not exist."""


class MissingError(RefusedError):
    """The path does not exist on the remote."""


class TooLargeError(HublessError):
    """The file is larger than the read cap and was not read."""

    def __init__(self, path, size, cap):
        super().__init__(
            "%s is %d bytes, over the %d byte read cap; it was not read" % (path, size, cap)
        )
        self.path = path
        self.size = size
        self.cap = cap


class AsleepError(HublessError):
    """The remote did not answer in time."""


# ---- LTCP wire codec (64-byte HID framing) -------------------------------
# Parameter and packet shapes follow the remote hal primary/secondary
# packet parsers: a 0xFF primary header, typed parameters, then secondary
# data packets of at most 60 payload bytes in framed HID mode.

OP_PING, OP_OPEN, OP_SEEK, OP_WRITE, OP_READ, OP_FLUSH, OP_DEVCTL, OP_CLOSE, OP_COMMAND, OP_NOTIFY = range(10)
ERR_NAMES = {
    0: "General", 1: "SequenceMismatch", 2: "Busy", 3: "BadVersion",
    4: "UnknownHandle", 5: "UnknownAction", 6: "AlreadyAborted",
    7: "NoMoreData", 8: "InvalidAddress", 9: "InvalidCommand",
    10: "BadDataLength", 11: "BadRegion", 12: "CheckSumMismatch",
    13: "TooManyFileOpen",
}


class NeedMore(Exception):
    pass


def _u8(value):
    return (1, int(value))


def _sstr(value):
    if isinstance(value, str):
        value = value.encode()
    return (0x80, value)


def _enc_param(param):
    kind, value = param
    if kind in (1, 2, 4):
        return bytes([kind]) + int(value).to_bytes(kind, "big")
    if kind == 0x80:
        return b"\x80" + value + b"\x00"
    if len(value) <= 63:
        return bytes([0x80 | len(value)]) + value
    return bytes([0xC0 | ((len(value) >> 8) & 0x3F), len(value) & 0xFF]) + value


def _enc_primary(cmd, mid, params):
    return b"\xff" + bytes([cmd, mid & 0x7F, len(params)]) + b"".join(
        _enc_param(param) for param in params
    )


def _enc_secondary(seq, chunk):
    if len(chunk) <= 63:
        return bytes([seq & 0xFF, 0x80 | len(chunk)]) + chunk
    return bytes([seq & 0xFF, 0xC0 | ((len(chunk) >> 8) & 0x3F), len(chunk) & 0xFF]) + chunk


def _dec_param(buf, pos):
    if pos >= len(buf):
        raise NeedMore
    head = buf[pos]
    pos += 1
    if head & 0x40:
        if pos >= len(buf):
            raise NeedMore
        size = ((head & 0x3F) << 8) | buf[pos]
        pos += 1
    else:
        size = head & 0x3F
    if size == 0 and (head & 0x80):
        end = buf.find(b"\x00", pos)
        if end < 0:
            raise NeedMore
        return buf[pos:end], end + 1
    if pos + size > len(buf):
        raise NeedMore
    data = bytes(buf[pos:pos + size])
    pos += size
    if not (head & 0x80) and size in (1, 2, 3, 4):
        return int.from_bytes(data, "big"), pos
    return data, pos


def _parse_primary(buf, pos=0):
    while pos < len(buf) and buf[pos] == 0:
        pos += 1
    if pos + 4 > len(buf):
        raise NeedMore
    if buf[pos] != 0xFF:
        raise ValueError("bad packet from the remote")
    cmd, mid, count = buf[pos + 1], buf[pos + 2], buf[pos + 3]
    pos += 4
    params = []
    for _ in range(count & 0x7F):
        value, pos = _dec_param(buf, pos)
        params.append(value)
    if count & 0x80:
        if pos >= len(buf):
            raise NeedMore
        pos += 1
    return {
        "cmd": cmd, "mid": mid & 0x7F, "error": mid == 0xFF,
        "eof": mid == 0xFE, "params": params,
    }, pos


def _parse_secondary(buf, pos=0):
    if pos >= len(buf):
        raise NeedMore
    seq = buf[pos]
    pos += 1
    value, pos = _dec_param(buf, pos)
    if isinstance(value, int):
        value = value.to_bytes(max(1, (value.bit_length() + 7) // 8), "big")
    return (seq, value), pos


class LtcpError(HublessError):
    def __init__(self, where, code):
        super().__init__(
            "%s: the remote answered with an error (%s)" % (where, ERR_NAMES.get(code, code))
        )
        self.code = code


class LtcpClient:
    """LTCP requests over a framed packet transport (HID). Read-only use."""

    CHUNK = 60

    def __init__(self, transport):
        self.t = transport
        self.mid = 0

    def _next_mid(self):
        mid = self.mid
        self.mid = 0 if self.mid >= 0x3F else self.mid + 1
        return mid

    def request(self, cmd, params, expect_secondaries=False):
        mid = self._next_mid()
        self.t.send_packet(_enc_primary(cmd, mid, params))
        resp = self.t.recv_primary()
        if resp["error"]:
            code = resp["params"][0] if resp["params"] and isinstance(resp["params"][0], int) else -1
            raise LtcpError("command %d" % cmd, code)
        data = b""
        if expect_secondaries:
            total = resp["params"][-1] if resp["params"] and isinstance(resp["params"][-1], int) else 1
            for _ in range(max(0, total - 1)):
                _seq, chunk = self.t.recv_secondary()
                data += chunk
            resp["data"] = data
        return resp

    def ping(self):
        mid = self._next_mid()
        self.t.send_packet(_enc_primary(OP_PING, mid, [_u8(1)]))
        self.t.recv_primary()
        return True

    def open(self, path, mode):
        if mode != "R":
            raise HublessError("this tool opens files for read only")
        resp = self.request(OP_OPEN, [_sstr(path), _sstr(mode)])
        handle = resp["params"][0]
        size = resp["params"][1] if len(resp["params"]) > 1 else 0
        return handle, size if isinstance(size, int) else 0

    def read(self, handle, packets):
        resp = self.request(OP_READ, [_u8(handle), _u8(packets)], expect_secondaries=True)
        return resp.get("data", b""), bool(resp.get("eof"))

    def close(self, handle):
        return self.request(OP_CLOSE, [_u8(handle)])


class HidTransport:
    """LTCP over USB HID through libhidapi. Every packet is one report."""

    FRAME = 64

    def __init__(self, vid=VID, pid=PID, timeout_ms=8000):
        lib = None
        candidates = [
            "/opt/homebrew/lib/libhidapi.dylib",
            "/usr/local/lib/libhidapi.dylib",
            ctypes.util.find_library("hidapi"),
            "libhidapi.dylib",
            "libhidapi.so",
        ]
        for candidate in candidates:
            if not candidate:
                continue
            try:
                lib = ctypes.CDLL(candidate)
                break
            except OSError:
                continue
        if lib is None:
            raise HublessError(
                "the HID library was not found. On macOS install hidapi, "
                "then run the command again."
            )
        self.lib = lib
        lib.hid_init.restype = ctypes.c_int
        lib.hid_open.argtypes = [ctypes.c_ushort, ctypes.c_ushort, ctypes.c_wchar_p]
        lib.hid_open.restype = ctypes.c_void_p
        lib.hid_write.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t]
        lib.hid_write.restype = ctypes.c_int
        lib.hid_read_timeout.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int,
        ]
        lib.hid_read_timeout.restype = ctypes.c_int
        lib.hid_close.argtypes = [ctypes.c_void_p]
        lib.hid_error.argtypes = [ctypes.c_void_p]
        lib.hid_error.restype = ctypes.c_wchar_p
        if lib.hid_init() != 0:
            raise HublessError("the HID library did not start")
        self.dev = lib.hid_open(vid, pid, None)
        if not self.dev:
            raise HublessError(
                "no Harmony remote was found over USB. Plug the remote in, "
                "wake it, then run the command again."
            )
        self.timeout_ms = timeout_ms

    def prime(self):
        # One all-zero report switches the connection to framed mode.
        written = self.lib.hid_write(self.dev, b"\x00" * (self.FRAME + 1), self.FRAME + 1)
        if written < 0:
            raise HublessError("writing to the remote over USB failed")

    def send_packet(self, packet):
        if len(packet) > self.FRAME:
            raise HublessError("an internal packet was too large for one USB report")
        frame = packet.ljust(self.FRAME, b"\x00")
        written = self.lib.hid_write(self.dev, b"\x00" + frame, self.FRAME + 1)
        if written < 0:
            raise HublessError("writing to the remote over USB failed")

    def _read_frame(self):
        buf = ctypes.create_string_buffer(self.FRAME)
        count = self.lib.hid_read_timeout(self.dev, buf, self.FRAME, self.timeout_ms)
        if count < 0:
            raise HublessError("reading from the remote over USB failed")
        if count == 0:
            raise TimeoutError("no USB answer within %d ms" % self.timeout_ms)
        return buf.raw[:count]

    def recv_primary(self):
        frame = self._read_frame()
        try:
            resp, _pos = _parse_primary(frame)
            return resp
        except Exception:
            raise HublessError("the remote sent a packet that could not be read") from None

    def recv_secondary(self):
        frame = self._read_frame()
        if frame and frame[0] == 0xFE:
            return (0xFE, b"")
        try:
            resp, _pos = _parse_secondary(frame)
            return resp
        except Exception:
            raise HublessError("the remote sent a packet that could not be read") from None

    def close(self):
        if self.dev:
            self.lib.hid_close(self.dev)
            self.dev = None


class HidFileTransport:
    """File-shaped adapter over LtcpClient, for RemoteClient."""

    def __init__(self, vid=VID, pid=PID, timeout_ms=8000):
        self.hid = HidTransport(vid=vid, pid=pid, timeout_ms=timeout_ms)
        self.hid.prime()
        self.client = LtcpClient(self.hid)

    def ping(self):
        try:
            return self.client.ping()
        except TimeoutError:
            raise AsleepError(ASLEEP_MESSAGE) from None

    def open(self, path, mode):
        try:
            return self.client.open(path, mode)
        except LtcpError as exc:
            raise RefusedError("the remote refused to open %s (%s)" % (path, exc)) from None
        except TimeoutError:
            raise AsleepError(ASLEEP_MESSAGE) from None

    def read(self, handle, packets):
        try:
            return self.client.read(handle, packets)
        except TimeoutError:
            raise AsleepError(ASLEEP_MESSAGE) from None

    def close(self, handle):
        try:
            self.client.close(handle)
        except Exception:
            pass

    def shutdown(self):
        self.hid.close()


class SshTransport:
    """Read-only SSH file transport for validation on a rooted remote.

    Runs only ``cat`` and ``ls``. HAL paths are mapped to the same files:
    ``/proc/../data/...`` becomes ``/data/...``; identity and power are
    derived from the remote's own settings and power files. This proves
    file shapes, sizes and hashes on that remote only; it is not stock-HID
    proof.
    """

    ALLOWED_PREFIXES = ("/proc/../data/", "/sys/sysinfo", "/tde/powerstate")
    POWER_FILE = "/sys/bus/i2c/devices/1-0048/tps6507x-juniper/powersource"

    def __init__(self, host="root@192.168.2.1", key=None, timeout_s=15):
        self.host = host
        self.key = key
        self.timeout_s = timeout_s
        self._handles = {}
        self._next_handle = 1

    def _run(self, remote_command):
        argv = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10"]
        if self.key:
            argv += ["-i", self.key]
        argv += [self.host, remote_command]
        try:
            done = subprocess.run(argv, capture_output=True, timeout=self.timeout_s)
        except subprocess.TimeoutExpired:
            raise TimeoutError("ssh did not answer") from None
        except OSError as exc:
            raise HublessError("ssh could not run: %s" % exc) from None
        if done.returncode != 0:
            raise RefusedError("the remote refused the read over ssh (exit %d)" % done.returncode)
        return done.stdout

    def _map(self, path):
        if path.startswith("/proc/../data/"):
            return "/data/" + path[len("/proc/../data/"):]
        return path

    def _fetch(self, path):
        if path == SYSINFO_PATH:
            settings = json.loads(self._run("cat /data/luadraws/settings.json"))
            digest = json.loads(
                self._run("cat /data/luaworks/tasks/harmonywebservices/core/statedigest")
            )
            skin = settings.get("SkinId")
            return json.dumps(
                {"skin": skin, "fw_ver": digest.get("hubSwVersion", "")}
            ).encode()
        if path == POWERSTATE_PATH:
            return self._run("cat " + shlex.quote(self.POWER_FILE))
        mapped = self._map(path)
        if ".." in mapped.split("/"):
            raise RefusedError("path not allowed: %s" % path)
        # A directory is listed one name per line, like the HID handler.
        listing = None
        try:
            listing = self._run("ls -1 " + shlex.quote(mapped))
            is_dir = True
        except RefusedError:
            is_dir = False
        if is_dir:
            # ls succeeds for files too; a single-line answer equal to the
            # path means a file. Compare entry count with cat fallback.
            names = [line for line in listing.decode("utf-8", "replace").splitlines() if line]
            if len(names) == 1 and names[0] == mapped:
                is_dir = False
            elif mapped.rstrip("/").count("/") >= 2 and names and "/" not in names[0]:
                # Heuristic kept simple: try cat; directories fail there.
                try:
                    return self._run("cat " + shlex.quote(mapped))
                except RefusedError:
                    return listing
            else:
                return listing
        return self._run("cat " + shlex.quote(mapped))

    def ping(self):
        self._run("true")
        return True

    def open(self, path, mode):
        if mode != "R":
            raise HublessError("this tool opens files for read only")
        if not any(path.startswith(prefix) for prefix in self.ALLOWED_PREFIXES):
            raise RefusedError("path not allowed: %s" % path)
        try:
            data = self._fetch(path)
        except TimeoutError:
            raise AsleepError(ASLEEP_MESSAGE) from None
        handle = self._next_handle
        self._next_handle += 1
        self._handles[handle] = [data, 0]
        return handle, len(data)

    def read(self, handle, packets):
        data, pos = self._handles[handle]
        want = max(1, packets) * 60
        chunk = data[pos:pos + want]
        self._handles[handle][1] = pos + len(chunk)
        return chunk, self._handles[handle][1] >= len(data)

    def close(self, handle):
        self._handles.pop(handle, None)

    def shutdown(self):
        pass


# ---- Remote file client ---------------------------------------------------

class RemoteClient:
    """Small capped reads over any file transport. Read-only."""

    def __init__(self, transport):
        self.transport = transport

    def ping(self):
        try:
            return self.transport.ping()
        except TimeoutError:
            raise AsleepError(ASLEEP_MESSAGE) from None

    def read_file(self, path, cap):
        """Read one whole file, refusing anything over the cap."""
        try:
            handle, size = self.transport.open(path, "R")
        except TimeoutError:
            raise AsleepError(ASLEEP_MESSAGE) from None
        try:
            if size > cap:
                raise TooLargeError(path, size, cap)
            data = b""
            while len(data) < size:
                try:
                    chunk, eof = self.transport.read(handle, 2)
                except TimeoutError:
                    raise AsleepError(ASLEEP_MESSAGE) from None
                if not chunk:
                    if eof:
                        break
                    raise AsleepError(ASLEEP_MESSAGE)
                data += chunk
                if eof:
                    break
            if len(data) != size:
                raise AsleepError(
                    "the read of %s stopped at %d of %d bytes; "
                    "the remote may have fallen asleep. %s"
                    % (path, len(data), size, ASLEEP_MESSAGE)
                )
            return data
        finally:
            try:
                self.transport.close(handle)
            except Exception:
                pass

    def list_dir(self, path, cap=PROBE_READ_CAP):
        raw = self.read_file(path, cap)
        names = []
        for line in raw.decode("utf-8", "replace").splitlines():
            name = line.strip()
            if name and name not in (".", ".."):
                names.append(name)
        return names


def _parse_json_object(raw):
    start = raw.find(b"{")
    end = raw.rfind(b"}")
    if start < 0 or end < start:
        raise HublessError("the remote sent data that was not the expected text")
    return json.loads(raw[start:end + 1].decode("utf-8", "replace"))


def _parse_skin(value):
    if isinstance(value, int):
        return value
    text = str(value).strip()
    try:
        return int(text, 0)
    except ValueError:
        raise HublessError("the remote reported an unknown model code") from None


def probe(client):
    """Small read-only probe. Raises HublessError with a plain message."""
    client.ping()
    sysinfo = _parse_json_object(client.read_file(SYSINFO_PATH, PROBE_READ_CAP))
    skin = _parse_skin(sysinfo.get("skin", 0))
    firmware = str(sysinfo.get("fw_ver", ""))
    power_raw = client.read_file(POWERSTATE_PATH, PROBE_READ_CAP)
    power = power_raw.decode("utf-8", "replace").strip().splitlines()
    power_source = power[0].strip() if power else ""
    provision = _parse_json_object(client.read_file(PROVISION_PATH, PROBE_READ_CAP))
    mode = provision.get("mode")
    resources = client.list_dir(RESOURCES_DIR, PROBE_READ_CAP)
    index = _parse_json_object(client.read_file(INDEX_PATH, PROBE_READ_CAP))
    return {
        "model": MODELS.get(skin, "unknown"),
        "skin": skin,
        "firmware": firmware,
        "mode": mode,
        "power_source": power_source,
        "resources": resources,
        "index_entries": sorted(str(key) for key in index.keys()),
    }


def _local_rel(source_path):
    if source_path.startswith("/proc/../"):
        rel = source_path[len("/proc/../"):]
    else:
        rel = source_path.lstrip("/")
    parts = [part for part in rel.split("/") if part and part not in (".", "..")]
    return "/".join(parts)


def _sha256(data):
    return hashlib.sha256(data).hexdigest()


def _load_manifest(out_dir):
    path = out_dir / "manifest.json"
    if not path.exists():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def _write_manifest(out_dir, manifest):
    manifest["updated"] = datetime.now(timezone.utc).isoformat()
    tmp = out_dir / "manifest.json.part"
    tmp.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    tmp.replace(out_dir / "manifest.json")


def _resumable_entry(old_manifest, out_dir, source_path):
    if not old_manifest:
        return None
    for entry in old_manifest.get("files", []):
        if entry.get("source_path") != source_path or entry.get("status") != "ok":
            continue
        local = out_dir / entry.get("local_path", "")
        if not local.exists():
            return None
        data = local.read_bytes()
        if len(data) == entry.get("size") and _sha256(data) == entry.get("sha256"):
            return dict(entry)
        return None
    return None


def backup(client, out_dir, max_file_bytes=BACKUP_READ_CAP):
    """Back up each file independently. Returns the manifest dict.

    The manifest says complete only when every discovered file, and every
    file named by index.json, was read and hashed. Anything else leaves the
    backup clearly incomplete, and a later run resumes the missing files.
    """
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    old = _load_manifest(out_dir)
    manifest = {
        "tool": "hubless-backup",
        "version": 1,
        "created": (old or {}).get("created") or datetime.now(timezone.utc).isoformat(),
        "updated": datetime.now(timezone.utc).isoformat(),
        "identity": {},
        "complete": False,
        "files": [],
        "errors": [],
    }
    _write_manifest(out_dir, manifest)

    sources = []
    discovery_failed = False
    for directory in (RESOURCES_DIR, LUADRAWS_DIR):
        try:
            names = client.list_dir(directory, PROBE_READ_CAP)
        except HublessError as exc:
            discovery_failed = True
            manifest["errors"].append("could not list %s: %s" % (directory, exc))
            names = []
        for name in sorted(names):
            sources.append(directory + "/" + name)
    for single in (PROVISION_PATH, OFFLINE_QUEUE_PATH, STATEDIGEST_PATH,
                   HUBSYSINFO_PATH, SYNC_COUNTER_PATH):
        if single not in sources:
            sources.append(single)

    downloaded = {}
    for source in sources:
        kept = _resumable_entry(old, out_dir, source)
        if kept is not None:
            manifest["files"].append(kept)
            local_data = (out_dir / kept["local_path"]).read_bytes()
            downloaded[source] = local_data
            _write_manifest(out_dir, manifest)
            continue
        entry = {
            "source_path": source,
            "local_path": _local_rel(source),
            "size": None,
            "sha256": None,
            "status": "incomplete",
            "error": None,
        }
        try:
            data = client.read_file(source, max_file_bytes)
        except TooLargeError as exc:
            entry["status"] = "too_large"
            entry["size"] = exc.size
            entry["error"] = str(exc)
        except MissingError as exc:
            entry["status"] = "missing"
            entry["error"] = str(exc)
        except RefusedError as exc:
            entry["status"] = "refused"
            entry["error"] = str(exc)
        except AsleepError as exc:
            entry["status"] = "incomplete"
            entry["error"] = str(exc)
        except HublessError as exc:
            entry["status"] = "error"
            entry["error"] = str(exc)
        else:
            local = out_dir / entry["local_path"]
            local.parent.mkdir(parents=True, exist_ok=True)
            part = local.with_name(local.name + ".part")
            part.write_bytes(data)
            part.replace(local)
            entry["size"] = len(data)
            entry["sha256"] = _sha256(data)
            entry["status"] = "ok"
            entry["error"] = None
            downloaded[source] = data
        manifest["files"].append(entry)
        _write_manifest(out_dir, manifest)

    # Every index entry must have its file, or the backup is incomplete.
    index_data = downloaded.get(INDEX_PATH)
    if index_data is not None:
        try:
            index = _parse_json_object(index_data)
        except HublessError:
            index = {}
            manifest["errors"].append("index.json could not be read as text")
            discovery_failed = True
        present = {entry["source_path"] for entry in manifest["files"]}
        for key in sorted(str(k) for k in index.keys()):
            candidates = [
                RESOURCES_DIR + "/" + key + ".json",
                RESOURCES_DIR + "/" + key + ".png",
            ]
            if not any(candidate in present for candidate in candidates):
                manifest["files"].append({
                    "source_path": candidates[0],
                    "local_path": _local_rel(candidates[0]),
                    "size": None,
                    "sha256": None,
                    "status": "missing",
                    "error": "named by index.json but not present on the remote",
                })

    identity = {}
    provision_data = downloaded.get(PROVISION_PATH)
    if provision_data is not None:
        try:
            identity["mode"] = _parse_json_object(provision_data).get("mode")
        except HublessError:
            pass
    settings_data = downloaded.get(LUADRAWS_DIR + "/settings.json")
    if settings_data is not None:
        try:
            skin = _parse_json_object(settings_data).get("SkinId")
            if isinstance(skin, int):
                identity["skin"] = skin
                identity["model"] = MODELS.get(skin, "unknown")
        except HublessError:
            pass
    manifest["identity"] = identity
    manifest["complete"] = (
        not discovery_failed
        and not manifest["errors"]
        and bool(manifest["files"])
        and all(entry["status"] == "ok" for entry in manifest["files"])
    )
    _write_manifest(out_dir, manifest)
    return manifest


# ---- CLI -------------------------------------------------------------------

def _make_client(args):
    if args.transport == "ssh":
        transport = SshTransport(host=args.ssh_host, key=args.ssh_key,
                                 timeout_s=max(1, args.timeout_ms // 1000))
        return RemoteClient(transport), transport
    transport = HidFileTransport(timeout_ms=args.timeout_ms)
    return RemoteClient(transport), transport


def _cmd_probe(args):
    client, transport = _make_client(args)
    try:
        result = probe(client)
    finally:
        shutdown = getattr(transport, "shutdown", None)
        if shutdown:
            shutdown()
    if args.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    else:
        print("model: %s (skin %s)" % (result["model"], result["skin"]))
        print("firmware: %s" % result["firmware"])
        print("mode: %s" % result["mode"])
        print("power source: %s" % result["power_source"])
        print("resources: %d files listed" % len(result["resources"]))
        print("index.json: %d entries read" % len(result["index_entries"]))
    return 0


def _cmd_backup(args):
    client, transport = _make_client(args)
    try:
        manifest = backup(client, Path(args.out_dir), max_file_bytes=args.max_file_bytes)
    finally:
        shutdown = getattr(transport, "shutdown", None)
        if shutdown:
            shutdown()
    ok = sum(1 for entry in manifest["files"] if entry["status"] == "ok")
    total_bytes = sum(entry["size"] or 0 for entry in manifest["files"] if entry["status"] == "ok")
    print("files: %d of %d read (%d bytes)" % (ok, len(manifest["files"]), total_bytes))
    print("backup: %s" % ("complete" if manifest["complete"] else "incomplete"))
    if not manifest["complete"]:
        print("run the backup again to resume the missing files")
    return 0 if manifest["complete"] else 3


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="hubless",
        description="Hub-less remote probe and backup (read-only, Phase 0/1).",
    )
    parser.add_argument("--transport", choices=("hid", "ssh"), default="hid",
                        help="hid is the stock USB route; ssh is rooted-remote validation only")
    parser.add_argument("--timeout-ms", type=int, default=8000,
                        help="answer timeout per read (default 8000)")
    parser.add_argument("--ssh-host", default="root@192.168.2.1",
                        help="ssh target for --transport ssh")
    parser.add_argument("--ssh-key", default=None,
                        help="ssh identity file for --transport ssh")
    sub = parser.add_subparsers(dest="command", required=True)

    probe_parser = sub.add_parser("probe", help="small read-only probe (safe on a paired remote)")
    probe_parser.add_argument("--json", action="store_true", help="print the readout as JSON")
    probe_parser.set_defaults(func=_cmd_probe)

    backup_parser = sub.add_parser("backup", help="back up files with a SHA-256 manifest")
    backup_parser.add_argument("out_dir", help="folder to hold the backup and manifest.json")
    backup_parser.add_argument("--max-file-bytes", type=int, default=BACKUP_READ_CAP,
                               help="hard cap per file (default %d)" % BACKUP_READ_CAP)
    backup_parser.set_defaults(func=_cmd_backup)

    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except AsleepError as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 2
    except HublessError as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
