"""Command admission: one ordered, bounded queue for every control command.

One hub connection does not by itself limit how many commands reach the
hub or how fast. Every tap (``command.send``), hold start and activity
start of every browser passes through this one gate:

- **Rate.** A token bucket per browser and one for all browsers together,
  each with a small burst. The defaults (8/s per browser, 12/s overall) are
  a pace a person reaches when tapping fast, not a measured hub limit;
  nothing here claims a rate is safe for the hub. Over the rate:
  ``rate_limited`` with ``retryAfterMs``.
- **Room.** At most ``max_queued_commands`` (4) wait to be sent and at most
  ``max_client_inflight`` per browser are queued or awaiting the hub;
  beyond that: ``busy``. Nothing is dropped silently: every refusal is an
  answer.
- **Age.** A tap or hold start whose socket write has not begun
  ``command_max_age`` (250 ms; activity starts have their own 3 s) after
  it was accepted is refused as ``expired`` and never sent, so a backlog
  never plays old key presses late. The deadline is fixed at acceptance
  (monotonic loop time) and is never reset: it covers the wait in this
  queue and everything after the dispatcher takes the command, such as
  the release of a previous hold, the hold lock and the hub connection's
  write lock. A timer refuses the command the moment its deadline passes,
  wherever it waits, and ``begin_write`` checks the deadline once more
  immediately before the first byte is written. Once the write has begun
  the deadline no longer applies; from then on a failure means the
  outcome is unknown. It is a maximum, not a delay: with free capacity a
  command goes out at once. The deadline governs the start of the write,
  not when the hub receives or runs the command.
- **Order.** Commands go out one after another in the order they were
  accepted. Taps are never merged or dropped for being similar: digits,
  toggles and navigation each go out as sent. At most
  ``max_open_commands`` taps await the hub's reply at once; the next waits
  (and may expire) rather than piling up on the hub.
- **Not in here.** Hold releases, hold heartbeats and ``hold.renew`` never
  wait in this queue nor use its rate (holds.py); neither does shutdown.
  PowerOff skips the queue and its limits (service.py describes it).
- **No replay.** A command is sent once. When the hub connection drops,
  everything still queued is refused (``hub_disconnected``, ``outcome:
  "not_sent"``); nothing is kept for after the reconnect.

These limits cover traffic through this gateway. Other clients talking to
the hub directly are outside its reach.
"""

import asyncio
import contextlib
import itertools
import logging
import math
import time
from collections import deque
from collections.abc import Awaitable, Callable
from dataclasses import dataclass, field
from typing import Any

from .config import Limits, Timing
from .metrics import Metrics

log = logging.getLogger("melodious_gateway.admission")


class AdmissionError(Exception):
    """A refusal; ``extra`` is merged into the browser's error object."""

    def __init__(self, code: str, message: str, **extra: Any) -> None:
        super().__init__(message)
        self.code = code
        self.extra = extra


class TokenBucket:
    __slots__ = ("rate", "burst", "tokens", "updated")

    def __init__(self, rate: float, burst: float) -> None:
        self.rate = rate
        self.burst = float(burst)
        self.tokens = float(burst)
        self.updated = time.monotonic()

    def _refill(self) -> None:
        now = time.monotonic()
        self.tokens = min(self.burst, self.tokens + (now - self.updated) * self.rate)
        self.updated = now

    def ready(self) -> bool:
        self._refill()
        return self.tokens >= 1.0

    def take(self) -> bool:
        self._refill()
        if self.tokens >= 1.0:
            self.tokens -= 1.0
            return True
        return False

    def retry_after_ms(self) -> int:
        self._refill()
        missing = max(0.0, 1.0 - self.tokens)
        return max(1, math.ceil(missing / self.rate * 1000))


# What a command does once it is its turn: send it, and either return the
# result at once or return an awaitable for the hub's reply (the tap then
# keeps one of the open-command slots until that reply or its timeout).
Executor = Callable[["Ticket"], Awaitable[dict | Awaitable[dict]]]


@dataclass(eq=False, slots=True)
class Ticket:
    seq: int
    owner: Any
    op: str
    kind: str  # "tap" | "hold" | "activity"
    args: dict
    accepted_at: float
    deadline: float
    future: asyncio.Future
    priority: bool = False
    is_cancelled: Callable[[], bool] = field(default=lambda: False)
    # Set by Admission.begin_write right before the first byte goes to the hub.
    write_started: bool = False
    timer: asyncio.TimerHandle | None = None


class Admission:
    def __init__(self, limits: Limits, timing: Timing, metrics: Metrics, *, execute: Executor,
                 spawn: Callable[[Awaitable[Any], str], asyncio.Task]) -> None:
        self._limits = limits
        self._timing = timing
        self._metrics = metrics
        self._execute = execute
        self._spawn = spawn
        self._queue: deque[Ticket] = deque()
        self._pending_by_owner: dict[int, int] = {}
        self._buckets: dict[int, TokenBucket] = {}
        self._global = TokenBucket(limits.global_control_rate_per_second, limits.global_control_rate_burst)
        self._seq = itertools.count(1)
        self._changed = asyncio.Event()
        self._open = 0
        # The ticket the dispatcher has taken and is executing (one at a time).
        self._dispatching: Ticket | None = None
        self._task: asyncio.Task | None = None
        self._closing = False

    # -- gauges ---------------------------------------------------------------

    @property
    def depth(self) -> int:
        return len(self._queue)

    @property
    def open_commands(self) -> int:
        return self._open

    def pending_for(self, owner: Any) -> int:
        return self._pending_by_owner.get(id(owner), 0)

    # -- lifecycle ------------------------------------------------------------

    def start(self) -> None:
        if self._task is None:
            self._task = self._spawn(self._dispatch_loop(), "admission-dispatch")

    async def close(self) -> None:
        self._closing = True
        self.fail_queued(AdmissionError("shutdown", "the gateway is shutting down; this command was not sent",
                                        outcome="not_sent"), counter="shutdown")
        if self._task is not None:
            self._task.cancel()
            with contextlib.suppress(asyncio.CancelledError, Exception):
                await self._task
            self._task = None

    def forget_owner(self, owner: Any) -> None:
        """The browser is gone: drop its unsent commands (nobody waits for their answer)."""
        kept: deque[Ticket] = deque()
        for ticket in self._queue:
            if ticket.owner is owner:
                self._metrics.count("admission.droppedClientGone")
                if not ticket.future.done():
                    ticket.future.cancel()
            else:
                kept.append(ticket)
        self._queue = kept
        self._buckets.pop(id(owner), None)
        self._changed.set()

    # -- admission --------------------------------------------------------------

    def submit(self, owner: Any, op: str, args: dict, *, kind: str, max_age: float, priority: bool = False,
               is_cancelled: Callable[[], bool] = lambda: False) -> Ticket:
        """Accept a command or raise AdmissionError. Never blocks."""
        if self._closing:
            raise self._refuse("shutdown", "the gateway is shutting down; nothing was sent")
        key = id(owner)
        if not priority:
            if self._pending_by_owner.get(key, 0) >= self._limits.max_client_inflight:
                raise self._refuse("busy", "this browser has too many commands waiting; nothing was sent",
                                   reason="client_limit")
            if len(self._queue) >= self._limits.max_queued_commands:
                raise self._refuse("busy", "the gateway is busy with other commands; nothing was sent",
                                   reason="queue_full")
            bucket = self._buckets.get(key)
            if bucket is None:
                bucket = self._buckets[key] = TokenBucket(self._limits.control_rate_per_second,
                                                          self._limits.control_rate_burst)
            for limiter, scope in ((bucket, "client"), (self._global, "global")):
                if not limiter.ready():
                    raise self._refuse("rate_limited", "too many commands; nothing was sent",
                                       scope=scope, retryAfterMs=limiter.retry_after_ms())
            bucket.take()
            self._global.take()
        loop = asyncio.get_running_loop()
        now = loop.time()
        ticket = Ticket(seq=next(self._seq), owner=owner, op=op, kind=kind, args=args, accepted_at=now,
                        deadline=now + max_age, future=loop.create_future(),
                        priority=priority, is_cancelled=is_cancelled)
        # The deadline is fixed here and never moves; this timer refuses the
        # command when it passes, whether it is still queued or already
        # waiting further down the send path.
        ticket.timer = loop.call_at(ticket.deadline, self._on_deadline, ticket)
        self._pending_by_owner[key] = self._pending_by_owner.get(key, 0) + 1
        ticket.future.add_done_callback(lambda _f, key=key, ticket=ticket: self._settled(key, ticket))
        if priority:
            self._queue.appendleft(ticket)
        else:
            self._queue.append(ticket)
        self._metrics.count("admission.accepted")
        self._metrics.queue_depth(len(self._queue))
        self._changed.set()
        return ticket

    def fail_queued(self, error: AdmissionError, *, counter: str, keep: Callable[[Ticket], bool] = lambda t: False,
                    include_dispatching: bool = False) -> int:
        """Refuse every queued (unsent) command, except those ``keep`` spares.

        With ``include_dispatching`` the command the dispatcher has already
        taken is refused as well, provided its write has not begun: settling
        its answer makes ``begin_write`` refuse it, so it can never reach the
        socket however its current wait (a previous hold's release, the hold
        lock, the write lock) ends. A command whose write has begun is left
        alone; its outcome is whatever the hub makes of it.
        """
        kept: deque[Ticket] = deque()
        failed = 0
        taken = self._dispatching
        if (include_dispatching and taken is not None and not keep(taken)
                and not taken.write_started and not taken.future.done()):
            failed += 1
            taken.future.set_exception(AdmissionError(error.code, str(error), **error.extra))
        for ticket in self._queue:
            if keep(ticket):
                kept.append(ticket)
                continue
            failed += 1
            if not ticket.future.done():
                ticket.future.set_exception(AdmissionError(error.code, str(error), **error.extra))
        self._queue = kept
        if failed:
            self._metrics.count(f"admission.{counter}", failed)
            self._changed.set()
        return failed

    def _refuse(self, code: str, message: str, **extra: Any) -> AdmissionError:
        self._metrics.count(f"admission.rejected.{code}")
        return AdmissionError(code, message, **extra)

    def _settled(self, key: int, ticket: Ticket) -> None:
        self._cancel_timer(ticket)
        left = self._pending_by_owner.get(key, 0) - 1
        if left > 0:
            self._pending_by_owner[key] = left
        else:
            self._pending_by_owner.pop(key, None)

    # -- deadlines and the write gate ------------------------------------------------

    @staticmethod
    def _cancel_timer(ticket: Ticket) -> None:
        if ticket.timer is not None:
            ticket.timer.cancel()
            ticket.timer = None

    def _refuse_unsent(self, ticket: Ticket, now: float) -> None:
        """Answer a command that never reached the socket: cancelled, or expired with waitedMs."""
        if ticket.future.done():
            return
        self._cancel_timer(ticket)
        if ticket.is_cancelled():
            self._metrics.count("admission.cancelled")
            ticket.future.set_exception(AdmissionError(
                "cancelled", "released before the press went out; nothing was sent", outcome="not_sent"))
        else:
            self._metrics.count("admission.expired")
            waited = int((now - ticket.accepted_at) * 1000)
            ticket.future.set_exception(AdmissionError(
                "expired", "the command waited too long and was not sent", waitedMs=waited, outcome="not_sent"))

    def _on_deadline(self, ticket: Ticket) -> None:
        ticket.timer = None
        if ticket.future.done() or ticket.write_started:
            return
        self._refuse_unsent(ticket, asyncio.get_running_loop().time())
        with contextlib.suppress(ValueError):
            self._queue.remove(ticket)  # still queued; otherwise its executor sees the refusal at the gate
        self._changed.set()

    def begin_write(self, ticket: Ticket) -> bool:
        """The gate right before the socket write; True means the write may begin now.

        Call it synchronously, with no await between it and the start of
        the write. False means nothing may be sent: the command was already
        answered (expired, cancelled, its browser left) or is refused now.
        """
        if ticket.write_started:
            return True
        if ticket.future.done():
            return False
        now = asyncio.get_running_loop().time()
        if now >= ticket.deadline or ticket.is_cancelled():
            self._refuse_unsent(ticket, now)
            self._changed.set()
            return False
        ticket.write_started = True
        self._cancel_timer(ticket)
        return True

    # -- the dispatcher -------------------------------------------------------------

    def _sweep(self, now: float) -> None:
        if not self._queue:
            return
        kept: deque[Ticket] = deque()
        for ticket in self._queue:
            if ticket.future.done():
                continue  # answered already (its browser went away, or its deadline passed)
            if ticket.is_cancelled() or now >= ticket.deadline:
                self._refuse_unsent(ticket, now)
            else:
                kept.append(ticket)
        self._queue = kept

    def _can_send(self, ticket: Ticket) -> bool:
        return ticket.kind != "tap" or self._open < self._limits.max_open_commands

    async def _dispatch_loop(self) -> None:
        loop = asyncio.get_running_loop()
        while True:
            now = loop.time()
            self._sweep(now)
            if self._queue and self._can_send(self._queue[0]):
                await self._dispatch(self._queue.popleft())
                continue
            timeout = min(t.deadline for t in self._queue) - now if self._queue else None
            self._changed.clear()
            with contextlib.suppress(TimeoutError):
                await asyncio.wait_for(self._changed.wait(), timeout=timeout)

    async def _dispatch(self, ticket: Ticket) -> None:
        if ticket.future.done():
            return
        self._metrics.count("admission.dispatched")
        is_tap = ticket.kind == "tap"
        if is_tap:
            self._open += 1
        handed_over = False
        self._dispatching = ticket
        try:
            outcome = await self._execute(ticket)
            if isinstance(outcome, dict):
                if not ticket.future.done():
                    ticket.future.set_result(outcome)
                return
            handed_over = True
            self._spawn(self._complete(ticket, outcome, is_tap), f"reply-{ticket.op}")
        except asyncio.CancelledError:
            if not ticket.future.done():
                ticket.future.set_exception(AdmissionError("shutdown", "the gateway is shutting down"))
            raise
        except Exception as error:
            if not ticket.future.done():
                now = asyncio.get_running_loop().time()
                if not ticket.write_started and (now >= ticket.deadline or getattr(error, "code", None) == "expired"):
                    self._refuse_unsent(ticket, now)  # one answer for every way the deadline can pass
                else:
                    ticket.future.set_exception(error)
        finally:
            self._dispatching = None
            if is_tap and not handed_over:
                self._open -= 1
                self._changed.set()

    async def _complete(self, ticket: Ticket, reply: Awaitable[dict], is_tap: bool) -> None:
        try:
            result = await reply
            if not ticket.future.done():
                ticket.future.set_result(result)
        except asyncio.CancelledError:
            if not ticket.future.done():
                ticket.future.set_exception(AdmissionError(
                    "shutdown", "the gateway shut down before the hub answered; the command may or may not have run",
                    outcome="unknown"))
            raise
        except Exception as error:
            if not ticket.future.done():
                ticket.future.set_exception(error)
        finally:
            if is_tap:
                self._open -= 1
                self._changed.set()
