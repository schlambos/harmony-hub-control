"""The browser message contract for ``/ws`` (protocol 1). ARCHITECTURE.md documents it."""

import json
from typing import Annotated, Any, Literal

from pydantic import BaseModel, ConfigDict, Field, TypeAdapter, ValidationError

RequestId = Annotated[str, Field(pattern=r"^[A-Za-z0-9_.:-]{1,64}$")]
HoldId = Annotated[str, Field(pattern=r"^[A-Za-z0-9]{8,40}$")]
DeviceId = Annotated[str, Field(pattern=r"^[0-9]{1,20}$")]
ActivityId = Annotated[str, Field(pattern=r"^(-1|[0-9]{1,20})$")]
# Printable, no quotes or backslashes: command names go into the engine's action JSON.
CommandName = Annotated[str, Field(min_length=1, max_length=128, pattern=r"^[^\x00-\x1f\x7f\"\\\\]+$")]


class _Op(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)
    id: RequestId


class ActivityStart(_Op):
    op: Literal["activity.start"]
    activityId: ActivityId


class CommandSend(_Op):
    op: Literal["command.send"]
    deviceId: DeviceId
    command: CommandName


class HoldStart(_Op):
    op: Literal["hold.start"]
    holdId: HoldId
    deviceId: DeviceId
    command: CommandName


class HoldRenew(_Op):
    op: Literal["hold.renew"]
    holdId: HoldId


class HoldRelease(_Op):
    op: Literal["hold.release"]
    holdId: HoldId


class StateGet(_Op):
    op: Literal["state.get"]


class CatalogGet(_Op):
    op: Literal["catalog.get"]


class ConfigReload(_Op):
    op: Literal["config.reload"]


Message = Annotated[
    ActivityStart | CommandSend | HoldStart | HoldRenew | HoldRelease | StateGet | CatalogGet | ConfigReload,
    Field(discriminator="op"),
]
OPS = frozenset({
    "activity.start", "command.send", "hold.start", "hold.renew", "hold.release",
    "state.get", "catalog.get", "config.reload",
})
# Answered inline, so a long-running command never delays a lease renewal.
INLINE_OPS = frozenset({"hold.renew", "state.get", "catalog.get"})

_adapter: TypeAdapter = TypeAdapter(Message)


class BadMessage(Exception):
    def __init__(self, code: str, message: str, request_id: str | None) -> None:
        super().__init__(message)
        self.code = code
        self.request_id = request_id


def _safe_id(value: Any) -> str | None:
    if isinstance(value, str) and 1 <= len(value) <= 64 and all(c.isalnum() or c in "_.:-" for c in value):
        return value
    return None


def parse_message(text: str) -> tuple[str, str, dict]:
    """-> (request id, op, arguments). Raises BadMessage."""
    try:
        raw = json.loads(text)
    except ValueError:
        raise BadMessage("bad_request", "not valid JSON", None) from None
    if not isinstance(raw, dict):
        raise BadMessage("bad_request", "a message must be a JSON object", None)
    request_id = _safe_id(raw.get("id"))
    op = raw.get("op")
    if not isinstance(op, str) or op not in OPS:
        raise BadMessage("unknown_op", "unknown operation", request_id)
    try:
        message = _adapter.validate_python(raw)
    except ValidationError as error:
        first = error.errors()[0] if error.errors() else {}
        where = ".".join(str(part) for part in first.get("loc", ())[1:]) or "message"
        raise BadMessage("bad_request", f"invalid {where}", request_id) from None
    args = message.model_dump(exclude={"id", "op"})
    return message.id, message.op, args


def ack(request_id: str | None, result: dict | None = None) -> dict:
    return {"type": "ack", "id": request_id, "ok": True, "result": result or {}}


def nack(request_id: str | None, error: dict) -> dict:
    return {"type": "ack", "id": request_id, "ok": False, "error": error}
