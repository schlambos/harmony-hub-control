"""What a refusal from the hub's engine tells about the device.

The gateway sends HBus commands itself, so its evidence is the engine's
reply: ``code``, ``msg`` and ``data``. That is not codex_webui's HTTP
``/api/ir-send`` contract; nothing here reads or imitates its fields. The
classification follows upstream PR #290 (feature/device-pairing, inspected
at 5150012466ba39743d2662d48ea82450adc63579, codex_webui.c
write_send_problem), which reads the same engine reply:

- code 506, the engine's "Bluetooth connection timeout": the device isn't
  connected to the hub over Bluetooth (``bt-not-connected``);
- code 403 with "Reauthentication" in its message: an IP device registered
  with a PIN (a Sony TV) no longer accepts the hub (``ip-reauth``).

Nothing else becomes a pairing hint: another 403, a timeout or a lost
connection says nothing about pairing. The hint names the device the engine
names in ``data.deviceId`` (when it is a plain ID), else the device the
command was for. The engine's own code and message are always kept.
"""

import re
from typing import Any

from .hbus import HubReply

ENGINE_CODE_IP_FORBIDDEN = 403
ENGINE_CODE_BT_TIMEOUT = 506
_PLAIN_ID = re.compile(r"^[A-Za-z0-9_.:-]{1,64}$")


def engine_problem(reply: HubReply, device_id: str | None = None) -> dict[str, Any]:
    """The fields an ``engine_error`` refusal carries to the browser."""
    message = "".join(ch for ch in reply.msg if ch.isprintable())[:200]
    fields: dict[str, Any] = {"engineCode": reply.code, "engineMessage": message}
    if reply.code == ENGINE_CODE_BT_TIMEOUT:
        kind, reason = "bluetooth", "bt-not-connected"
    elif reply.code == ENGINE_CODE_IP_FORBIDDEN and "Reauthentication" in reply.msg:
        kind, reason = "ip-register", "ip-reauth"
    else:
        return fields
    named = reply.data.get("deviceId") if isinstance(reply.data, dict) else None
    target = named if isinstance(named, str) and _PLAIN_ID.fullmatch(named) else device_id
    if isinstance(target, str) and _PLAIN_ID.fullmatch(target):
        fields["needsPairing"] = {"deviceId": target, "kind": kind, "reason": reason}
    return fields
