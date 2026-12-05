"""The acceptance deadline of a tap or initial hold press covers the whole path to the socket write.

A tap or hold start accepted at time T must not begin its socket write after
T + 250 ms, wherever it waits: in the admission queue, behind the release of a
previous hold, on the hold lock or on the hub connection's write lock. Once
refused as ``expired`` it never goes out, not even after the wait ends.
Releases, heartbeats and activity starts keep their own rules.

The waits are made deterministic with asyncio primitives: a release frame
held back by an event, and the HBus write lock taken by the test itself.
"""

import asyncio
import contextlib
import json
from dataclasses import replace

import pytest
from websockets.exceptions import ConnectionClosed
from websockets.protocol import State

from helpers import FAST, environment, make_settings, run
from melodious_gateway.config import Timing
from melodious_gateway.hbus import HubBus, HubDisconnected, HubExpired
from test_hbus import Recorder, bus_env, wait

HOLD = "harmony.engine?holdaction"
AGE = Timing().command_max_age  # the production default, 250 ms
TIMING = replace(FAST, command_max_age=AGE, hold_lease=5.0, hold_max=5.0, request_timeout=2.0)


def sent(hub, status):
    return [json.loads(f["params"]["action"])["command"] for f in hub.frames(HOLD, status=status)]


def hold_back_releases(env) -> asyncio.Event:
    """Keep every hold release from reaching the write until the returned event is set."""
    bus = env.gateway.bus
    original = bus.send_tracked
    gate = asyncio.Event()

    async def send_tracked(cmd, params, ttl, **kwargs):
        if params.get("status") == "release":
            await gate.wait()
        return await original(cmd, params, ttl, **kwargs)

    bus.send_tracked = send_tracked
    return gate


def assert_expired(ack):
    assert ack["ok"] is False, ack
    error = ack["error"]
    assert error["code"] == "expired" and error["outcome"] == "not_sent", error
    assert AGE * 1000 - 10 <= error["waitedMs"] < AGE * 1000 + 200, error


def test_new_tap_and_hold_start_behind_a_blocked_release_expire_and_are_never_sent():
    async def scenario():
        async with environment(timing=TIMING) as env:
            holder, presser = await env.browser(), await env.browser()
            await holder.next("hello")
            await presser.next("hello")
            assert (await holder.call("hold.start", holdId="blocked001", deviceId="102", command="VolumeUp"))["ok"]
            release_gate = hold_back_releases(env)
            loop = asyncio.get_running_loop()

            # A tap: the dispatcher takes it, ends the hold, and waits for its release.
            began = loop.time()
            tap = await presser.request("command.send", deviceId="101", command="Home")
            hold = env.gateway.holds.current
            await env.wait(lambda: hold.stop.is_set(), timeout=AGE)  # the tap's dispatch ends the hold first
            assert env.gateway.admission.depth == 0  # the tap waits past the queue, behind the release
            assert_expired(await presser.ack(tap, timeout=1.0))
            assert loop.time() - began < AGE + 0.2  # refused promptly, not when the release finally goes

            # A hold start: same wait, same answer.
            start = await presser.request("hold.start", holdId="blocked002", deviceId="101", command="DirectionUp")
            assert_expired(await presser.ack(start, timeout=1.0))
            assert env.gateway.admission.open_commands == 0

            # Well past both deadlines the release gets through: still neither press goes out.
            await asyncio.sleep(0.15)
            release_gate.set()
            await env.hub.wait_for_frames(lambda: sent(env.hub, "release") == ["VolumeUp"])
            assert (await holder.next("hold.ended"))["reason"] == "superseded"
            await asyncio.sleep(0.3)
            assert sent(env.hub, "pressrelease") == []
            assert sent(env.hub, "press") == ["VolumeUp"]
            assert env.gateway.holds.current is None
            assert env.gateway.metrics.counters["admission.expired"] == 2

            # Fresh commands start at once again.
            began = loop.time()
            assert (await presser.call("command.send", deviceId="101", command="Home"))["ok"]
            assert env.hub.frames(HOLD, status="pressrelease")[0]["at"] - began < 0.1
            assert (await presser.call("hold.start", holdId="blocked003", deviceId="101", command="DirectionUp"))["ok"]
            assert (await presser.call("hold.release", holdId="blocked003"))["ok"]
            assert sent(env.hub, "press") == ["VolumeUp", "DirectionUp"]
    run(scenario)


def test_tap_and_hold_press_waiting_on_the_hub_write_lock_expire_and_are_never_written():
    async def scenario():
        async with environment(timing=TIMING) as env:
            browser = await env.browser()
            await browser.next("hello")
            bus = env.gateway.bus
            loop = asyncio.get_running_loop()
            await bus._send_lock.acquire()  # another write that does not finish
            try:
                began = loop.time()
                first = await browser.request("command.send", deviceId="101", command="1")
                second = await browser.request("command.send", deviceId="101", command="2")  # queued behind it
                assert_expired(await browser.ack(first, timeout=1.0))
                assert_expired(await browser.ack(second, timeout=1.0))
                assert loop.time() - began < AGE + 0.2
                start = await browser.request("hold.start", holdId="locked0001", deviceId="102", command="VolumeUp")
                assert_expired(await browser.ack(start, timeout=1.0))
                await asyncio.sleep(0.1)
            finally:
                bus._send_lock.release()
            await asyncio.sleep(0.3)
            assert env.hub.frames(HOLD) == []  # nothing of the three, even with the lock free again
            assert env.gateway.holds.current is None
            assert env.gateway.admission.open_commands == 0
            # The first tap and the press expired on the write lock; the second tap either in the queue
            # or, if the dispatcher reached it first, on the lock as well.
            assert bus.metrics.counters["hub.expiredBeforeWrite"] in {2, 3}
            assert env.gateway.metrics.counters["admission.expired"] == 3
            await env.wait(lambda: bus.pending_count == 0)
            # A fresh tap goes out at once.
            began = loop.time()
            assert (await browser.call("command.send", deviceId="101", command="3"))["ok"]
            assert sent(env.hub, "pressrelease") == ["3"]
            assert env.hub.frames(HOLD)[0]["at"] - began < 0.1
    run(scenario)


def test_a_release_waits_out_a_held_write_lock_and_still_goes_out():
    async def scenario():
        async with environment(timing=TIMING) as env:
            browser = await env.browser()
            await browser.next("hello")
            assert (await browser.call("hold.start", holdId="pressure01", deviceId="102", command="VolumeUp"))["ok"]
            bus = env.gateway.bus
            await bus._send_lock.acquire()
            try:
                release = await browser.request("hold.release", holdId="pressure01")
                await asyncio.sleep(2 * AGE)  # far past any tap's maximum age
                assert sent(env.hub, "release") == []
            finally:
                bus._send_lock.release()
            assert (await browser.ack(release))["result"] == {"released": True}
            assert sent(env.hub, "release") == ["VolumeUp"]
            assert env.gateway.holds.current is None
    run(scenario)


@pytest.mark.parametrize("activity_id", ["2001", "-1"], ids=["activity", "poweroff"])
def test_activity_starts_and_poweroff_keep_their_longer_deadline_behind_a_blocked_release(activity_id):
    async def scenario():
        timing = replace(TIMING, activity_max_age=Timing().activity_max_age)
        async with environment(timing=timing) as env:
            browser = await env.browser()
            await browser.next("hello")
            assert (await browser.call("hold.start", holdId="actblock01", deviceId="102", command="VolumeUp"))["ok"]
            release_gate = hold_back_releases(env)
            start = await browser.request("activity.start", activityId=activity_id)
            await asyncio.sleep(2 * AGE)  # longer than a tap may wait, well within the 3 s
            assert env.hub.frames("harmony.engine?startactivity") == []
            release_gate.set()
            ack = await browser.ack(start, timeout=3.0)
            assert ack["ok"], ack
            frames = env.hub.frames()
            statuses = [f["params"].get("status") or f["cmd"] for f in frames if f["cmd"] != "connect.statedigest?get"]
            assert statuses[-2:] == ["release", "harmony.engine?startactivity"]  # release before the start
            assert env.gateway.metrics.counters["admission.expired"] == 0
    run(scenario)


class OpenSocket:
    """A connection that reports OPEN and drops while a frame is being written."""

    def __init__(self) -> None:
        self.state = State.OPEN
        self.closed = asyncio.Event()
        self.writes = 0

    async def send(self, frame) -> None:
        self.writes += 1
        await asyncio.sleep(0)
        raise ConnectionClosed(None, None)

    def __aiter__(self):
        return self

    async def __anext__(self):
        await self.closed.wait()
        raise ConnectionClosed(None, None)

    async def close(self) -> None:
        self.closed.set()


def test_hub_bus_deadline_gate_and_truthful_outcome_once_the_write_began():
    async def scenario():
        async with bus_env() as (hub, bus, _recorder):
            loop = asyncio.get_running_loop()
            # Waiting for the write lock ends at the deadline; nothing is written afterwards.
            await bus._send_lock.acquire()
            waiting = asyncio.create_task(bus.send_tracked("test.late", {}, 5.0, deadline=loop.time() + 0.1))
            await asyncio.sleep(0.25)
            assert waiting.done()
            with pytest.raises(HubExpired):
                waiting.result()
            bus._send_lock.release()
            # A deadline already passed when the lock is free: refused right before the write.
            with pytest.raises(HubExpired):
                await bus.send_tracked("test.past", {}, 5.0, deadline=loop.time() - 0.001)
            # The gate refuses at the last moment.
            with pytest.raises(HubExpired):
                await bus.send_tracked("test.gated", {}, 5.0, gate=lambda: False)
            await asyncio.sleep(0.2)
            assert [f["cmd"] for f in hub.frames() if f["cmd"].startswith("test.")] == []
            assert bus.pending_count == 0
            # A gate that lets it through, before the deadline: written.
            calls = []
            future = await bus.send_tracked("test.ok", {}, 5.0, deadline=loop.time() + 1.0,
                                            gate=lambda: calls.append(1) or True)
            assert calls == [1]
            future.cancel()
            await hub.wait_for_frames(lambda: any(f["cmd"] == "test.ok" for f in hub.frames()))
        # Once the write began, a dropped connection is "outcome unknown", never "not sent".
        sockets: list[OpenSocket] = []

        @contextlib.asynccontextmanager
        async def connect(url, **kwargs):
            sockets.append(OpenSocket())
            yield sockets[-1]

        async def hub_id():
            return "1"

        recorder = Recorder()
        bus = HubBus(make_settings(1, 1), hub_id, on_connected=recorder.on_connected,
                     on_disconnected=recorder.on_disconnected, on_notification=recorder.on_notification,
                     connect=connect)
        bus.start()
        try:
            await wait(lambda: bus.online)
            with pytest.raises(HubDisconnected):
                await bus.send_tracked("test.dropped", {}, 5.0, deadline=loop.time() + 1.0, gate=lambda: True)
            assert sockets[0].writes == 1
            assert bus.pending_count == 0
        finally:
            await bus.close()
    run(scenario)
