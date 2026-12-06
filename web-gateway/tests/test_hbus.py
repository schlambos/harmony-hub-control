"""The hub connection on its own, against the fake hub."""

import asyncio
import contextlib

import pytest

from fakehub import FakeHub
from helpers import FAST, make_settings, run, serve
from melodious_gateway.config import Limits
from websockets.exceptions import ConnectionClosed

from melodious_gateway.hbus import HubBus, HubBusy, HubDisconnected, HubTimeout, HubUnavailable


class Recorder:
    def __init__(self) -> None:
        self.connected: list[int] = []
        self.disconnected: list[tuple[int, str]] = []
        self.notifications: list[tuple[str, object, int]] = []
        self.progress: list[tuple[str, object]] = []
        self.changed = asyncio.Event()

    def on_connected(self, epoch):
        self.connected.append(epoch)
        self.changed.set()

    def on_disconnected(self, epoch, reason):
        self.disconnected.append((epoch, reason))
        self.changed.set()

    def on_notification(self, kind, data, epoch):
        self.notifications.append((kind, data, epoch))
        self.changed.set()

    def on_progress(self, cmd, data, epoch):
        self.progress.append((cmd, data))


@contextlib.asynccontextmanager
async def bus_env(hub: FakeHub | None = None, **overrides):
    hub = hub or FakeHub()
    server = await serve(hub.hbus_app())
    settings = make_settings(server.port, 1, **overrides)
    recorder = Recorder()

    async def hub_id():
        return hub.hub_id

    bus = HubBus(settings, hub_id, on_connected=recorder.on_connected, on_disconnected=recorder.on_disconnected,
                 on_notification=recorder.on_notification, on_progress=recorder.on_progress)
    bus.start()
    try:
        await wait(lambda: bus.online)
        yield hub, bus, recorder
    finally:
        await bus.close()
        await hub.stop_tasks()
        await server.stop()


async def wait(predicate, timeout=2.0):
    async def poll():
        while not predicate():
            await asyncio.sleep(0.005)
    await asyncio.wait_for(poll(), timeout)


def test_handshake_uses_hub_id_query_and_origin():
    async def scenario():
        async with bus_env() as (hub, bus, _):
            assert hub.handshakes[-1] == {"origin": "http://sl.dhg.myharmony.com",
                                          "query": {"domain": "svcs.myharmony.com", "hubId": "4242"}}
            reply = await bus.request("connect.statedigest?get", {"format": "json"})
            assert reply.ok and reply.data["activityId"] == "-1"
            frame = hub.frames("connect.statedigest?get")[0]
            assert frame["hubId"] == "4242" and frame["params"] == {"format": "json"}
    run(scenario)


def test_replies_matched_by_id_with_notifications_between_and_reversed_order():
    async def scenario():
        hub = FakeHub()
        held: list = []
        both = asyncio.Event()

        async def collect(conn, frame):
            held.append((conn, frame))
            if len(held) == 2:
                both.set()

        hub.handlers["test.first"] = collect
        hub.handlers["test.second"] = collect
        async with bus_env(hub) as (hub, bus, recorder):
            first = asyncio.create_task(bus.request("test.first", {"n": 1}))
            second = asyncio.create_task(bus.request("test.second", {"n": 2}))
            await asyncio.wait_for(both.wait(), 2)
            (conn, f1), (_, f2) = held
            # Interleave: notification, someone else's reply, progress, then the answers reversed.
            await conn.send({"type": "connect.stateDigest?notify", "data": {"activityId": "5", "stateVersion": 11}})
            await conn.send({"cmd": "other", "id": "not-ours", "code": 200, "data": {}})
            await conn.send({"cmd": "test.first", "id": f1["hbus"]["id"], "code": "100", "msg": "progress",
                             "data": {"done": 1, "total": 2}})
            await conn.send({"type": "connect.stateDigest?notify", "data": '{"activityId": "6", "stateVersion": 12}'})
            await conn.reply(f2, data={"answer": 2})
            await conn.reply(f1, code="200", data={"answer": 1})
            r1, r2 = await asyncio.gather(first, second)
            assert r1.data == {"answer": 1} and r1.code == 200
            assert r2.data == {"answer": 2}
            assert [(k, d["activityId"]) for k, d, _ in recorder.notifications] == [
                ("connect.stateDigest?notify", "5"), ("connect.stateDigest?notify", "6")]
            assert recorder.progress == [("test.first", {"done": 1, "total": 2})]
            assert bus.unmatched_frames == 1
    run(scenario)


def test_timeout_does_not_resend_and_late_answer_is_dropped():
    async def scenario():
        hub = FakeHub()
        frames: list = []

        async def silent(conn, frame):
            frames.append((conn, frame))

        hub.handlers["test.slow"] = silent
        async with bus_env(hub) as (hub, bus, _):
            with pytest.raises(HubTimeout):
                await bus.request("test.slow", {}, timeout=0.1)
            await asyncio.sleep(0.2)
            assert len(hub.frames("test.slow")) == 1
            conn, frame = frames[0]
            await conn.reply(frame)  # too late: nobody waits any more
            await wait(lambda: bus.unmatched_frames == 1)
            assert bus.pending_count == 0
    run(scenario)


def test_pending_requests_are_bounded():
    async def scenario():
        hub = FakeHub()

        async def silent(conn, frame):
            return None

        hub.handlers["test.slow"] = silent
        async with bus_env(hub, limits=Limits(max_pending_requests=3)) as (hub, bus, _):
            futures = [await bus.send_tracked("test.slow", {}, 1.0) for _ in range(3)]
            with pytest.raises(HubBusy):
                await bus.send_tracked("test.slow", {}, 1.0)
            await hub.wait_for_frames(lambda: len(hub.frames("test.slow")) == 3)
            for future in futures:
                with pytest.raises(HubTimeout):
                    await future
            assert len(hub.frames("test.slow")) == 3
    run(scenario)


def test_disconnect_fails_pending_marks_offline_and_reconnects_without_replay():
    async def scenario():
        hub = FakeHub()
        arrived = asyncio.Event()

        async def silent(conn, frame):
            arrived.set()

        hub.handlers["test.slow"] = silent
        async with bus_env(hub) as (hub, bus, recorder):
            waiting = asyncio.create_task(bus.request("test.slow", {}, timeout=2.0))
            await asyncio.wait_for(arrived.wait(), 2)
            await hub.drop_connections()
            with pytest.raises(HubDisconnected):
                await waiting
            assert recorder.disconnected and recorder.disconnected[0][0] == 1
            await wait(lambda: bus.online and bus.epoch == 2)
            await asyncio.sleep(0.1)
            assert [f["conn"] for f in hub.frames("test.slow")] == [0]  # never re-sent on connection 1
            assert recorder.connected == [1, 2]
    run(scenario)


def test_requests_while_offline_fail_at_once():
    async def scenario():
        hub = FakeHub()
        async with bus_env(hub) as (hub, bus, recorder):
            hub.reject_handshakes = True
            await hub.drop_connections()
            await wait(lambda: not bus.online)
            with pytest.raises(HubUnavailable):
                await bus.request("connect.statedigest?get", {})
            # The drop itself is reported first; the refused handshakes after it say so.
            await wait(lambda: bus.state == "offline" and "handshake refused (HTTP 403)" in (bus.last_error or ""))
            hub.reject_handshakes = False
            await wait(lambda: bus.online, timeout=3)
    run(scenario)


def test_backoff_is_bounded():
    async def scenario():
        hub = FakeHub()
        hub.reject_handshakes = True
        server = await serve(hub.hbus_app())
        settings = make_settings(server.port, 1, timing=FAST)
        recorder = Recorder()

        async def hub_id():
            return hub.hub_id

        bus = HubBus(settings, hub_id, on_connected=recorder.on_connected,
                     on_disconnected=recorder.on_disconnected, on_notification=recorder.on_notification)
        bus.start()
        await asyncio.sleep(0.8)
        attempts = len(hub.handshakes)
        await bus.close()
        await server.stop()
        # backoff_min 0.05 doubling to backoff_max 0.2: several tries, but no tight loop.
        assert 3 <= attempts <= 12, attempts
        assert recorder.connected == []
    run(scenario)


class StuckSocket:
    """A hub connection that accepts the handshake, then never takes another byte."""

    def __init__(self) -> None:
        self.closed = asyncio.Event()
        self.transport = self
        self.aborted = False

    def abort(self) -> None:
        self.aborted = True
        self.closed.set()

    async def send(self, frame) -> None:
        await asyncio.Event().wait()  # the TCP window never opens again

    def __aiter__(self):
        return self

    async def __anext__(self):
        await self.closed.wait()
        raise ConnectionClosed(None, None)

    async def close(self) -> None:
        self.closed.set()


def test_a_stuck_write_breaks_the_connection_instead_of_blocking_every_send():
    async def scenario():
        sockets: list[StuckSocket] = []

        @contextlib.asynccontextmanager
        async def connect(url, **kwargs):
            sockets.append(StuckSocket())
            yield sockets[-1]

        recorder = Recorder()

        async def hub_id():
            return "1"

        settings = make_settings(1, 1)
        bus = HubBus(settings, hub_id, on_connected=recorder.on_connected,
                     on_disconnected=recorder.on_disconnected, on_notification=recorder.on_notification,
                     connect=connect)
        bus.start()
        try:
            await wait(lambda: bus.online)
            loop = asyncio.get_running_loop()
            began = loop.time()
            first = asyncio.create_task(bus.send_tracked("test.a", {}, 5.0))
            await asyncio.sleep(0.05)
            second = asyncio.create_task(bus.send_tracked("test.b", {}, 5.0, priority=True))
            with pytest.raises(HubDisconnected):
                await first  # possibly half written: outcome unknown
            assert FAST.hub_write_timeout <= loop.time() - began < FAST.hub_write_timeout + 0.5
            with pytest.raises(HubUnavailable):
                await second  # it never went out: it fails at once instead of waiting its turn
            assert sockets[0].aborted
            assert bus.metrics.counters["hub.writeTimeouts"] == 1
            assert bus.pending_count == 0
            await wait(lambda: len(sockets) == 2 and bus.online)  # reconnected
            assert recorder.disconnected[0][0] == 1
        finally:
            await bus.close()
    run(scenario)
