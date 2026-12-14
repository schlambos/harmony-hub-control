#!/usr/bin/env python3
"""The setup gates decide the same way everywhere they are written.

"What the setup doesn't use doesn't run" (docs/ARCHITECTURE.md, "What runs
while the hub is idle") rests on a few lines of hub shell: the TV service
scripts' needed(), init.sh's bt_keyboard_configured, and the installers'
restart step. This runs the real text of each against a scratch hub tree:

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
        path.write_text(text, encoding="utf-8")
        return path

    def script(self, name: str) -> Path:
        path = self.root / name
        path.write_text(relocate((SCRIPTS / name).read_text(encoding="utf-8"), self.root), encoding="utf-8")
        return path

    def sh(self, *args: str, timeout: int = 30) -> subprocess.CompletedProcess:
        return subprocess.run(["sh", *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=timeout)


class TvServiceGate(HubTree):
    CASES = (
        ("androidtv", "codex_androidtv", "melodious-androidtv", "melodious-webos"),
        ("webos", "codex_webos", "melodious-webos", "melodious-androidtv"),
    )

    def test_needed_follows_the_setup(self):
        for name, _daemon, tag, other_tag in self.CASES:
            with self.subTest(service=name):
                script = self.script(f"{name}_service.sh")
                tvs = self.root / f"data/codex/{name}/tvs.tsv"
                devices = self.root / "data/resources/DeviceList.json"
                needed = lambda: self.sh(str(script), "needed").returncode
                self.assertEqual(needed(), 1, "a hub with no setup files")
                tvs.write_text("")
                self.assertEqual(needed(), 1, "an empty tvs.tsv is no TV")
                devices.write_text(device_list(other_tag))
                self.assertEqual(needed(), 1, "the other kind of TV")
                devices.write_text(device_list("some-ir-tv"))
                self.assertEqual(needed(), 1, "a device list with no network TV")
                tvs.write_text(f"{name}6742a754\t192.168.1.40\n")
                self.assertEqual(needed(), 0, "a paired TV")
                tvs.unlink()
                devices.write_text(device_list(tag))
                self.assertEqual(needed(), 0, "a device that is one")
                # The real file is one line of up to a megabyte; the tag is at its end.
                devices.write_text(device_list(tag, padding=14000))
                self.assertGreater(devices.stat().st_size, 900_000)
                self.assertNotIn("\n", devices.read_text())
                self.assertEqual(needed(), 0, "a device at the end of a 1 MB line")
                devices.unlink()

    def test_without_a_tv_nothing_starts_and_with_start_it_does(self):
        for name, daemon, tag, _other in self.CASES:
            with self.subTest(service=name):
                script = self.script(f"{name}_service.sh")
                marker = self.root / f"{daemon}.ran"
                pid_file = self.root / f"var/run/codex-{name}-service.pid"
                # The daemon stand-in: note that it ran, then switch Melodious
                # off so the service loop ends instead of respawning it.
                stub = self.put(f"data/codex/bin/{daemon}",
                                f"#!/bin/sh\necho ran >> {marker}\n: > {self.root}/etc/melodious-off\n")
                stub.chmod(0o755)
                done = self.sh(str(script))
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertFalse(marker.exists(), "no TV: the daemon must not start")
                self.assertFalse(pid_file.exists(), "no TV: no service was started")
                done = self.sh(str(script), "start")
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertTrue(marker.exists(), "start: the daemon runs whatever the setup")
                marker.unlink()
                (self.root / "etc/melodious-off").unlink()
                self.put("data/resources/DeviceList.json", device_list(tag))
                done = self.sh(str(script))
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertTrue(marker.exists(), "a TV on the hub: the boot call starts the daemon")
                marker.unlink()
                (self.root / "etc/melodious-off").unlink()
                (self.root / "data/resources/DeviceList.json").unlink()

    def test_an_unneeded_call_never_kills_a_process_that_is_not_the_service(self):
        # A pid file can outlive its owner and the pid be reused: here it
        # names this test. The call must leave it alone and drop the file.
        for name, _daemon, _tag, _other in self.CASES:
            with self.subTest(service=name):
                script = self.script(f"{name}_service.sh")
                pid_file = self.root / f"var/run/codex-{name}-service.pid"
                bystander = subprocess.Popen(["sleep", "30"])
                try:
                    pid_file.write_text(f"{bystander.pid}\n")
                    done = self.sh(str(script))
                    self.assertEqual(done.returncode, 0, done.stderr)
                    time.sleep(0.2)
                    self.assertIsNone(bystander.poll(), "an unrelated process was killed")
                    self.assertFalse(pid_file.exists(), "the stale pid file stays")
                    for junk in ("", "not-a-pid\n", "12 34\n"):
                        pid_file.write_text(junk)
                        self.assertEqual(self.sh(str(script)).returncode, 0)
                finally:
                    bystander.kill()
                    bystander.wait()

    @unittest.skipUnless(os.path.exists("/proc/self/cmdline"), "needs /proc/<pid>/cmdline (Linux, like the hub)")
    def test_an_unneeded_call_stops_the_service_an_older_release_left_running(self):
        for name, _daemon, _tag, _other in self.CASES:
            with self.subTest(service=name):
                script = self.script(f"{name}_service.sh")
                pid_file = self.root / f"var/run/codex-{name}-service.pid"
                # The older script: no gate, and a TERM trap that returns to its loop.
                (self.root / "old").mkdir(exist_ok=True)
                old = self.put(f"old/{name}_service.sh",
                               "#!/bin/sh\ntrap 'true' 15\nwhile true; do sleep 1; done\n")
                running = subprocess.Popen(["sh", str(old)])
                try:
                    pid_file.write_text(f"{running.pid}\n")
                    time.sleep(0.3)
                    done = self.sh(str(script))
                    self.assertEqual(done.returncode, 0, done.stderr)
                    self.assertEqual(running.wait(timeout=10), -signal.SIGKILL)
                    self.assertFalse(pid_file.exists())
                finally:
                    if running.poll() is None:
                        running.kill()
                        running.wait()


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


if __name__ == "__main__":
    unittest.main()
