import json
from pathlib import Path

import pytest

from fakehub import load_fixture
from melodious_gateway.catalog import CatalogError, build_catalog, command_key, is_holdable, is_one_shot


@pytest.fixture()
def catalog():
    return build_catalog(load_fixture(), version=1)


def activity(catalog, activity_id):
    return next(a for a in catalog.public["activities"] if a["id"] == activity_id)


def test_activities_and_power_off(catalog):
    ids = [a["id"] for a in catalog.public["activities"]]
    assert ids == ["2001", "2002", "2003"]
    assert catalog.public["powerOff"] == {"id": "-1", "name": "PowerOff"}
    assert catalog.has_activity("2002") and not catalog.has_activity("-1")
    assert activity(catalog, "2001")["deviceIds"] == ["101", "102"]


def test_no_credentials_ir_codes_or_account_data_reach_browsers(catalog):
    text = json.dumps(catalog.public)
    for forbidden in ["fixture-token-must-not-leak", "KeyCode", "G:Example", "AccountId", "777000777",
                      "00:11:22:33:44:55", "BTAddress", "Tokens", "haState"]:
        assert forbidden not in text


def test_devices_transports_and_support(catalog):
    devices = {d["id"]: d for d in catalog.public["devices"]}
    assert devices["101"]["transport"] == "ir" and devices["101"]["supported"]
    assert devices["103"]["transport"] == "bluetooth"
    assert devices["103"]["supported"] is False
    assert devices["103"]["unsupportedReason"] == "bluetooth_preconnect_required"
    assert devices["104"]["transport"] == "ip" and devices["104"]["network"] == "home_assistant"
    assert devices["105"]["supported"] is False and devices["105"]["unsupportedReason"] == "unknown_transport"
    commands = {c["name"]: c for c in devices["101"]["commands"]}
    assert commands["VolumeUp"]["holdable"] and not commands["VolumeUp"]["oneShot"]
    assert commands["PowerToggle"]["oneShot"] and not commands["PowerToggle"]["holdable"]
    assert not commands["PowerOn"]["holdable"]
    assert not commands["InputHdmi1"]["holdable"]


def test_families_are_kept_apart_and_16417_is_the_default(catalog):
    watch = activity(catalog, "2001")
    assert set(watch["families"]) == {"16417", "16414"}
    assert watch["defaultFamily"] == "16417"
    screen, smart = watch["families"]["16417"], watch["families"]["16414"]
    # Same key, different targets per family: never merged.
    assert screen["keys"]["VolumeUp"]["press"]["deviceId"] == "102"
    assert smart["keys"]["VolumeUp"]["press"]["deviceId"] == "101"
    # Guide exists only in the 16414 map and is not borrowed by 16417.
    assert "Guide" in smart["keys"] and "Guide" not in screen["keys"]
    # The first of two identical keys wins, and it is reported.
    assert any("VolumeUp appears twice" in w for w in catalog.warnings)


def test_whole_map_fallback_when_the_preferred_family_is_missing(catalog):
    music = activity(catalog, "2002")
    assert list(music["families"]) == ["16414"]
    assert music["defaultFamily"] == "16414"
    lights = activity(catalog, "2003")
    assert lights["families"] == {} and lights["defaultFamily"] is None


def test_family_order_is_configurable():
    built = build_catalog(load_fixture(), version=1, family_order=("16414", "16417"))
    watch = next(a for a in built.public["activities"] if a["id"] == "2001")
    assert watch["defaultFamily"] == "16414"


def test_short_and_long_press_targets_stay_separate(catalog):
    keys = activity(catalog, "2001")["families"]["16417"]["keys"]
    mute = keys["VolumeMute"]
    assert (mute["press"]["deviceId"], mute["press"]["command"]) == ("102", "Mute")
    assert (mute["longPress"]["deviceId"], mute["longPress"]["command"]) == ("101", "Mute")
    menu = keys["Menu"]
    assert menu["press"]["command"] == "Home" and menu["longPress"]["command"] == "Netflix"
    assert keys["VolumeUp"]["longPress"] is None


def test_key_names_are_canonical(catalog):
    keys = activity(catalog, "2001")["families"]["16417"]["keys"]
    assert "Dvr" in keys and "DVR" not in keys
    assert keys["Dvr"]["label"] == "DVR"
    assert "Exit" not in keys  # an action-less button is not a key


def test_soft_buttons_number_pad_sequences_and_activity_actions(catalog):
    screen = activity(catalog, "2001")["families"]["16417"]
    soft = screen["softButtons"]
    assert [b["slot"] for b in soft] == [0, 1, 2]
    sequence = soft[0]["press"]
    assert sequence == {"kind": "sequence", "sequenceId": "9001", "name": "Start streaming",
                        "supported": False, "reason": "sequence_not_supported"}
    assert soft[1]["press"]["command"] == "Netflix" and soft[1]["press"]["supported"]
    assert soft[2]["press"] == {"kind": "activity", "activityId": "2002", "supported": True}
    pad = screen["numberPad"]
    assert [(b["slot"], b["label"]) for b in pad] == [(0, "1"), (1, "2")]
    assert screen["gesturesOmitted"] == 1


def test_unsupported_targets_are_marked_not_replaced(catalog):
    keys = activity(catalog, "2001")["families"]["16417"]["keys"]
    assert keys["ChannelUp"]["press"]["supported"] is False
    assert keys["ChannelUp"]["press"]["reason"] == "bluetooth_preconnect_required"
    assert keys["Red"]["press"] == {"kind": "command", "deviceId": "999", "command": "Red",
                                    "supported": False, "reason": "unknown_device", "holdable": False}
    assert keys["Info"]["press"]["kind"] == "unsupported"
    assert keys["Info"]["press"]["reason"] == "action_type_not_supported"


def test_lookup_command(catalog):
    device, info = catalog.lookup_command("101", "VolumeUp")
    assert device.name == "Test TV" and info.holdable
    for args, code in [(("999", "VolumeUp"), "unknown_device"), (("101", "Nope"), "unknown_command"),
                       (("103", "Select"), "unsupported"), (("101", "volumeup"), "unknown_command")]:
        with pytest.raises(CatalogError) as error:
            catalog.lookup_command(*args)
        assert error.value.code == code


def test_invalid_configuration_is_refused():
    with pytest.raises(CatalogError):
        build_catalog({"activityList": {}}, version=1)
    with pytest.raises(CatalogError):
        build_catalog([], version=1)  # type: ignore[arg-type]


def test_command_semantics_match_the_web_app():
    assert command_key("Volume +") == "volumeup"
    assert command_key("Channel-") == "channeldown"
    assert is_one_shot("Play Pause") and is_one_shot("Mute") and is_one_shot("Wake")
    assert is_one_shot("BrightnessPct 40") and not is_one_shot("BrightnessUp")
    assert not is_one_shot("Brightness 40")  # remote-model.js: only the Pct presets are one-shot
    assert not is_one_shot("brightness_step_up")
    assert is_holdable("VolumeUp") and is_holdable("DirectionLeft")
    assert not is_holdable("PowerOff") and not is_holdable("Input HDMI 2") and not is_holdable("")


# -- fields the original web app's components read (UI stage) ------------------------------------

SIM_FIXTURE = Path(__file__).resolve().parents[2] / "tools" / "webui-sim" / "fixtures" / "activity-config.json"


def test_activity_roles_and_map_order_are_kept_for_the_web_app(catalog):
    watch = activity(catalog, "2001")
    assert [r["deviceId"] for r in watch["roles"]] == ["101", "102"]
    assert {r["role"] for r in watch["roles"]} == {"DisplayActivityRole", "VolumeActivityRole"}
    assert all(isinstance(r["powerOnOrder"], int) for r in watch["roles"])
    # The MapList order (16417 before 16414 in this fixture), separate from the default family.
    assert watch["familyOrder"] == ["16417", "16414"]
    assert activity(catalog, "2003")["roles"] == [] and activity(catalog, "2003")["familyOrder"] == []


@pytest.mark.skipif(not SIM_FIXTURE.exists(), reason="needs the repository's webui-sim fixture (not mounted)")
def test_power_inputs_and_learned_flags_carry_command_names_only():
    raw = json.loads(SIM_FIXTURE.read_text(encoding="utf-8"))
    built = build_catalog(raw, version=1)
    devices = {d["id"]: d for d in built.public["devices"]}
    names_by_device = {d["id"]: {c["name"] for c in d["commands"]} for d in built.public["devices"]}
    some_power = [d for d in devices.values() if d["power"] is not None]
    some_inputs = [d for d in devices.values() if d["inputs"]]
    assert some_power and some_inputs
    for device in some_power:
        power = device["power"]
        assert set(power) == {"typeId", "on", "off", "toggle"}
        for kind in ("on", "off", "toggle"):
            assert set(power[kind]) <= names_by_device[device["id"]]
    for device in some_inputs:
        for item in device["inputs"]:
            assert set(item) == {"name", "order", "commands"}
            assert set(item["commands"]) <= names_by_device[device["id"]]
    assert any(c["learned"] for d in devices.values() for c in d["commands"])
    assert all(isinstance(d["deviceType"], (int, str)) for d in devices.values())
    roles = [r for a in built.public["activities"] for r in a["roles"]]
    assert any(r["input"] for r in roles)
    text = json.dumps(built.public)
    for forbidden in ["KeyCode", "BTAddress", "DeviceProfileUri", "AccountId", "Tokens", "ProtocolId", "G:HID"]:
        assert forbidden not in text


def test_role_types_are_restricted_to_role_names():
    raw = load_fixture()
    raw["activityList"]["Activities"][0]["Roles"][0]["__type"] = "<img src=x onerror=alert(1)>"
    built = build_catalog(raw, version=1)
    assert activity(built, "2001")["roles"][0]["role"] == "DisplayActivityRole"


def test_command_key_matches_the_web_app_vectors():
    vectors = json.loads((Path(__file__).parent / "fixtures" / "command-key-vectors.json").read_text(encoding="utf-8"))
    assert len(vectors) >= 30
    for case in vectors:
        assert command_key(case["name"]) == case["key"], case


def test_hub_order_and_function_groups_are_kept_for_the_web_app():
    raw = load_fixture()
    built = build_catalog(raw, version=1)
    hub_devices = [str(e["Device"]["Id-"]) for e in raw["deviceList"]["DevicesWithFeatures"]]
    by_index = sorted(built.public["devices"], key=lambda d: d["hubIndex"])
    assert [d["id"] for d in by_index] == list(dict.fromkeys(hub_devices))
    hub_activities = [str(a["Id-"]) for a in raw["activityList"]["Activities"] if str(a["Id-"]) != "-1"]
    assert [a["id"] for a in sorted(built.public["activities"], key=lambda a: a["hubIndex"])] == hub_activities
    for a in built.public["activities"]:
        for family in a["families"].values():
            for entry in family["softButtons"] + family["numberPad"]:
                assert entry["functionGroup"] is None or isinstance(entry["functionGroup"], int)
    groups = [e["functionGroup"] for a in built.public["activities"] for f in a["families"].values()
              for e in f["softButtons"] + f["numberPad"]]
    assert 0 in groups
