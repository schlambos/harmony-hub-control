"""Protocols the account lacks arrive by briefly adding the device (#285). No network or real sign-in."""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import harmony_catalog as hc  # noqa: E402

FIXTURE = json.loads((Path(__file__).resolve().parent / "fixtures" / "arcam-avr390-rc5.json").read_text(encoding="utf-8"))
RC5 = FIXTURE["protocol"]
ARCAM_COMMANDS = [{k: v for k, v in c.items() if k != "_rc5"} for c in FIXTURE["commands"]]
SAMSUNG_686 = {
    "__type": "IrProtocol", "Id-": 686, "Name": "Samsung 16 and 20 Bit", "CarrierFrequency": 38000,
    "IRSegments": [{"Header": [{"Value": 4500, "Type": 1}, {"Value": 4480, "Type": 0}],
                    "Payload": {"NumberOfBits": 16, "Encodings": [], "ToggleBit": None, "EncodingType": 0},
                    "Trailer": [], "TotalLength": 0, "Name": "Samsung 16 and 20 Bit"}],
    "CodeSegments": [], "KeyCode": {"Start": None, "Repeat": [{"SegmentType": 1, "SegmentName": "Samsung 16 and 20 Bit"}], "Finish": None},
}
SAMSUNG_COMMANDS = [{"Name": "PowerToggle", "KeyCode": "G:Samsung 16 and 20 Bit:()(0x0CF0_1x00EF1)():3", "ProtocolId": 686}]
ACCOUNT = "acct-secret-123"
SVC = "https://svcs.myharmony.com"
OPS = [
    {"Identifier": "DeviceManager/SearchGlobalDevices", "Address": f"{SVC}/HarmonyPlatform/DeviceManager.svc/json/", "Name": "SearchGlobalDevices"},
    {"Identifier": "DeviceManager/GetGlobalDevices", "Address": f"{SVC}/HarmonyPlatform/DeviceManager.svc/json/", "Name": "GetGlobalDevices"},
    {"Identifier": "DeviceManager/GetCommands", "Address": f"{SVC}/HarmonyPlatform/DeviceManager.svc/json/", "Name": "GetCommands"},
    {"Identifier": "UserAccountDirector/ProtocolList", "Address": f"{SVC}/UserAccountDirectorPlatform/UserAccountDirector.svc/json/Account/{{accountId}}/", "Name": "ProtocolList"},
    {"Identifier": "UserAccountDirector/SimpleRestGetDeviceList", "Address": f"{SVC}/UserAccountDirectorPlatform/UserAccountDirector.svc/json/Account/{{accountId}}/", "Name": "SimpleRestGetDeviceList"},
    {"Identifier": "UserAccountDirector/SimpleRestSaveDeviceAndFeatures", "Address": f"{SVC}/UserAccountDirectorPlatform/UserAccountDirector.svc/json/Account/{{accountId}}/", "Name": "SimpleRestSaveDeviceAndFeatures"},
    {"Identifier": "DeletionManager/DeleteDevices", "Address": f"{SVC}/SyncPlatform/DeletionManager.svc/json/", "Name": "DeleteDevices"},
    {"Identifier": "AccountManager/GetMyHousehold", "Address": f"{SVC}/HarmonyPlatform/AccountManager.svc/json/", "Name": "GetMyHousehold"},
]
LB = SVC  # Discovery's host, used as given (#470; was lb-svcs.myharmony.com)
UAD = f"{LB}/UserAccountDirectorPlatform/UserAccountDirector.svc/json2/Account/{ACCOUNT}"


class FakeLogitech:
    """Logitech as the live probe showed it: the account's ProtocolList holds
    the protocols of the devices on the account, nothing more."""

    def __init__(self, *, devices=None, protocols_by_global=None, commands=None, global_id=337037,
                 save_status=200, delete_status=200, lag_reads=0, ops=OPS, remotes=None, household_status=200):
        self.devices = {d["Id-"]: d for d in (devices or [])}
        self.protocols_by_global = protocols_by_global if protocols_by_global is not None else {337037: [RC5], 523365: [SAMSUNG_686]}
        self.commands = commands or ARCAM_COMMANDS
        self.global_id = global_id
        self.save_status, self.delete_status, self.lag_reads = save_status, delete_status, lag_reads
        self.ops = ops
        self.remotes = [{"Id-": 15390924, "SkinId": 106, "IsActiveRemote": True}] if remotes is None else remotes
        self.household_status = household_status
        self.calls = []
        self.next_id = 90000001
        self.protocol_reads_since_save = 0

    def __enter__(self):
        return self

    def __exit__(self, *_):
        return None

    def _protocols(self):
        out, seen = [], set()
        lagging = self.protocol_reads_since_save <= self.lag_reads
        for d in self.devices.values():
            if d.get("_new") and lagging:
                continue
            for p in self.protocols_by_global.get(d.get("ParentDevice-"), []):
                if p["Id-"] not in seen:
                    seen.add(p["Id-"])
                    out.append(p)
        return out

    def get(self, url, *, token=None, headers=None):
        self.calls.append(("GET", url, None))
        if url == f"{UAD}/ProtocolList":
            self.protocol_reads_since_save += 1
            return 200, {"Protocols": self._protocols()}
        if url == f"{UAD}/SimpleRestGetDeviceList":
            return 200, {"DevicesWithFeatures": [{"Device": d, "DeviceFeatures": []} for d in self.devices.values()]}
        return 404, None

    def post(self, url, payload, *, token=None, headers=None):
        self.calls.append(("POST", url, payload))
        if url == hc.HARMONY_SIGNIN_URL:
            return 200, {"AccountId": ACCOUNT}
        if url == hc.DISCOVERY_URL:
            return 200, {"GetJsonOperationsResult": self.ops}
        if url.endswith("/json2/SearchGlobalDevices"):
            return 200, {"SearchGlobalDevicesResult": {"Matches": [FIXTURE["match"] if self.global_id == 337037 else
                                                                   {"Id-": self.global_id, "Manufacturer": "Samsung", "DeviceModel": "HW-Q990D"}]}}
        if url.endswith("/json2/GetGlobalDevices"):
            return 200, {"GetGlobalDevicesResult": [FIXTURE["global_device"] if self.global_id == 337037 else
                                                    {"Id": self.global_id, "DefaultGlobalLanguageVersionId": 251247}]}
        if url.endswith("/json/GetGlobalLanguageCommands"):
            return 200, {"GetGlobalLanguageCommandsResult": self.commands}
        if url == f"{UAD}/SimpleRestSaveDeviceAndFeatures":
            if self.save_status != 200:
                return self.save_status, {"Message": "Device limit reached"}
            device = dict(payload["deviceList"][0]["Device"], **{"Id-": self.next_id, "_new": True})
            self.next_id += 1
            self.devices[device["Id-"]] = device
            self.protocol_reads_since_save = 0
            return 200, {"DevicesWithFeatures": [{"Device": d} for d in self.devices.values()]}
        if url == f"{LB}/HarmonyPlatform/AccountManager.svc/json2/GetMyHousehold":
            if self.household_status != 200:
                return self.household_status, {"Message": "Internal Error"}
            return 200, {"GetMyHouseholdResult": {"Accounts": [
                {"Id-": ACCOUNT, "IsRemoved": False, "ProductIdentifier": "97", "Remotes": self.remotes}]}}
        if url == f"{LB}/SyncPlatform/DeletionManager.svc/json/DeleteDevices":
            if self.delete_status != 200:
                return self.delete_status, {"Message": "Internal Error"}
            for item in payload["deviceIds"]:
                self.devices.pop(item["Value"], None)
            return 200, {"DeleteDevicesResult": True}
        return 400, {"Message": f"unexpected {url}"}


def package(fake, manufacturer="Arcam", model="AVR390", *, allow=True, asked=None, log=None):
    """fetch_package against `fake` with the user's answer `allow`, recording
    sleeps instead of sleeping and each consent question in `asked`."""
    session = hc.HarmonySession(ACCOUNT, hc.LipTokens("tok", "id"))
    sleeps = []
    asked = asked if asked is not None else []
    original = hc.fetch_needed_protocols

    def no_sleep(catalog, commands, **kw):
        return original(catalog, commands, sleep=sleeps.append, **kw)

    def confirm(device_name, protocols):
        asked.append((device_name, protocols))
        return allow

    hc.fetch_needed_protocols = no_sleep
    try:
        return hc.fetch_package(fake, session, manufacturer, model, confirm=confirm, log=log), sleeps
    finally:
        hc.fetch_needed_protocols = original


def writes(fake):
    return [c for c in fake.calls if c[0] == "POST" and ("SimpleRestSave" in c[1] or "DeleteDevices" in c[1])]


class AccountAddTests(unittest.TestCase):
    def test_arcam_rc5_arrives_and_the_account_is_left_as_it_was(self):
        existing = {"Id-": 111, "Name": "Living Room TV", "ParentDevice-": 523365}
        fake = FakeLogitech(devices=[existing])
        asked, log = [], []
        pkg, sleeps = package(fake, asked=asked, log=log.append)
        self.assertEqual(asked, [("Melodious temp Arcam AVR390", ["Philips RC5 13 Bit Toggle"])])
        self.assertEqual(log, [
            'Logitech account devices before: 111 "Living Room TV"',
            'ADDED 90000001 "Melodious temp Arcam AVR390"',
            "FETCHED 674 Philips RC5 13 Bit Toggle",
            "REMOVED 90000001",
            'Logitech account devices after: 111 "Living Room TV" (same as before)',
        ])
        household = [c for c in fake.calls if c[1].endswith("/GetMyHousehold")]
        self.assertEqual([(c[0], c[2]) for c in household], [("POST", None)])
        res = pkg["resources"]
        self.assertEqual([p["Id-"] for p in res["protocols"]], [674])
        note = res["protocol_fetch"]
        self.assertEqual(note["missing"], [])
        self.assertEqual(note["found"], ["Philips RC5 13 Bit Toggle"])
        self.assertIn("SimpleRestSaveDeviceAndFeatures", note["sources"]["Philips RC5 13 Bit Toggle"])
        add = note["account_add"]
        self.assertEqual((add["status"], add["removed"], add["device_name"]), ("ok", True, "Melodious temp Arcam AVR390"))
        self.assertEqual(list(fake.devices), [111])
        self.assertEqual(sleeps, [])
        saves = [c for c in fake.calls if c[1].endswith("SimpleRestSaveDeviceAndFeatures")]
        self.assertEqual(len(saves), 1)
        device = saves[0][2]["deviceList"][0]["Device"]
        self.assertEqual((device["ParentDevice-"], device["GlobalDeviceVersionId-"], device["Transport"], device["ControlPort"]), (337037, 337037, 1, 1))
        self.assertEqual(saves[0][2]["accountId"], ACCOUNT)
        deletes = [c for c in fake.calls if c[1].endswith("DeleteDevices")]
        self.assertEqual(deletes[0][2], {"accountId": {"Value": ACCOUNT}, "deviceIds": [{"Value": 90000001}]})
        self.assertNotIn(ACCOUNT, json.dumps(pkg))
        lines = hc.protocol_report_lines(note)
        self.assertEqual(lines[0], "Protocol Philips RC5 13 Bit Toggle (674): fetched via UserAccountDirector/SimpleRestSaveDeviceAndFeatures "
                                   "then UserAccountDirector/ProtocolList (device added to your Logitech account, then removed).")
        self.assertIn("has been removed", lines[1])

    def test_a_protocol_already_on_the_account_needs_no_write(self):
        fake = FakeLogitech(devices=[{"Id-": 5, "ParentDevice-": 523365}], commands=SAMSUNG_COMMANDS, global_id=523365)
        pkg, _ = package(fake, "Samsung", "HW-Q990D")
        self.assertEqual([p["Id-"] for p in pkg["resources"]["protocols"]], [686])
        self.assertNotIn("account_add", pkg["resources"]["protocol_fetch"])
        self.assertEqual(writes(fake), [])
        self.assertEqual(hc.protocol_report_lines(pkg["resources"]["protocol_fetch"]),
                         ["Protocol Samsung 16 and 20 Bit (686): fetched via UserAccountDirector/ProtocolList (already on your Logitech account)."])

    def test_a_protocol_built_into_the_hub_needs_no_write_or_question(self):
        fake = FakeLogitech(commands=SAMSUNG_COMMANDS, global_id=523365)
        asked = []
        pkg, _ = package(fake, "Samsung", "HW-Q990D", asked=asked)
        note = pkg["resources"]["protocol_fetch"]
        self.assertEqual(pkg["resources"]["protocols"], [])
        self.assertEqual(note["missing"], [])
        self.assertNotIn("account_add", note)
        self.assertEqual((asked, writes(fake)), ([], []))
        self.assertEqual(hc.protocol_report_lines(note),
                         ["Protocol Samsung 16 and 20 Bit (686): built into the Melodious hub, nothing to fetch."])

    def test_without_consent_nothing_is_written_and_the_fix_is_named(self):
        fake = FakeLogitech()
        asked = []
        pkg, _ = package(fake, allow=False, asked=asked)
        note = pkg["resources"]["protocol_fetch"]
        self.assertEqual(len(asked), 1)
        self.assertEqual(writes(fake), [])
        self.assertFalse([c for c in fake.calls if c[1].endswith("SimpleRestGetDeviceList")])
        self.assertEqual(note["account_add"]["status"], "declined")
        self.assertEqual(note["missing"], ["Philips RC5 13 Bit Toggle"])
        self.assertIn("Run again with --allow-account-write (or answer yes)", hc.protocol_report_lines(note)[0])

    def test_an_account_with_no_hub_is_never_written_to_and_says_why(self):
        for remotes in ([], [{"Id-": 1, "IsActiveRemote": False}]):
            fake = FakeLogitech(remotes=remotes)
            asked = []
            pkg, _ = package(fake, asked=asked)
            note = pkg["resources"]["protocol_fetch"]
            self.assertEqual((asked, writes(fake), fake.devices), ([], [], {}))
            self.assertEqual(note["account_add"]["status"], "no-hub")
            self.assertEqual(hc.protocol_report_lines(note)[0],
                             "Protocol Philips RC5 13 Bit Toggle (674): NOT fetched. This Logitech account has no Harmony "
                             "hub or remote registered, and Logitech only adds devices to an account that has one, so it "
                             "can't provide this protocol. Nothing was added to the account.")
        fake = FakeLogitech(household_status=500)
        pkg, _ = package(fake)
        self.assertEqual(writes(fake), [])
        self.assertIn("could not check the Logitech account for a Harmony hub", pkg["resources"]["protocol_fetch"]["account_add"]["detail"])

    def test_consent_comes_from_the_flag_or_an_interactive_yes(self):
        class Tty:
            def __init__(self, tty):
                self.tty = tty

            def isatty(self):
                return self.tty

        never = lambda _prompt: self.fail("must not ask")  # noqa: E731
        self.assertTrue(hc.account_write_consent(True, stdin=Tty(False), ask=never)("D", ["P"]))
        self.assertFalse(hc.account_write_consent(False, stdin=Tty(False), ask=never)("D", ["P"]))
        prompts = []
        yes = hc.account_write_consent(False, stdin=Tty(True), ask=lambda p: prompts.append(p) or "y")
        self.assertTrue(yes("Melodious temp Arcam AVR390", ["Philips RC5 13 Bit Toggle"]))
        self.assertEqual(prompts, ['Philips RC5 13 Bit Toggle isn\'t on your Logitech account. To get it, Melodious will '
                                   'briefly add "Melodious temp Arcam AVR390" to your Logitech account and then remove it. '
                                   'Continue? [y/N] '])
        self.assertFalse(hc.account_write_consent(False, stdin=Tty(True), ask=lambda p: "")("D", ["P"]))

    def test_a_slow_protocol_list_is_read_again(self):
        fake = FakeLogitech(lag_reads=1)
        pkg, sleeps = package(fake)
        self.assertEqual([p["Id-"] for p in pkg["resources"]["protocols"]], [674])
        self.assertEqual(sleeps, [hc.PROTOCOL_LIST_RETRY_S])
        self.assertEqual(fake.devices, {})

    def test_logitech_listing_nothing_is_said_plainly_and_the_device_still_goes(self):
        fake = FakeLogitech(protocols_by_global={})
        pkg, sleeps = package(fake)
        note = pkg["resources"]["protocol_fetch"]
        self.assertEqual(note["missing"], ["Philips RC5 13 Bit Toggle"])
        self.assertEqual(len(sleeps), hc.PROTOCOL_LIST_TRIES - 1)
        self.assertEqual(fake.devices, {})
        self.assertEqual(hc.protocol_report_lines(note)[0],
                         "Protocol Philips RC5 13 Bit Toggle (674): NOT fetched. Logitech didn't list it for this device, "
                         "even with the device added to the account.")

    def test_a_refused_add_changes_nothing_and_says_why(self):
        fake = FakeLogitech(save_status=400)
        pkg, _ = package(fake)
        add = pkg["resources"]["protocol_fetch"]["account_add"]
        self.assertEqual((add["status"], add["added_ids"]), ("failed", []))
        self.assertIn("Device limit reached", add["detail"])
        self.assertFalse([c for c in fake.calls if c[1].endswith("DeleteDevices")])
        self.assertIn("NOT fetched. Logitech didn't provide it: Logitech didn't add the device to the account",
                      hc.protocol_report_lines(pkg["resources"]["protocol_fetch"])[0])

    def test_a_failed_removal_is_a_loud_warning(self):
        fake = FakeLogitech(delete_status=500)
        pkg, _ = package(fake)
        note = pkg["resources"]["protocol_fetch"]
        self.assertEqual([p["Id-"] for p in pkg["resources"]["protocols"]], [674])
        self.assertFalse(note["account_add"]["removed"])
        self.assertTrue(hc.protocol_report_lines(note)[-1].startswith('WARNING: "Melodious temp Arcam AVR390" was added to your Logitech account'))

    def test_devices_already_on_the_account_are_never_removed(self):
        twin = {"Id-": 7, "Name": "Melodious temp Arcam AVR390", "ParentDevice-": 999}
        fake = FakeLogitech(devices=[twin])
        package(fake)
        self.assertEqual(list(fake.devices), [7])
        deletes = [c for c in fake.calls if c[1].endswith("DeleteDevices")]
        self.assertEqual([d[2]["deviceIds"] for d in deletes], [[{"Value": 90000001}]])

    def test_without_the_account_operations_nothing_is_written(self):
        fake = FakeLogitech(ops=[o for o in OPS if o["Identifier"] != "DeletionManager/DeleteDevices"])
        pkg, _ = package(fake)
        add = pkg["resources"]["protocol_fetch"]["account_add"]
        self.assertEqual(add["status"], "not-offered")
        self.assertFalse([c for c in fake.calls if "SimpleRestSave" in c[1]])

    def test_cli_prints_one_line_per_protocol(self):
        fake = FakeLogitech()
        saved = hc.JsonClient, hc.ensure_session
        hc.JsonClient = lambda: fake
        hc.ensure_session = lambda client, token_file, cid: hc.HarmonySession(ACCOUNT, hc.LipTokens("tok", "id"))
        try:
            with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(hc.main(["arcam", "avr390", "--allow-account-write", "--output", tmp]), 0)
        finally:
            hc.JsonClient, hc.ensure_session = saved
        text = out.getvalue()
        order = [text.index(s) for s in ("devices before:", "ADDED 90000001", "FETCHED 674", "REMOVED 90000001",
                                         "devices after: none (same as before)", "Protocol Philips RC5")]
        self.assertEqual(order, sorted(order))
        self.assertIn("5 commands, 1 protocol for Arcam AVR390", text)
        self.assertIn("Protocol Philips RC5 13 Bit Toggle (674): fetched via UserAccountDirector/SimpleRestSaveDeviceAndFeatures", text)
        self.assertNotIn(ACCOUNT, text)


if __name__ == "__main__":
    unittest.main()
