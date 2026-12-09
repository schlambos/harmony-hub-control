"""Press-and-hold through the gateway, against the fake hub (timings from helpers.FAST)."""

import asyncio
import contextlib
import json
import time
from dataclasses import replace

from fakehub import FakeHub
from helpers import FAST, environment, run
from melodious_gateway.config import Limits

HOLD = "harmony.engine?holdaction"


def statuses(hub, conn=None):
    return [(f["params"]["status"], json.loads(f["params"]["action"])["command"])
            for f in hub.frames(HOLD, conn=conn)]


async def renew_until(browser, hold_id, stop: asyncio.Event, every=FAST.hold_heartbeat):
    while not stop.is_set():
        await browser.request("hold.renew", holdId=hold_id)
        with contextlib.suppress(TimeoutError):
            await asyncio.wait_for(stop.wait(), every)


async def stop_task(task):
    task.cancel()
    await asyncio.gather(task, return_exceptions=True)


def test_tap_sends_one_pressrelease():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            ack = await browser.call("command.send", deviceId="102", command="Mute")
            assert ack["ok"] and ack["result"] == {"deviceId": "102", "command": "Mute"}
            frames = env.hub.frames(HOLD)
            assert len(frames) == 1
            params = frames[0]["params"]
            assert params["status"] == "pressrelease" and params["count"] == 1
            assert json.loads(params["action"]) == {"type": "IRCommand", "deviceId": "102", "command": "Mute"}
    run(scenario)


def test_normal_hold_press_heartbeats_release_in_order():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            ack = await browser.call("hold.start", holdId="holdnormal1", deviceId="102", command="VolumeUp")
            assert ack["ok"]
            result = ack["result"]
            assert result["holdId"] == "holdnormal1" and result["confirmed"] is True
            assert result["leaseMs"] == 150 and result["renewEveryMs"] == 30
            stop = asyncio.Event()
            renewer = asyncio.create_task(renew_until(browser, "holdnormal1", stop))
            await asyncio.sleep(0.3)
            stop.set()
            await renewer
            ack = await browser.call("hold.release", holdId="holdnormal1")
            assert ack["ok"] and ack["result"] == {"released": True}
            sent = statuses(env.hub)
            assert sent[0] == ("press", "VolumeUp") and sent[-1] == ("release", "VolumeUp")
            beats = [s for s, _ in sent[1:-1]]
            assert beats and set(beats) == {"hold"}
            # first heartbeat at 60 ms, then every 30 ms: about (300 - 60) / 30 = 8 in 0.3 s; never a burst.
            assert 4 <= len(beats) <= 12, len(beats)
            ended = await browser.next("hold.ended")
            assert ended == {"type": "hold.ended", "holdId": "holdnormal1", "reason": "released"}
            assert env.gateway.holds.current is None
    run(scenario)


def test_quick_tap_hold_releases_no_earlier_than_min_press():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            loop = asyncio.get_running_loop()
            started = loop.time()
            await browser.call("hold.start", holdId="quicktap01", deviceId="102", command="VolumeDown")
            await browser.call("hold.release", holdId="quicktap01")
            assert loop.time() - started >= FAST.hold_min_press
            assert statuses(env.hub) == [("press", "VolumeDown"), ("release", "VolumeDown")]
    run(scenario)


def test_release_before_the_press_went_out_sends_nothing():
    async def scenario():
        # A long minimum press keeps the other browser's hold finishing while this start waits;
        # a long lease keeps it alive without renewals.
        async with environment(timing=replace(FAST, hold_min_press=0.3, hold_lease=2.0)) as env:
            browser, other = await env.browser(), await env.browser()
            await browser.next("hello")
            await other.next("hello")
            await other.call("hold.start", holdId="otherhold1", deviceId="101", command="VolumeUp")
            start = await browser.request("hold.start", holdId="earlyrel01", deviceId="102", command="VolumeUp")
            release = await browser.request("hold.release", holdId="earlyrel01")
            assert (await browser.ack(release))["result"] == {"released": True, "beforePress": True}
            ack = await browser.ack(start)
            assert ack["error"]["code"] == "cancelled"
            # Nothing of the cancelled start went out. Cancelled while still queued, it didn't even
            # end the other hold; cancelled while that hold was being released, it took its place
            # and gave it up again. Which one depends on when the dispatcher picked it up.
            assert all(json.loads(f["params"]["action"])["deviceId"] == "101" for f in env.hub.frames(HOLD))
            if env.gateway.holds.current is not None:
                assert env.gateway.holds.current.hold_id == "otherhold1"
                await other.call("hold.release", holdId="otherhold1")
            await env.hub.wait_for_frames(lambda: ("release", "VolumeUp") in statuses(env.hub))
            assert statuses(env.hub)[0] == ("press", "VolumeUp") and statuses(env.hub)[-1] == ("release", "VolumeUp")
            assert all(json.loads(f["params"]["action"])["deviceId"] == "101" for f in env.hub.frames(HOLD))
    run(scenario)


def test_lease_expiry_releases_a_half_open_browser():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="halfopen01", deviceId="102", command="VolumeUp")
            # The browser goes silent without closing its socket.
            ended = await browser.next("hold.ended", timeout=2)
            assert ended["reason"] == "lease_expired"
            assert statuses(env.hub)[-1] == ("release", "VolumeUp")
            # The hub connection staying up never keeps a hold alive on its own.
            assert env.gateway.bus.online
    run(scenario)


def test_client_disconnect_releases_its_hold():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="dropclient1", deviceId="102", command="VolumeUp")
            await browser.close()
            await env.hub.wait_for_frames(lambda: ("release", "VolumeUp") in statuses(env.hub))
            assert env.gateway.holds.current is None
    run(scenario)


def test_max_duration_ends_a_hold():
    async def scenario():
        # FAST renews every 30 ms; leave room for the post-expiry probe so this
        # tests the hold deadline independently of the browser's rate limit.
        limits = Limits(renew_rate_per_second=1 / FAST.hold_heartbeat)
        async with environment(limits=limits) as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="maxhold001", deviceId="102", command="VolumeUp")
            stop = asyncio.Event()
            renewer = asyncio.create_task(renew_until(browser, "maxhold001", stop))
            ended = await browser.next("hold.ended", timeout=3)
            stop.set()
            await renewer
            assert ended["reason"] == "max_duration"
            assert statuses(env.hub)[-1] == ("release", "VolumeUp")
            # Renewals after the end change nothing.
            ack = await browser.call("hold.renew", holdId="maxhold001")
            assert ack["error"]["code"] == "hold_not_active"
    run(scenario)


def test_a_new_hold_from_another_browser_releases_the_old_one_first():
    async def scenario():
        async with environment() as env:
            alice, bob = await env.browser(), await env.browser()
            await alice.next("hello")
            await bob.next("hello")
            stop_a = asyncio.Event()
            await alice.call("hold.start", holdId="alicehold1", deviceId="102", command="VolumeUp")
            renew_a = asyncio.create_task(renew_until(alice, "alicehold1", stop_a))
            await asyncio.sleep(0.1)
            ack = await bob.call("hold.start", holdId="bobhold001", deviceId="101", command="DirectionUp")
            assert ack["ok"]
            ended = await alice.next("hold.ended")
            assert ended["reason"] == "superseded"
            sent = statuses(env.hub)
            release_a = sent.index(("release", "VolumeUp"))
            press_b = sent.index(("press", "DirectionUp"))
            assert release_a < press_b
            # Alice's late heartbeat and release don't touch Bob's hold.
            stop_a.set()
            await renew_a
            assert (await alice.call("hold.renew", holdId="alicehold1"))["error"]["code"] == "hold_not_active"
            assert (await alice.call("hold.release", holdId="alicehold1"))["error"]["code"] == "hold_not_active"
            # Alice can't stop Bob's hold even with Bob's holdId.
            assert (await alice.call("hold.release", holdId="bobhold001"))["error"]["code"] == "hold_not_active"
            assert env.gateway.holds.current is not None and env.gateway.holds.current.hold_id == "bobhold001"
            assert ("release", "DirectionUp") not in statuses(env.hub)
            await bob.call("hold.release", holdId="bobhold001")
            assert statuses(env.hub)[-1] == ("release", "DirectionUp")
    run(scenario)


def test_hold_ids_cannot_be_reused_and_late_messages_of_an_old_interaction_do_nothing():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="firsthold1", deviceId="102", command="VolumeUp")
            await browser.call("hold.release", holdId="firsthold1")
            ack = await browser.call("hold.start", holdId="firsthold1", deviceId="102", command="VolumeUp")
            assert ack["error"]["code"] == "hold_id_reused"
            await browser.call("hold.start", holdId="secondhold", deviceId="102", command="VolumeDown")
            late = await browser.call("hold.release", holdId="firsthold1")
            assert late["error"]["code"] == "hold_not_active"
            assert env.gateway.holds.current.hold_id == "secondhold"
            await browser.call("hold.release", holdId="secondhold")
    run(scenario)


def test_a_tap_or_an_activity_start_ends_the_running_hold_first():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="tapover001", deviceId="102", command="VolumeUp")
            await browser.call("command.send", deviceId="101", command="Home")
            assert (await browser.next("hold.ended"))["reason"] == "superseded"
            sent = statuses(env.hub)
            assert sent.index(("release", "VolumeUp")) < sent.index(("pressrelease", "Home"))
            await browser.call("hold.start", holdId="actover001", deviceId="102", command="VolumeUp")
            await browser.call("activity.start", activityId="2001")
            assert (await browser.next("hold.ended", lambda m: m["holdId"] == "actover001"))["reason"] == "superseded"
    run(scenario)


def test_reconnect_during_a_hold_ends_it_and_never_resumes_it():
    async def scenario():
        hub = FakeHub()
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="reconnect1", deviceId="102", command="VolumeUp")
            stop = asyncio.Event()
            renewer = asyncio.create_task(renew_until(browser, "reconnect1", stop))
            await asyncio.sleep(0.1)
            await hub.drop_connections()
            ended = await browser.next("hold.ended")
            assert ended["reason"] == "hub_disconnected"
            await env.wait(lambda: env.gateway.bus.online and len(hub.live) == 1, timeout=3)
            await asyncio.sleep(0.2)  # the browser keeps renewing the old hold meanwhile
            stop.set()
            await renewer
            assert statuses(hub, conn=1) == []  # nothing of the old hold on the new connection
            assert ("release", "VolumeUp") not in statuses(hub, conn=0)  # the socket was gone
            assert env.gateway.holds.current is None
            # A fresh hold works on the new connection.
            ack = await browser.call("hold.start", holdId="reconnect2", deviceId="102", command="VolumeUp")
            assert ack["ok"]
            await browser.call("hold.release", holdId="reconnect2")
            assert statuses(hub, conn=1) == [("press", "VolumeUp"), ("release", "VolumeUp")]
    run(scenario)


def test_engine_refusals_end_holds():
    async def scenario():
        hub = FakeHub()

        async def refuse_press(conn, frame):
            code = 404 if frame["hbus"]["params"]["status"] == "press" else 200
            await conn.reply(frame, code=code, msg="Command not found")

        hub.handlers[HOLD] = refuse_press
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            ack = await browser.call("hold.start", holdId="refused001", deviceId="102", command="VolumeUp")
            assert ack["error"]["code"] == "engine_error" and ack["error"]["engineCode"] == 404
            assert statuses(hub) == [("press", "VolumeUp")]  # no release for a refused press
            assert env.gateway.holds.current is None

            async def refuse_beats(conn, frame):
                code = 500 if frame["hbus"]["params"]["status"] == "hold" else 200
                await conn.reply(frame, code=code, msg="busy")

            hub.handlers[HOLD] = refuse_beats
            await browser.call("hold.start", holdId="refused002", deviceId="102", command="VolumeUp")
            stop = asyncio.Event()
            renewer = asyncio.create_task(renew_until(browser, "refused002", stop))
            ended = await browser.next("hold.ended", lambda m: m["holdId"] == "refused002")
            stop.set()
            await renewer
            assert ended["reason"] == "engine_error" and ended["error"]["engineCode"] == 500
            assert statuses(hub)[-1] == ("release", "VolumeUp")
    run(scenario)


def test_slow_engine_press_is_not_confirmed_but_runs_and_a_late_refusal_ends_it():
    async def scenario():
        hub = FakeHub()
        presses: list = []

        async def late(conn, frame):
            if frame["hbus"]["params"]["status"] == "press":
                presses.append((conn, frame))
                return
            await conn.reply(frame)

        hub.handlers[HOLD] = late
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            ack = await browser.call("hold.start", holdId="latepress1", deviceId="102", command="VolumeUp")
            assert ack["ok"] and ack["result"]["confirmed"] is False
            stop = asyncio.Event()
            renewer = asyncio.create_task(renew_until(browser, "latepress1", stop))
            conn, frame = presses[0]
            await conn.reply(frame, code=500, msg="IR busy")
            ended = await browser.next("hold.ended")
            stop.set()
            await renewer
            assert ended["reason"] == "engine_error"
    run(scenario)


def test_heartbeats_do_not_pile_up_when_the_loop_stalls():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="stallhold1", deviceId="102", command="VolumeUp")
            stop = asyncio.Event()
            renewer = asyncio.create_task(renew_until(browser, "stallhold1", stop))
            await asyncio.sleep(0.1)
            before = len(env.hub.frames(HOLD, status="hold"))
            time.sleep(0.1)  # block the event loop for three heartbeat periods (below the lease)
            await asyncio.sleep(0.04)
            after = len(env.hub.frames(HOLD, status="hold"))
            stop.set()
            await renewer
            assert after - before <= 2, (before, after)
            await browser.call("hold.release", holdId="stallhold1")
    run(scenario)
