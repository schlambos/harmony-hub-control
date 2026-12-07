"""PowerOff invalidates unsent work the dispatcher has already taken.

The admission dispatcher executes one command at a time. A command it has
taken may still wait before its write: for the previous hold's release, the
hold lock or the hub connection's write lock. A PowerOff that arrives then
must refuse that command through the final write gate, not only in the
queue: once the release completes, the superseded command must still never
reach the hub, the release must go out first and the PowerOff after it.
A command whose write has already begun is left alone.

The waits are deterministic: hold releases are held back by an event until
the test lets them through (as in test_command_deadline.py), and the test
waits until the command sits in the dispatcher rather than in the queue.
Only a local fake hub is used.
"""

import asyncio
import json
from dataclasses import replace

import pytest

from helpers import environment, run
from melodious_gateway.config import Timing
from test_command_deadline import TIMING, hold_back_releases

HOLD = "harmony.engine?holdaction"
START = "harmony.engine?startactivity"
DIGEST = "connect.statedigest?get"

# Production activity age (3 s). Taps and hold presses get 2 s here instead of
# 250 ms so the scenario never depends on scheduling speed: without the fix the
# superseded command would be written well inside its deadline.
SLOW = replace(TIMING, activity_max_age=Timing().activity_max_age, command_max_age=2.0)


def hub_sequence(hub) -> list[str]:
    """Every control frame the fake hub received, in order: holdaction statuses and starts."""
    out = []
    for frame in hub.frames():
        if frame["cmd"] == HOLD:
            command = json.loads(frame["params"]["action"])["command"]
            out.append(f"{frame['params']['status']}:{command}")
        elif frame["cmd"] == START:
            out.append(f"start:{frame['params']['activityId']}")
    return out


async def taken_by_dispatcher(env, running) -> None:
    """Wait until the command left the queue and its execution asked the running hold to end.

    Only the dispatcher ends a hold before a new command, so the command is
    then in the dispatcher, waiting for the release, and not in the queue.
    """
    admission = env.gateway.admission
    await env.wait(lambda: admission.depth == 0 and running.stop.is_set() and running.reason == "superseded")


def assert_cancelled_by_power_off(ack: dict) -> None:
    assert ack["ok"] is False, ack
    error = ack["error"]
    assert error["code"] == "cancelled", error
    assert error["reason"] == "power_off" and error["outcome"] == "not_sent", error


@pytest.mark.parametrize("kind", ["activity", "tap", "hold"])
def test_poweroff_cancels_a_dispatched_unsent_command_waiting_behind_a_release(kind):
    async def scenario():
        async with environment(timing=SLOW) as env:
            holder, other = await env.browser(), await env.browser()
            await holder.next("hello")
            await other.next("hello")
            assert (await holder.call("hold.start", holdId="powrace01", deviceId="102", command="VolumeUp"))["ok"]
            running = env.gateway.holds.current
            release_gate = hold_back_releases(env)

            # The dispatcher takes the command and waits for the running hold's release.
            if kind == "activity":
                pending = await other.request("activity.start", activityId="2001")
                await taken_by_dispatcher(env, running)
            elif kind == "tap":
                pending = await other.request("command.send", deviceId="101", command="Home")
                await taken_by_dispatcher(env, running)
            else:
                pending = await other.request("hold.start", holdId="powrace02", deviceId="101",
                                              command="DirectionUp")
                await taken_by_dispatcher(env, running)

            power = await holder.request("activity.start", activityId="-1")
            # The superseded command is answered at once, before the release is even let through.
            assert_cancelled_by_power_off(await other.ack(pending, timeout=1.0))
            assert hub_sequence(env.hub) == ["press:VolumeUp"]

            release_gate.set()
            power_ack = await holder.ack(power, timeout=3.0)
            assert power_ack["ok"], power_ack
            assert power_ack["result"]["activityId"] == "-1"
            await asyncio.sleep(0.2)  # room for a late write of the cancelled command, if any slipped through

            # Release first, then PowerOff; the cancelled command never reached the hub.
            assert hub_sequence(env.hub) == ["press:VolumeUp", "release:VolumeUp", "start:-1"]
            assert (await holder.next("hold.ended"))["reason"] == "superseded"
            assert env.gateway.metrics.counters["admission.cancelledByPowerOff"] == 1
            assert env.gateway.metrics.counters.get("admission.expired", 0) == 0
            assert env.gateway.holds.current is None
            assert env.gateway.admission.open_commands == 0
            if kind == "activity":
                assert env.gateway.metrics.counters["transition.superseded"] == 1
                assert env.gateway.metrics.counters.get("transition.not_sent", 0) == 0
            # Nothing is replayed later either.
            await asyncio.sleep(0.2)
            assert hub_sequence(env.hub) == ["press:VolumeUp", "release:VolumeUp", "start:-1"]
    run(scenario)


def test_poweroff_leaves_a_command_whose_write_began_alone():
    """A tap already written is not declared not_sent: its own reply settles it."""
    async def scenario():
        async with environment(timing=SLOW) as env:
            browser = await env.browser()
            await browser.next("hello")
            async def slow_reply(conn, frame):
                await asyncio.sleep(0.3)  # the tap is written; its reply is slow
                await conn.reply(frame)

            env.hub.handlers[HOLD] = slow_reply
            tap = await browser.request("command.send", deviceId="101", command="Home")
            await env.hub.wait_for_frames(lambda: hub_sequence(env.hub) == ["pressrelease:Home"])
            power = await browser.request("activity.start", activityId="-1")
            tap_ack = await browser.ack(tap, timeout=2.0)
            assert tap_ack["ok"], tap_ack  # written before PowerOff: answered by the hub, not cancelled
            assert (await browser.ack(power, timeout=3.0))["ok"]
            assert hub_sequence(env.hub) == ["pressrelease:Home", "start:-1"]
            assert env.gateway.metrics.counters.get("admission.cancelledByPowerOff", 0) == 0
    run(scenario)
