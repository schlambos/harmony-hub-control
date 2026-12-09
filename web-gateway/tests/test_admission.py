"""Command admission and backlog (ARCHITECTURE.md, "Command admission"), against the fake hub."""

import asyncio
import json
from dataclasses import replace

import httpx

from fakehub import FakeHub
from helpers import FAST, environment, run
from melodious_gateway.config import Limits

HOLD = "harmony.engine?holdaction"
START = "harmony.engine?startactivity"

# Generous room so the rate is what a test measures, unless it sets otherwise.
ROOMY = dict(max_client_inflight=64, max_queued_commands=64, max_open_commands=8,
             global_control_rate_per_second=1000.0, global_control_rate_burst=1000,
             client_rate_per_second=1000.0, client_rate_burst=1000)


def taps(hub, status="pressrelease"):
    return [json.loads(f["params"]["action"])["command"] for f in hub.frames(HOLD, status=status)]


async def silent(conn, frame):
    return None


async def answers(browser, request_ids, timeout=3.0):
    return [await browser.ack(r, timeout=timeout) for r in request_ids]


async def metrics(env):
    async with httpx.AsyncClient(base_url=f"http://127.0.0.1:{env.port}", trust_env=False) as client:
        return (await client.get("/api/state")).json()["gateway"]["metrics"]


def test_short_burst_is_cut_at_the_burst_and_every_tap_gets_an_answer():
    async def scenario():
        limits = Limits(**{**ROOMY, "control_rate_per_second": 2.0, "control_rate_burst": 6})
        async with environment(limits=limits) as env:
            browser = await env.browser()
            await browser.next("hello")
            sent = [await browser.request("command.send", deviceId="101", command=str(n % 2 + 1)) for n in range(15)]
            acks = await answers(browser, sent)
            ok = [a for a in acks if a["ok"]]
            refused = [a for a in acks if not a["ok"]]
            assert len(ok) == 6 and len(refused) == 9  # nothing lost: 15 requests, 15 answers
            for ack in refused:
                assert ack["error"]["code"] == "rate_limited" and ack["error"]["scope"] == "client"
                assert ack["error"]["retryAfterMs"] > 0
            # The six accepted taps went out once each, in order: alternating digits, nothing merged.
            assert taps(env.hub) == ["1", "2", "1", "2", "1", "2"]
            await asyncio.sleep(0.2)
            assert len(taps(env.hub)) == 6
    run(scenario)


def test_sustained_overload_is_refused_not_queued_and_nothing_trails_behind():
    async def scenario():
        limits = Limits(**{**ROOMY, "control_rate_per_second": 10.0, "control_rate_burst": 3})
        async with environment(limits=limits) as env:
            browser = await env.browser()
            await browser.next("hello")
            sent = []
            loop = asyncio.get_running_loop()
            began = loop.time()
            while loop.time() - began < 1.0:  # 50 taps a second for one second
                sent.append(await browser.request("command.send", deviceId="101", command="DirectionUp"))
                await asyncio.sleep(0.02)
            acks = await answers(browser, sent)
            ok = sum(1 for a in acks if a["ok"])
            assert len(acks) == len(sent)
            # burst 3 + 10/s over one second, give or take scheduling
            assert 9 <= ok <= 16, ok
            assert all(a["error"]["code"] == "rate_limited" for a in acks if not a["ok"])
            frames_at_end = len(taps(env.hub))
            assert frames_at_end == ok
            await asyncio.sleep(0.3)
            assert len(taps(env.hub)) == frames_at_end  # no backlog plays on after the flood
    run(scenario)


def test_two_browsers_share_the_global_rate():
    async def scenario():
        limits = Limits(**{**ROOMY, "control_rate_per_second": 0.1, "control_rate_burst": 6,
                           "global_control_rate_per_second": 0.1, "global_control_rate_burst": 8})
        async with environment(limits=limits) as env:
            alice, bob = await env.browser(), await env.browser()
            await alice.next("hello")
            await bob.next("hello")
            results = {"alice": [], "bob": []}
            for _ in range(8):  # taking turns
                results["alice"].append(await alice.call("command.send", deviceId="101", command="1"))
                results["bob"].append(await bob.call("command.send", deviceId="102", command="VolumeUp"))
            assert [a["ok"] for a in results["alice"]] == [True] * 4 + [False] * 4
            assert [a["ok"] for a in results["bob"]] == [True] * 4 + [False] * 4
            for ack in results["alice"][4:] + results["bob"][4:]:
                assert ack["error"]["code"] == "rate_limited" and ack["error"]["scope"] == "global"
            assert len(taps(env.hub)) == 8
            # Alone, one browser stops at its own limit and leaves the rest of the global budget.
            limits = Limits(**{**ROOMY, "control_rate_per_second": 0.1, "control_rate_burst": 3,
                               "global_control_rate_per_second": 0.1, "global_control_rate_burst": 8})
        async with environment(limits=limits) as env:
            alice, bob = await env.browser(), await env.browser()
            await alice.next("hello")
            await bob.next("hello")
            first = [await alice.call("command.send", deviceId="101", command="1") for _ in range(5)]
            assert [a["ok"] for a in first] == [True] * 3 + [False] * 2
            assert {a["error"]["scope"] for a in first[3:]} == {"client"}
            assert all(a["ok"] for a in [await bob.call("command.send", deviceId="102", command="Mute") for _ in range(3)])
    run(scenario)


def test_unanswering_hub_bounds_open_commands_and_ages_out_the_queue():
    async def scenario():
        hub = FakeHub()
        hub.handlers[HOLD] = silent
        limits = Limits(**{**ROOMY, "max_open_commands": 2})
        timing = replace(FAST, request_timeout=1.0, command_max_age=0.3)
        async with environment(hub, limits=limits, timing=timing) as env:
            browser = await env.browser()
            await browser.next("hello")
            sent = [await browser.request("command.send", deviceId="101", command=c)
                    for c in ["1", "2", "3", "4", "5"]]
            acks = {r: None for r in sent}
            expired = [await browser.ack(r) for r in sent[2:]]
            for ack in expired:
                assert ack["error"]["code"] == "expired"
                assert 250 <= ack["error"]["waitedMs"] <= 1000
            # Only two went to the hub; they wait for an answer that never comes.
            assert taps(hub) == ["1", "2"]
            for r in sent[:2]:
                acks[r] = await browser.ack(r)
                assert acks[r]["error"] == {"code": "timeout", "outcome": "unknown",
                                            "message": "the hub did not answer in time; the command may or may not have run"}
            await asyncio.sleep(0.2)
            assert taps(hub) == ["1", "2"]  # nothing retried, nothing expired went out late
            counters = (await metrics(env))["counters"]
            assert counters["admission.expired"] == 3 and counters["hub.timeouts"] == 2
    run(scenario)


def test_full_queue_answers_busy():
    async def scenario():
        hub = FakeHub()
        hub.handlers[HOLD] = silent
        limits = Limits(**{**ROOMY, "max_open_commands": 1, "max_queued_commands": 2})
        async with environment(hub, limits=limits, timing=replace(FAST, request_timeout=1.0)) as env:
            browser = await env.browser()
            await browser.next("hello")
            first = await browser.request("command.send", deviceId="101", command="1")
            await hub.wait_for_frames(lambda: len(taps(hub)) == 1)
            queued = [await browser.request("command.send", deviceId="101", command="2") for _ in range(2)]
            ack = await browser.call("command.send", deviceId="101", command="3")
            assert ack["error"]["code"] == "busy" and ack["error"]["reason"] == "queue_full"
            other = await env.browser()
            await other.next("hello")
            ack = await other.call("command.send", deviceId="101", command="3")
            assert ack["error"]["reason"] == "queue_full"  # the room is shared by all browsers
            for r in queued:
                assert (await browser.ack(r))["error"]["code"] == "expired"
            assert (await browser.ack(first))["error"]["code"] == "timeout"
    run(scenario)


def test_per_browser_room_is_limited():
    async def scenario():
        hub = FakeHub()
        hub.handlers[HOLD] = silent
        limits = Limits(**{**ROOMY, "max_client_inflight": 3})
        async with environment(hub, limits=limits, timing=replace(FAST, request_timeout=0.6)) as env:
            browser = await env.browser()
            await browser.next("hello")
            for _ in range(3):
                await browser.request("command.send", deviceId="101", command="Home")
            ack = await browser.call("command.send", deviceId="101", command="Home")
            assert ack["error"]["code"] == "busy" and ack["error"]["reason"] == "client_limit"
            other = await env.browser()
            await other.next("hello")
            other_id = await other.request("command.send", deviceId="101", command="Home")
            await hub.wait_for_frames(lambda: len(taps(hub)) == 4)
            assert (await other.ack(other_id))["error"]["code"] == "timeout"
    run(scenario)


def test_release_goes_out_although_queue_rate_and_hub_requests_are_full():
    async def scenario():
        hub = FakeHub()

        async def taps_silent(conn, frame):
            if frame["hbus"]["params"]["status"] != "pressrelease":
                await conn.reply(frame)

        hub.handlers[HOLD] = taps_silent
        hub.handlers["test.silent"] = silent
        # client_rate_* is the per-browser message flood guard (every frame but hold.release).
        limits = Limits(**{**ROOMY, "max_open_commands": 2, "max_queued_commands": 3, "max_pending_requests": 6,
                           "client_rate_per_second": 0.5, "client_rate_burst": 7})
        timing = replace(FAST, request_timeout=3.0, command_max_age=2.0, hold_lease=3.0)
        async with environment(hub, limits=limits, timing=timing) as env:
            holder, tapper = await env.browser(), await env.browser()
            await holder.next("hello")
            await tapper.next("hello")
            # Two unanswered taps take both open slots ...
            for _ in range(2):
                await tapper.request("command.send", deviceId="101", command="Home")
            await hub.wait_for_frames(lambda: len(taps(hub)) == 2)
            # ... the holder starts a hold (it needs no slot) ...
            ack = await holder.call("hold.start", holdId="fullqueue1", deviceId="102", command="VolumeUp")
            assert ack["ok"]
            # ... the queue fills up behind the busy slots ...
            for _ in range(3):
                await tapper.request("command.send", deviceId="101", command="Home")
            assert (await tapper.call("command.send", deviceId="101", command="Home"))["error"]["reason"] == "queue_full"
            # ... the hub's normal request budget is used up ...
            bus = env.gateway.bus
            while bus.pending_count < limits.max_pending_requests:
                await bus.send_tracked("test.silent", {}, 5.0)
            # ... and the holder's own message budget is spent.
            for _ in range(limits.client_rate_burst + 5):
                await holder.request("state.get")
            await holder.next("ack", lambda m: m["ok"] is False and m["error"]["code"] == "rate_limited")
            release = await holder.call("hold.release", holdId="fullqueue1")
            assert release["ok"] and release["result"] == {"released": True}
            assert taps(hub, status="release") == ["VolumeUp"]
            assert env.gateway.holds.current is None
    run(scenario, timeout=30)


def test_heartbeats_follow_the_gateway_clock_not_the_browser():
    async def scenario():
        limits = Limits(**{**ROOMY, "renew_rate_per_second": 20.0, "renew_rate_burst": 5,
                           "control_rate_per_second": 0.1, "control_rate_burst": 4})
        async with environment(limits=limits, timing=replace(FAST, hold_lease=0.5)) as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="beatclock1", deviceId="102", command="VolumeUp")
            renewals = []
            for _ in range(60):  # a renewal flood: 300 per second
                renewals.append(await browser.request("hold.renew", holdId="beatclock1"))
                await asyncio.sleep(0.003)
            await asyncio.sleep(0.05)
            acks = await answers(browser, renewals)
            assert any(a["ok"] for a in acks)
            limited = [a for a in acks if not a["ok"]]
            assert limited and all(a["error"]["code"] == "rate_limited" and a["error"]["scope"] == "renew"
                                   for a in limited)
            beats = len(env.hub.frames(HOLD, status="hold"))
            # About (0.25 s - 0.06 s) / 0.03 s heartbeats, however many renewals came in.
            assert 3 <= beats <= 10, beats
            await browser.call("hold.release", holdId="beatclock1")
            # The renewals took nothing from the tap budget: of the burst of 4 only the hold's press is gone.
            ok = [await browser.call("command.send", deviceId="101", command="Home") for _ in range(4)]
            assert [a["ok"] for a in ok] == [True, True, True, False]
    run(scenario)


def test_unanswered_heartbeats_are_skipped_not_piled_up():
    async def scenario():
        hub = FakeHub()

        async def beats_silent(conn, frame):
            if frame["hbus"]["params"]["status"] != "hold":
                await conn.reply(frame)

        hub.handlers[HOLD] = beats_silent
        async with environment(hub, timing=replace(FAST, hold_reply_ttl=2.0, hold_lease=2.0)) as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("hold.start", holdId="skipbeats1", deviceId="102", command="VolumeUp")
            await asyncio.sleep(0.35)
            sent = len(hub.frames(HOLD, status="hold"))
            assert sent == env.settings.limits.max_open_heartbeats
            await browser.call("hold.release", holdId="skipbeats1")
            counters = (await metrics(env))["counters"]
            assert counters["hold.heartbeatsSkipped"] >= 5
            assert taps(hub, status="release") == ["VolumeUp"]
    run(scenario)


def test_one_activity_switch_at_a_time_followed_by_state():
    async def scenario():
        hub = FakeHub()
        hub.switch_delay = 0.4
        async with environment(hub) as env:
            alice, bob = await env.browser(), await env.browser()
            await alice.next("hello")
            await bob.next("hello")
            ack = await alice.call("activity.start", activityId="2001")
            assert ack["result"] == {"activityId": "2001", "accepted": True, "confirmed": False}
            event = await bob.next("state", lambda m: m["state"]["transition"]["active"] is not None
                                   and m["state"]["transition"]["active"]["phase"] == "accepted")
            assert event["state"]["transition"]["active"]["targetId"] == "2001"
            ack = await bob.call("activity.start", activityId="2002")
            assert ack["error"]["code"] == "busy" and ack["error"]["reason"] == "activity_switching"
            assert ack["error"]["targetId"] == "2001"
            assert (await bob.call("activity.start", activityId="2001"))["error"]["code"] == "already_in_progress"
            event = await bob.next("state", lambda m: (m["state"]["transition"]["last"] or {}).get("outcome") == "confirmed")
            assert event["state"]["transition"]["active"] is None
            assert event["state"]["activity"]["id"] == "2001" and event["state"]["activity"]["status"] == "on"
            ack = await bob.call("activity.start", activityId="2002")
            assert ack["ok"]
            assert [f["params"]["activityId"] for f in hub.frames(START)] == ["2001", "2002"]
    run(scenario)


def test_a_switch_the_hub_reports_blocks_starts_but_not_poweroff():
    async def scenario():
        hub = FakeHub()
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            await hub.notify_state(activityId="2002", activityStatus=1)  # someone used the remote
            await browser.next("state", lambda m: m["state"]["activity"]["status"] == "starting")
            ack = await browser.call("activity.start", activityId="2001")
            assert ack["error"]["code"] == "busy" and ack["error"]["reason"] == "hub_switching"
            ack = await browser.call("activity.start", activityId="-1")
            assert ack["ok"]
            assert [f["params"]["activityId"] for f in hub.frames(START)] == ["-1"]
    run(scenario)


def test_poweroff_has_abort_priority():
    async def scenario():
        hub = FakeHub()
        hub.switch_delay = 1.0
        hub.handlers[HOLD] = silent
        limits = Limits(**{**ROOMY, "max_open_commands": 1})
        timing = replace(FAST, request_timeout=2.0, command_max_age=2.0, transition_timeout=3.0)
        async with environment(hub, limits=limits, timing=timing) as env:
            browser, other = await env.browser(), await env.browser()
            await browser.next("hello")
            await other.next("hello")
            await browser.call("activity.start", activityId="2001")  # switching for a second
            first = await other.request("command.send", deviceId="101", command="1")
            await hub.wait_for_frames(lambda: taps(hub) == ["1"])
            queued = [await other.request("command.send", deviceId="101", command=c) for c in ["2", "3"]]
            ack = await browser.call("activity.start", activityId="-1")
            assert ack["ok"] and ack["result"]["accepted"] is True
            for r in queued:
                error = (await other.ack(r))["error"]
                assert error["code"] == "cancelled" and error["reason"] == "power_off" and error["outcome"] == "not_sent"
            assert taps(hub) == ["1"]
            assert [f["params"]["activityId"] for f in hub.frames(START)] == ["2001", "-1"]
            state = env.gateway.state()["transition"]
            assert state["active"]["targetId"] == "-1"
            assert state["last"]["targetId"] == "2001" and state["last"]["outcome"] == "superseded"
            again = await browser.call("activity.start", activityId="-1")
            assert again["error"]["code"] == "already_in_progress"
            assert (await other.call("activity.start", activityId="2002"))["error"]["reason"] == "activity_switching"
            # Let the gateway's request deadline expire before the test's own deadline.
            assert (await other.ack(first, timeout=timing.request_timeout + 1))["error"]["code"] == "timeout"
    run(scenario)


def test_accepted_but_never_confirmed_start_ends_as_unconfirmed():
    async def scenario():
        hub = FakeHub()

        async def ack_only(conn, frame):
            await conn.reply(frame)  # the engine takes it on, and the state never moves

        hub.handlers[START] = ack_only
        async with environment(hub, timing=replace(FAST, transition_timeout=0.4)) as env:
            browser = await env.browser()
            await browser.next("hello")
            ack = await browser.call("activity.start", activityId="2001")
            assert ack["result"]["confirmed"] is False
            event = await browser.next("state", lambda m: (m["state"]["transition"]["last"] or {}).get("outcome")
                                       == "unconfirmed", timeout=2)
            assert event["state"]["transition"]["active"] is None
            assert (await browser.call("activity.start", activityId="2002"))["ok"]
    run(scenario)


def test_accepted_start_that_lands_elsewhere_ends_as_different():
    async def scenario():
        hub = FakeHub()

        async def lands_elsewhere(conn, frame):
            await conn.reply(frame)
            await hub.notify_state(activityId="2003", activityStatus=1)
            await hub.notify_state(activityId="2003", activityStatus=2)

        hub.handlers[START] = lands_elsewhere
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.call("activity.start", activityId="2001")
            event = await browser.next("state", lambda m: (m["state"]["transition"]["last"] or {}).get("outcome")
                                       == "different", timeout=2)
            assert event["state"]["activity"]["id"] == "2003"
    run(scenario)


def test_start_timeout_is_unconfirmed_and_never_resent():
    async def scenario():
        hub = FakeHub()
        hub.handlers[START] = silent
        async with environment(hub, timing=replace(FAST, activity_timeout=0.3)) as env:
            browser = await env.browser()
            await browser.next("hello")
            ack = await browser.call("activity.start", activityId="2001")
            assert ack["error"]["code"] == "timeout" and ack["error"]["outcome"] == "unknown"
            assert env.gateway.state()["transition"]["last"]["outcome"] == "unconfirmed"
            await asyncio.sleep(0.3)
            assert len(hub.frames(START)) == 1
    run(scenario)


def test_lost_connection_refuses_the_queue_and_replays_nothing():
    async def scenario():
        hub = FakeHub()
        hub.handlers[HOLD] = silent
        limits = Limits(**{**ROOMY, "max_open_commands": 1})
        async with environment(hub, limits=limits, timing=replace(FAST, request_timeout=2.0, command_max_age=2.0)) as env:
            browser = await env.browser()
            await browser.next("hello")
            sent = [await browser.request("command.send", deviceId="101", command=c) for c in ["1", "2", "3"]]
            await hub.wait_for_frames(lambda: taps(hub) == ["1"])
            await asyncio.sleep(0.05)
            await hub.drop_connections()
            first, *rest = await answers(browser, sent)
            assert first["error"]["code"] == "hub_disconnected" and first["error"]["outcome"] == "unknown"
            for ack in rest:
                assert ack["error"]["code"] == "hub_disconnected" and ack["error"]["outcome"] == "not_sent"
            await env.wait(lambda: env.gateway.bus.online and len(hub.live) == 1, timeout=3)
            await asyncio.sleep(0.2)
            assert taps(hub) == ["1"]
    run(scenario)


def test_metrics_are_light_and_carry_no_payloads():
    async def scenario():
        limits = Limits(**{**ROOMY, "control_rate_per_second": 1.0, "control_rate_burst": 2})
        async with environment(limits=limits) as env:
            browser = await env.browser()
            await browser.next("hello")
            for _ in range(4):
                await browser.call("command.send", deviceId="101", command="Netflix")
            data = await metrics(env)
            counters, gauges = data["counters"], data["gauges"]
            assert counters["admission.accepted"] == 2
            assert counters["admission.rejected.rate_limited"] == 2
            assert set(gauges) == {"queueDepth", "openCommands", "hubPendingRequests", "holdActive", "clients",
                                   "queueDepthMax"}
            assert gauges["queueDepth"] == 0 and gauges["clients"] == 1
            assert data["replyTimes"]["holdaction"]["count"] == 2
            assert data["replyTimes"]["statedigest"]["count"] >= 1
            text = json.dumps(data)
            for private in ["Netflix", "101", "Test TV", "4242", "127.0.0.1"]:
                assert private not in text
    run(scenario)
