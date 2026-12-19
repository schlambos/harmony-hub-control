"""Host tests for the hub-less Phase 0/1 probe and backup CLI.

These tests run against a fake transport only. No hub, no remote and no
network is contacted. They cover the directory listing, the index read,
resume, manifest correctness, refusal and incomplete cases and the read cap.
"""

import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import hubless


SYSINFO = b'{"skin": "0x70", "fw_ver": "4.15.330", "hw_ver": "01.00"}'
PROVISION = (
    b'{"mode": 4, "accountId": "12345678", "remoteId": 15390924,'
    b' "email": "person@example.com"}'
)
INDEX = {
    "DeviceList": {"etag": "\"aaa\"", "type": "application/json"},
    "Settings": {"etag": "\"bbb\"", "type": "application/json"},
}


class FakeTransport:
    """In-memory transport with the same interface as the HID transport.

    Files are held as path -> bytes. Directories are derived from the file
    paths. Faults can be injected per path: refused opens, a suspend (timeout)
    part-way through a read, and corrupt (unparseable) payloads.
    """

    def __init__(self, files, refused=(), suspend_paths=(), corrupt=()):
        self.files = dict(files)
        self.refused = set(refused)
        self.suspend_paths = set(suspend_paths)
        self.corrupt = set(corrupt)
        self.ops = []
        self.open_counts = {}
        self._handles = {}
        self._next_handle = 1
        self._suspended_once = set()

    def ping(self):
        self.ops.append(("ping",))
        return True

    def open(self, path, mode):
        self.ops.append(("open", path, mode))
        if mode != "R":
            raise AssertionError("the CLI must only open for read, got %r" % mode)
        if path in self.refused:
            raise hubless.RefusedError("open refused for %s" % path)
        if path in self.files:
            data = self.files[path]
        elif self._is_dir(path):
            names = self._dir_names(path)
            data = "".join(name + "\n" for name in [".", ".."] + names).encode()
        else:
            raise hubless.RefusedError("no such path %s" % path)
        handle = self._next_handle
        self._next_handle += 1
        self._handles[handle] = [path, data, 0]
        self.open_counts[path] = self.open_counts.get(path, 0) + 1
        return handle, len(data)

    def read(self, handle, packets):
        self.ops.append(("read", handle, packets))
        path, data, pos = self._handles[handle]
        if path in self.corrupt:
            raise hubless.HublessError("unparseable frame from the remote")
        if path in self.suspend_paths and path not in self._suspended_once:
            self._suspended_once.add(path)
            raise TimeoutError("no answer from the remote")
        want = max(1, packets) * 60
        chunk = data[pos:pos + want]
        self._handles[handle][2] = pos + len(chunk)
        eof = self._handles[handle][2] >= len(data)
        return chunk, eof

    def close(self, handle):
        self.ops.append(("close", handle))
        self._handles.pop(handle, None)

    def _is_dir(self, path):
        prefix = path.rstrip("/") + "/"
        return any(name.startswith(prefix) for name in self.files)

    def _dir_names(self, path):
        prefix = path.rstrip("/") + "/"
        names = []
        for name in sorted(self.files):
            if name.startswith(prefix):
                rest = name[len(prefix):]
                if "/" not in rest:
                    names.append(rest)
        return names


def base_files():
    files = {
        hubless.SYSINFO_PATH: SYSINFO,
        hubless.POWERSTATE_PATH: b"usb\n",
        hubless.PROVISION_PATH: PROVISION,
        hubless.RESOURCES_DIR + "/index.json": json.dumps(INDEX).encode(),
        hubless.RESOURCES_DIR + "/DeviceList.json": b'{"DevicesWithFeatures": []}',
        hubless.RESOURCES_DIR + "/Settings.json": b'{"Settings": []}',
        hubless.LUADRAWS_DIR + "/settings.json": b'{"SkinId": 112}',
        hubless.OFFLINE_QUEUE_PATH: b"[]",
        hubless.STATEDIGEST_PATH: b'{"configVersion": 82}',
        hubless.HUBSYSINFO_PATH: b'{"fw_ver": "4.15.600", "skin": "0x6a"}',
        hubless.SYNC_COUNTER_PATH: b'{"syncCount": 0}',
    }
    return files


def make_client(files=None, **faults):
    transport = FakeTransport(base_files() if files is None else files, **faults)
    return hubless.RemoteClient(transport), transport


class ProbeTests(unittest.TestCase):
    def test_listing_and_index_read(self):
        client, _transport = make_client()
        result = hubless.probe(client)
        self.assertIn("DeviceList.json", result["resources"])
        self.assertIn("index.json", result["resources"])
        self.assertNotIn(".", result["resources"])
        self.assertNotIn("..", result["resources"])
        self.assertEqual(sorted(result["index_entries"]), ["DeviceList", "Settings"])

    def test_probe_identity_mode_and_power(self):
        client, _transport = make_client()
        result = hubless.probe(client)
        self.assertEqual(result["skin"], 112)
        self.assertEqual(result["model"], "950")
        self.assertEqual(result["firmware"], "4.15.330")
        self.assertEqual(result["mode"], 4)
        self.assertEqual(result["power_source"], "usb")

    def test_probe_redacts_provision_secrets(self):
        client, _transport = make_client()
        result = hubless.probe(client)
        rendered = json.dumps(result)
        self.assertNotIn("12345678", rendered)
        self.assertNotIn("15390924", rendered)
        self.assertNotIn("person@example.com", rendered)

    def test_probe_never_writes(self):
        client, transport = make_client()
        hubless.probe(client)
        for op in transport.ops:
            self.assertIn(op[0], ("ping", "open", "read", "close"))
            if op[0] == "open":
                self.assertEqual(op[2], "R")

    def test_probe_refused_listing_is_plain_error(self):
        client, _transport = make_client(refused={hubless.RESOURCES_DIR})
        with self.assertRaises(hubless.HublessError) as caught:
            hubless.probe(client)
        self.assertIn("refused", str(caught.exception).lower())

    def test_probe_read_cap_refuses_large_index(self):
        files = base_files()
        files[hubless.INDEX_PATH] = b"x" * (hubless.PROBE_READ_CAP + 1)
        client, _transport = make_client(files)
        with self.assertRaises(hubless.HublessError) as caught:
            hubless.probe(client)
        self.assertIn("cap", str(caught.exception).lower())


class BackupTests(unittest.TestCase):
    def test_manifest_correctness_and_complete(self):
        client, _transport = make_client()
        with tempfile.TemporaryDirectory() as tmp:
            manifest = hubless.backup(client, Path(tmp))
            self.assertTrue(manifest["complete"], manifest)
            self.assertTrue((Path(tmp) / "manifest.json").exists())
            for entry in manifest["files"]:
                self.assertEqual(entry["status"], "ok", entry)
                local = Path(tmp) / entry["local_path"]
                data = local.read_bytes()
                self.assertEqual(entry["size"], len(data))
                self.assertEqual(entry["sha256"], hashlib.sha256(data).hexdigest())
                self.assertTrue(entry["source_path"].startswith("/proc/../data/"))

    def test_backup_never_writes_to_remote(self):
        client, transport = make_client()
        with tempfile.TemporaryDirectory() as tmp:
            hubless.backup(client, Path(tmp))
        for op in transport.ops:
            if op[0] == "open":
                self.assertEqual(op[2], "R")

    def test_refused_file_marks_incomplete(self):
        target = hubless.RESOURCES_DIR + "/Settings.json"
        client, _transport = make_client(refused={target})
        with tempfile.TemporaryDirectory() as tmp:
            manifest = hubless.backup(client, Path(tmp))
            self.assertFalse(manifest["complete"])
            entry = [e for e in manifest["files"] if e["source_path"].endswith("Settings.json")][0]
            self.assertEqual(entry["status"], "refused")

    def test_too_large_file_is_not_read_and_marks_incomplete(self):
        files = base_files()
        big = hubless.RESOURCES_DIR + "/MapList.json"
        files[big] = b"x" * (hubless.BACKUP_READ_CAP + 1)
        client, transport = make_client(files)
        with tempfile.TemporaryDirectory() as tmp:
            manifest = hubless.backup(client, Path(tmp), max_file_bytes=hubless.BACKUP_READ_CAP)
            self.assertFalse(manifest["complete"])
            entry = [e for e in manifest["files"] if e["source_path"].endswith("MapList.json")][0]
            self.assertEqual(entry["status"], "too_large")
            self.assertFalse((Path(tmp) / entry["local_path"]).exists())
        reads = [op for op in transport.ops if op[0] == "read"]
        self.assertTrue(reads)  # small files were still read

    def test_suspend_mid_read_then_resume_completes(self):
        target = hubless.RESOURCES_DIR + "/DeviceList.json"
        client, transport = make_client(suspend_paths={target})
        with tempfile.TemporaryDirectory() as tmp:
            first = hubless.backup(client, Path(tmp))
            self.assertFalse(first["complete"])
            entry = [e for e in first["files"] if e["source_path"] == target][0]
            self.assertEqual(entry["status"], "incomplete")
            second = hubless.backup(client, Path(tmp))
            self.assertTrue(second["complete"], second)
            data = (Path(tmp) / [e for e in second["files"] if e["source_path"] == target][0]["local_path"]).read_bytes()
            self.assertEqual(data, base_files()[target])

    def test_resume_skips_completed_files(self):
        client, transport = make_client()
        with tempfile.TemporaryDirectory() as tmp:
            hubless.backup(client, Path(tmp))
            counts_after_first = dict(transport.open_counts)
            hubless.backup(client, Path(tmp))
            # Directory listings run again to discover what to resume, but
            # no completed file is opened a second time.
            for path, count in transport.open_counts.items():
                if path in (hubless.RESOURCES_DIR, hubless.LUADRAWS_DIR):
                    continue
                self.assertEqual(count, counts_after_first[path], path)

    def test_missing_index_entry_marks_incomplete(self):
        files = base_files()
        index = dict(INDEX)
        index["MapList"] = {"etag": "\"ccc\"", "type": "application/json"}
        files[hubless.INDEX_PATH] = json.dumps(index).encode()
        client, _transport = make_client(files)
        with tempfile.TemporaryDirectory() as tmp:
            manifest = hubless.backup(client, Path(tmp))
            self.assertFalse(manifest["complete"])
            entry = [e for e in manifest["files"] if e["source_path"].endswith("MapList.json")][0]
            self.assertEqual(entry["status"], "missing")

    def test_corrupt_read_is_plain_incomplete(self):
        target = hubless.RESOURCES_DIR + "/DeviceList.json"
        client, _transport = make_client(corrupt={target})
        with tempfile.TemporaryDirectory() as tmp:
            manifest = hubless.backup(client, Path(tmp))
            self.assertFalse(manifest["complete"])
            entry = [e for e in manifest["files"] if e["source_path"] == target][0]
            self.assertIn(entry["status"], ("incomplete", "error"))
            self.assertTrue(entry["error"])


if __name__ == "__main__":
    unittest.main()
