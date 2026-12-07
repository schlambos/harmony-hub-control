"""Compatibility with two open upstream PRs (no real hub).

- #286 (fix/transport-bitmask, 48bac81c): Device.Transport is a bitmask.
  Labels and what the gateway can send are checked separately.
- #290 (feature/device-pairing, 5150012): which engine refusals mean the
  device needs pairing again; everything else keeps its own meaning.
"""

import asyncio
import json

import pytest

from fakehub import FakeHub, load_fixture
from helpers import environment, run
from melodious_gateway.catalog import CatalogError, build_catalog, transport_bits
from melodious_gateway.hbus import HubReply
from melodious_gateway.problems import engine_problem


def device(device_id, transport=..., *, commands, manufacturer="Example", auto=None, missing=False):
    raw = {"Id-": int(device_id), "Name": f"Device {device_id}", "Manufacturer": manufacturer, "Model": "M",
           "DeviceTypeDisplayName": "Television"}
    if transport is not ...:
        raw["Transport"] = transport
    if auto:
        raw["AutoDetectedDevice"] = {"Id": auto}
    cmds = []
    for name, kind in commands:
        cmd = {"Name": name, "Action": "{}", "FunctionGroupId": 0}
        if kind is not ...:
            cmd["TransportType"] = kind
        cmds.append(cmd)
    return {"Device": raw, "Commands": cmds}


def build(entries):
    config = load_fixture()
    config["deviceList"]["DevicesWithFeatures"] = entries
    for a in config["activityList"]["Activities"]:
        a["Roles"] = []
    config["mapList"]["ButtonMaps"] = []
    return build_catalog(config, 1)


FIXTURES = [
    # id, Transport, commands (name, TransportType), manufacturer, AutoDetectedDevice.Id
    ("201", ..., [("PowerToggle", ...), ("VolumeUp", ...)], "Example", None),  # stock IR default
    ("202", 1, [("PowerToggle", 1), ("VolumeUp", 1)], "Example", None),
    ("203", 32, [("Home", 32), ("Select", ...)], "NVIDIA", None),  # stock Bluetooth HID
    ("204", 33, [("PowerToggle", 1), ("Home", 32), ("Select", ...)], "NVIDIA", None),  # Bluetooth + IR
    ("205", 64, [("Home", 64), ("Select", ...)], "Roku", None),  # IP only, not Home Assistant
    ("206", 65, [("PowerOn", 64), ("InputHdmi1", 1), ("VolumeUp", ...)], "Sony", None),  # IP + IR fallback
    ("207", 64, [("On", 64)], "Example", "melodious-ha-hall"),  # Home Assistant by tag
    ("208", 64, [("On", 64)], "Home Assistant", None),  # Home Assistant by manufacturer
    ("209", 64, [("Home", 64)], "Google", "melodious-androidtv-209"),
    ("210", 64, [("Home", 64)], "LG", "melodious-webos-210"),
    ("211", 64, [("Wake", 64)], "Nintendo", "melodious-switch2-211"),
    ("212", 64, [("Home", 64)], "Melodious", "melodious-bt-212"),
    ("213", True, [("PowerToggle", 1)], "Example", None),
    ("214", "65", [("PowerToggle", 1)], "Example", None),
    ("215", 64.5, [("PowerToggle", 1)], "Example", None),
    ("216", 0, [("PowerToggle", 1)], "Example", None),
    ("217", 65, [("PowerToggle", True), ("Home", "64"), ("Menu", 2.5)], "Sony", None),  # invalid command values
    ("218", None, [("PowerToggle", None)], "Example", None),  # null reads as missing
    ("219", 97, [("Home", 64), ("Select", ...)], "Example", None),  # IP + Bluetooth + IR
    ("220", 129, [("PowerToggle", 1), ("Select", ...)], "Example", None),  # IR + an unknown bit
]


@pytest.fixture(scope="module")
def devices():
    catalog = build([device(i, t, commands=c, manufacturer=m, auto=a) for i, t, c, m, a in FIXTURES])
    return catalog, {d["id"]: d for d in catalog.public["devices"]}


def commands(d):
    return {c["name"]: (c["supported"], c["unsupportedReason"], c["transportBits"]) for c in d["commands"]}


def test_transport_values_are_read_as_the_hub_reads_them():
    assert transport_bits(None) == 1
    for value in (1, 32, 33, 64, 65, 97, 129):
        assert transport_bits(value) == value
    for value in (True, False, "65", "1", 64.5, 1.0, 0, -1, 2 ** 31, [1], {"a": 1}):
        assert transport_bits(value) is None, value


def test_labels_keep_the_whole_bitmask(devices):
    _, d = devices
    expect = {
        "201": (1, ["ir"], "ir"), "202": (1, ["ir"], "ir"), "203": (32, ["bluetooth"], "bluetooth"),
        "204": (33, ["ir", "bluetooth"], "bluetooth"), "205": (64, ["ip"], "ip"), "206": (65, ["ir", "ip"], "ip"),
        "207": (64, ["ip"], "ip"), "209": (64, ["ip"], "ip"), "213": (None, [], "other"), "214": (None, [], "other"),
        "215": (None, [], "other"), "216": (None, [], "other"), "218": (1, ["ir"], "ir"),
        "219": (97, ["ir", "bluetooth", "ip"], "bluetooth"), "220": (129, ["ir"], "ir"),
    }
    for device_id, (bits, names, label) in expect.items():
        assert (d[device_id]["transportBits"], d[device_id]["transports"], d[device_id]["transport"]) == \
            (bits, names, label), device_id
    # The network identities stay apart; a Roku or a Sony is no Home Assistant device.
    assert d["205"]["network"] is None and d["206"]["network"] is None
    assert d["207"]["network"] == "home_assistant"
    assert [d[i]["network"] for i in ("209", "210", "211", "212")] == ["android_tv", "webos_tv", "switch2_wake",
                                                                        "hub_bluetooth"]
    assert d["208"]["manufacturer"] == "Home Assistant" and d["208"]["network"] is None


def test_what_can_be_sent_is_decided_per_command(devices):
    catalog, d = devices
    ok = (True, None)
    assert {k: v[:2] for k, v in commands(d["201"]).items()} == {"PowerToggle": ok, "VolumeUp": ok}
    assert commands(d["201"])["VolumeUp"][2] == 1
    bt = (False, "bluetooth_preconnect_required")
    assert {k: v[:2] for k, v in commands(d["203"]).items()} == {"Home": bt, "Select": bt}
    assert (d["203"]["supported"], d["203"]["unsupportedReason"]) == bt
    # Bluetooth + IR: the IR command goes, the Bluetooth one doesn't, an unlabelled one can't be told apart.
    c = commands(d["204"])
    assert c["PowerToggle"] == (True, None, 1)
    assert c["Home"] == (False, "bluetooth_preconnect_required", 32)
    assert c["Select"] == (False, "command_transport_unknown", None)
    assert d["204"]["supported"] is True and d["204"]["unsupportedReason"] is None
    assert commands(d["205"]) == {"Home": (True, None, 64), "Select": (True, None, 64)}
    # Sony's 65: IP and IR commands both go through the engine; an unlabelled one too.
    assert commands(d["206"]) == {"PowerOn": (True, None, 64), "InputHdmi1": (True, None, 1),
                                  "VolumeUp": (True, None, None)}
    for device_id in ("207", "208", "209", "210", "211", "212", "218"):
        assert d[device_id]["supported"] is True, device_id
    for device_id in ("213", "214", "215", "216"):
        assert (d[device_id]["supported"], d[device_id]["unsupportedReason"]) == (False, "invalid_transport")
    # Invalid command values are not coerced: unknown, then the device's own transport decides (65: fine).
    assert commands(d["217"]) == {"PowerToggle": (True, None, None), "Home": (True, None, None),
                                  "Menu": (True, None, None)}
    assert commands(d["219"])["Home"] == (True, None, 64)
    assert commands(d["219"])["Select"] == (False, "command_transport_unknown", None)
    assert commands(d["220"]) == {"PowerToggle": (True, None, 1), "Select": (False, "unknown_transport", None)}
    # The gateway's own lookup agrees, with the reason.
    catalog.lookup_command("204", "PowerToggle")
    with pytest.raises(CatalogError) as refused:
        catalog.lookup_command("204", "Home")
    assert refused.value.code == "unsupported" and refused.value.reason == "bluetooth_preconnect_required"


def test_refusals_reach_the_browser_with_their_reason():
    async def scenario():
        hub = FakeHub()
        hub.config["deviceList"]["DevicesWithFeatures"].append(
            device("204", 33, commands=[("PowerToggle", 1), ("Home", 32)], manufacturer="NVIDIA"))
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            ack = await browser.call("command.send", deviceId="204", command="Home")
            assert ack["error"]["code"] == "unsupported"
            assert ack["error"]["reason"] == "bluetooth_preconnect_required"
            ack = await browser.call("command.send", deviceId="204", command="PowerToggle")
            assert ack["ok"] is True
            sent = [f["params"]["action"] for f in hub.frames("harmony.engine?holdaction")]
            assert len(sent) == 1 and '"command":"PowerToggle"' in sent[0].replace(" ", "")
    run(scenario)


# -- PR #290: engine refusals ------------------------------------------------------------------


def reply(code, msg="", data=None):
    return HubReply(cmd="harmony.engine?holdaction", code=code, msg=msg, data=data)


def test_only_the_documented_evidence_means_pairing():
    reauth = engine_problem(reply(403, "Reauthentication required"), "206")
    assert reauth == {"engineCode": 403, "engineMessage": "Reauthentication required",
                      "needsPairing": {"deviceId": "206", "kind": "ip-register", "reason": "ip-reauth"}}
    bt = engine_problem(reply(506, "Bluetooth connection timeout", {"deviceId": "203"}), "999")
    assert bt["needsPairing"] == {"deviceId": "203", "kind": "bluetooth", "reason": "bt-not-connected"}
    # A 403 without the reauthentication text, other refusals: no hint, the engine's words kept.
    for code, msg in ((403, "Forbidden"), (500, "Device not found"), (566, "Command not found for device id:1"),
                      (560, "Account config data is not available"), (401, "Reauthentication")):
        problem = engine_problem(reply(code, msg), "206")
        assert problem == {"engineCode": code, "engineMessage": msg}, code
    # The engine's deviceId is used only when it is a plain ID; an activity start has no fallback.
    hostile = engine_problem(reply(506, "x", {"deviceId": '<img src=x onerror="1">'}), "203")
    assert hostile["needsPairing"]["deviceId"] == "203"
    assert "needsPairing" not in engine_problem(reply(506, "x", {"deviceId": "../../x y"}))
    assert engine_problem(reply(506, "x", {"deviceId": "203"}))["needsPairing"]["deviceId"] == "203"


def test_taps_holds_and_starts_carry_the_engine_answer_and_unknown_outcomes_stay_unknown():
    async def scenario():
        hub = FakeHub()
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            answers = {}

            async def holdaction(conn, frame):
                code, msg, data = answers["hold"]
                await conn.reply(frame, code=code, msg=msg, data=data)

            async def start(conn, frame):
                code, msg, data = answers["start"]
                await conn.reply(frame, code=code, msg=msg, data=data)

            hub.handlers["harmony.engine?holdaction"] = holdaction
            hub.handlers["harmony.engine?startactivity"] = start
            # A tap to an IP device that lost its registration.
            answers["hold"] = (403, "Reauthentication required", None)
            ack = await browser.call("command.send", deviceId="101", command="Mute")
            assert ack["error"]["code"] == "engine_error"
            assert ack["error"]["needsPairing"] == {"deviceId": "101", "kind": "ip-register", "reason": "ip-reauth"}
            assert ack["error"]["engineMessage"] == "Reauthentication required"
            # An unrelated 403: no pairing hint.
            answers["hold"] = (403, "Forbidden", None)
            ack = await browser.call("command.send", deviceId="101", command="Mute")
            assert ack["error"]["code"] == "engine_error" and "needsPairing" not in ack["error"]
            # The first press of a hold: 506.
            answers["hold"] = (506, "Bluetooth connection timeout", None)
            ack = await browser.call("hold.start", holdId="pr290hold1", deviceId="101", command="VolumeUp")
            assert ack["error"]["code"] == "engine_error"
            assert ack["error"]["needsPairing"]["reason"] == "bt-not-connected"
            assert ack["error"]["needsPairing"]["deviceId"] == "101"
            # An activity start the engine refuses, naming the device.
            answers["start"] = (506, "Bluetooth connection timeout", {"deviceId": "103"})
            ack = await browser.call("activity.start", activityId="2001")
            assert ack["error"]["code"] == "engine_error"
            assert ack["error"]["needsPairing"] == {"deviceId": "103", "kind": "bluetooth", "reason": "bt-not-connected"}
            # A plain engine refusal of a start.
            answers["start"] = (500, "Activity failed", None)
            ack = await browser.call("activity.start", activityId="2001")
            assert ack["error"] == {"code": "engine_error", "message": "the hub refused to start the activity",
                                    "engineCode": 500, "engineMessage": "Activity failed"}

            # No answer: the outcome is unknown and nothing hints at pairing.
            async def silent(conn, frame):
                return None

            hub.handlers["harmony.engine?holdaction"] = silent
            ack = await browser.call("command.send", deviceId="101", command="PowerToggle", timeout=3)
            assert ack["error"]["code"] == "timeout" and ack["error"]["outcome"] == "unknown"
            assert "needsPairing" not in ack["error"]
            await asyncio.sleep(0.1)
    run(scenario)


def test_nothing_else_of_the_engine_answer_reaches_the_browser():
    # Only the code, the printable message and the plain device ID go on;
    # other members of the engine's data (a PIN, a cookie) never do.
    problem = engine_problem(reply(403, "Reauthentication required\x00", {"deviceId": "206", "pin": "4321",
                                                                          "cookie": "auth=secret"}), "206")
    assert problem == {"engineCode": 403, "engineMessage": "Reauthentication required",
                       "needsPairing": {"deviceId": "206", "kind": "ip-register", "reason": "ip-reauth"}}
    assert "4321" not in json.dumps(problem) and "secret" not in json.dumps(problem)
