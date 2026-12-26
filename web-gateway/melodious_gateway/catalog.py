"""The minimal browser model built from ``GET /api/activity-config``.

Input shapes are the hub's own resources (docs/API.md "Activities",
"Activity map identity rules"; docs/TOUCH_EDITOR.md "The MapList contract"):

- ``activityList.Activities[]``: ``Id-``, ``Name``, ``Type``, ``ActivityOrder``, ``Roles[]``
- ``deviceList.DevicesWithFeatures[]``: ``Device`` (``Id-``, ``Name``,
  ``Transport``, ``AutoDetectedDevice``...) and ``Commands[]`` (``Name``)
- ``mapList.ButtonMaps[]``: one map per remote family and activity,
  ``<family>Activity<id>``, with Hard/Soft/Gesture buttons whose
  ``ButtonAction`` / ``ButtonLongPressAction`` / ``ButtonDoublePressAction``
  are Command, Sequence, Activity or other actions.

What reaches browsers: activities, devices, their command names, and per
activity the key maps of each remote family that has one. Nothing else (no
accounts, tokens, IR codes, raw maps or diagnostics). A Home Assistant
device's ``{d}`` token, the key its live state is pushed under, stays in
``Catalog.ha_devices`` for ha_state.py and never reaches a browser.

Remote families are never merged: the engine answers a remote's press from
that remote's own ``<family>Activity<id>`` map (docs/API.md, RF remotes), so
a key the chosen family lacks stays absent rather than borrowed from
another family. The default family is the first in the configured order
(16417, 16414, 16422, 16423) whose map exists for the activity; it is a
whole-map choice, never a per-key one.
"""

import re
from dataclasses import dataclass, field
from typing import Any

from .config import KNOWN_FAMILIES
from .images import image_name

FAMILY_LABELS = {
    "16417": "Remote with a screen (Touch, Ultimate, Ultimate One/Home, Elite, 950)",
    "16414": "Harmony Smart Control",
    "16422": "Harmony Companion",
    "16423": "Harmony Companion",
}

# Firmware ButtonKey -> label, as the web app shows them
# (tools/webui-sim/public/js/views/remote-model.js KEY_LABELS).
# KEY_LABELS, _ONE_SHOT and is_one_shot() translate remote-model.js code:
# Copyright (c) 2026 Matthew Gibbons, MIT License (see LICENSE in this directory).
KEY_LABELS = {
    "Rewind": "Rewind", "Play": "Play", "Pause": "Pause", "FastForward": "Fast forward",
    "Record": "Record", "Stop": "Stop", "Red": "Red", "Green": "Green", "Yellow": "Yellow",
    "Blue": "Blue", "Dvr": "DVR", "Guide": "Guide", "Info": "Info", "Exit": "Exit",
    "Menu": "Menu", "DirectionUp": "Up", "DirectionDown": "Down", "DirectionLeft": "Left",
    "DirectionRight": "Right", "Select": "OK", "VolumeUp": "Volume up",
    "VolumeDown": "Volume down", "VolumeMute": "Mute", "PrevChannel": "Back",
    "ChannelUp": "Channel up", "ChannelDown": "Channel down",
    "Number1": "1", "Number2": "2", "Number3": "3", "Number4": "4", "Number5": "5",
    "Number6": "6", "Number7": "7", "Number8": "8", "Number9": "9", "Number0": "0",
    "NumberPlus": "Dash (–)", "NumberEnter": "Enter (E)",
}
_CANONICAL_KEYS = {key.lower(): key for key in KEY_LABELS}
_CANONICAL_KEYS.update({"dash": "NumberPlus", "enter": "NumberEnter"})

# One-shot commands fire once per press (remote-model.js ONE_SHOT_COMMANDS):
# holding them must never turn into a stream of repeats.
_ONE_SHOT = {"powertoggle", "playpause", "mute", "skipforward", "skipback", "run", "activate", "press", "wake"}
# Power and input commands are not repeatable either.
_POWER = {"poweron", "poweroff", "powertoggle", "power", "on", "off"}

# Transports. Device.Transport is a bitmask (upstream PR #286, inspected at
# 48bac81c6f7966cb060c5a2c1b11bed70581dc7f): 1 IR, 32 Bluetooth (the hub as a
# HID keyboard), 64 IP. A stock Sony TV is 65 (IP with an IR fallback), a
# Roku 64. A missing value is the stock IR default; anything but a positive
# whole number (true, "65", 64.5, 0) has no bits, as codexactivity reads it.
# Each command carries its own TransportType with the same bits.
#
# What the gateway can send, per command: commands over IR or IP go through
# the engine's holdaction like codex_webui's /api/ir-send. A Bluetooth
# command needs the HID link up first. The engine brings it up for a stock
# device when an activity starts; codex_webui connects only one of the hub's
# own Bluetooth keyboard pairings before a press (bt_press_preconnect, and
# only for a device whose Transport is exactly 32). The gateway does neither,
# so every command whose transport has the Bluetooth bit is refused here, on
# mixed devices too. A command without a readable TransportType takes its
# device's transport when that is a single known one; on a device with
# Bluetooth or unknown bits it is refused, since it can't be told apart from
# a Bluetooth one.
TRANSPORT_IR = 1
TRANSPORT_BLUETOOTH = 32
TRANSPORT_IP = 64
_TRANSPORT_NAMES = ((TRANSPORT_IR, "ir"), (TRANSPORT_BLUETOOTH, "bluetooth"), (TRANSPORT_IP, "ip"))
_KNOWN_TRANSPORT_BITS = TRANSPORT_IR | TRANSPORT_BLUETOOTH | TRANSPORT_IP
_MAX_TRANSPORT = 2 ** 31 - 1


def transport_bits(value: Any) -> int | None:
    """Device.Transport or a command's TransportType as bits. None (or a missing
    value) reads as IR, as the hub reads it; an invalid value gives None."""
    if value is None:
        return TRANSPORT_IR
    if isinstance(value, bool) or not isinstance(value, int) or not 0 < value <= _MAX_TRANSPORT:
        return None
    return value


def transport_names(bits: int | None) -> list[str]:
    return [name for bit, name in _TRANSPORT_NAMES if bits is not None and bits & bit]


def _transport_label(bits: int | None) -> str:
    """The single transport word of protocol 1 ("ir", "bluetooth", "ip", "other"),
    kept for existing readers: Bluetooth when the bit is there, then IP, then IR.
    ``transportBits`` and ``transports`` carry the whole mask."""
    if bits is None or not bits & _KNOWN_TRANSPORT_BITS:
        return "other"
    if bits & TRANSPORT_BLUETOOTH:
        return "bluetooth"
    if bits & TRANSPORT_IP:
        return "ip"
    return "ir"


def command_transport(device_bits: int | None, raw_command: dict) -> tuple[int | None, str | None]:
    """(the command's transport bits or None when unknown, the refusal reason or None)."""
    if device_bits is None:
        return None, "invalid_transport"
    stated = raw_command.get("TransportType")
    bits = transport_bits(stated) if "TransportType" in raw_command and stated is not None else None
    if bits is None:
        single = device_bits if device_bits in (TRANSPORT_IR, TRANSPORT_BLUETOOTH, TRANSPORT_IP) else None
        if single is not None:
            bits = single
        elif device_bits & ~_KNOWN_TRANSPORT_BITS:
            return None, "unknown_transport"
        elif device_bits & TRANSPORT_BLUETOOTH:
            return None, "command_transport_unknown"
        else:
            # IR and IP only (a Sony TV's 65): either way the engine sends it.
            return None, None
    if bits & ~_KNOWN_TRANSPORT_BITS:
        return bits, "unknown_transport"
    if bits & TRANSPORT_BLUETOOTH:
        return bits, "bluetooth_preconnect_required"
    return bits, None


# The whitespace JavaScript's \s matches; the web app normalises command
# names with it, so the gateway uses the same set.
_JS_SPACE = frozenset("\t\n\v\f\r \u00a0\u1680\u2028\u2029\u202f\u205f\u3000\ufeff"
                      + "".join(chr(c) for c in range(0x2000, 0x200B)))
_STEP_SIGNS = {"+": "up", "-": "down"}


def _strip_space(text: str) -> str:
    end = len(text)
    while end and text[end - 1] in _JS_SPACE:
        end -= 1
    return text[:end]


def command_key(name: Any) -> str:
    """The comparison key of a command name, with the web app's results.

    Lowercase; a name that ends in "+" or "-" right after a letter (spaces
    allowed around the sign) reads as ending in "up" or "down", so "VOLUME +"
    and "CH -" become "volumeup" and "chdown"; then only ASCII letters and
    digits are kept. The keys match tools/webui-sim/public/js/remote-layout.js
    commandKey() for the same input (tests/fixtures/command-key-vectors.json
    checks both). This is an implementation of that behaviour written for the
    gateway, without regular expressions; it is not a clean-room
    reimplementation (PROVENANCE.md).
    """
    text = str(name or "").lower()
    trimmed = _strip_space(text)
    if trimmed and trimmed[-1] in _STEP_SIGNS:
        head = _strip_space(trimmed[:-1])
        if head and "a" <= head[-1] <= "z":
            text = head + _STEP_SIGNS[trimmed[-1]]
    return "".join(ch for ch in text if "a" <= ch <= "z" or "0" <= ch <= "9")


_HA_PRESET = re.compile(r"^(brightnesspct|position|tilt|temperature|percentage|setvalue|volumeset|soundmode|hvacmode|presetmode|selectoption|effect|colortemp)")
_HA_FAMILY = re.compile(r"^(brightness|position|tilt|temperature|percentage|setvalue|volume|soundmode|hvacmode|presetmode|selectoption|effect|colortemp)")
_HA_STEP = re.compile(r"(step|increment|decrement|next|previous)$")


def is_one_shot(name: Any) -> bool:
    key = command_key(name)
    if not key:
        return False
    if key in _ONE_SHOT:
        return True
    if _HA_FAMILY.match(key):
        if _HA_STEP.search(key):
            return False
        return bool(_HA_PRESET.match(key))
    return False


def is_holdable(name: Any) -> bool:
    key = command_key(name)
    if not key or is_one_shot(name) or key in _POWER:
        return False
    return not key.startswith("input")


def canonical_key(button_key: Any) -> str | None:
    if not isinstance(button_key, str) or not button_key:
        return None
    return _CANONICAL_KEYS.get(button_key.lower(), button_key)


def _humanize(text: str) -> str:
    return text if " " in text else re.sub(r"([a-z])([A-Z])", r"\1 \2", text)


def _id(value: Any) -> str | None:
    if isinstance(value, bool) or value is None:
        return None
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str) and re.fullmatch(r"-?\d{1,20}", value.strip()):
        return str(int(value.strip()))
    return None


def _list(value: Any) -> list:
    return value if isinstance(value, list) else []


def _dict(value: Any) -> dict:
    return value if isinstance(value, dict) else {}


def _text(value: Any, limit: int = 200) -> str:
    if not isinstance(value, str):
        return ""
    cleaned = "".join(ch for ch in value if ch.isprintable())
    return cleaned.strip()[:limit]


class CatalogError(Exception):
    def __init__(self, code: str, message: str, reason: str | None = None) -> None:
        super().__init__(message)
        self.code = code
        self.reason = reason


@dataclass(slots=True)
class CommandInfo:
    name: str
    one_shot: bool
    holdable: bool
    supported: bool = True
    reason: str | None = None
    transport_bits: int | None = None


@dataclass(slots=True)
class DeviceInfo:
    id: str
    name: str
    transport: str
    supported: bool
    reason: str | None
    commands: dict[str, CommandInfo] = field(default_factory=dict)
    ha_key: str | None = None  # a Home Assistant device's {d} token; internal only


@dataclass(slots=True)
class Catalog:
    version: int
    revision: str | None
    activity_ids: frozenset[str]
    devices: dict[str, DeviceInfo]
    public: dict[str, Any]
    warnings: list[str]
    image_names: frozenset[str] = frozenset()
    # Home Assistant key ({d} token) -> the hub devices it belongs to (ha_state.py).
    ha_devices: dict[str, tuple[str, ...]] = field(default_factory=dict)

    def has_activity(self, activity_id: str) -> bool:
        return activity_id in self.activity_ids

    def lookup_command(self, device_id: str, command: str) -> tuple[DeviceInfo, CommandInfo]:
        device = self.devices.get(device_id)
        if device is None:
            raise CatalogError("unknown_device", "no device with this ID in the hub's configuration")
        info = device.commands.get(command)
        if info is None:
            raise CatalogError("unknown_command", "the device has no command with this name")
        if not info.supported:
            raise CatalogError("unsupported", f"this command can't be sent through the gateway yet ({info.reason})",
                               reason=info.reason)
        return device, info


def _device_model(entry: dict) -> tuple[DeviceInfo, dict] | None:
    device = _dict(entry.get("Device"))
    device_id = _id(device.get("Id-"))
    if device_id is None:
        return None
    bits = transport_bits(device.get("Transport"))
    transport = _transport_label(bits)
    commands: dict[str, CommandInfo] = {}
    learned: set[str] = set()
    for raw in _list(entry.get("Commands")):
        raw = _dict(raw)
        name = raw.get("Name")
        if not isinstance(name, str) or not name.strip() or name in commands:
            continue
        if len(name) > 128 or not name.isprintable():
            continue
        command_bits, command_reason = command_transport(bits, raw)
        commands[name] = CommandInfo(name=name, one_shot=is_one_shot(name), holdable=is_holdable(name),
                                     supported=command_reason is None, reason=command_reason,
                                     transport_bits=command_bits)
        if raw.get("IsLearned") is True:
            learned.add(name)
    # The device: driveable when some command is (or, without commands, when
    # nothing about its transport stands in the way). Otherwise the reason its
    # commands share, the transport's own when they differ.
    if commands:
        supported = any(c.supported for c in commands.values())
        reasons = {c.reason for c in commands.values() if not c.supported}
    else:
        _, empty_reason = command_transport(bits, {})
        supported = empty_reason is None
        reasons = {empty_reason} if empty_reason else set()
    if supported:
        reason = None
    elif len(reasons) == 1:
        reason = reasons.pop()
    else:
        reason = "invalid_transport" if bits is None else "unknown_transport" if bits & ~_KNOWN_TRANSPORT_BITS \
            else "bluetooth_preconnect_required"
    auto = _dict(device.get("AutoDetectedDevice")).get("Id")
    info = DeviceInfo(
        id=device_id,
        name=_text(device.get("Name")) or f"Device {device_id}",
        transport=transport,
        supported=supported,
        reason=reason,
        commands=commands,
        ha_key=_ha_key(device, auto),
    )
    public = {
        "id": device_id,
        "name": info.name,
        "manufacturer": _text(device.get("Manufacturer")),
        "model": _text(device.get("Model")),
        "type": _text(device.get("DeviceTypeDisplayName")),
        "deviceType": _type_name(device.get("DeviceType")),
        "transport": transport,
        "transportBits": bits,  # the whole Device.Transport mask; None when the hub's value is invalid
        "transports": transport_names(bits),
        "network": _network_kind(auto),
        "supported": supported,
        "unsupportedReason": reason,
        "commands": [
            {"name": c.name, "label": _humanize(c.name), "oneShot": c.one_shot, "holdable": c.holdable,
             "learned": c.name in learned, "transportBits": c.transport_bits, "supported": c.supported,
             "unsupportedReason": c.reason}
            for c in commands.values()
        ],
        "power": _power_feature(entry, commands),
        "inputs": _input_feature(entry, commands),
    }
    return info, public


# The web app's device page, its power key and its Fix it sheet read a
# device's configured power and input commands (device-settings-model.js
# readDeviceSettings and inputNames, remote-model.js fixItDevices,
# control-power.js resolveSkinPowerAction). Only command names that the
# device really has, the power type and the input names and order are
# passed on: no codes, delays or other settings.
_MAX_INPUTS = 32
_MAX_FEATURE_COMMANDS = 4


def _type_name(value: Any) -> int | str:
    """The hub's DeviceType as it stores it: a number (kept a number) or a short name."""
    if isinstance(value, bool):
        return ""
    if isinstance(value, int):
        return value
    return _text(value, 64)


def _feature(entry: dict, kind: str) -> dict | None:
    for feature in _list(entry.get("DeviceFeatures")):
        feature = _dict(feature)
        if kind in str(feature.get("__type", "")):
            return feature
    return None


def _action_commands(actions: Any, commands: dict[str, CommandInfo]) -> list[str]:
    out: list[str] = []
    for action in _list(actions):
        name = _dict(action).get("IRCommandName")
        if isinstance(name, str) and name in commands and name not in out:
            out.append(name)
            if len(out) >= _MAX_FEATURE_COMMANDS:
                break
    return out


def _power_feature(entry: dict, commands: dict[str, CommandInfo]) -> dict | None:
    feature = _feature(entry, "PowerFeature")
    if feature is None:
        return None
    type_id = feature.get("PowerTypeId")
    return {
        "typeId": type_id if isinstance(type_id, int) and not isinstance(type_id, bool) else None,
        "on": _action_commands(feature.get("PowerOnActions"), commands),
        "off": _action_commands(feature.get("PowerOffActions"), commands),
        "toggle": _action_commands(feature.get("PowerToggleActions"), commands),
    }


def _input_feature(entry: dict, commands: dict[str, CommandInfo]) -> list[dict]:
    feature = _feature(entry, "InputFeature")
    out: list[dict] = []
    for item in _list(feature.get("Inputs") if feature else None):
        item = _dict(item)
        name = _text(item.get("InputName"), 80)
        if not name:
            continue
        order = item.get("InputOrder")
        out.append({
            "name": name,
            "order": order if isinstance(order, int) and not isinstance(order, bool) else 0,
            "commands": _action_commands(item.get("Actions"), commands),
        })
        if len(out) >= _MAX_INPUTS:
            break
    return out


def _ha_key(device: dict, auto_id: Any) -> str | None:
    """The key a Home Assistant device's live state is pushed under: its {d} token.

    A Home Assistant device as the web app finds one (remote-model.js
    isHaDevice, haDeviceKey): the hub's ``melodious-ha-`` tag, or a Home
    Assistant manufacturer on a device that is none of the hub's own network
    kinds. Any other device's tokens are never read.
    """
    kind = _network_kind(auto_id)
    manufacturer = device.get("Manufacturer")
    if kind != "home_assistant" and (
        kind is not None or not isinstance(manufacturer, str) or "home assistant" not in manufacturer.lower()
    ):
        return None
    for param in _list(_dict(device.get("Tokens")).get("Parameters")):
        param = _dict(param)
        if param.get("Key") == "{d}":
            value = param.get("Value")
            key = value.strip() if isinstance(value, str) else ""
            return key if 0 < len(key) <= 256 and key.isprintable() else None
    return None


def _network_kind(auto_id: Any) -> str | None:
    if not isinstance(auto_id, str):
        return None
    for prefix, kind in (
        ("melodious-ha-", "home_assistant"),
        ("melodious-androidtv-", "android_tv"),
        ("melodious-webos-", "webos_tv"),
        ("melodious-switch2-", "switch2_wake"),
        ("melodious-bt-", "hub_bluetooth"),
    ):
        if auto_id.startswith(prefix):
            return kind
    return None


class _Builder:
    def __init__(self, devices: dict[str, DeviceInfo], activity_ids: set[str]) -> None:
        self.devices = devices
        self.activity_ids = activity_ids

    def target(self, action: Any, sequences: dict[str, str]) -> dict | None:
        if not isinstance(action, dict):
            return None
        kind = action.get("__type")
        if kind == "ButtonCommandAction":
            device_id = _id(action.get("DeviceId-"))
            command = action.get("CommandName")
            if device_id is None or not isinstance(command, str) or not command:
                return {"kind": "unsupported", "actionType": kind, "supported": False, "reason": "incomplete_action"}
            target = {"kind": "command", "deviceId": device_id, "command": command}
            device = self.devices.get(device_id)
            if device is None:
                target.update(supported=False, reason="unknown_device", holdable=False)
            elif command not in device.commands:
                target.update(supported=False, reason="unknown_command", holdable=False)
            elif not device.commands[command].supported:
                target.update(supported=False, reason=device.commands[command].reason, holdable=False)
            else:
                target.update(supported=True, holdable=device.commands[command].holdable)
            return target
        if kind == "ButtonSequenceAction":
            sequence_id = _id(action.get("SequenceId"))
            return {
                "kind": "sequence",
                "sequenceId": sequence_id,
                "name": sequences.get(sequence_id or "", ""),
                "supported": False,
                "reason": "sequence_not_supported",
            }
        if kind == "ButtonActivityAction":
            activity_id = _id(action.get("ActivityId-"))
            exists = activity_id is not None and (activity_id == "-1" or activity_id in self.activity_ids)
            target = {"kind": "activity", "activityId": activity_id, "supported": exists}
            if not exists:
                target["reason"] = "unknown_activity"
            return target
        return {
            "kind": "unsupported",
            "actionType": _text(kind, 64) or None,
            "supported": False,
            "reason": "action_type_not_supported",
        }

    def family_map(self, raw_map: dict, warnings: list[str], label: str) -> dict:
        sequences = {}
        for sequence in _list(raw_map.get("Sequences")):
            sequence = _dict(sequence)
            sequence_id = _id(sequence.get("SequenceId"))
            if sequence_id is not None:
                sequences[sequence_id] = _text(sequence.get("Name"))
        keys: dict[str, dict] = {}
        soft: list[tuple[int, int, dict]] = []
        pad: list[tuple[int, int, dict]] = []
        gestures = 0
        for position, button in enumerate(_list(raw_map.get("Buttons"))):
            button = _dict(button)
            kind = button.get("__type")
            press = self.target(button.get("ButtonAction"), sequences)
            long_press = self.target(button.get("ButtonLongPressAction"), sequences)
            double_press = self.target(button.get("ButtonDoublePressAction"), sequences)
            if press is None and long_press is None and double_press is None:
                continue
            if kind == "HardRemoteButton":
                key = canonical_key(button.get("ButtonKey"))
                if key is None:
                    continue
                if key in keys:
                    warnings.append(f"{label}: key {key} appears twice; the first one is used")
                    continue
                keys[key] = {
                    "label": KEY_LABELS.get(key, _humanize(key)),
                    "press": press,
                    "longPress": long_press,
                    "doublePress": double_press,
                }
            elif kind == "SoftRemoteButton":
                menu = _dict(button.get("MenuItem"))
                slot = menu.get("IndexInMenu")
                slot = slot if isinstance(slot, int) and not isinstance(slot, bool) and slot >= 0 else None
                command = press.get("command") if press and press.get("kind") == "command" else None
                group = button.get("FunctionGroupType")
                is_pad = group == 2 or (group is None and isinstance(command, str) and re.fullmatch(r"\d", command.strip()) is not None)
                text = _text(button.get("TextOnRemote"), 80) or (command or "")
                # The web app tells number-pad digits from on-screen buttons by
                # this group (remote-model.js touchButtons), so it is passed on.
                group_id = group if isinstance(group, int) and not isinstance(group, bool) else None
                entry = {"slot": slot, "label": _humanize(text) if text else "", "press": press, "longPress": long_press,
                         "functionGroup": group_id}
                order = slot if slot is not None else 1 << 30
                (pad if is_pad else soft).append((order, position, entry))
            elif kind == "GestureRemoteButton":
                gestures += 1
        return {
            "keys": keys,
            "softButtons": [entry for _, _, entry in sorted(soft, key=lambda item: item[:2])],
            "numberPad": [entry for _, _, entry in sorted(pad, key=lambda item: item[:2])],
            "gesturesOmitted": gestures,
        }


_ROLE_TYPE = re.compile(r"[A-Za-z]{1,40}ActivityRole")


def _role(role: dict, device_id: str) -> dict:
    """One activity role: the device, its job, its input and its power-on order (remote-model.js activityRoles)."""
    kind = role.get("__type")
    order = role.get("PowerOnOrder")
    selected = _dict(role.get("SelectedInput"))
    return {
        "deviceId": device_id,
        "role": kind if isinstance(kind, str) and _ROLE_TYPE.fullmatch(kind) else "DisplayActivityRole",
        "input": _text(selected.get("Name"), 80) or None,
        "powerOnOrder": order if isinstance(order, int) and not isinstance(order, bool) else 1,
    }


def build_catalog(raw: dict[str, Any], version: int, family_order: tuple[str, ...] = KNOWN_FAMILIES) -> Catalog:
    if not isinstance(raw, dict):
        raise CatalogError("invalid_config", "the activity configuration is not an object")
    activity_list = _dict(raw.get("activityList"))
    device_list = _dict(raw.get("deviceList"))
    map_list = _dict(raw.get("mapList"))
    if not isinstance(activity_list.get("Activities"), list) or not isinstance(
        device_list.get("DevicesWithFeatures"), list
    ):
        raise CatalogError("invalid_config", "the activity configuration lacks Activities or DevicesWithFeatures")

    warnings: list[str] = []
    devices: dict[str, DeviceInfo] = {}
    public_devices: list[dict] = []
    for entry in _list(device_list.get("DevicesWithFeatures")):
        built = _device_model(_dict(entry))
        if built is None:
            continue
        info, public = built
        if info.id in devices:
            warnings.append(f"device {info.id} appears twice; the first one is used")
            continue
        devices[info.id] = info
        # The web app lists devices and breaks activity-order ties in the
        # hub's own order; the catalog's lists are sorted, so keep it.
        public["hubIndex"] = len(public_devices)
        public_devices.append(public)
    public_devices.sort(key=lambda d: (d["name"].lower(), d["id"]))

    raw_activities: list[dict] = []
    activity_ids: set[str] = set()
    power_off_name = "Power off"
    for activity in _list(activity_list.get("Activities")):
        activity = _dict(activity)
        activity_id = _id(activity.get("Id-"))
        if activity_id is None:
            continue
        if activity_id == "-1":
            power_off_name = _text(activity.get("Name")) or power_off_name
            continue
        if activity_id in activity_ids:
            warnings.append(f"activity {activity_id} appears twice; the first one is used")
            continue
        activity_ids.add(activity_id)
        raw_activities.append(activity)

    maps_by_identifier: dict[str, dict] = {}
    map_positions: dict[str, int] = {}
    for raw_map in _list(map_list.get("ButtonMaps")):
        raw_map = _dict(raw_map)
        identifier = raw_map.get("ButtonMapIdentifier")
        if not isinstance(identifier, str) or "ActivityButtonMap" not in str(raw_map.get("__type", "")):
            continue
        if identifier in maps_by_identifier:
            warnings.append(f"map {identifier} appears twice; the first one is used")
            continue
        maps_by_identifier[identifier] = raw_map
        map_positions[identifier] = len(map_positions)

    builder = _Builder(devices, activity_ids)
    public_activities: list[dict] = []
    for activity in raw_activities:
        activity_id = _id(activity.get("Id-"))
        assert activity_id is not None
        families: dict[str, dict] = {}
        for family in KNOWN_FAMILIES:
            identifier = f"{family}Activity{activity_id}"
            raw_map = maps_by_identifier.get(identifier)
            if raw_map is None:
                continue
            model = builder.family_map(raw_map, warnings, identifier)
            model["source"] = identifier
            families[family] = model
        default_family = next((f for f in family_order if f in families), None)
        if default_family is None and families:
            default_family = next(iter(families))
        device_ids: list[str] = []
        roles: list[dict] = []
        for role in _list(activity.get("Roles")):
            role = _dict(role)
            device_id = _id(role.get("DeviceId-"))
            if device_id is None:
                continue
            if device_id not in device_ids:
                device_ids.append(device_id)
            roles.append(_role(role, device_id))
        order = activity.get("ActivityOrder")
        kind = activity.get("Type")
        public_activities.append({
            "id": activity_id,
            "hubIndex": len(public_activities),
            "name": _text(activity.get("Name")) or f"Activity {activity_id}",
            "type": kind if isinstance(kind, int) and not isinstance(kind, bool) else None,
            "order": order if isinstance(order, int) and not isinstance(order, bool) else None,
            "deviceIds": device_ids,
            "roles": roles[:64],
            "defaultFamily": default_family,
            # The families in the order their maps appear in the hub's MapList.
            "familyOrder": sorted(families, key=lambda f: map_positions[families[f]["source"]]),
            "families": families,
            # The activity's own icon on the hub (ImageKey "Activity/<name>.png", upstream
            # PR #237), as its checked name only; images.py serves it. None: the symbol.
            "image": image_name(activity.get("ImageKey")),
        })
    public_activities.sort(key=lambda a: (a["order"] if a["order"] is not None else 1 << 30, a["name"].lower(), a["id"]))

    revision = raw.get("revision")
    revision = _text(revision, 120) if isinstance(revision, str) else None
    public = {
        "catalogVersion": version,
        "revision": revision,
        "powerOff": {"id": "-1", "name": power_off_name},
        "activities": public_activities,
        "devices": public_devices,
        "remoteFamilies": [
            {"id": family, "label": FAMILY_LABELS[family]} for family in family_order
        ],
        "warnings": warnings[:50],
    }
    return Catalog(
        version=version,
        revision=revision,
        activity_ids=frozenset(activity_ids),
        devices=devices,
        public=public,
        warnings=warnings,
        image_names=frozenset(a["image"] for a in public_activities if a["image"]),
        ha_devices=_ha_devices(devices),
    )


def _ha_devices(devices: dict[str, DeviceInfo]) -> dict[str, tuple[str, ...]]:
    out: dict[str, list[str]] = {}
    for device in devices.values():
        if device.ha_key:
            out.setdefault(device.ha_key, []).append(device.id)
    return {key: tuple(sorted(ids, key=int)) for key, ids in out.items()}
