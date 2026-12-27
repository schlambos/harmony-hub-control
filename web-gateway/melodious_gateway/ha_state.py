"""Live Home Assistant device state, read from the hub and shared with every browser.

The Melodious Home Assistant integration pushes the live state of each Home
Assistant device (power, source, app, playback, volume, an LG TV's theater
data) to the hub's RAM-only ``/api/ha-state`` (docs/API.md,
docs/HOME_ASSISTANT.md); the hub's own web app reads it back every 3 s. The
gateway reads it once for all browsers, at that pace, and only while a
browser is connected and the catalog has a Home Assistant device with a
state key. A change reaches every browser as one ``haState`` event.

What reaches a browser is rebuilt field by field: only the fields the web
app shows, each checked for type and length. A state's Home Assistant key
is replaced by the hub device it belongs to (``device:<id>``, the key the
gateway's ``state.js`` gives that device), so no Home Assistant entity or
device name is passed on; a state that matches no device is dropped, unless
it carries LG theater links, which name hub devices themselves. Everything
else the hub holds (entity maps, sequence numbers, timestamps) stays there.

``stale`` is the hub's own (no push for 90 s), or the gateway's when its
last read failed or is older than a few intervals: a state that isn't
current is never shown as current. A hub without the route (older hub
software, 404) is asked again after 10 min; a refused sign-in, an
unreachable web API or an invalid answer after 5 s, doubling to 2 min; and
any of them at once on a new hub connection (a restarted or updated hub).
None of this touches the control path or the hub's ``connection`` state.
"""

import asyncio
import contextlib
import math
import time
from collections.abc import Callable
from typing import Any

from .config import Settings
from .hubhttp import HubHttp, HubHttpError

UNKNOWN = "unknown"
SUPPORTED = "supported"
UNSUPPORTED = "unsupported"
AUTH_FAILED = "auth_failed"
UNREACHABLE = "unreachable"
INVALID = "invalid"

_MAX_PORTS = 16
_MAX_LINKS = 16


def _text(value: Any, limit: int) -> str | None:
    if not isinstance(value, str):
        return None
    cleaned = "".join(ch for ch in value if ch.isprintable()).strip()
    return cleaned[:limit] or None


def _number(value: Any) -> int | float | None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    return value if math.isfinite(value) else None


def _flag(value: Any) -> bool | None:
    return value if isinstance(value, bool) else None


def _put(out: dict, key: str, value: Any) -> None:
    if value is not None:
        out[key] = value


def _theater(raw: Any) -> dict | None:
    """An LG TV's ports, active input and sound output (remote-model.js parseTheater)."""
    if not isinstance(raw, dict):
        return None
    out: dict[str, Any] = {}
    ports = []
    for port in raw.get("ports") if isinstance(raw.get("ports"), list) else []:
        if not isinstance(port, dict) or (port_id := _text(port.get("id"), 32)) is None:
            continue
        item = {"id": port_id}
        _put(item, "label", _text(port.get("label"), 64))
        _put(item, "connected", _flag(port.get("connected")))
        _put(item, "signal", _flag(port.get("signal")))
        _put(item, "cec_name", _text(port.get("cec_name"), 64))
        cec_type = port.get("cec_type")
        if isinstance(cec_type, int) and not isinstance(cec_type, bool):
            item["cec_type"] = cec_type
        ports.append(item)
        if len(ports) >= _MAX_PORTS:
            break
    if ports:
        out["ports"] = ports
    active = raw.get("active_input")
    if isinstance(active, dict) and (active_id := _text(active.get("id"), 32)) is not None:
        out["active_input"] = {"id": active_id}
        _put(out["active_input"], "label", _text(active.get("label"), 64))
    sound = raw.get("sound")
    if isinstance(sound, dict):
        item = {}
        _put(item, "output", _text(sound.get("output"), 32))
        _put(item, "label", _text(sound.get("label"), 64))
        _put(item, "port", _text(sound.get("port"), 32))
        _put(item, "volume", _number(sound.get("volume")))
        _put(item, "muted", _flag(sound.get("muted")))
        if item:
            out["sound"] = item
    return out


def _links(raw: Any) -> list[dict] | None:
    """Hub devices linked to an LG TV's HDMI ports (remote-model.js describeTheaterLink)."""
    if not isinstance(raw, list):
        return None
    out = []
    for link in raw:
        if not isinstance(link, dict):
            continue
        device_id = link.get("device_id")
        if isinstance(device_id, int) and not isinstance(device_id, bool):
            device_id = str(device_id)
        port = _text(link.get("port"), 32)
        if not isinstance(device_id, str) or not device_id.isdigit() or len(device_id) > 20 or port is None:
            continue
        out.append({"device_id": device_id, "port": port})
        if len(out) >= _MAX_LINKS:
            break
    return out


def public_states(raw: list, devices: dict[str, tuple[str, ...]], limit: int) -> list[dict]:
    """The hub's states as browsers get them: checked fields, keyed by hub device."""
    out: list[dict] = []
    for item in raw:
        if not isinstance(item, dict):
            continue
        state: dict[str, Any] = {}
        _put(state, "available", _flag(item.get("available")))
        _put(state, "power", _text(item.get("power"), 16))
        _put(state, "source", _text(item.get("source"), 128))
        _put(state, "volume", _number(item.get("volume")))
        _put(state, "muted", _flag(item.get("muted")))
        _put(state, "playing", _text(item.get("playing"), 16))
        _put(state, "activity", _text(item.get("activity"), 128))
        _put(state, "theater", _theater(item.get("theater")))
        _put(state, "theater_links", _links(item.get("theater_links")))
        key = item.get("key")
        owners = devices.get(key.strip(), ()) if isinstance(key, str) else ()
        if owners:
            out.extend({"key": f"device:{device_id}", **state} for device_id in owners)
        elif state.get("theater_links"):
            out.append({"key": None, **state})
        if len(out) >= limit:
            return out[:limit]
    return out


class HaStateRelay:
    def __init__(self, settings: Settings, hub_http: HubHttp, on_change: Callable[[], None]) -> None:
        self._timing = settings.timing
        self._limit = settings.limits.ha_state_max_states
        self._hub_http = hub_http
        self._on_change = on_change
        self._devices: dict[str, tuple[str, ...]] = {}
        self._raw: list | None = None  # the hub's states as last read
        self._version = 0
        self._hub_stale = True
        self._read_at: float | None = None  # monotonic time of the last good read
        self._failed = False
        self._support = UNKNOWN
        self._failures = 0
        self._next_read = 0.0
        self._listeners = 0
        self._wake = asyncio.Event()
        self.stats = {"reads": 0, "failures": 0}

    # -- inputs ---------------------------------------------------------------------

    def set_catalog(self, devices: dict[str, tuple[str, ...]], envelope: Any = None) -> None:
        """A new catalog: its Home Assistant devices, and the state its configuration carried."""
        self._devices = dict(devices)
        if isinstance(envelope, dict) and isinstance(envelope.get("states"), list):
            version = self._version_of(envelope.get("version"))
            if self._raw is None or version >= self._version:
                self._accept(envelope, version)
        self._on_change()
        self._wake.set()

    def hub_connected(self) -> None:
        """A new hub connection: whatever failed before is asked again now."""
        if self._support != SUPPORTED:
            self._next_read = 0.0
            self._wake.set()

    def listen(self, delta: int) -> None:
        """A browser came (+1) or went (-1). Nothing is read while nobody listens."""
        self._listeners = max(0, self._listeners + delta)
        if self._listeners:
            self._wake.set()

    # -- outputs --------------------------------------------------------------------

    def public(self) -> dict | None:
        """The envelope the web app reads as ``haState``, or None when there is nothing to show."""
        if not self._devices or self._raw is None:
            return None
        return {"version": self._version, "stale": self._stale(),
                "states": public_states(self._raw, self._devices, self._limit)}

    def status(self) -> dict:
        """For the state snapshot: whether the hub offers live state (images.py's statuses, and invalid)."""
        return {"status": self._support}

    def _stale(self) -> bool:
        if self._hub_stale or self._failed or self._read_at is None:
            return True
        window = max(3 * self._timing.ha_state_interval, self._timing.ha_state_interval + self._timing.ha_state_timeout)
        return time.monotonic() - self._read_at > window

    # -- reading --------------------------------------------------------------------

    async def run(self) -> None:
        while True:
            if not (self._devices and self._listeners):
                self._wake.clear()
                await self._wake.wait()
                continue
            wait = self._next_read - time.monotonic()
            if wait > 0:
                self._wake.clear()
                with contextlib.suppress(TimeoutError):
                    await asyncio.wait_for(self._wake.wait(), wait)
                continue
            delay = await self._read()
            self._next_read = time.monotonic() + delay

    async def _read(self) -> float:
        current = self._raw is not None and not self._hub_stale and not self._failed
        self.stats["reads"] += 1
        try:
            envelope = await self._hub_http.fetch_ha_state(self._version if current else None)
        except HubHttpError as error:
            self.stats["failures"] += 1
            if error.status == 404:
                # Older hub software: no live state to show, and nothing to retry soon.
                self._support, self._failures, self._raw = UNSUPPORTED, 0, None
                self._on_change()
                return self._timing.ha_state_unsupported_retry
            self._support = (AUTH_FAILED if error.code == "hub_auth_failed"
                             else INVALID if error.code == "invalid_ha_state" else UNREACHABLE)
            self._failed = True
            self._failures += 1
            self._on_change()
            return min(self._timing.ha_state_error_retry_max,
                       self._timing.ha_state_error_retry_min * (2 ** min(self._failures - 1, 16)))
        self._accept(envelope, self._version_of(envelope.get("version")))
        self._support, self._failures = SUPPORTED, 0
        self._on_change()
        return self._timing.ha_state_interval

    def _accept(self, envelope: dict, version: int) -> None:
        self._raw = envelope["states"][: self._limit]
        self._version = version
        self._hub_stale = envelope.get("stale") is not False
        self._read_at = time.monotonic()
        self._failed = False

    @staticmethod
    def _version_of(value: Any) -> int:
        return value if isinstance(value, int) and not isinstance(value, bool) and value >= 0 else 0
