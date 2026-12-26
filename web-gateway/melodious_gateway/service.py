"""The gateway: one hub connection, one configuration cache, many browser sessions.

Browsers never cause hub traffic of their own beyond the commands they
send: state reaches them as pushed events from the single HBus connection,
and the configuration is fetched once (on start, on a configVersion change,
or on an explicit reload) and shared. Home Assistant device state, which
the hub only offers over HTTP, is read by the gateway for all browsers
together (ha_state.py).
"""

import asyncio
import contextlib
import itertools
import logging
import secrets
import time
from collections import deque
from collections.abc import Awaitable, Callable
from typing import Any

from . import __version__
from .admission import Admission, AdmissionError, Ticket, TokenBucket
from .catalog import Catalog, CatalogError, build_catalog
from .config import Settings
from .ha_state import HaStateRelay
from .hbus import HubBus, HubError, HubReply, HubTimeout, parse_code
from .holds import HOLD_CMD, Hold, HoldError, HoldManager, ir_action
from .problems import engine_problem
from .hubhttp import HubHttp, HubHttpError
from .images import ActivityImages
from .metrics import Metrics

log = logging.getLogger("melodious_gateway")

# Engine activityStatus (connect.statedigest): 0 off, 1 starting, 2 on, 3 stopping.
ACTIVITY_STATUS = {0: "off", 1: "starting", 2: "on", 3: "stopping"}
# netservicestarter.lua answers a start inside an activity's time
# restrictions with this code (codex_webui.c ENGINE_CODE_RESTRICTED).
ENGINE_CODE_RESTRICTED = 568

STATE_DIGEST_CMD = "connect.statedigest?get"
START_ACTIVITY_CMD = "harmony.engine?startactivity"


def _now_ms() -> int:
    return int(time.time() * 1000)


class OpError(Exception):
    def __init__(self, code: str, message: str, **extra: Any) -> None:
        super().__init__(message)
        self.code = code
        self.extra = extra

    def as_dict(self) -> dict:
        return {"code": self.code, "message": str(self), **self.extra}


class ClientSession:
    """One browser WebSocket. Outgoing events go through a bounded queue."""

    def __init__(self, gateway: "Gateway", session_id: str) -> None:
        limits = gateway.settings.limits
        self.id = session_id
        self.queue: asyncio.Queue = asyncio.Queue(maxsize=limits.client_queue_size)
        self.kill = asyncio.Event()
        self.kill_reason: str | None = None
        self.recent_hold_ids: deque[str] = deque(maxlen=limits.recent_hold_ids)
        self.pending_hold_starts: dict[str, bool] = {}
        # Message flood guard (every frame but hold.release), and the renewal pace.
        self._messages = TokenBucket(limits.client_rate_per_second, limits.client_rate_burst)
        self.renewals = TokenBucket(limits.renew_rate_per_second, limits.renew_rate_burst)
        self.closed = False

    def push(self, event: dict) -> bool:
        if self.closed:
            return False
        try:
            self.queue.put_nowait(event)
        except asyncio.QueueFull:
            # A browser that can't keep up is dropped; it reconnects and gets a fresh snapshot.
            self.terminate("slow_client")
            return False
        return True

    def terminate(self, reason: str) -> None:
        if self.kill_reason is None:
            self.kill_reason = reason
        self.kill.set()

    def take_token(self) -> bool:
        return self._messages.take()


class Transition:
    """An activity start this gateway sent, followed until the hub's state confirms it.

    phase: queued (accepted, not sent) -> sent -> accepted (the engine's ACK:
    the start was taken on, not finished). It ends as confirmed (the state
    reached the target), different (after the ACK the hub settled on another
    state), unconfirmed (no confirmation within transition_timeout, a
    timeout, or the connection dropped), refused, not_sent or superseded
    (a PowerOff took over).
    """

    __slots__ = ("target", "phase", "since", "ticket", "version_at_send", "seen_moving", "timer", "settle")

    def __init__(self, target: str) -> None:
        self.target = target
        self.phase = "queued"
        self.since = _now_ms()
        self.ticket: Ticket | None = None
        self.version_at_send: int | None = None
        self.seen_moving = False
        self.timer: asyncio.TimerHandle | None = None
        self.settle: asyncio.TimerHandle | None = None

    def cancel_timers(self) -> None:
        for handle in (self.timer, self.settle):
            if handle is not None:
                handle.cancel()
        self.timer = self.settle = None


class Gateway:
    def __init__(self, settings: Settings, *, hub_http: HubHttp | None = None,
                 connect: Callable[..., Any] | None = None) -> None:
        self.settings = settings
        self.timing = settings.timing
        self.limits = settings.limits
        self._hub_http = hub_http or HubHttp(settings)
        self._own_http = hub_http is None
        self._tasks: set[asyncio.Task] = set()
        self._sessions: dict[str, ClientSession] = {}
        self._session_ids = itertools.count(1)
        self._closing = False
        self._started_at = _now_ms()
        self.images = ActivityImages(settings, self._hub_http, started_at_ms=self._started_at,
                                     on_change=self._broadcast_state)
        self.ha_state = HaStateRelay(settings, self._hub_http, on_change=self._ha_state_changed)
        self._last_ha_state: dict | None = None

        self.metrics = Metrics()
        bus_kwargs = {"connect": connect} if connect is not None else {}
        self.bus = HubBus(
            settings,
            self._hub_id,
            on_connected=self._on_bus_connected,
            on_disconnected=self._on_bus_disconnected,
            on_notification=self._on_notification,
            on_progress=self._on_progress,
            on_handshake_rejected=self._forget_discovered_hub_id,
            metrics=self.metrics,
            **bus_kwargs,
        )
        self.holds = HoldManager(self.bus, self.timing, self._on_hold_end, self._track, self.limits)
        self.admission = Admission(self.limits, self.timing, self.metrics, execute=self._execute, spawn=self._spawn)
        self._transition: Transition | None = None
        self._last_transition: dict | None = None

        self._discovered_hub_id: str | None = None

        # Activity state from the hub's state digest.
        self._activity_id: str | None = None
        self._activity_status: int | None = None
        self._state_version: int | None = None
        self._activity_epoch: int | None = None  # connection epoch of the last applied digest
        self._activity_updated: int | None = None
        self._stale_since: int | None = None
        self._digest_task: asyncio.Task | None = None
        self._first_digest = asyncio.Event()

        # Configuration cache.
        self.catalog: Catalog | None = None
        self._catalog_counter = 0
        self._config_status = "missing"  # missing | loading | ready | stale | error
        self._config_error: dict | None = None
        self._config_loaded_at: int | None = None
        self._config_version_loaded: int | None = None
        self._config_version_seen: int | None = None
        self._config_task: asyncio.Task | None = None
        self._config_version_attempted: int | None = None
        self._config_retry_task: asyncio.Task | None = None
        self._config_failures = 0
        self.config_fetches = 0

        self._last_state: dict | None = None

    # -- lifecycle -------------------------------------------------------------

    async def start(self) -> None:
        self.admission.start()
        self.bus.start()
        self._spawn(self._initial_config(), "config-initial")
        self._spawn(self._resync_loop(), "state-resync")
        self._spawn(self.ha_state.run(), "ha-state")

    async def close(self) -> None:
        if self._closing:
            return
        self._closing = True
        await self.admission.close()
        if self._transition is not None:
            self._end_transition(self._transition, "unconfirmed" if self._transition.phase != "queued" else "not_sent")
        await self.holds.close()
        self.images.close()
        for session in list(self._sessions.values()):
            session.terminate("shutdown")
        await self.bus.close()
        tasks = [t for t in self._tasks if not t.done()]
        for task in tasks:
            task.cancel()
        if tasks:
            await asyncio.gather(*tasks, return_exceptions=True)
        if self._own_http:
            await self._hub_http.aclose()

    def _spawn(self, coro: Any, name: str) -> asyncio.Task:
        task = asyncio.get_running_loop().create_task(coro, name=name)
        self._track(task)
        return task

    def _track(self, task: asyncio.Task) -> None:
        self._tasks.add(task)
        task.add_done_callback(self._task_done)

    def _task_done(self, task: asyncio.Task) -> None:
        self._tasks.discard(task)
        if not task.cancelled() and task.exception() is not None:
            log.error("background task %s failed", task.get_name(), exc_info=task.exception())

    @property
    def open_tasks(self) -> int:
        return sum(1 for t in self._tasks if not t.done())

    # -- hub id -----------------------------------------------------------------

    async def _hub_id(self) -> str:
        if self.settings.hub_id:
            return self.settings.hub_id
        if self._discovered_hub_id is None:
            try:
                self._discovered_hub_id = await self._hub_http.fetch_hub_id()
            except HubHttpError as error:
                raise HubError(f"hub ID lookup failed: {error}") from None
        return self._discovered_hub_id

    def _forget_discovered_hub_id(self) -> None:
        self._discovered_hub_id = None

    # -- hub events ---------------------------------------------------------------

    def _on_bus_connected(self, epoch: int) -> None:
        # Whatever was known is from before: not fresh until this connection says so.
        self._broadcast_state()
        self._request_digest()
        self.ha_state.hub_connected()

    def _on_bus_disconnected(self, epoch: int, reason: str) -> None:
        if self._stale_since is None:
            self._stale_since = _now_ms()
        self.holds.bus_disconnected(epoch)
        # Nothing waits for the next connection: unsent commands are refused now.
        self.admission.fail_queued(
            AdmissionError("hub_disconnected", "the hub connection dropped before this command was sent",
                           outcome="not_sent"), counter="failedHubDisconnected")
        if self._transition is not None and self._transition.phase in {"sent", "accepted"}:
            self._end_transition(self._transition, "unconfirmed")
        self._broadcast_state()

    def _on_notification(self, kind: str, data: Any, epoch: int) -> None:
        lowered = kind.lower()
        if lowered.endswith("statedigest?notify"):
            if isinstance(data, dict):
                self._apply_digest(data, epoch)
            return
        if "startactivityfinished" in lowered or "activity" in lowered:
            # Ask for the digest rather than trusting a partial notification.
            self._request_digest()

    def _on_progress(self, cmd: str, data: Any, epoch: int) -> None:
        if isinstance(data, dict) and "activityStatus" in data:
            self._apply_digest(data, epoch)

    def _apply_digest(self, digest: dict, epoch: int) -> None:
        if epoch != self.bus.epoch or not self.bus.online:
            return  # from a connection that is already gone
        version = parse_code(digest.get("stateVersion"))
        if (
            self._activity_epoch == epoch
            and version is not None
            and self._state_version is not None
            and version < self._state_version
        ):
            return  # an older answer overtaken by a newer notification
        activity = digest.get("activityId")
        activity_id = str(activity) if isinstance(activity, (str, int)) and not isinstance(activity, bool) else None
        status = parse_code(digest.get("activityStatus"))
        if activity_id is not None:
            self._activity_id = activity_id.strip()
        if status is not None:
            self._activity_status = status
        if version is not None:
            self._state_version = version
        self._activity_epoch = epoch
        self._activity_updated = _now_ms()
        self._stale_since = None
        self._first_digest.set()
        self._follow_transition(activity_id.strip() if activity_id is not None else None, status, version)
        # Stored activity icons move contentVersion (upstream PR #237); a new
        # connection starts a new image generation too.
        self.images.observe(epoch, parse_code(digest.get("contentVersion")))
        config_version = parse_code(digest.get("configVersion"))
        if config_version is not None:
            self._config_version_seen = config_version
            needed = self.catalog is None or self._config_version_loaded != config_version
            loading = self._config_task is not None and not self._config_task.done()
            retrying = self._config_retry_task is not None and not self._config_retry_task.done()
            # A load in progress re-checks the version when it ends; a failing
            # hub is retried on its backoff, not on every notification.
            if needed and not loading and (not retrying or config_version != self._config_version_attempted):
                self.request_config_refresh("configVersion")
        self._broadcast_state()

    def _request_digest(self) -> None:
        if self._closing or not self.bus.online:
            return
        if self._digest_task is not None and not self._digest_task.done():
            return
        self._digest_task = self._spawn(self._fetch_digest(), "state-digest")

    async def _fetch_digest(self) -> None:
        epoch = self.bus.epoch
        try:
            reply = await self.bus.request(STATE_DIGEST_CMD, {"format": "json"})
        except HubError as error:
            log.info("state digest request failed: %s", error.code)
            return
        if reply.ok and isinstance(reply.data, dict):
            self._apply_digest(reply.data, epoch)

    async def _resync_loop(self) -> None:
        # One central safety net for missed notifications; browsers never poll.
        while not self._closing:
            await asyncio.sleep(self.timing.state_resync_interval)
            self._request_digest()

    # -- configuration --------------------------------------------------------------

    async def _initial_config(self) -> None:
        # Prefer to learn configVersion first, so the first fetch is the only one.
        with contextlib.suppress(TimeoutError):
            await asyncio.wait_for(self._first_digest.wait(), timeout=self.timing.config_initial_wait)
        if self._config_task is None:
            self.request_config_refresh("startup")

    def request_config_refresh(self, reason: str) -> asyncio.Task | None:
        if self._closing:
            return None
        if self._config_task is not None and not self._config_task.done():
            return self._config_task  # join the fetch already running
        if self._config_retry_task is not None and not self._config_retry_task.done():
            self._config_retry_task.cancel()
        self._config_task = self._spawn(self._load_config(reason), "config-load")
        return self._config_task

    async def reload_config(self) -> dict:
        task = self.request_config_refresh("explicit")
        if task is None:
            raise OpError("shutdown", "the gateway is shutting down")
        await asyncio.shield(task)
        if self._config_status != "ready":
            raise OpError("config_unavailable", "the configuration could not be loaded",
                          reason=(self._config_error or {}).get("code"))
        return {"catalogVersion": self.catalog.version if self.catalog else None}

    async def _load_config(self, reason: str) -> None:
        while True:
            version_at_start = self._config_version_seen
            self._config_version_attempted = version_at_start
            if self.catalog is None:
                self._config_status = "loading"
                self._broadcast_state()
            self.config_fetches += 1
            try:
                raw = await self._hub_http.fetch_activity_config()
                catalog = build_catalog(raw, self._catalog_counter + 1, self.settings.family_order)
            except (HubHttpError, CatalogError) as error:
                self._config_failures += 1
                self._config_error = {"code": error.code, "message": str(error), "at": _now_ms()}
                self._config_status = "stale" if self.catalog is not None else "error"
                log.warning("configuration load failed (%s): %s", reason, error.code)
                self._broadcast_state()
                self._schedule_config_retry()
                return
            self._catalog_counter += 1
            self.catalog = catalog
            self.images.set_known(catalog.image_names)
            self._config_failures = 0
            self._config_error = None
            self._config_status = "ready"
            self._config_loaded_at = _now_ms()
            self._config_version_loaded = version_at_start
            log.info("configuration loaded (%s): %d activities, %d devices", reason,
                     len(catalog.activity_ids), len(catalog.devices))
            self._broadcast({"type": "catalog", "catalog": catalog.public})
            self.ha_state.set_catalog(catalog.ha_devices, raw.get("haState"))
            self._broadcast_state()
            moved = self._config_version_seen is not None and self._config_version_seen != version_at_start
            if not moved or self._closing:
                return
            reason = "configVersion"

    def _schedule_config_retry(self) -> None:
        if self._closing:
            return
        delay = min(self.timing.config_retry_max,
                    self.timing.config_retry_min * (2 ** min(self._config_failures - 1, 16)))

        async def retry() -> None:
            await asyncio.sleep(delay)
            self._config_retry_task = None
            self.request_config_refresh("retry")

        self._config_retry_task = self._spawn(retry(), "config-retry")

    # -- state ------------------------------------------------------------------------

    def state(self) -> dict:
        bus = self.bus
        fresh = bus.online and self._activity_epoch == bus.epoch and self._activity_epoch is not None
        status_code = self._activity_status
        retry_in = None
        if bus.state == "offline" and bus.next_retry_at is not None:
            retry_in = max(0, int((bus.next_retry_at - asyncio.get_running_loop().time()) * 1000))
        hub = {
            "connection": "online" if bus.online else ("connecting" if bus.state in {"idle", "connecting"} else "offline"),
            "lastError": bus.last_error,
            "retryInMs": retry_in,
        }
        activity = {
            "id": self._activity_id,
            "status": ACTIVITY_STATUS.get(status_code, "unknown") if status_code is not None else "unknown",
            "statusCode": status_code,
            "fresh": fresh,
            "stateVersion": self._state_version,
            "updatedAt": self._activity_updated,
            "staleSince": None if fresh else self._stale_since,
        }
        config = {
            "status": self._config_status,
            "catalogVersion": self.catalog.version if self.catalog else None,
            "revision": self.catalog.revision if self.catalog else None,
            "configVersion": self._config_version_loaded,
            "loadedAt": self._config_loaded_at,
            "error": self._config_error,
        }
        transition = self._transition
        switching = {
            "active": None if transition is None else {
                "targetId": transition.target, "phase": transition.phase, "since": transition.since},
            "last": self._last_transition,
        }
        ready, reasons = self.readiness()
        return {"hub": hub, "activity": activity, "transition": switching, "config": config,
                "images": self.images.public(), "haState": self.ha_state.status(), "ready": ready,
                "notReady": reasons}

    def readiness(self) -> tuple[bool, list[str]]:
        reasons = []
        if not self.bus.online:
            reasons.append("hub_offline")
        if self.catalog is None:
            reasons.append("config_unavailable")
        return not reasons, reasons

    def gateway_info(self) -> dict:
        return {"version": __version__, "startedAt": self._started_at}

    def metrics_snapshot(self) -> dict:
        return self.metrics.snapshot(
            queueDepth=self.admission.depth,
            openCommands=self.admission.open_commands,
            hubPendingRequests=self.bus.pending_count,
            holdActive=int(self.holds.current is not None),
            clients=len(self._sessions),
        )

    def _broadcast_state(self) -> None:
        if not self._sessions:
            self._last_state = None
            return
        snapshot = self.state()
        if snapshot == self._last_state:
            return
        self._last_state = snapshot
        self._broadcast({"type": "state", "state": snapshot})

    def _ha_state_changed(self) -> None:
        self._broadcast_state()
        self._sync_ha_state()

    def _sync_ha_state(self) -> dict | None:
        """Send the browsers the relay's envelope if it differs from what they were sent last.

        Every browser holds the same envelope: the hellos carry it too, so a
        new browser first brings the others up to date (see open_session).
        """
        snapshot = self.ha_state.public()
        if snapshot != self._last_ha_state and self._sessions:
            self._broadcast({"type": "haState", "haState": snapshot})
        self._last_ha_state = snapshot
        return snapshot

    def _broadcast(self, event: dict) -> None:
        for session in list(self._sessions.values()):
            session.push(event)

    # -- sessions ------------------------------------------------------------------------

    def open_session(self) -> ClientSession:
        if self._closing:
            raise OpError("shutdown", "the gateway is shutting down")
        if len(self._sessions) >= self.limits.max_clients:
            raise OpError("too_many_clients", "too many browser connections")
        session = ClientSession(self, f"c{next(self._session_ids)}-{secrets.token_hex(4)}")
        # Home Assistant state is the one exception: it can go stale with time
        # alone, so the others are sent the current envelope first, and every
        # browser then shares the baseline the next change is compared with.
        ha_state = self._sync_ha_state()
        self._sessions[session.id] = session
        # The hello carries this snapshot to the new browser only. It must not
        # become the broadcast baseline: a change the other browsers haven't
        # been sent yet would then never reach them.
        snapshot = self.state()
        session.push({
            "type": "hello",
            "protocol": 1,
            "clientId": session.id,
            "gateway": self.gateway_info(),
            "state": snapshot,
            "catalog": self.catalog.public if self.catalog else None,
            "haState": ha_state,
            "limits": self.client_limits(),
        })
        self.ha_state.listen(+1)
        return session

    def client_limits(self) -> dict:
        timing, limits = self.timing, self.limits
        return {
            "maxMessageBytes": limits.browser_message_max_bytes,
            "maxInflight": limits.max_client_inflight,
            "commandRatePerSecond": limits.control_rate_per_second,
            "commandBurst": limits.control_rate_burst,
            "commandMaxAgeMs": int(timing.command_max_age * 1000),
            "holdRenewEveryMs": int(timing.hold_heartbeat * 1000),
            "holdLeaseMs": int(timing.hold_lease * 1000),
            "holdMaxMs": int(timing.hold_max * 1000),
        }

    async def close_session(self, session: ClientSession, reason: str) -> None:
        session.closed = True
        if self._sessions.pop(session.id, None) is not None:
            self.ha_state.listen(-1)
        for hold_id in list(session.pending_hold_starts):
            session.pending_hold_starts[hold_id] = True
        self.admission.forget_owner(session)
        await self.holds.end_for_owner(session, reason)

    def _on_hold_end(self, hold: Hold, reason: str, error: dict | None) -> None:
        session: ClientSession = hold.owner
        if session.closed:
            return
        event = {"type": "hold.ended", "holdId": hold.hold_id, "reason": reason}
        if error:
            event["error"] = error
        session.push(event)

    # -- operations -------------------------------------------------------------------------

    async def run_op(self, session: ClientSession, op: str, args: dict) -> dict:
        if op == "state.get":
            return {"state": self.state()}
        if op == "catalog.get":
            if self.catalog is None:
                raise OpError("config_unavailable", "the configuration is not loaded yet")
            return {"catalog": self.catalog.public}
        if op == "hold.renew":
            if not session.renewals.take():
                self.metrics.count("hold.renewalsRateLimited")
                raise OpError("rate_limited", "hold.renew is sent too often; the hold keeps its current lease",
                              scope="renew", retryAfterMs=session.renewals.retry_after_ms())
            return self._hold_call(lambda: self.holds.renew(session, args["holdId"]))
        if op == "hold.release":
            hold_id = args["holdId"]
            if hold_id in session.pending_hold_starts:
                session.pending_hold_starts[hold_id] = True
                return {"released": True, "beforePress": True}
            try:
                return await self.holds.release(session, hold_id)
            except HoldError as error:
                raise OpError(error.code, str(error), **error.extra) from None
        if op == "config.reload":
            return await self.reload_config()
        if op == "command.send":
            self._lookup(args["deviceId"], args["command"], for_hold=False)
            self._require_online()
            ticket = self._submit(session, op, args, kind="tap", max_age=self.timing.command_max_age)
            return await self._outcome(ticket)
        if op == "hold.start":
            return await self._start_hold(session, args["holdId"], args["deviceId"], args["command"])
        if op == "activity.start":
            return await self._start_activity(session, args["activityId"])
        raise OpError("unknown_op", "unknown operation")

    @staticmethod
    def _hold_call(call: Callable[[], dict]) -> dict:
        try:
            return call()
        except HoldError as error:
            raise OpError(error.code, str(error), **error.extra) from None

    def _require_catalog(self) -> Catalog:
        if self.catalog is None:
            raise OpError("config_unavailable", "the configuration is not loaded yet; nothing was sent")
        return self.catalog

    def _require_online(self) -> None:
        if not self.bus.online:
            raise OpError("hub_offline", "the hub connection is down; nothing was sent")

    def _lookup(self, device_id: str, command: str, *, for_hold: bool) -> None:
        catalog = self._require_catalog()
        try:
            _, info = catalog.lookup_command(device_id, command)
        except CatalogError as error:
            raise OpError(error.code, str(error), **({"reason": error.reason} if error.reason else {})) from None
        if for_hold and not info.holdable:
            raise OpError("not_holdable",
                          "this command fires once per press (toggle, power or input); send it as a tap")

    # -- admission ------------------------------------------------------------------

    def _submit(self, session: ClientSession, op: str, args: dict, **kwargs: Any) -> Ticket:
        try:
            return self.admission.submit(session, op, args, **kwargs)
        except AdmissionError as error:
            raise OpError(error.code, str(error), **error.extra) from None

    @staticmethod
    async def _outcome(ticket: Ticket) -> dict:
        try:
            return await ticket.future
        except AdmissionError as error:
            raise OpError(error.code, str(error), **error.extra) from None
        except HoldError as error:
            raise OpError(error.code, str(error), **error.extra) from None

    async def _execute(self, ticket: Ticket) -> dict | Awaitable[dict]:
        """Called by the admission dispatcher, in order, when it is this command's turn.

        The ticket's acceptance deadline travels with it: every wait before
        the write (the previous hold's release, the hold lock, the write
        lock) ends there, and the admission gate checks it once more right
        before the write. It is never reset here.
        """
        if not self.bus.online:
            raise OpError("hub_offline", "the hub connection is down; nothing was sent")
        if ticket.kind == "tap":
            return await self._send_tap(ticket)
        if ticket.kind == "hold":
            args = ticket.args
            try:
                return await self.holds.start(ticket.owner, args["holdId"], args["deviceId"], args["command"],
                                              cancelled=ticket.is_cancelled, deadline=ticket.deadline,
                                              gate=self._write_gate(ticket))
            except HoldError as error:
                raise OpError(error.code, str(error), **error.extra) from None
        if ticket.kind == "activity":
            return await self._send_activity(ticket)
        raise OpError("internal_error", "unknown command kind")

    def _write_gate(self, ticket: Ticket) -> Callable[[], bool]:
        return lambda: self.admission.begin_write(ticket)

    async def _end_hold_first(self, ticket: Ticket) -> None:
        try:
            await self.holds.end_before_other_command(ticket.deadline)
        except HoldError as error:
            raise OpError(error.code, str(error), **error.extra) from None

    # -- taps -------------------------------------------------------------------------

    async def _send_tap(self, ticket: Ticket) -> Awaitable[dict]:
        device_id, command = ticket.args["deviceId"], ticket.args["command"]
        await self._end_hold_first(ticket)
        params = {"status": "pressrelease", "count": 1, "action": ir_action(device_id, command)}
        future = await self._send(HOLD_CMD, params, self.timing.request_timeout, ticket=ticket)

        async def reply() -> dict:
            answer = await self._reply(future)
            if not answer.ok:
                raise OpError("engine_error", "the hub refused the command", **engine_problem(answer, device_id))
            return {"deviceId": device_id, "command": command}

        return reply()

    # -- holds ------------------------------------------------------------------------

    async def _start_hold(self, session: ClientSession, hold_id: str, device_id: str, command: str) -> dict:
        if hold_id in session.recent_hold_ids:
            raise OpError("hold_id_reused", "use a new holdId for every hold")
        self._lookup(device_id, command, for_hold=True)
        self._require_online()
        session.pending_hold_starts[hold_id] = False
        try:
            ticket = self._submit(session, "hold.start", {"holdId": hold_id, "deviceId": device_id, "command": command},
                                  kind="hold", max_age=self.timing.command_max_age,
                                  is_cancelled=lambda: session.pending_hold_starts.get(hold_id, True))
            session.recent_hold_ids.append(hold_id)
            return await self._outcome(ticket)
        finally:
            session.pending_hold_starts.pop(hold_id, None)

    # -- activity starts ------------------------------------------------------------------

    def _hub_switching(self) -> bool:
        state = self.state()["activity"]
        return state["fresh"] and state["statusCode"] in {1, 3}

    async def _start_activity(self, session: ClientSession, activity_id: str) -> dict:
        """Start an activity, or PowerOff (-1).

        One switch at a time: while a start sent through this gateway is not
        yet confirmed, or the hub itself reports starting/stopping, another
        activity start is refused as ``busy`` (reason ``activity_switching``
        / ``hub_switching``); the same target again is
        ``already_in_progress``.

        PowerOff has abort priority: it is accepted during a switch, skips
        the queue and its rate and room limits, ends a running hold (release
        first), takes over the tracked switch (that one ends as
        ``superseded``) and refuses every unsent command as ``cancelled``
        (reason ``power_off``): the queued ones and the one the dispatcher
        has taken but not yet begun to write. It is sent once; whether the
        engine cuts a running start short is up to the engine. A second
        PowerOff while one is pending is ``already_in_progress``.
        """
        power_off = activity_id == "-1"
        if not power_off and not self._require_catalog().has_activity(activity_id):
            raise OpError("unknown_activity", "no activity with this ID in the hub's configuration")
        self._require_online()
        current = self._transition
        if current is not None:
            if current.target == activity_id:
                raise OpError("already_in_progress", "this activity is already being started; nothing was sent")
            if not power_off:
                self.metrics.count("admission.rejected.activitySwitching")
                raise OpError("busy", "another activity switch is still running; nothing was sent",
                              reason="activity_switching", targetId=current.target)
        elif not power_off and self._hub_switching():
            self.metrics.count("admission.rejected.hubSwitching")
            raise OpError("busy", "the hub is switching activities; nothing was sent", reason="hub_switching")
        ticket = self._submit(session, "activity.start", {"activityId": activity_id}, kind="activity",
                              max_age=self.timing.activity_max_age, priority=power_off)
        if power_off:
            # Queued commands, and the one the dispatcher has taken but not yet
            # written (it may be waiting for a previous hold's release), are
            # refused now; the write gate then keeps them off the socket.
            self.admission.fail_queued(
                AdmissionError("cancelled", "PowerOff was requested; this command was not sent",
                               reason="power_off", outcome="not_sent"),
                counter="cancelledByPowerOff", keep=lambda t: t is ticket, include_dispatching=True)
            if current is not None:
                self._end_transition(current, "superseded")
        transition = Transition(activity_id)
        transition.ticket = ticket
        self._transition = transition

        def settled(future: asyncio.Future) -> None:
            if transition.phase == "queued" and self._transition is transition:
                self._end_transition(transition, "not_sent")

        ticket.future.add_done_callback(settled)
        self._broadcast_state()
        return await self._outcome(ticket)

    async def _send_activity(self, ticket: Ticket) -> Awaitable[dict]:
        transition = self._transition
        activity_id = ticket.args["activityId"]
        if transition is None or transition.ticket is not ticket:
            raise OpError("cancelled", "a PowerOff took over; this start was not sent", reason="power_off",
                          outcome="not_sent")
        await self._end_hold_first(ticket)
        future = await self._send(START_ACTIVITY_CMD, {"activityId": activity_id, "timestamp": _now_ms()},
                                  self.timing.activity_timeout, ticket=ticket)
        transition.phase = "sent"
        transition.version_at_send = self._state_version
        self._broadcast_state()

        async def reply() -> dict:
            try:
                answer = await self._reply(future)
            except OpError:
                if self._transition is transition:
                    self._end_transition(transition, "unconfirmed")
                raise
            finally:
                self._request_digest()
            if answer.code == ENGINE_CODE_RESTRICTED or not answer.ok:
                if self._transition is transition:
                    self._end_transition(transition, "refused")
                if answer.code == ENGINE_CODE_RESTRICTED:
                    raise OpError("restricted", "this activity can't be started now: it has time restrictions",
                                  engineCode=answer.code)
                raise OpError("engine_error", "the hub refused to start the activity", **engine_problem(answer))
            # The ACK says the engine took the start on, not that it finished.
            confirmed = self._last_transition_confirms(transition)
            if self._transition is transition:
                if self._state_matches(transition.target):
                    self._end_transition(transition, "confirmed")  # nothing to switch, or already there
                    confirmed = True
                else:
                    transition.phase = "accepted"
                    transition.timer = asyncio.get_running_loop().call_later(
                        self.timing.transition_timeout, self._transition_timed_out, transition)
                    self._broadcast_state()
            return {"activityId": activity_id, "accepted": True, "confirmed": confirmed}

        return reply()

    def _state_matches(self, target: str) -> bool:
        if not self.bus.online or self._activity_epoch != self.bus.epoch:
            return False
        if target == "-1":
            return self._activity_status == 0
        return self._activity_id == target and self._activity_status == 2

    def _last_transition_confirms(self, transition: Transition) -> bool:
        last = self._last_transition
        return (self._transition is not transition and last is not None
                and last.get("targetId") == transition.target and last.get("outcome") == "confirmed")

    def _follow_transition(self, activity_id: str | None, status: int | None, version: int | None) -> None:
        transition = self._transition
        if transition is None or transition.phase not in {"sent", "accepted"}:
            return
        if status in {1, 3}:
            transition.seen_moving = True
            if transition.settle is not None:
                transition.settle.cancel()
                transition.settle = None
            return
        newer = (transition.version_at_send is None or
                 (version is not None and version > transition.version_at_send))
        if not (transition.seen_moving or newer):
            return  # still the state from before the start went out
        if self._state_matches(transition.target):
            self._end_transition(transition, "confirmed")
        elif transition.phase == "accepted" and status in {0, 2} and transition.settle is None:
            transition.settle = asyncio.get_running_loop().call_later(
                self.timing.transition_settle, self._transition_settled_elsewhere, transition)

    def _transition_settled_elsewhere(self, transition: Transition) -> None:
        if self._transition is transition and not self._state_matches(transition.target):
            self._end_transition(transition, "different")

    def _transition_timed_out(self, transition: Transition) -> None:
        if self._transition is transition:
            self._end_transition(transition, "unconfirmed")

    def _end_transition(self, transition: Transition, outcome: str) -> None:
        transition.cancel_timers()
        if self._transition is transition:
            self._transition = None
        self._last_transition = {"targetId": transition.target, "outcome": outcome, "at": _now_ms()}
        self.metrics.count(f"transition.{outcome}")
        self._broadcast_state()

    # -- sending ------------------------------------------------------------------------

    async def _send(self, cmd: str, params: dict, timeout: float, *, ticket: Ticket) -> asyncio.Future:
        try:
            return await self.bus.send_tracked(cmd, params, timeout, deadline=ticket.deadline,
                                               gate=self._write_gate(ticket))
        except HubError as error:
            if error.code in {"hub_offline", "busy", "expired"}:
                raise OpError(error.code, f"{error}; nothing was sent", outcome="not_sent") from None
            # The write had begun: some or all of the frame may have reached the hub.
            raise OpError(error.code, "the connection dropped while sending; the command may or may not have run",
                          outcome="unknown") from None

    async def _reply(self, future: asyncio.Future) -> HubReply:
        try:
            return await future
        except HubTimeout:
            self._request_digest()
            raise OpError("timeout", "the hub did not answer in time; the command may or may not have run",
                          outcome="unknown") from None
        except HubError as error:
            raise OpError(error.code, "the connection dropped before the hub answered; the command may or may not have run",
                          outcome="unknown") from None
