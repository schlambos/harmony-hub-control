#!/usr/bin/env python3
"""check_idle_budget.py must fail on the changes it exists to stop.

Each test takes the tree's real start paths, makes one of those changes in
memory, and expects the check to name it:

    python3 -m unittest tools/ci/test_idle_budget.py
"""
import importlib.util
import sys
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("check_idle_budget", HERE / "check_idle_budget.py")
budget = importlib.util.module_from_spec(spec)
sys.modules["check_idle_budget"] = budget
spec.loader.exec_module(budget)

ROOT = budget.ROOT
INIT = "payload/scripts/init.sh"
PY = "install_webui.py start_services"
PS1 = "install_webui.ps1 Start-Services"
DESKTOP = "desktop/src/hub-update/hub_update.sh start_services"
BTHID_START = "/data/codex/bin/codex_bthid_keyboard >> /var/volatile/codex-init.log 2>&1 &"


class IdleBudget(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.paths = budget.start_paths()

    def problems(self, **changed):
        paths = dict(self.paths)
        paths.update(changed)
        return budget.check_paths(paths)

    def test_the_tree_passes(self):
        self.assertEqual(self.problems(), [])
        self.assertEqual(budget.check_self_gates(), [])
        self.assertEqual(budget.check_budget(), [])
        self.assertEqual(budget.check_webui_startup(
            (ROOT / "payload/source/webui/main.c").read_text(encoding="utf-8")), [])
        self.assertEqual(budget.check_docs((ROOT / budget.DOC).read_text(encoding="utf-8")), [])

    def test_every_start_path_is_read(self):
        for where, text in self.paths.items():
            keys = {key for key, _conditions, _line in budget.scan(text)}
            self.assertIn("codex_webui", keys, where)
            self.assertIn("codex_bthid_keyboard", keys, where)
        # The desktop updater's start_services does not restart the broker
        # (a gap on next before the sync), so only the other three do.
        for where in (INIT, PY, PS1):
            keys = {key for key, _conditions, _line in budget.scan(self.paths[where])}
            self.assertIn("hubd_service.sh", keys, where)
        init_keys = {key for key, _conditions, _line in budget.scan(self.paths[INIT])}
        self.assertTrue({"plugin-service", "ble_service.sh"} <= init_keys, init_keys)

    def test_a_new_always_on_program_in_init_sh_fails(self):
        text = self.paths[INIT] + "\nif [ -x /data/codex/bin/codex_newd ]; then\n  /data/codex/bin/codex_newd &\nfi\n"
        problems = self.problems(**{INIT: text})
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("starts codex_newd, which the idle budget does not declare", problems[0])

    def test_a_new_program_in_each_installer_fails(self):
        for where in (PY, PS1, DESKTOP):
            text = self.paths[where] + "; /data/codex/new_service.sh >/dev/null 2>&1 &"
            problems = self.problems(**{where: text})
            self.assertEqual(len(problems), 1, (where, problems))
            self.assertIn(f"{where}: starts new_service.sh", problems[0])

    def test_a_new_job_of_a_declared_script_is_not_its_declared_job(self):
        # recovery_ap.sh monitor is declared; any other long-running use of
        # the same file is a new resident.
        text = self.paths[INIT] + "\n/data/codex/recovery_ap.sh watch &\n"
        problems = self.problems(**{INIT: text})
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("starts recovery_ap.sh", problems[0])

    def test_init_sh_starting_the_bluetooth_helpers_ungated_fails(self):
        text = self.paths[INIT]
        self.assertIn("if bt_keyboard_configured; then", text)
        ungated = text.replace("if bt_keyboard_configured; then", "if true; then")
        ungated = ungated.replace("codex_bt_pair_agent ] && bt_keyboard_configured; then", "codex_bt_pair_agent ]; then")
        problems = self.problems(**{INIT: ungated})
        self.assertEqual(len(problems), 2, problems)
        self.assertTrue(any("starts codex_bthid_keyboard without its setup gate" in p for p in problems), problems)
        self.assertTrue(any("starts codex_bt_pair_agent without its setup gate" in p for p in problems), problems)

    def test_legacy_tv_services_started_ungated_fail(self):
        for name in ("androidtv_service.sh", "webos_service.sh"):
            with self.subTest(service=name):
                text = self.paths[INIT] + f"\nif [ -x /data/codex/{name} ]; then\n  /data/codex/{name} >/dev/null 2>&1 &\nfi\n"
                problems = self.problems(**{INIT: text})
                self.assertTrue(any(f"starts {name} without its setup gate" in p for p in problems), problems)

    def test_an_installer_starting_the_text_runtime_ungated_fails(self):
        for where in (PY, PS1, DESKTOP):
            text = self.paths[where] + "\n" + BTHID_START
            problems = self.problems(**{where: text})
            self.assertEqual(len(problems), 1, (where, problems))
            self.assertIn("starts codex_bthid_keyboard without its setup gate", problems[0])

    def test_the_breadcrumb_loop_started_unconditionally_fails(self):
        text = self.paths[INIT] + "\n/data/codex/codex_breadcrumb.sh loop >/dev/null 2>&1 &\n"
        problems = self.problems(**{INIT: text})
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("starts codex_breadcrumb.sh loop without its setup gate", problems[0])

    def test_a_k6_program_that_loses_its_gate_fails(self):
        for name, (rel, marker) in budget.SELF_GATE.items():
            with self.subTest(program=name):
                def read(path, rel=rel, marker=marker):
                    text = (ROOT / path).read_text(encoding="utf-8")
                    return text.replace(marker, "true") if path == rel else text
                problems = budget.check_self_gates(read)
                self.assertEqual(len(problems), 1, problems)
                self.assertIn(name, problems[0])
                self.assertIn(rel, problems[0])

    def test_every_k6_only_program_has_a_gate_marker(self):
        k6 = {k for k, e in budget.RESIDENTS.items() if e["kind"] == budget.K6_ONLY}
        self.assertEqual(k6, set(budget.SELF_GATE))

    def test_codex_webui_starting_a_helper_ungated_fails(self):
        main_c = (ROOT / "payload/source/webui/main.c").read_text(encoding="utf-8")
        gated = "if (bt_keyboard_configured()) ensure_bt_keyboard_runtime();"
        self.assertIn(gated, main_c)
        problems = budget.check_webui_startup(main_c.replace(gated, "ensure_bt_keyboard_runtime();"))
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("without bt_keyboard_configured()", problems[0])

    def test_an_always_on_program_over_the_budget_fails(self):
        saved = dict(budget.RESIDENTS)
        try:
            budget.RESIDENTS["codex_newd"] = dict(kind=budget.ALWAYS, rss_kb=250)
            problems = budget.check_budget()
            self.assertEqual(len(problems), 1, problems)
            self.assertIn("over the idle budget", problems[0])
            # ... and the docs table has to list it too.
            docs = budget.check_docs((ROOT / budget.DOC).read_text(encoding="utf-8"))
            self.assertEqual(len(docs), 1, docs)
            self.assertIn("`codex_newd`", docs[0])
        finally:
            budget.RESIDENTS.clear()
            budget.RESIDENTS.update(saved)

    def test_a_path_is_not_a_start_when_it_is_an_argument(self):
        text = (
            "if [ -x /data/codex/bin/codex_newd ]; then\n"
            "  ln -s /data/codex/bin/codex_newd /cache/bin/newd\n"
            "  grep x /data/codex/new.sh >/dev/null 2>&1 < /data/codex/other.sh\n"
            "fi\n"
            "# /data/codex/bin/codex_commented &\n"
        )
        self.assertEqual(budget.scan(text), [])

    def test_a_k6_program_without_a_measured_rss_fails(self):
        self.assertEqual(budget.check_k6_declared(), [])
        with mock.patch.dict(budget.RESIDENTS, {"codex_newd": dict(kind=budget.K6_ONLY)}):
            problems = budget.check_k6_declared()
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("codex_newd is a 3.0 program with no measured idle RSS", problems[0])


# One sample of a real `qemu_test.sh idle-rss` log (2026-12-21), %s its number.
K6_SAMPLE = """\
K6RSS|%s|1|0|382|476|/bin/busybox|init
K6RSS|%s|45|1|381|140|/init|/init
K6RSS|%s|46|1|381|140|/init|/init
K6RSS|%s|47|46|381|580|/bin/busybox|/bin/sh --
K6RSS|%s|73|1|381|1300|/usr/sbin/wpa_supplicant|/usr/sbin/wpa_supplicant -s -iath0 -c /etc/wpa_supplicant.conf
K6RSS|%s|74|1|381|588|/bin/busybox|/bin/sh /usr/bin/netmonitor
K6RSS|%s|4259|74|20|380|/bin/busybox|sleep 30
K6RSS|%s|92|1|381|580|/bin/busybox|/bin/sh /data/codex/init.sh
K6RSS|%s|94|92|381|148|/data/codex/bin/plugin-service|/data/codex/bin/plugin-service
K6RSS|%s|100|94|380|336|/data/codex/bin/plugin-service|/data/codex/bin/plugin-service
K6RSS|%s|95|1|381|520|/bin/busybox|/bin/sh /data/codex/init.sh
K6RSS|%s|96|95|381|684|/bin/busybox|/bin/sh /data/codex/offline_egress_guard.sh monitor
K6RSS|%s|4471|96|0|380|/bin/busybox|sleep 2
K6RSS|%s|126|1|380|256|/data/codex/bin/dropbearmulti|/data/codex/bin/dropbear -K 300
K6RSS|%s|128|1|380|584|/bin/busybox|/bin/sh /data/codex/hubd_service.sh
K6RSS|%s|131|128|380|144|/data/codex/bin/codex_hubd|/data/codex/bin/codex_hubd
K6RSS|%s|135|1|380|188|/data/codex/bin/codex_webui|/data/codex/bin/codex_webui 8080
K6RSS|%s|148|135|380|124|/data/codex/bin/codex_webui|/data/codex/bin/codex_webui 8080
K6RSS|%s|141|1|380|644|/bin/busybox|/bin/sh /data/codex/recovery_ap.sh monitor
K6RSS|%s|4473|141|0|384|/bin/busybox|sleep 1
K6RSS|%s|263|1|372|96|/data/codex/bin/melodious-usbd|/usr/bin/usbhid -s
"""
K6_LOG = "K6GATE|ble|off\nK6GATE|plugins|off\n" + "".join(K6_SAMPLE.replace("%s", n) for n in budget.K6_SAMPLES)


class K6IdleRss(unittest.TestCase):
    def problems(self, old="", new="", extra=""):
        self.assertIn(old, K6_LOG)
        log = K6_LOG.replace(old, new) if old else K6_LOG
        return budget.check_k6_log(log + "".join(extra.replace("%s", n) for n in budget.K6_SAMPLES))[0]

    def test_a_recorded_log_passes_and_reports_what_is_gated_off(self):
        problems, report = budget.check_k6_log(K6_LOG.replace("\n", "\r\n"))
        self.assertEqual(problems, [])
        self.assertEqual(set(budget.k6_samples(K6_LOG)["2"]), set(budget.K6_RSS_KB))
        self.assertIn("codex_ble: not running, not measured (setup gate ble: off)", report)
        self.assertIn("plugin worker: not running, not measured (setup gate plugins: off)", report)

    def test_a_process_over_its_cap_fails(self):
        self.assertEqual([budget.k6_cap(kb) for kb in (1, 64, 65)], [64, 64, 128])
        self.assertEqual(self.problems("|144|/data/codex/bin/codex_hubd", "|192|/data/codex/bin/codex_hubd"), [])
        problems = self.problems("|144|/data/codex/bin/codex_hubd", "|196|/data/codex/bin/codex_hubd")
        self.assertEqual(problems, ["codex_hubd: 196 / 196 / 196 kB, over its cap of 192 kB."])

    def test_a_missing_process_fails(self):
        problems = self.problems("|/data/codex/bin/codex_hubd|", "|/bin/other|")
        self.assertEqual(problems, ["codex_hubd runs on every 3.0 hub, but was not measured in every sample "
                                    "(missing / missing / missing kB)."])
        # In one sample only, and a log that measured nothing at all.
        self.assertEqual(len(self.problems("K6RSS|3|263|", "K6RSS|x|263|")), 1)
        self.assertEqual(sum("runs on every 3.0 hub" in p for p in budget.check_k6_log("")[0]), len(budget.K6_RSS_KB))

    def test_an_undeclared_resident_fails_and_a_passing_command_does_not(self):
        newd = "K6RSS|%s|900|1|380|300|/data/codex/bin/codex_newd|/data/codex/bin/codex_newd\n"
        problems = self.problems(extra=newd)
        self.assertEqual(problems, ["codex_newd keeps running (300 / 300 / 300 kB) and is not declared in K6_RSS_KB."])
        self.assertEqual(self.problems(extra=newd.replace("|380|", "|2|")), [])

    def test_a_gated_program_may_only_be_absent_with_its_gate_off(self):
        for state in ("K6GATE|ble|on", ""):
            problems = self.problems("K6GATE|ble|off", state)
            self.assertEqual([p.split()[0] for p in problems], ["ble_service.sh", "codex_ble"], problems)
        problems = self.problems(
            extra="K6RSS|%s|902|1|380|500|/data/codex/bin/codex_ble|/data/codex/bin/codex_ble --device 1\n")
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("codex_ble is not measured", problems[0])

    def test_the_docs_table_lists_what_every_3_0_hub_runs(self):
        doc = (ROOT / budget.DOC).read_text(encoding="utf-8")
        problems = budget.check_docs(doc.replace("`melodious-usbd`", "the USB daemon"))
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("`melodious-usbd`", problems[0])


if __name__ == "__main__":
    unittest.main()
