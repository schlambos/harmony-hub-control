"""The read-only protocol-source probe. No network, token files, or real sign-in."""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import probe_protocol_sources as probe  # noqa: E402
from harmony_catalog import DISCOVERY_URL, HARMONY_SIGNIN_URL, HarmonySession, LipTokens, parse_operations  # noqa: E402

ACCOUNT = "acct-secret-123"
RC5 = {
    "__type": "IrProtocol",
    "Id-": 41,
    "Name": "Philips RC5 13 Bit Toggle",
    "CarrierFrequency": 36000,
    "IRSegments": [{"Header": [], "Payload": {"NumberOfBits": 13, "Encodings": []}, "Trailer": [], "TotalLength": 113778,
                    "Name": "Philips RC5 13 Bit Toggle"}],
    "CodeSegments": [],
    "KeyCode": {"Start": None, "Repeat": [{"SegmentType": 1, "SegmentName": "Philips RC5 13 Bit Toggle"}], "Finish": None},
}
# The three protocol-capable reads exactly as Logitech's discovery listed them on 2026-11-28.
OPS = [
    {"Identifier": "DeviceManager/SearchGlobalDevices", "Address": "https://svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json/", "Name": "SearchGlobalDevices"},
    {"Identifier": "DeviceManager/GetGlobalDevices", "Address": "https://svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json/", "Name": "GetGlobalDevices"},
    {"Identifier": "DeviceManager/GetCommands", "Address": "https://svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json/", "Name": "GetCommands"},
    {"Identifier": "UserAccountDirector/ProtocolList", "Address": "https://svcs.myharmony.com/UserAccountDirectorPlatform/UserAccountDirector.svc/json/Account/{accountId}/", "Name": "ProtocolList"},
    {"Identifier": "DeviceManager/ProtocolList", "Address": "https://svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json/Account/{accountId}/", "Name": "ProtocolList"},
    {"Identifier": "DeviceManager/GetGlobalDevicesByAccountAndGlobalDeviceID",
     "Address": "https://svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json/GetGlobalDevicesByAccountAndGlobalDeviceID?accountId={accountId}",
     "Name": "GetGlobalDevicesByAccountAndGlobalDeviceID"},
]
READ_ENDPOINTS = ("/signin", "/GetJsonOperations", "/SearchGlobalDevices", "/GetGlobalDevices",
                  "/GetGlobalLanguageCommands", "/ProtocolList", "/GetGlobalDevicesByAccountAndGlobalDeviceID")


class FakeClient:
    """Logitech as an Arcam AVR390 owner would see it: the account list lacks
    RC5 and DeviceManager's list has it (one possible answer of the probe)."""

    def __init__(self):
        self.calls = []

    def __enter__(self):
        return self

    def __exit__(self, *_):
        return None

    def post(self, url, payload, *, token=None, headers=None):
        self.calls.append(("POST", url, payload))
        if url == HARMONY_SIGNIN_URL:
            return 200, {"AccountId": ACCOUNT}
        if url == DISCOVERY_URL:
            return 200, {"GetJsonOperationsResult": OPS}
        if url.endswith("/SearchGlobalDevices"):
            return 200, {"SearchGlobalDevicesResult": {"Matches": [{"Id-": 9001, "Manufacturer": "Arcam", "DeviceModel": "AVR390"}]}}
        if url.endswith("/GetGlobalDevices"):
            return 200, {"GetGlobalDevicesResult": [{"Id": 9001, "DefaultGlobalLanguageVersionId": 77}]}
        if url.endswith("/GetGlobalLanguageCommands"):
            return 200, {"GetGlobalLanguageCommandsResult": [
                {"Name": "PowerToggle", "KeyCode": "G:Philips RC5 13 Bit Toggle:(0x10C)()():3", "ProtocolId": 41},
                {"Name": "Mute", "KeyCode": "G:Philips RC5 13 Bit Toggle:(0x10D)()():3", "ProtocolId": 41},
            ]}
        return 400, {"Message": "Bad request shape"}

    def get(self, url, *, token=None, headers=None):
        self.calls.append(("GET", url, None))
        if "UserAccountDirector.svc" in url:
            return 200, {"Protocols": []}
        if "DeviceManager.svc/json2/Account/" in url:
            return 200, {"Protocols": [RC5]}
        return 404, None


class ProbeTests(unittest.TestCase):
    def test_needed_protocols_reads_ids_and_names(self):
        self.assertEqual(probe.needed_protocols([
            {"KeyCode": "G:Philips RC5 13 Bit Toggle:(0x10C)()():3", "ProtocolId": 41},
            {"KeyCode": "G:Sony 15 Bit:()(0x480C)():3", "ProtocolId": 17},
            {"KeyCode": None, "Raw": "x", "ProtocolId": 0},
            "junk",
        ]), {41: "Philips RC5 13 Bit Toggle", 17: "Sony 15 Bit"})

    def test_attempts_fill_the_account_and_skip_absent_operations(self):
        ops = parse_operations({"GetJsonOperationsResult": OPS})
        plan = probe.attempts(ops, ACCOUNT, 9001)
        self.assertEqual({p[0] for p in plan}, {probe.USER_PROTOCOL_LIST, probe.DEVICE_PROTOCOL_LIST, probe.BY_ACCOUNT_AND_GLOBAL_ID})
        for _, method, shown, real, _ in plan:
            self.assertIn(method, ("GET", "POST"))
            self.assertNotIn(ACCOUNT, shown)
            self.assertIn(ACCOUNT, real)
            self.assertTrue(real.startswith("https://lb-svcs.myharmony.com/"), real)
        self.assertIn("https://lb-svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json2/Account/acct-secret-123/ProtocolList",
                      [p[3] for p in plan])
        self.assertIn("https://lb-svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json/GetGlobalDevicesByAccountAndGlobalDeviceID?accountId=acct-secret-123",
                      [p[3] for p in plan])
        del ops[probe.DEVICE_PROTOCOL_LIST]
        self.assertNotIn(probe.DEVICE_PROTOCOL_LIST, {p[0] for p in probe.attempts(ops, ACCOUNT, 9001)})

    def test_main_reports_the_source_reads_only_and_hides_the_account(self):
        fake = FakeClient()
        saved = probe.JsonClient, probe.ensure_session
        probe.JsonClient = lambda: fake
        probe.ensure_session = lambda client, token_file, cid: HarmonySession(ACCOUNT, LipTokens("tok", "id"))
        try:
            with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(probe.main(["arcam", "avr390", "--output", tmp]), 0)
                dumps = "".join(p.read_text(encoding="utf-8") for p in sorted(Path(tmp).glob("attempt-*.json")))
        finally:
            probe.JsonClient, probe.ensure_session = saved
        text = out.getvalue()
        self.assertIn("Needs: Philips RC5 13 Bit Toggle (41)", text)
        self.assertIn("Philips RC5 13 Bit Toggle (41): FETCHED from DeviceManager/ProtocolList (GET https://lb-svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json2/Account/{accountId}/ProtocolList)", text)
        self.assertNotIn(ACCOUNT, text)
        self.assertNotIn(ACCOUNT, dumps)
        self.assertIn("Philips RC5 13 Bit Toggle", dumps)
        for method, url, _ in fake.calls:
            path = url.split("?", 1)[0]
            self.assertTrue(path.endswith(READ_ENDPOINTS), f"{method} {url} is not a read")

    def test_main_says_plainly_when_nothing_delivers(self):
        fake = FakeClient()
        fake.get = lambda url, *, token=None, headers=None: (200, {"Protocols": []})
        saved = probe.JsonClient, probe.ensure_session
        probe.JsonClient = lambda: fake
        probe.ensure_session = lambda client, token_file, cid: HarmonySession(ACCOUNT, LipTokens("tok", "id"))
        try:
            with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()) as out:
                probe.main(["arcam", "avr390", "--output", tmp])
        finally:
            probe.JsonClient, probe.ensure_session = saved
        self.assertIn("Philips RC5 13 Bit Toggle (41): NOT returned by any read operation", out.getvalue())
        self.assertIn('HTTP 400 "Bad request shape"', out.getvalue())


if __name__ == "__main__":
    unittest.main()
