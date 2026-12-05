"""Press-and-hold over the shared hub connection.

The engine's ``harmony.engine?holdaction`` takes ``press`` (send the command;
the hardware keeps repeating it), ``hold`` (a heartbeat; the hardware stops
by itself without one for 500 ms) and ``release``. They must reach the
engine in order, which one connection guarantees. Timings follow
codex_webui.c ``hold_run()``: first heartbeat 380 ms after the press, then
every 200 ms; the browser lease lapses 700 ms after its last renewal; a hold
ends after 30 s; release goes out at least 170 ms after press.

Rules:

- One hold at a time on the hub (the engine runs one). A new hold, a tap or
  an activity start ends the current hold first: its release is sent before
  the new press.
- A hold belongs to one browser session and one holdId. Renewals and
  releases only act on that exact hold; anything else is answered
  ``hold_not_active`` and changes nothing, so a late release can never stop
  a newer hold.
- The hold ends on release, client disconnect, lease expiry, the 30 s cap,
  an engine refusal, a lost hub connection or shutdown. Heartbeats are paced
  from the current time: a stalled loop sends one heartbeat, never a burst.
- After a reconnect nothing of an old hold is sent, not even its release:
  the hardware has already stopped on its own (no heartbeat for 500 ms).
- Heartbeats come from the gateway's own clock, one per period at most,
  whatever the browser sends (``hold.renew`` only extends the lease and
  never reaches the hub). An overdue heartbeat is replaced by one fresh
  one, and while ``max_open_heartbeats`` are unanswered the next is
  skipped. They don't use the tap rate or the command queue, and the one
  hold at a time with its 30 s cap bounds them.
- Releases and heartbeats go out with priority (a reserve above the
  normal pending cap). The press itself is a user action: it goes through
  the command admission like a tap.
- A new press (a hold start here, or a tap or activity start through
  ``end_before_other_command``) carries its admission deadline. Waiting
  for the hold lock or for the previous hold's release ends at that
  deadline (``expired``, nothing sent), and the initial press is written
  only if the deadline has not passed by then. The previous hold is still
  ended and released either way. Releases and heartbeats have no such
  deadline.
"""

import asyncio
import contextlib
import json
import logging
from collections.abc import Callable
from dataclasses import dataclass, field
from typing import Any

from .config import Limits, Timing
from .hbus import HubBus, HubDisconnected, HubError, HubReply
from .problems import engine_problem

log = logging.getLogger("melodious_gateway.holds")

HOLD_CMD = "harmony.engine?holdaction"


def ir_action(device_id: str, command: str) -> str:
    """The holdaction ``action`` value: an IRCommand, itself JSON text (codex_webui.c format_ir_action)."""
    return json.dumps({"type": "IRCommand", "deviceId": device_id, "command": command}, separators=(",", ":"))


class HoldError(Exception):
    def __init__(self, code: str, message: str, **extra: Any) -> None:
        super().__init__(message)
        self.code = code
        self.extra = extra


@dataclass(eq=False, slots=True)
class Hold:
    owner: Any
    hold_id: str
    device_id: str
    command: str
    epoch: int
    stop: asyncio.Event = field(default_factory=asyncio.Event)
    reason: str | None = None
    error: dict | None = None
    pressed_at: float | None = None
    lease_deadline: float = 0.0
    press_deadline: float | None = None  # latest start of the initial press write (admission deadline)
    press_gate: Callable[[], bool] | None = None
    started: asyncio.Future | None = None
    task: asyncio.Task | None = None

    def request_stop(self, reason: str, error: dict | None = None) -> None:
        if self.reason is None:
            self.reason = reason
            self.error = error
        self.stop.set()


EndCallback = Callable[[Hold, str, dict | None], None]


class HoldManager:
    def __init__(self, bus: HubBus, timing: Timing, on_end: EndCallback, track: Callable[[asyncio.Task], None],
                 limits: Limits | None = None) -> None:
        self._bus = bus
        self._timing = timing
        self._limits = limits or Limits()
        self._metrics = bus.metrics
        self._on_end = on_end
        self._track = track
        self._lock = asyncio.Lock()
        self.current: Hold | None = None
        self._closing = False

    @staticmethod
    def _now() -> float:
        return asyncio.get_running_loop().time()

    async def start(self, owner: Any, hold_id: str, device_id: str, command: str,
                    cancelled: Callable[[], bool] = lambda: False, *, deadline: float | None = None,
                    gate: Callable[[], bool] | None = None) -> dict:
        """Start a hold; ``deadline`` bounds every wait before the press, ``gate`` guards its write."""
        await self._acquire(deadline)
        try:
            if self._closing:
                raise HoldError("shutdown", "the gateway is shutting down")
            await self._end_current("superseded", deadline)
            if cancelled():
                raise HoldError("cancelled", "released before the press went out; nothing was sent")
            if not self._bus.online:
                raise HoldError("hub_offline", "the hub connection is down; nothing was sent")
            hold = Hold(owner=owner, hold_id=hold_id, device_id=device_id, command=command, epoch=self._bus.epoch,
                        press_deadline=deadline, press_gate=gate)
            hold.started = asyncio.get_running_loop().create_future()
            self.current = hold
            hold.task = asyncio.get_running_loop().create_task(self._run(hold), name=f"hold-{hold_id}")
            self._track(hold.task)
        finally:
            self._lock.release()
        return await asyncio.shield(hold.started)

    def renew(self, owner: Any, hold_id: str) -> dict:
        hold = self.current
        if hold is None or hold.owner is not owner or hold.hold_id != hold_id or hold.stop.is_set():
            raise HoldError("hold_not_active", "this hold is not active (ended, superseded or never started)")
        hold.lease_deadline = self._now() + self._timing.hold_lease
        return {"leaseMs": int(self._timing.hold_lease * 1000)}

    async def release(self, owner: Any, hold_id: str) -> dict:
        hold = self.current
        if hold is None or hold.owner is not owner or hold.hold_id != hold_id:
            raise HoldError("hold_not_active", "this hold is not active (ended, superseded or never started)")
        hold.request_stop("released")
        if hold.task is not None:
            await asyncio.shield(hold.task)
        return {"released": True}

    async def end_for_owner(self, owner: Any, reason: str) -> None:
        hold = self.current
        if hold is not None and hold.owner is owner:
            hold.request_stop(reason)
            if hold.task is not None:
                with contextlib.suppress(Exception):
                    await asyncio.shield(hold.task)

    async def end_before_other_command(self, deadline: float | None = None) -> None:
        """A tap or activity start ends the running hold first (release before the new command).

        Waiting ends at ``deadline`` with HoldError ``expired``; the running
        hold is still released, but the new command must not go out.
        """
        await self._acquire(deadline)
        try:
            await self._end_current("superseded", deadline)
        finally:
            self._lock.release()

    def bus_disconnected(self, epoch: int) -> None:
        hold = self.current
        if hold is not None and hold.epoch == epoch:
            hold.request_stop("hub_disconnected")

    async def close(self) -> None:
        self._closing = True
        hold = self.current
        if hold is not None:
            hold.request_stop("shutdown")
            if hold.task is not None:
                with contextlib.suppress(Exception):
                    await asyncio.wait_for(asyncio.shield(hold.task), timeout=self._timing.shutdown_grace)
                if not hold.task.done():
                    hold.task.cancel()
                    with contextlib.suppress(asyncio.CancelledError, Exception):
                        await hold.task

    async def _acquire(self, deadline: float | None) -> None:
        try:
            async with asyncio.timeout_at(deadline):
                await self._lock.acquire()
        except TimeoutError:
            raise _expired("its deadline passed while another hold was starting or ending") from None

    async def _end_current(self, reason: str, deadline: float | None = None) -> None:
        hold = self.current
        if hold is None:
            return
        hold.request_stop(reason)
        if hold.task is not None:
            try:
                async with asyncio.timeout_at(deadline):
                    with contextlib.suppress(Exception):
                        await asyncio.shield(hold.task)  # the shield keeps the release going after a timeout
            except TimeoutError:
                raise _expired("its deadline passed while the previous hold was being released") from None

    # -- the holder ----------------------------------------------------------

    def _watch(self, hold: Hold, future: asyncio.Future) -> None:
        def done(fut: asyncio.Future) -> None:
            if fut.cancelled():
                return
            error = fut.exception()
            if error is not None:
                return  # a lost heartbeat reply is no refusal; the lease and the connection decide
            reply: HubReply = fut.result()
            if not reply.ok and hold.reason is None:
                hold.request_stop("engine_error", engine_problem(reply, hold.device_id))

        future.add_done_callback(done)

    def _send_ok(self, hold: Hold) -> bool:
        return self._bus.online and self._bus.epoch == hold.epoch

    async def _run(self, hold: Hold) -> None:
        timing = self._timing
        action = ir_action(hold.device_id, hold.command)
        started = hold.started
        assert started is not None
        try:
            try:
                press = await self._bus.send_tracked(HOLD_CMD, {"status": "press", "action": action},
                                                     timing.request_timeout, deadline=hold.press_deadline,
                                                     gate=hold.press_gate)
            except HubError as error:
                hold.request_stop(error.code)
                if isinstance(error, HubDisconnected):
                    # The write had begun: the press may have reached the hub.
                    started.set_exception(HoldError(error.code, f"{error}; the press may or may not have run",
                                                    outcome="unknown"))
                else:
                    started.set_exception(HoldError(error.code, f"{error}; nothing was sent", outcome="not_sent"))
                self._clear(hold)
                return
            hold.pressed_at = self._now()
            confirmed = False
            try:
                reply = await asyncio.wait_for(asyncio.shield(press), timeout=timing.hold_refusal_wait)
            except TimeoutError:
                self._watch(hold, press)
            except HubError as error:
                hold.request_stop(error.code)
                started.set_exception(HoldError(error.code, str(error), outcome="unknown"))
                self._clear(hold)
                return
            else:
                if not reply.ok:
                    hold.request_stop("engine_error", engine_problem(reply, hold.device_id))
                    started.set_exception(HoldError("engine_error", "the hub refused the command", **engine_problem(reply, hold.device_id)))
                    self._clear(hold)
                    return
                confirmed = True
            # The lease clock starts when the browser hears the press went out.
            hold.lease_deadline = self._now() + timing.hold_lease
            started.set_result({
                "holdId": hold.hold_id,
                "confirmed": confirmed,
                "renewEveryMs": int(timing.hold_heartbeat * 1000),
                "leaseMs": int(timing.hold_lease * 1000),
                "maxMs": int(timing.hold_max * 1000),
            })
            next_beat = hold.pressed_at + timing.hold_repeat_after
            hard_end = hold.pressed_at + timing.hold_max
            open_beats: set[asyncio.Future] = set()
            while not hold.stop.is_set():
                now = self._now()
                if now >= hold.lease_deadline:
                    hold.request_stop("lease_expired")
                    break
                if now >= hard_end:
                    hold.request_stop("max_duration")
                    break
                if now >= next_beat:
                    if not self._send_ok(hold):
                        hold.request_stop("hub_disconnected")
                        break
                    overdue = int((now - next_beat) / timing.hold_heartbeat)
                    if overdue:
                        self._metrics.count("hold.heartbeatsCoalesced", overdue)
                    open_beats = {f for f in open_beats if not f.done()}
                    if len(open_beats) >= self._limits.max_open_heartbeats:
                        self._metrics.count("hold.heartbeatsSkipped")
                    else:
                        try:
                            beat = await self._bus.send_tracked(
                                HOLD_CMD, {"status": "hold", "action": action}, timing.hold_reply_ttl, priority=True
                            )
                        except HubError as error:
                            hold.request_stop("hub_disconnected" if error.code in {"hub_offline", "hub_disconnected"}
                                              else error.code)
                            break
                        self._metrics.count("hold.heartbeats")
                        open_beats.add(beat)
                        self._watch(hold, beat)
                    next_beat = self._now() + timing.hold_heartbeat
                wake = min(next_beat, hold.lease_deadline, hard_end) - self._now()
                if wake > 0:
                    with contextlib.suppress(TimeoutError):
                        await asyncio.wait_for(hold.stop.wait(), timeout=wake)
            await self._finish(hold, action)
        except asyncio.CancelledError:
            if not started.done():
                started.set_exception(HoldError("shutdown", "the gateway is shutting down"))
            self._clear(hold)
            raise
        except Exception as error:  # never leave a hold dangling
            log.exception("hold failed")
            hold.request_stop("internal_error")
            if not started.done():
                started.set_exception(HoldError("internal_error", str(error)))
            self._clear(hold)

    async def _finish(self, hold: Hold, action: str) -> None:
        """Release (unless the connection is gone) and tell the owner how the hold ended."""
        timing = self._timing
        if hold.pressed_at is not None and self._send_ok(hold) and hold.reason != "hub_disconnected":
            remaining = hold.pressed_at + timing.hold_min_press - self._now()
            if remaining > 0:
                await asyncio.sleep(remaining)
            if self._send_ok(hold):
                try:
                    await self._bus.send_tracked(HOLD_CMD, {"status": "release", "action": action},
                                                 timing.hold_reply_ttl, priority=True)
                    self._metrics.count("hold.releases")
                except HubError as error:
                    self._metrics.count("hold.releasesFailed")
                    log.warning("hold release could not be sent (%s)", error.code)
        self._clear(hold)
        reason = hold.reason or "released"
        try:
            self._on_end(hold, reason, hold.error)
        except Exception:
            log.exception("hold end callback failed")

    def _clear(self, hold: Hold) -> None:
        if self.current is hold:
            self.current = None


def _expired(why: str) -> HoldError:
    return HoldError("expired", f"{why}; nothing was sent", outcome="not_sent")
