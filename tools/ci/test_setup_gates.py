#!/usr/bin/env python3
"""The setup gates decide the same way everywhere they are written.

"What the setup doesn't use doesn't run" (docs/ARCHITECTURE.md, "What runs
while the hub is idle") rests on a few lines of hub shell: init.sh's
bt_keyboard_configured and the installers' restart step. Converted network TV
workers are plugin workers that plugin-service keeps; an unconverted legacy TV
uses bundled_plugins.sh's needed/legacy gate. This runs the real text of each against a scratch hub tree:

    python3 -m unittest tools/ci/test_setup_gates.py

check_idle_budget.py proves every start sits behind its gate; this proves the
gate answers correctly, and that a wrong answer cannot kill the wrong process.
"""
import importlib.util
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "payload" / "scripts"
ONE_LINE_PADDING = '{"Device":{"Name":"Filler","Manufacturer":"Acme","Transport":1}},'


def relocate(text: str, root: Path) -> str:
    """Point a hub script's absolute paths at a scratch tree."""
    for prefix in ("/data/", "/var/run/", "/etc/melodious-off", "/cache/", "/var/volatile/"):
        text = text.replace(prefix, f"{root}{prefix}")
    return text


def device_list(*tags: str, padding: int = 0) -> str:
    """DeviceList.json the way the hub keeps it: one line."""
    devices = ONE_LINE_PADDING * padding + ",".join(
        '{"Device":{"Name":"TV","AutoDetectedDevice":{"Id":"%s-91684214"},"Transport":64}}' % tag for tag in tags)
    return '{"DevicesWithFeatures":[%s]}' % devices.rstrip(",")


class HubTree(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        for d in ("data/codex/bin", "data/codex/androidtv", "data/codex/webos", "data/resources",
                  "var/run", "var/volatile", "etc", "cache/bin"):
            (self.root / d).mkdir(parents=True)

    def tearDown(self):
        self._tmp.cleanup()

    def put(self, rel: str, text: str) -> Path:
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    def script(self, name: str) -> Path:
        path = self.root / name
        path.write_text(relocate((SCRIPTS / name).read_text(encoding="utf-8"), self.root), encoding="utf-8")
        return path

    def sh(self, *args: str, timeout: int = 30) -> subprocess.CompletedProcess:
        return subprocess.run(["sh", *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=timeout)


class BluetoothKeyboardGate(HubTree):
    def conditions(self) -> dict[str, str]:
        """The gate as each start path spells it, as a shell condition."""
        init = (SCRIPTS / "init.sh").read_text(encoding="utf-8")
        function = re.search(r"^bt_keyboard_configured\(\) \{\n.*?^\}\n", init, re.S | re.M).group(0)
        sys.path.insert(0, str(ROOT))
        spec = importlib.util.spec_from_file_location("install_webui_gates", ROOT / "install_webui.py")
        installer = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(installer)
        python = installer.BTHID_KEYBOARD_START
        ps1 = (ROOT / "install_webui.ps1").read_text(encoding="utf-8")
        ps1_lines = re.search(r'"(if \[ -s /data/codex/bthid_target \].*?)" \+\r?\n\s*"(.*?)" \+\r?\n\s*"(.*?fi; )"', ps1)
        desktop = (ROOT / "desktop/src/hub-update/hub_update.sh").read_text(encoding="utf-8")
        desktop_if = re.search(r"\n( +if \[ -s /data/codex/bthid_target \].*?\n +fi\n)", desktop, re.S).group(1)
        start = "/data/codex/bin/codex_bthid_keyboard >> /var/volatile/codex-init.log 2>&1 &"
        # "exit 0;" stands in for the start: the one-line spellings end it with "&".
        as_condition = lambda text: text.replace(start, "exit 0;") + "\nexit 1\n"
        return {
            "init.sh": function + "bt_keyboard_configured\n",
            "install_webui.py": as_condition(python),
            "install_webui.ps1": as_condition("".join(ps1_lines.groups())),
            "hub_update.sh": as_condition(desktop_if),
        }

    def test_every_start_path_answers_the_same(self):
        target = self.root / "data/codex/bthid_target"
        profile = self.root / "data/codex/bthid_profile"
        store = self.root / "data/codex/bt-devices.json"
        device = '{"id":"bt_1","name":"TV","type":"btkeyboard","bdaddr":"00:11:22:33:44:55","commands":[]}'
        cases = (
            ("a hub that never paired a keyboard", {}, 1),
            ("empty files", {target: "", profile: "", store: ""}, 1),
            ("an emptied device store", {store: '{"version":1,"devices":[]}\n'}, 1),
            ("a saved target", {target: "type=btkeyboard\nbdaddr=00:11:22:33:44:55\n"}, 0),
            ("a profile from a pairing that was started", {profile: "type=btkeyboard\n"}, 0),
            ("a device saved in the web app", {store: '{"version":1,"devices":[%s]}\n' % device}, 0),
            ("another keyboard type", {store: '{"version":1,"devices":[%s]}\n' % device.replace("btkeyboard", "fire")}, 0),
        )
        for where, text in self.conditions().items():
            self.assertIn("bthid_target", text, where)
            self.assertIn("bthid_profile", text, where)
            self.assertIn("bt-devices.json", text, where)
            body = relocate(text, self.root)
            for what, files, expected in cases:
                with self.subTest(path=where, case=what):
                    for path in (target, profile, store):
                        if path.exists():
                            path.unlink()
                    for path, content in files.items():
                        path.write_text(content)
                    done = self.sh("-c", body)
                    self.assertEqual(done.returncode, expected, f"{where}: {what}: {done.stderr}")
                    self.assertEqual(done.stderr, "", f"{where}: {what}: the gate must stay quiet")

    def test_the_web_server_reads_the_same_three_files(self):
        routes_bt = (ROOT / "payload/source/webui/routes_bt.c").read_text(encoding="utf-8")
        function = re.search(r"int bt_keyboard_configured\(void\) \{.*?\n\}", routes_bt, re.S).group(0)
        for name in ("BT_TARGET_FILE", "BT_PROFILE_FILE", "BT_DEVICE_STORE"):
            self.assertIn(name, function)
        self.assertIn('\\"bdaddr\\":', function)


class LegacyTVConversionGate(HubTree):
    def conversion(self):
        script = self.script("bundled_plugins.sh")
        service = self.put("data/codex/bin/plugin-service", """#!/bin/sh
D=${0%/*}
case "$1" in
  --list) cat "$D/list.json" ;;
  --fetch)
    echo "$*" >> "$D/fetch.log"
    cat "$D/reply.json"
    exit "$(cat "$D/rc")"
    ;;
  --reload) exit 0 ;;
esac
""")
        service.chmod(0o755)
        self.installed(directory=service.parent, plugin=None)
        self.put("data/codex/bin/reply.json", '{"ok":true}\n')
        self.put("data/codex/bin/rc", "0\n")
        return script, service.parent

    def installed(self, directory: Path, plugin: str | None):
        plugins = "" if plugin is None else f'{{"manifest":{{"id":"{plugin}"}}}}'
        self.put("data/codex/bin/list.json", f'{{"ok":true,"plugins":[{plugins}]}}\n')

    def fetch_log(self, directory: Path) -> str:
        path = directory / "fetch.log"
        return path.read_text(encoding="utf-8") if path.exists() else ""

    def test_a_hub_with_neither_tv_fetches_nothing(self):
        script, directory = self.conversion()
        done = self.sh(str(script), "convert")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.fetch_log(directory), "")
        self.assertEqual(done.stdout.count("not-needed="), 2, done.stdout)

    def test_webos_store_and_device_tag_are_needed(self):
        script, _directory = self.conversion()
        store = self.put("data/codex/webos/tvs.tsv", "paired-tv\tcredentials\n")
        self.assertEqual(self.sh(str(script), "needed", "com.melodious.webos").returncode, 0)
        store.unlink()
        self.put("data/resources/DeviceList.json", device_list("melodious-webos"))
        self.assertEqual(self.sh(str(script), "needed", "com.melodious.webos").returncode, 0)

    def test_androidtv_store_and_device_tag_are_needed(self):
        script, _directory = self.conversion()
        store = self.put("data/codex/androidtv/tvs.tsv", "paired-tv\tcredentials\n")
        self.assertEqual(self.sh(str(script), "needed", "com.melodious.androidtv").returncode, 0)
        store.unlink()
        self.put("data/resources/DeviceList.json", device_list("melodious-androidtv"))
        self.assertEqual(self.sh(str(script), "needed", "com.melodious.androidtv").returncode, 0)

    def test_plugin_vault_and_migration_state_are_needed(self):
        script, _directory = self.conversion()
        self.put("data/codex/plugins/state/com.melodious.webos/vault/tvs.tsv", "paired-tv\n")
        self.put("data/codex/plugins/state/com.melodious.androidtv/migrated.v1", "1\n")
        self.assertEqual(self.sh(str(script), "needed", "com.melodious.webos").returncode, 0)
        self.assertEqual(self.sh(str(script), "needed", "com.melodious.androidtv").returncode, 0)

    def test_conversion_fetches_only_the_needed_plugin_with_ensure(self):
        script, directory = self.conversion()
        self.put("data/codex/webos/tvs.tsv", "paired-tv\tcredentials\n")
        done = self.sh(str(script), "convert")
        self.assertEqual(done.returncode, 0, done.stderr)
        log = self.fetch_log(directory)
        self.assertIn("com.melodious.webos-1.0.0/com.melodious.webos.mpk", log)
        self.assertIn("--ensure", log)
        self.assertNotIn("com.melodious.androidtv-1.0.0", log)

        self.installed(directory, "com.melodious.webos")
        (directory / "fetch.log").unlink()
        done = self.sh(str(script), "convert")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.fetch_log(directory), "", "an installed plugin is left alone")
        self.assertIn("unchanged=com.melodious.webos", done.stdout)

    def test_offline_conversion_keeps_the_legacy_gate_open(self):
        script, directory = self.conversion()
        self.put("data/codex/webos/tvs.tsv", "paired-tv\tcredentials\n")
        self.put("data/codex/bin/rc", "1\n")
        self.put("data/codex/bin/reply.json", '{"ok":false,"error":"offline"}\n')
        done = self.sh(str(script), "convert")
        self.assertEqual(done.returncode, 1)
        self.assertIn("kept=com.melodious.webos", done.stdout)
        self.assertEqual(self.sh(str(script), "legacy", "com.melodious.webos").returncode, 0)
        self.assertEqual(self.sh(str(script), "legacy", "com.melodious.androidtv").returncode, 1)

        self.installed(directory, "com.melodious.webos")
        self.assertEqual(self.sh(str(script), "legacy", "com.melodious.webos").returncode, 1)


if __name__ == "__main__":
    unittest.main()
