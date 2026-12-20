#!/usr/bin/env python3
"""Exercise the real export/restore routes through a human JSON edit."""

import base64
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
BG_NAME = "13279029_5f0dd788-ba13-46ee-87ea-012d9018be0d.png"
JSON_FILES = {
    "DeviceList.json": "resources/DeviceList.json",
    "FunctionList.json": "resources/FunctionList.json",
    "ProtocolList.json": "resources/ProtocolList.json",
    "ActivityList.json": "resources/ActivityList.json",
    "MapList.json": "resources/MapList.json",
    "AutomationConfig.json": "resources/AutomationConfig.json",
    "mqtt-config.json": "mqtt.json",
    "bt-devices.json": "bt-devices.json",
    "activity-restrictions.json": "restrictions.json",
    "resources/Settings.json": "resources/Settings.json",
    "resources/ContentUser.json": "resources/ContentUser.json",
    "resources/CapabilityList.json": "resources/CapabilityList.json",
    "resources/CD_65521940.json": "resources/CD_65521940.json",
    "resources/CS_11111111.json": "resources/CS_11111111.json",
    "account/Context.json": "resources/Context.json",
    "account/preferences": "luaworks/provision/preferences",
    "account/policymgr.json": "luaworks/policymgr.json",
}
TEXT_FILES = {
    "wpa_supplicant.conf": "wpa_supplicant.conf",
    "cloud-blocker.conf": "cloud_blocker.conf",
    "timezone.conf": "timezone.conf",
    "ntp_servers.conf": "ntp_servers.conf",
    "two_screen.conf": "two_screen.conf",
    "multi_remote.conf": "multi_remote.conf",
    "bthid_target": "bthid_target",
    "bthid_profile": "bthid_profile",
    "usb_eth.conf": "usb_eth.conf",
    "androidtv/tvs.tsv": "androidtv/tvs.tsv",
    "androidtv/inputs-androidtv1a2b3c4d.tsv": "androidtv/inputs-androidtv1a2b3c4d.tsv",
    "webos/tvs.tsv": "webos/tvs.tsv",
}
BINARY_FILES = {
    "resources/" + BG_NAME: "resources/" + BG_NAME,
    "androidtv/client.key.der": "androidtv/client.key.der",
    "androidtv/tv-androidtv1a2b3c4d.crt.der": "androidtv/tv-androidtv1a2b3c4d.crt.der",
}


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def json_text(value):
    if not isinstance(value, str):
        return False
    stripped = value.strip()
    if not stripped or stripped[0] not in "{[":
        return False
    try:
        json.loads(stripped)
    except json.JSONDecodeError:
        return False
    return True


def expand(bundle):
    result = dict(bundle)
    result["files"] = {
        name: json.loads(content.strip()) if json_text(content) else content
        for name, content in bundle["files"].items()
    }
    return result


def recompress(expanded):
    result = dict(expanded)
    files = {}
    for index, (name, content) in enumerate(expanded["files"].items()):
        if isinstance(content, (dict, list)):
            text = compact(content)
            if index % 2 == 0:
                text = text.replace("/", "\\/")
            if index % 3 == 0:
                text += "\n"
            files[name] = text
        else:
            files[name] = content
    result["files"] = files
    return result


def main():
    failures = []

    def check(ok, message):
        if not ok:
            failures.append(message)

    with tempfile.TemporaryDirectory(prefix="cbr-json-") as temporary:
        temp = Path(temporary)
        hub = temp / "hub"
        binary = temp / "backup-restore-test"
        command = shlex.split(os.environ.get("CC", "cc")) + [
            "-std=gnu99", "-O1", "-w",
            "-I", str(ROOT / "payload/source"),
            "-I", str(ROOT / "payload/source/webui"),
            f'-DTEST_DIR="{hub}"',
            "-o", str(binary),
            str(ROOT / "tools/backup-restore-test/test_backup_restore.c"),
        ]
        subprocess.run(command, check=True)
        subprocess.run([binary, "export-json-round-trip"], check=True)
        exported = json.loads((hub / "round-trip-export.json").read_text())

        for name, content in exported["files"].items():
            if not json_text(content):
                continue
            expected = compact(json.loads(content.strip()))
            if content.endswith("\n"):
                expected += "\n"
            check(content == expected, f"export: {name} is not compact, slash-normalised JSON")

        pretty = json.dumps(expand(exported), ensure_ascii=False, indent=2) + "\n"
        expanded_path = temp / "expanded.json"
        expanded_path.write_text(pretty)
        recompressed_path = temp / "recompressed.json"
        recompressed_path.write_text(compact(recompress(json.loads(pretty))))

        for label, path in (("expanded", expanded_path), ("recompressed", recompressed_path)):
            restored = subprocess.run(
                [binary, "restore-json-round-trip", path],
                capture_output=True,
                text=True,
            )
            check(restored.returncode == 0, f"{label}: restore failed: {restored.stderr.strip()}")
            if restored.returncode != 0:
                continue
            for name, relative in JSON_FILES.items():
                try:
                    expected = json.loads(exported["files"][name])
                    actual = json.loads((hub / relative).read_text())
                    check(actual == expected, f"{label}: {name} changed JSON meaning")
                except (KeyError, OSError, json.JSONDecodeError) as error:
                    check(False, f"{label}: {name} could not be compared: {error}")
            for name, relative in TEXT_FILES.items():
                try:
                    check(
                        (hub / relative).read_text() == exported["files"][name],
                        f"{label}: {name} did not restore byte for byte",
                    )
                except (KeyError, OSError) as error:
                    check(False, f"{label}: {name} could not be compared: {error}")
            for name, relative in BINARY_FILES.items():
                try:
                    expected = base64.b64decode(exported["files"][name])
                    check((hub / relative).read_bytes() == expected, f"{label}: {name} changed bytes")
                except (KeyError, OSError) as error:
                    check(False, f"{label}: {name} could not be compared: {error}")

    if failures:
        for failure in failures:
            print("FAIL", failure)
        raise SystemExit(1)
    print("PASS export, expand, pretty-print, recompress and restore round trip")


main()
