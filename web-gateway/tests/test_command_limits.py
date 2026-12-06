"""The command admission with its production defaults (250 ms age, queue 4, 2 open taps, default rates).

Only the hub-side deadlines come from helpers.FAST; every admission limit and
the maximum age are the shipped defaults.
"""

import asyncio
import json
from dataclasses import replace

from fakehub import FakeHub
from helpers import FAST, environment, run
from melodious_gateway.config import Limits, Timing

HOLD = "harmony.engine?holdaction"
DEFAULT_LIMITS = Limits()
DEFAULT_AGE = Timing().command_max_age


def taps(hub, status="pressrelease"):
    return [json.loads(f["params"]["action"])["command"] for f in hub.frames(HOLD, status=status)]


async def silent(conn, frame):
    return None


def test_the_defaults_are_the_agreed_ones():
    assert DEFAULT_AGE == 0.25
    assert DEFAULT_LIMITS.max_queued_commands == 4
    assert DEFAULT_LIMITS.max_open_commands == 2
    assert Timing().activity_max_age == 3.0  # activity starts keep their own maximum age
    assert (DEFAULT_LIMITS.control_rate_per_second, DEFAULT_LIMITS.control_rate_burst) == (8.0, 8)
    assert (DEFAULT_LIMITS.global_control_rate_per_second, DEFAULT_LIMITS.global_control_rate_burst) == (12.0, 16)
    assert DEFAULT_LIMITS.priority_pending_reserve == 8


def test_free_capacity_sends_at_once_without_waiting_out_the_age():
    async def scenario():
        async with environment(timing=replace(FAST, command_max_age=DEFAULT_AGE)) as env:
            browser = await env.browser()
            await browser.next("hello")
            loop = asyncio.get_running_loop()
            delays = []
            for command in ["1", "2", "3", "Mute", "Mute"]:
                before = len(env.hub.frames(HOLD))
                sent_at = loop.time()
                ack = await browser.call("command.send", deviceId="101", command=command)
                assert ack["ok"], ack
                frame = env.hub.frames(HOLD)[before]
                delays.append(frame["at"] - sent_at)
            # From the browser's send to the hub's receipt: far below the 250 ms maximum age.
            assert max(delays) < 0.1, delays
            assert taps(env.hub) == ["1", "2", "3", "Mute", "Mute"]  # in order, nothing merged
            # A hold start goes out at once too.
            sent_at = loop.time()
            ack = await browser.call("hold.start", holdId="freecap001", deviceId="102", command="VolumeUp")
            assert ack["ok"]
            assert env.hub.frames(HOLD, status="press")[0]["at"] - sent_at < 0.1
            await browser.call("hold.release", holdId="freecap001")
            assert env.gateway.metrics.counters["admission.expired"] == 0
    run(scenario)


def test_full_queue_gives_a_clear_busy_for_every_browser():
    async def scenario():
        hub = FakeHub()
        hub.handlers[HOLD] = silent
        async with environment(hub, timing=replace(FAST, command_max_age=DEFAULT_AGE, request_timeout=1.0)) as env:
            browsers = [await env.browser() for _ in range(4)]
            for browser in browsers:
                await browser.next("hello")
            # Two taps fill the open slots, four more fill the queue (two browsers, two each).
            await browsers[0].request("command.send", deviceId="101", command="1")
            await browsers[0].request("command.send", deviceId="101", command="2")
            await hub.wait_for_frames(lambda: len(taps(hub)) == 2)
            for browser in browsers[1:3]:
                for _ in range(2):
                    await browser.request("command.send", deviceId="101", command="3")
            await env.wait(lambda: env.gateway.admission.depth == 4)
            for browser in (browsers[3], browsers[0]):
                ack = await browser.call("command.send", deviceId="101", command="4")
                assert ack["ok"] is False
                assert ack["error"]["code"] == "busy" and ack["error"]["reason"] == "queue_full"
            assert taps(hub) == ["1", "2"]
    run(scenario)


def test_commands_unsent_after_250_ms_expire_and_never_reach_the_hub():
    async def scenario():
        hub = FakeHub()

        async def slow(conn, frame):
            await asyncio.sleep(0.6)  # slots free up long after the queued taps' 250 ms
            await conn.reply(frame)

        hub.handlers[HOLD] = slow
        async with environment(hub, timing=replace(FAST, command_max_age=DEFAULT_AGE, request_timeout=2.0)) as env:
            alice, bob = await env.browser(), await env.browser()
            await alice.next("hello")
            await bob.next("hello")
            first = [await alice.request("command.send", deviceId="101", command=c) for c in ["1", "2"]]
            await hub.wait_for_frames(lambda: len(taps(hub)) == 2)
            queued = [await bob.request("command.send", deviceId="101", command=c) for c in ["3", "4"]]
            queued.append(await bob.request("hold.start", holdId="expired001", deviceId="102", command="VolumeUp"))
            for request_id in queued:
                error = (await bob.ack(request_id))["error"]
                assert error["code"] == "expired"
                assert 240 <= error["waitedMs"] < 450, error  # 250 ms, not the old 1.5 s
            for request_id in first:
                assert (await alice.ack(request_id))["ok"]
            await asyncio.sleep(0.4)  # capacity is free again: still nothing of the expired ones
            assert taps(hub) == ["1", "2"]
            assert hub.frames(HOLD, status="press") == []
            assert env.gateway.metrics.counters["admission.expired"] == 3
    run(scenario)


def test_activity_starts_keep_their_own_longer_maximum_age():
    async def scenario():
        hub = FakeHub()
        hub.handlers[HOLD] = silent
        timing = replace(FAST, command_max_age=DEFAULT_AGE, activity_max_age=Timing().activity_max_age,
                         request_timeout=0.5)
        async with environment(hub, timing=timing) as env:
            browser, other = await env.browser(), await env.browser()
            await browser.next("hello")
            await other.next("hello")
            for _ in range(2):
                await other.request("command.send", deviceId="101", command="Home")
            await hub.wait_for_frames(lambda: len(taps(hub)) == 2)
            await other.request("command.send", deviceId="101", command="Home")  # waits ahead of the start
            ack = await browser.call("activity.start", activityId="2001", timeout=3)
            # The tap ahead of it expired after 250 ms; the start waited for the slots (500 ms) and went out.
            assert ack["ok"], ack
            assert [f["params"]["activityId"] for f in hub.frames("harmony.engine?startactivity")] == ["2001"]
    run(scenario)


def test_release_still_goes_out_while_the_queue_is_full():
    async def scenario():
        hub = FakeHub()

        async def taps_silent(conn, frame):
            if frame["hbus"]["params"]["status"] != "pressrelease":
                await conn.reply(frame)

        hub.handlers[HOLD] = taps_silent
        async with environment(hub, timing=replace(FAST, command_max_age=DEFAULT_AGE, request_timeout=1.0,
                                                   hold_lease=2.0)) as env:
            holder, tapper, third = await env.browser(), await env.browser(), await env.browser()
            for browser in (holder, tapper, third):
                await browser.next("hello")
            for _ in range(2):
                await tapper.request("command.send", deviceId="101", command="Home")
            await hub.wait_for_frames(lambda: len(taps(hub)) == 2)
            assert (await holder.call("hold.start", holdId="fullqueue2", deviceId="102", command="VolumeUp"))["ok"]
            for browser in (tapper, tapper, third, third):
                await browser.request("command.send", deviceId="101", command="Home")
            await env.wait(lambda: env.gateway.admission.depth == 4)
            refused = await third.call("command.send", deviceId="101", command="Home")
            assert refused["error"]["reason"] == "queue_full"
            assert env.gateway.admission.depth == 4  # still full when the release comes
            release = await holder.call("hold.release", holdId="fullqueue2")
            assert release["ok"] and release["result"] == {"released": True}
            assert taps(hub, status="release") == ["VolumeUp"]
            assert env.gateway.holds.current is None
    run(scenario)


def test_browsers_share_the_global_rate_and_room():
    async def scenario():
        async with environment(timing=replace(FAST, command_max_age=DEFAULT_AGE)) as env:
            browsers = [await env.browser() for _ in range(3)]
            for browser in browsers:
                await browser.next("hello")
            results: dict[int, list[dict]] = {0: [], 1: [], 2: []}
            for _ in range(8):  # taking turns, each browser within its own 8/s, burst 8
                for index, browser in enumerate(browsers):
                    results[index].append(await browser.call("command.send", deviceId="101", command="1"))
            everything = [a for acks in results.values() for a in acks]
            accepted = [a for a in everything if a["ok"]]
            refused = [a["error"] for a in everything if not a["ok"]]
            # The global burst of 16 (plus what 12/s refills while the test runs) is shared by all three.
            assert 16 <= len(accepted) <= 19, len(accepted)
            assert refused and all(e["code"] == "rate_limited" and e["scope"] == "global" for e in refused)
            assert all(any(a["ok"] for a in acks) and any(not a["ok"] for a in acks) for acks in results.values())
            assert len(taps(env.hub)) == len(accepted)
    run(scenario)
