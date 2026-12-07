"""The one persistent HBus WebSocket connection to the hub (port 8088).

Protocol, as Android/iOS HBusWebSocketClient and payload/source/codex_hbus.c
speak it (docs/PROTOCOLS.md section 3):

- URL ``ws://<hub>:8088/?domain=svcs.myharmony.com&hubId=<hubId>`` with the
  header ``Origin: http://sl.dhg.myharmony.com``.
- Request:  ``{"hubId": ..., "timeout": <s>, "hbus": {"id", "cmd", "params"}}``
- Response: ``{"cmd", "id", "code", "msg", "data"}``; ``code`` may be a number
  or a string. Code 100 is interim progress, not the answer.
- Notification: ``{"type": "connect.stateDigest?notify", "data": {...}}``
  without an id (``data`` can also arrive JSON-encoded as a string).

Replies are matched by id, so notifications in between and answers in any
order are fine. Nothing is ever re-sent: a request that was in flight when
the connection dropped fails with HubDisconnected and its outcome is unknown.

A request may carry a deadline for the start of its write (user commands:
the admission deadline). It is checked while waiting for the write lock
and once more immediately before the write; past it the request fails
with HubExpired and nothing is written. Once the write has begun, any
failure is reported as HubDisconnected (outcome unknown), never as "not
sent".
"""

import asyncio
import contextlib
import itertools
import json
import logging
import random
from collections.abc import Awaitable, Callable
from dataclasses import dataclass
from typing import Any

from websockets.asyncio.client import connect as ws_connect
from websockets.exceptions import ConnectionClosed, InvalidStatus
from websockets.protocol import State

from .config import Settings
from .metrics import Metrics

log = logging.getLogger("melodious_gateway.hbus")


class HubError(Exception):
    code = "hub_error"


class HubUnavailable(HubError):
    """Not connected; nothing was sent."""

    code = "hub_offline"


class HubBusy(HubError):
    """Too many requests already wait for the hub; nothing was sent."""

    code = "busy"


class HubExpired(HubError):
    """Its deadline passed before the write could begin; nothing was sent."""

    code = "expired"


class HubTimeout(HubError):
    """Sent, but no answer in time: the hub may or may not have run it."""

    code = "timeout"


class HubDisconnected(HubError):
    """Sent, then the connection dropped before the answer: outcome unknown."""

    code = "hub_disconnected"


class HubClosed(HubError):
    code = "shutdown"


@dataclass(frozen=True, slots=True)
class HubReply:
    cmd: str
    code: int | None
    msg: str
    data: Any

    @property
    def ok(self) -> bool:
        return self.code == 200


def parse_code(value: Any) -> int | None:
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value
    if isinstance(value, str) and value.strip().isdigit():
        return int(value.strip())
    return None


def decode_data(value: Any) -> Any:
    """``data`` sometimes arrives as a JSON string (connect.broadcastEvent of an encoded digest)."""
    if isinstance(value, str):
        text = value.strip()
        if text.startswith("{"):
            with contextlib.suppress(ValueError):
                return json.loads(text)
    return value


HubIdProvider = Callable[[], Awaitable[str]]


class HubBus:
    def __init__(
        self,
        settings: Settings,
        hub_id_provider: HubIdProvider,
        *,
        on_connected: Callable[[int], None],
        on_disconnected: Callable[[int, str], None],
        on_notification: Callable[[str, Any, int], None],
        on_progress: Callable[[str, Any, int], None] | None = None,
        on_handshake_rejected: Callable[[], None] | None = None,
        connect: Callable[..., Any] = ws_connect,
        metrics: Metrics | None = None,
    ) -> None:
        self._settings = settings
        self._timing = settings.timing
        self._limits = settings.limits
        self._hub_id_provider = hub_id_provider
        self._on_connected = on_connected
        self._on_disconnected = on_disconnected
        self._on_notification = on_notification
        self._on_progress = on_progress
        self._on_handshake_rejected = on_handshake_rejected
        self._connect = connect
        self.metrics = metrics or Metrics()

        self._ws: Any = None
        self._hub_id: str | None = None
        self._send_lock = asyncio.Lock()
        # request id -> (reply future, expiry timer, command, send time)
        self._pending: dict[str, tuple[asyncio.Future, asyncio.TimerHandle | None, str, float]] = {}
        self._ids = itertools.count(1)
        self._task: asyncio.Task | None = None
        self._closing = False
        self._wake = asyncio.Event()

        self.state = "idle"  # idle | connecting | online | offline | closed
        self.epoch = 0
        self.last_error: str | None = None
        self.next_retry_at: float | None = None
        self.attempt = 0
        self.unmatched_frames = 0
        self.malformed_frames = 0

    # -- lifecycle ---------------------------------------------------------

    def start(self) -> None:
        if self._task is None:
            self._task = asyncio.get_running_loop().create_task(self._run(), name="hbus-connection")

    def reconnect_now(self) -> None:
        """Skip the rest of a backoff wait (used after an explicit request)."""
        self._wake.set()

    @property
    def online(self) -> bool:
        return self.state == "online" and self._ws is not None

    @property
    def pending_count(self) -> int:
        return len(self._pending)

    async def close(self) -> None:
        self._closing = True
        self._wake.set()
        ws = self._ws
        if ws is not None:
            with contextlib.suppress(Exception):
                await asyncio.wait_for(ws.close(), timeout=self._timing.shutdown_grace)
        if self._task is not None:
            self._task.cancel()
            with contextlib.suppress(asyncio.CancelledError, Exception):
                await self._task
            self._task = None
        self._fail_pending(HubClosed("gateway shutting down"))
        self.state = "closed"

    # -- requests ----------------------------------------------------------

    async def send_tracked(self, cmd: str, params: dict, ttl: float, *, priority: bool = False,
                           deadline: float | None = None, gate: Callable[[], bool] | None = None,
                           ) -> asyncio.Future:
        """Send one command and return a future for its reply.

        The future fails with HubTimeout after ``ttl`` seconds, or with
        HubDisconnected when the connection drops first. If sending fails
        before the write begins, HubUnavailable, HubBusy or HubExpired is
        raised here and nothing went out; HubDisconnected raised here means
        the write had begun, so the outcome is unknown.

        ``deadline`` (event-loop time) is the latest moment the write may
        begin: the wait for the write lock ends there, and it is checked
        again right before writing. ``gate`` is called synchronously right
        before the write; if it returns False nothing is written (it lets
        the caller refuse at the last moment and mark the write as begun).

        ``priority`` (hold releases and heartbeats) may use a small reserve
        above the normal pending cap, so a hub that stopped answering
        ordinary requests can't keep a release from going out.

        A write that takes longer than ``hub_write_timeout`` (the hub stopped
        reading) breaks the connection: the frame may be half written, so it
        is reported as HubDisconnected (outcome unknown), and every later
        send fails at once instead of queueing behind it.
        """
        ws = self._ws
        if ws is None or self.state != "online":
            raise HubUnavailable("the hub connection is down")
        cap = self._limits.max_pending_requests + (self._limits.priority_pending_reserve if priority else 0)
        if len(self._pending) >= cap:
            self.metrics.count("hub.rejectedPendingFull")
            raise HubBusy("too many requests are waiting for the hub")
        request_id = f"gw{self.epoch}-{next(self._ids)}"
        frame = json.dumps(
            {
                "hubId": self._hub_id or "0",
                "timeout": max(1, int(ttl + 0.999)),
                "hbus": {"id": request_id, "cmd": cmd, "params": params},
            },
            separators=(",", ":"),
        )
        loop = asyncio.get_running_loop()
        future: asyncio.Future = loop.create_future()
        timer = loop.call_later(ttl, self._expire, request_id)
        self._pending[request_id] = (future, timer, cmd, loop.time())
        try:
            try:
                async with asyncio.timeout_at(deadline):
                    await self._send_lock.acquire()
            except TimeoutError:
                self.metrics.count("hub.expiredBeforeWrite")
                raise HubExpired("its deadline passed while it waited for the hub connection") from None
            try:
                if self._ws is not ws:
                    raise HubUnavailable("the hub connection is down")
                if request_id not in self._pending:
                    # The reply timer ran out while this request waited for the lock.
                    raise HubExpired("its reply time ran out before it could be written")
                if deadline is not None and loop.time() >= deadline:
                    self.metrics.count("hub.expiredBeforeWrite")
                    raise HubExpired("its deadline passed before it could be written")
                if getattr(ws, "state", State.OPEN) is not State.OPEN:
                    raise HubUnavailable("the hub connection closed before the command was sent")
                if gate is not None and not gate():
                    raise HubExpired("it was refused right before the write")
                # From here on bytes may reach the hub: no failure below means "not sent".
                try:
                    await asyncio.wait_for(ws.send(frame), timeout=self._timing.hub_write_timeout)
                except TimeoutError:
                    self.metrics.count("hub.writeTimeouts")
                    self._break(ws)
                    raise HubDisconnected("writing to the hub timed out; the connection is reset") from None
                except (ConnectionClosed, OSError) as error:
                    raise HubDisconnected(
                        "the hub connection closed while the command was being written") from error
            finally:
                self._send_lock.release()
        except HubError:
            self._drop_pending(request_id)
            raise
        # The expiry timer started before the write; a slow write eats into it, never extends it.
        self.metrics.count("hub.sent")
        return future

    def _break(self, ws: Any) -> None:
        """Abort a connection whose writes no longer complete; the read loop then reconnects."""
        if self._ws is ws:
            self._ws = None
            self.state = "offline"
        transport = getattr(ws, "transport", None)
        if transport is not None:
            with contextlib.suppress(Exception):
                transport.abort()

    async def request(self, cmd: str, params: dict, timeout: float | None = None) -> HubReply:
        future = await self.send_tracked(cmd, params, timeout or self._timing.request_timeout)
        return await future

    def _expire(self, request_id: str) -> None:
        entry = self._pending.pop(request_id, None)
        if entry and not entry[0].done():
            self.metrics.count("hub.timeouts")
            entry[0].set_exception(HubTimeout("the hub did not answer in time"))
            # Nobody may be awaiting a watched reply; don't warn about it.
            entry[0].exception()

    def _drop_pending(self, request_id: str) -> None:
        entry = self._pending.pop(request_id, None)
        if entry:
            if entry[1] is not None:
                entry[1].cancel()
            if not entry[0].done():
                entry[0].cancel()

    def _fail_pending(self, error: HubError) -> None:
        pending, self._pending = self._pending, {}
        for future, timer, _cmd, _sent in pending.values():
            if timer is not None:
                timer.cancel()
            if not future.done():
                future.set_exception(error)
                future.exception()

    # -- connection loop ---------------------------------------------------

    async def _run(self) -> None:
        while not self._closing:
            self.state = "connecting"
            self.next_retry_at = None
            connected_epoch: int | None = None
            reason = "closed"
            try:
                hub_id = await self._hub_id_provider()
                self._hub_id = hub_id
                async with self._connect(
                    self._settings.hbus_ws_url(hub_id),
                    origin=self._settings.hbus_origin,
                    open_timeout=self._timing.hub_connect_timeout,
                    ping_interval=self._timing.hub_ping_interval,
                    ping_timeout=self._timing.hub_ping_timeout,
                    close_timeout=self._timing.shutdown_grace,
                    max_size=self._limits.hub_message_max_bytes,
                    compression=None,
                    user_agent_header="melodious-web-gateway",
                ) as ws:
                    self.epoch += 1
                    connected_epoch = self.epoch
                    self._ws = ws
                    self.state = "online"
                    self.attempt = 0
                    self.last_error = None
                    log.info("hub connection open (epoch %d)", connected_epoch)
                    self._safe_call(self._on_connected, connected_epoch)
                    await self._read(ws, connected_epoch)
                    reason = "the hub closed the connection"
            except asyncio.CancelledError:
                raise
            except InvalidStatus as error:
                status = getattr(getattr(error, "response", None), "status_code", None)
                reason = f"handshake refused (HTTP {status})"
                if self._on_handshake_rejected is not None:
                    self._safe_call(self._on_handshake_rejected)
            except ConnectionClosed:
                reason = "the connection dropped"
            except HubError as error:
                reason = str(error)
            except (OSError, TimeoutError) as error:
                reason = f"cannot reach the hub ({error.__class__.__name__})"
            except Exception as error:  # a broken frame or library error must not kill the loop
                log.exception("hub connection failed")
                reason = f"unexpected error ({error.__class__.__name__})"
            finally:
                self._ws = None
                if connected_epoch is not None:
                    self._fail_pending(HubDisconnected("the hub connection dropped"))
                    if not self._closing:
                        self._safe_call(self._on_disconnected, connected_epoch, reason)
            if self._closing:
                break
            self.last_error = reason
            self.state = "offline"
            self.attempt += 1
            delay = min(
                self._timing.backoff_max,
                self._timing.backoff_min * (2 ** min(self.attempt - 1, 16)),
            )
            delay *= random.uniform(0.8, 1.0)
            loop = asyncio.get_running_loop()
            self.next_retry_at = loop.time() + delay
            log.info("hub connection down (%s); retry in %.1f s", reason, delay)
            self._wake.clear()
            with contextlib.suppress(TimeoutError):
                await asyncio.wait_for(self._wake.wait(), timeout=delay)
        self.state = "closed"

    async def _read(self, ws: Any, epoch: int) -> None:
        async for message in ws:
            if isinstance(message, (bytes, bytearray)):
                self.malformed_frames += 1
                continue
            try:
                frame = json.loads(message)
            except ValueError:
                self.malformed_frames += 1
                continue
            if not isinstance(frame, dict):
                self.malformed_frames += 1
                continue
            self._dispatch(frame, epoch)

    def _dispatch(self, frame: dict, epoch: int) -> None:
        raw_id = frame.get("id")
        request_id = str(raw_id) if isinstance(raw_id, (str, int)) and not isinstance(raw_id, bool) else None
        if request_id is not None and request_id in self._pending:
            code = parse_code(frame.get("code"))
            cmd = str(frame.get("cmd") or "")
            data = decode_data(frame.get("data"))
            if code == 100:
                if self._on_progress is not None:
                    self._safe_call(self._on_progress, cmd, data, epoch)
                return
            future, timer, sent_cmd, sent_at = self._pending.pop(request_id)
            if timer is not None:
                timer.cancel()
            self.metrics.reply_time(sent_cmd, (asyncio.get_running_loop().time() - sent_at) * 1000)
            if not future.done():
                msg = frame.get("msg")
                future.set_result(HubReply(cmd=cmd, code=code, msg=str(msg) if msg is not None else "", data=data))
            return
        kind = frame.get("type")
        if not isinstance(kind, str) and request_id is None:
            cmd = frame.get("cmd")
            if isinstance(cmd, str) and cmd.lower().endswith("notify"):
                kind = cmd
        if isinstance(kind, str) and kind:
            self._safe_call(self._on_notification, kind, decode_data(frame.get("data")), epoch)
            return
        # An answer to a request that already timed out, or someone else's.
        self.unmatched_frames += 1
        self.metrics.count("hub.unmatchedReplies")

    @staticmethod
    def _safe_call(callback: Callable[..., Any], *args: Any) -> None:
        try:
            callback(*args)
        except Exception:
            log.exception("hub callback failed")
