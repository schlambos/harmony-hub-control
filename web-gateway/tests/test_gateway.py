"""The whole gateway (FastAPI app under uvicorn) against the fake hub."""

import asyncio
import io
import json
import logging

import httpx
import pytest
from websockets.exceptions import InvalidStatus

from fakehub import FakeHub
from helpers import environment, run
from melodious_gateway.config import Limits


async def get(env, path, host=None):
    headers = {"Host": host} if host else {}
    async with httpx.AsyncClient(base_url=f"http://127.0.0.1:{env.port}", trust_env=False) as client:
        return await client.get(path, headers=headers)


def test_two_browsers_share_one_hub_connection_and_one_config_fetch():
    async def scenario():
        async with environment() as env:
            first = await env.browser()
            second = await env.browser()
            hello1 = await first.next("hello")
            hello2 = await second.next("hello")
            for hello in (hello1, hello2):
                assert hello["protocol"] == 1
                assert hello["state"]["ready"] is True
                assert hello["state"]["activity"] == {
                    "id": "-1", "status": "off", "statusCode": 0, "fresh": True, "stateVersion": 10,
                    "updatedAt": hello["state"]["activity"]["updatedAt"], "staleSince": None}
                assert hello["catalog"]["catalogVersion"] == 1
                assert hello["limits"]["holdLeaseMs"] == 150
            assert hello1["clientId"] != hello2["clientId"]
            await first.call("state.get")
            await second.call("catalog.get")
            assert len(env.hub.connections) == 1
            assert env.hub.config_requests == 1
            assert env.gateway.config_fetches == 1
            # Only the gateway asked for the digest: once, when it connected.
            assert len(env.hub.frames("connect.statedigest?get")) == 1
    run(scenario)


def test_state_fan_out_to_every_browser():
    async def scenario():
        async with environment() as env:
            browsers = [await env.browser(), await env.browser()]
            for browser in browsers:
                await browser.next("hello")
            await env.hub.notify_state(activityId="2001", activityStatus=1)
            for browser in browsers:
                event = await browser.next("state", lambda m: m["state"]["activity"]["id"] == "2001")
                assert event["state"]["activity"]["status"] == "starting"
                assert event["state"]["activity"]["fresh"] is True
            await env.hub.notify_state(activityStatus=2)
            for browser in browsers:
                event = await browser.next("state", lambda m: m["state"]["activity"]["status"] == "on")
                assert event["state"]["activity"]["stateVersion"] == 12
    run(scenario)


def test_older_digest_does_not_overwrite_newer_state():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            await env.hub.notify_state(activityId="2001", activityStatus=2)  # stateVersion 11
            await browser.next("state", lambda m: m["state"]["activity"]["id"] == "2001")
            conn = env.hub.live[0]
            await conn.send({"type": "connect.stateDigest?notify",
                             "data": {"activityId": "2002", "activityStatus": 2, "stateVersion": 9}})
            await env.hub.notify_state(activityStatus=3)  # stateVersion 12
            event = await browser.next("state", lambda m: m["state"]["activity"]["status"] == "stopping")
            assert event["state"]["activity"]["id"] == "2001"
            assert all(m["state"]["activity"]["id"] != "2002" for m in browser.seen("state"))
    run(scenario)


def test_config_version_change_refreshes_the_catalog_once():
    async def scenario():
        async with environment() as env:
            browsers = [await env.browser(), await env.browser()]
            for browser in browsers:
                await browser.next("hello")
            env.hub.config["activityList"]["Activities"][0]["Name"] = "Watch TV (renamed)"
            await env.hub.notify_state(configVersion=8)
            for browser in browsers:
                event = await browser.next("catalog")
                assert event["catalog"]["catalogVersion"] == 2
                assert event["catalog"]["activities"][0]["name"] == "Watch TV (renamed)"
            assert env.hub.config_requests == 2
            # Unrelated state changes don't refetch.
            await env.hub.notify_state(activityId="2001", activityStatus=2)
            await browsers[0].next("state", lambda m: m["state"]["activity"]["id"] == "2001")
            assert env.hub.config_requests == 2
            assert env.gateway.state()["config"]["configVersion"] == 8
    run(scenario)


def test_failed_refresh_keeps_the_last_catalog_marked_stale_and_retries():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            env.hub.config_status = 503
            await env.hub.notify_state(configVersion=8)
            event = await browser.next("state", lambda m: m["state"]["config"]["status"] == "stale")
            config = event["state"]["config"]
            assert config["catalogVersion"] == 1 and config["error"]["code"] == "hub_http_error"
            assert event["state"]["ready"] is True  # the previous catalog still serves
            response = await get(env, "/api/catalog")
            assert response.status_code == 200 and response.json()["catalogVersion"] == 1
            failures = env.hub.config_requests
            await asyncio.sleep(0.3)
            assert env.hub.config_requests > failures  # retried with backoff...
            assert env.hub.config_requests < failures + 10  # ...but not in a tight loop
            env.hub.config_status = 200
            event = await browser.next("catalog", timeout=3)
            assert event["catalog"]["catalogVersion"] == 2
            await browser.next("state", lambda m: m["state"]["config"]["status"] == "ready")
    run(scenario)


def test_explicit_reload_and_concurrent_reloads_share_one_fetch():
    async def scenario():
        async with environment() as env:
            first, second = await env.browser(), await env.browser()
            await first.next("hello")
            await second.next("hello")
            env.hub.config_gate = asyncio.Event()
            r1 = await first.request("config.reload")
            r2 = await second.request("config.reload")
            await env.wait(lambda: env.hub.config_requests == 2)
            await asyncio.sleep(0.05)
            env.hub.config_gate.set()
            a1, a2 = await first.ack(r1), await second.ack(r2)
            assert a1["ok"] and a2["ok"]
            assert a1["result"]["catalogVersion"] == a2["result"]["catalogVersion"] == 2
            assert env.hub.config_requests == 2
    run(scenario)


def test_gateway_starts_without_a_hub_and_reports_not_ready():
    async def scenario():
        hub = FakeHub()
        hub.reject_handshakes = True
        hub.config_status = 503
        async with environment(hub, wait_ready=False) as env:
            assert (await get(env, "/healthz")).status_code == 200
            await env.wait(lambda: env.gateway.state()["config"]["status"] == "error")
            ready = await get(env, "/readyz")
            assert ready.status_code == 503
            assert set(ready.json()["notReady"]) == {"hub_offline", "config_unavailable"}
            assert (await get(env, "/api/catalog")).status_code == 503
            state = (await get(env, "/api/state")).json()["state"]
            assert state["hub"]["connection"] in {"offline", "connecting"}
            assert state["activity"]["fresh"] is False
            browser = await env.browser()
            hello = await browser.next("hello")
            assert hello["catalog"] is None and hello["state"]["ready"] is False
            nack = await browser.call("command.send", deviceId="101", command="VolumeUp")
            assert nack["error"]["code"] == "config_unavailable"
            # The hub comes back: the gateway recovers by itself.
            hub.reject_handshakes = False
            hub.config_status = 200
            # ready (connected, catalog loaded) and fresh (digest arrived) may come in either order.
            await browser.next("state", lambda m: m["state"]["ready"] and m["state"]["activity"]["fresh"],
                               timeout=3)
            assert (await get(env, "/readyz")).status_code == 200
    run(scenario)


def test_lost_hub_marks_state_stale_and_reconnect_needs_a_new_digest():
    async def scenario():
        hub = FakeHub()
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            await hub.notify_state(activityId="2001", activityStatus=2)
            await browser.next("state", lambda m: m["state"]["activity"]["id"] == "2001")
            # The hub's next digest after the reconnect is slow; until it arrives, nothing is fresh.
            gate = asyncio.Event()

            async def slow_digest(conn, frame):
                await gate.wait()
                await conn.reply(frame, data=dict(hub.state))

            hub.handlers["connect.statedigest?get"] = slow_digest
            await hub.drop_connections()
            event = await browser.next("state", lambda m: m["state"]["hub"]["connection"] != "online")
            assert event["state"]["activity"]["fresh"] is False
            assert event["state"]["activity"]["id"] == "2001"  # last known, labelled stale
            assert event["state"]["activity"]["staleSince"] is not None
            assert event["state"]["ready"] is False
            event = await browser.next("state", lambda m: m["state"]["hub"]["connection"] == "online", timeout=3)
            assert event["state"]["activity"]["fresh"] is False  # connected, but not confirmed yet
            hub.state.update(activityId="-1", activityStatus=0)
            gate.set()
            event = await browser.next("state", lambda m: m["state"]["activity"]["fresh"], timeout=3)
            assert event["state"]["activity"]["id"] == "-1"
    run(scenario)


def test_invalid_messages_are_refused():
    async def scenario():
        async with environment() as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.send("not json")
            assert (await browser.next("ack"))["error"]["code"] == "bad_request"
            await browser.send({"id": "x1", "op": "hub.raw", "cmd": "harmony.engine?reboot"})
            assert (await browser.ack("x1"))["error"]["code"] == "unknown_op"
            await browser.send({"id": "x2", "op": "command.send", "deviceId": "101", "command": "VolumeUp", "extra": 1})
            assert (await browser.ack("x2"))["error"]["code"] == "bad_request"
            await browser.send({"id": "x3", "op": "command.send", "deviceId": 101, "command": "VolumeUp"})
            assert (await browser.ack("x3"))["error"]["code"] == "bad_request"
            await browser.send({"id": "x4", "op": "command.send", "deviceId": "101", "command": 'Vol"ume'})
            assert (await browser.ack("x4"))["error"]["code"] == "bad_request"
            await browser.send({"id": "x5", "op": "hold.start", "holdId": "short", "deviceId": "101", "command": "VolumeUp"})
            assert (await browser.ack("x5"))["error"]["code"] == "bad_request"
            await browser.send({"id": "x6", "op": "activity.start", "activityId": "abc"})
            assert (await browser.ack("x6"))["error"]["code"] == "bad_request"
            await browser.send({"id": "x" * 65, "op": "state.get"})
            ack = await browser.next("ack", lambda m: m["id"] is None)
            assert ack["error"]["code"] == "bad_request"
            for request, code in [
                ({"op": "command.send", "deviceId": "999", "command": "VolumeUp"}, "unknown_device"),
                ({"op": "command.send", "deviceId": "101", "command": "Reboot"}, "unknown_command"),
                ({"op": "command.send", "deviceId": "103", "command": "Select"}, "unsupported"),
                ({"op": "activity.start", "activityId": "31337"}, "unknown_activity"),
                ({"op": "hold.start", "holdId": "abcdefgh1", "deviceId": "101", "command": "PowerToggle"}, "not_holdable"),
                ({"op": "hold.start", "holdId": "abcdefgh2", "deviceId": "101", "command": "PowerOn"}, "not_holdable"),
                ({"op": "hold.renew", "holdId": "abcdefgh3"}, "hold_not_active"),
            ]:
                request_id = await browser.request(**request)
                ack = await browser.ack(request_id)
                assert ack["ok"] is False and ack["error"]["code"] == code, (request, ack)
            # Nothing of the above reached the hub.
            assert env.hub.frames("harmony.engine?holdaction") == []
            assert env.hub.frames("harmony.engine?startactivity") == []
            assert {f["cmd"] for f in env.hub.received} == {"connect.statedigest?get"}
    run(scenario)


def test_foreign_origin_and_unknown_hosts_are_refused():
    async def scenario():
        async with environment(public_origins=("https://remote.example.test",)) as env:
            with pytest.raises(InvalidStatus) as error:
                await env.browser(origin="https://evil.example.test")
            assert error.value.response.status_code == 403
            with pytest.raises(InvalidStatus):
                await env.browser(origin=f"http://127.0.0.1:{env.port + 1}")
            # The configured public origin (the proxy keeps Host as the public name).
            from websockets.asyncio.client import connect
            async with connect("ws://remote.example.test/ws", origin="https://remote.example.test",
                               host="127.0.0.1", port=env.port) as ws:
                hello = json.loads(await ws.recv())
                assert hello["type"] == "hello"
            # DNS rebinding: an unknown name is refused for plain HTTP too.
            response = await get(env, "/api/catalog", host=f"rebind.attacker.test:{env.port}")
            assert response.status_code == 421
            assert (await get(env, "/api/catalog")).status_code == 200
            # X-Forwarded-* changes nothing.
            async with httpx.AsyncClient(base_url=f"http://127.0.0.1:{env.port}", trust_env=False) as client:
                response = await client.get("/api/state", headers={"Host": "rebind.attacker.test",
                                                                   "X-Forwarded-Host": "remote.example.test"})
                assert response.status_code == 421
            # No proxy, no docs. (The browser UI at / is checked in test_webui.py.)
            for path in ["/api/activity-config", "/api/ir-send", "/api/remote-images/image?name=x", "/docs",
                         "/openapi.json"]:
                assert (await get(env, path)).status_code == 404
    run(scenario)


def test_oversized_messages_close_the_connection():
    async def scenario():
        async with environment(limits=Limits(browser_message_max_bytes=1024)) as env:
            browser = await env.browser()
            await browser.next("hello")
            await browser.send({"id": "big", "op": "state.get", "pad": "x" * 4000})
            await asyncio.wait_for(browser.closed.wait(), 2)
            assert browser.ws.close_code == 1009
            other = await env.browser()
            assert (await other.next("hello"))["type"] == "hello"
            await env.wait(lambda: len(env.gateway._sessions) == 1)
    run(scenario)


def test_engine_errors_restrictions_and_timeouts_are_reported_without_replay():
    async def scenario():
        hub = FakeHub()
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            ack = await browser.call("activity.start", activityId="2001")
            assert ack["ok"] and ack["result"]["activityId"] == "2001" and ack["result"]["accepted"] is True
            start = hub.frames("harmony.engine?startactivity")[-1]
            assert start["params"]["activityId"] == "2001" and isinstance(start["params"]["timestamp"], int)
            # The ACK means accepted; the switch is confirmed by the state digests.
            event = await browser.next("state", lambda m: m["state"]["transition"]["last"] is not None)
            assert event["state"]["transition"] == {
                "active": None, "last": {"targetId": "2001", "outcome": "confirmed",
                                         "at": event["state"]["transition"]["last"]["at"]}}
            assert event["state"]["activity"]["status"] == "on"

            async def refuse(conn, frame):
                await conn.reply(frame, code=500, msg="Device not found\x07")

            hub.handlers["harmony.engine?holdaction"] = refuse
            ack = await browser.call("command.send", deviceId="101", command="VolumeUp")
            assert ack["error"]["code"] == "engine_error"
            assert ack["error"]["engineCode"] == 500 and ack["error"]["engineMessage"] == "Device not found"

            async def restricted(conn, frame):
                await conn.reply(frame, code=568, msg="restricted")

            hub.handlers["harmony.engine?startactivity"] = restricted
            ack = await browser.call("activity.start", activityId="2002")
            assert ack["error"]["code"] == "restricted"

            async def silent(conn, frame):
                return None

            hub.handlers["harmony.engine?holdaction"] = silent
            hub.handlers["harmony.engine?startactivity"] = silent
            before_taps = len(hub.frames("harmony.engine?holdaction"))
            ack = await browser.call("command.send", deviceId="101", command="PowerToggle", timeout=3)
            assert ack["error"] == {"code": "timeout", "outcome": "unknown",
                                    "message": "the hub did not answer in time; the command may or may not have run"}
            before_starts = len(hub.frames("harmony.engine?startactivity"))
            ack = await browser.call("activity.start", activityId="-1", timeout=3)
            assert ack["error"]["code"] == "timeout" and ack["error"]["outcome"] == "unknown"
            await asyncio.sleep(0.4)
            assert len(hub.frames("harmony.engine?holdaction")) == before_taps + 1
            assert len(hub.frames("harmony.engine?startactivity")) == before_starts + 1
            tap = hub.frames("harmony.engine?holdaction")[-1]["params"]
            assert tap["status"] == "pressrelease" and tap["count"] == 1
            assert json.loads(tap["action"]) == {"type": "IRCommand", "deviceId": "101", "command": "PowerToggle"}
    run(scenario)


def test_command_lost_with_the_connection_is_not_replayed_after_reconnect():
    async def scenario():
        hub = FakeHub()
        arrived = asyncio.Event()

        async def swallow(conn, frame):
            arrived.set()

        hub.handlers["harmony.engine?startactivity"] = swallow
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            request_id = await browser.request("activity.start", activityId="2001")
            await asyncio.wait_for(arrived.wait(), 2)
            await hub.drop_connections()
            ack = await browser.ack(request_id)
            assert ack["error"]["code"] == "hub_disconnected" and ack["error"]["outcome"] == "unknown"
            await env.wait(lambda: len(hub.live) == 1 and env.gateway.bus.online, timeout=3)
            await asyncio.sleep(0.2)
            assert [f["conn"] for f in hub.frames("harmony.engine?startactivity")] == [0]
            # While the hub is away, nothing is queued for later either.
            hub.reject_handshakes = True
            await hub.drop_connections()
            await env.wait(lambda: not env.gateway.bus.online)
            ack = await browser.call("command.send", deviceId="101", command="VolumeUp")
            assert ack["error"]["code"] == "hub_offline"
            hub.reject_handshakes = False
            await env.wait(lambda: env.gateway.bus.online, timeout=3)
            await asyncio.sleep(0.1)
            assert hub.frames("harmony.engine?holdaction") == []
    run(scenario)


def test_activity_start_in_progress_is_not_sent_twice():
    async def scenario():
        hub = FakeHub()
        gate = asyncio.Event()

        async def slow(conn, frame):
            await gate.wait()
            await conn.reply(frame)

        hub.handlers["harmony.engine?startactivity"] = slow
        async with environment(hub) as env:
            first, second = await env.browser(), await env.browser()
            await first.next("hello")
            await second.next("hello")
            r1 = await first.request("activity.start", activityId="2001")
            await hub.wait_for_frames(lambda: len(hub.frames("harmony.engine?startactivity")) == 1)
            ack = await second.call("activity.start", activityId="2001")
            assert ack["error"]["code"] == "already_in_progress"
            gate.set()
            assert (await first.ack(r1))["ok"]
            assert len(hub.frames("harmony.engine?startactivity")) == 1
    run(scenario)


def test_per_client_inflight_limit():
    async def scenario():
        hub = FakeHub()
        gate = asyncio.Event()

        async def slow(conn, frame):
            await gate.wait()
            await conn.reply(frame)

        hub.handlers["harmony.engine?holdaction"] = slow
        async with environment(hub, limits=Limits(max_client_inflight=2)) as env:
            browser = await env.browser()
            await browser.next("hello")
            pending = [await browser.request("command.send", deviceId="101", command="Home") for _ in range(2)]
            await hub.wait_for_frames(lambda: len(hub.frames("harmony.engine?holdaction")) >= 1)
            await asyncio.sleep(0.05)
            ack = await browser.call("command.send", deviceId="101", command="Home")
            assert ack["error"]["code"] == "busy"
            gate.set()
            for request_id in pending:
                assert (await browser.ack(request_id))["ok"]
    run(scenario)


def test_slow_browser_is_dropped_instead_of_buffering_forever():
    async def scenario():
        async with environment(limits=Limits(client_queue_size=4)) as env:
            session = env.gateway.open_session()  # a session nobody reads
            for n in range(10):
                env.gateway._broadcast({"type": "state", "n": n})
            assert session.kill.is_set() and session.kill_reason == "slow_client"
            assert session.queue.qsize() == 4
            await env.gateway.close_session(session, "slow_client")
    run(scenario)


def test_hub_credentials_are_used_but_never_exposed():
    async def scenario():
        hub = FakeHub()
        hub.required_auth = ("owner", "pw-secret-value")
        stream = io.StringIO()
        handler = logging.StreamHandler(stream)
        root = logging.getLogger()
        root.addHandler(handler)
        old_level = root.level
        root.setLevel(logging.DEBUG)
        try:
            async with environment(hub, hub_http_user="owner", hub_http_password="pw-secret-value") as env:
                browser = await env.browser()
                hello = await browser.next("hello")
                assert hello["catalog"] is not None
                texts = [json.dumps(hello), (await get(env, "/api/state")).text,
                         (await get(env, "/api/catalog")).text, (await get(env, "/readyz")).text,
                         repr(env.settings)]
                for text in texts:
                    assert "pw-secret-value" not in text and "cHctc2VjcmV0" not in text
                hub.required_auth = ("owner", "changed")
                await hub.notify_state(configVersion=99)
                event = await browser.next("state", lambda m: m["state"]["config"]["status"] == "stale")
                assert event["state"]["config"]["error"]["code"] == "hub_auth_failed"
                assert "pw-secret-value" not in json.dumps(event)
            assert all(h and h.startswith("Basic ") for h in hub.auth_headers_seen)
        finally:
            root.removeHandler(handler)
            root.setLevel(old_level)
        logs = stream.getvalue()
        assert "configuration load failed" in logs
        assert "pw-secret-value" not in logs and "cHctc2VjcmV0" not in logs
    run(scenario)


def test_hub_id_is_discovered_when_not_configured_and_used_when_configured():
    async def scenario():
        hub = FakeHub(hub_id="5150")
        async with environment(hub) as env:
            assert hub.provision_calls == 1
            assert hub.handshakes[-1]["query"]["hubId"] == "5150"
            assert env.hub.frames()[0]["hubId"] == "5150"
        hub = FakeHub(hub_id="6160")
        async with environment(hub, hub_id="6160"):
            assert hub.provision_calls == 0
    run(scenario)


def test_shutdown_releases_holds_closes_browsers_and_leaves_no_tasks():
    async def scenario():
        hub = FakeHub()
        gate = asyncio.Event()

        async def swallow(conn, frame):
            await gate.wait()

        hub.handlers["harmony.engine?startactivity"] = swallow
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            # The activity start goes first: a start ends a running hold, by design.
            await browser.request("activity.start", activityId="2002")
            await hub.wait_for_frames(lambda: len(hub.frames("harmony.engine?startactivity")) == 1)
            ack = await browser.call("hold.start", holdId="shutdown01", deviceId="101", command="VolumeUp")
            assert ack["ok"]
            renewing = asyncio.create_task(_renew(browser, "shutdown01"))
            await asyncio.sleep(0.1)
            assert env.gateway.holds.current is not None
            # Stop the gateway while the browser, the hold and the activity start are all live.
            await env.server.stop()
            await asyncio.wait_for(browser.closed.wait(), 2)
            renewing.cancel()
            await asyncio.gather(renewing, return_exceptions=True)
            assert env.gateway.open_tasks == 0
            assert env.gateway.holds.current is None
            assert env.gateway.bus.state == "closed"
            assert len(hub.frames("harmony.engine?holdaction", status="release")) == 1
            # The swallowed activity start was never answered, and nothing re-sent it.
            assert len(hub.frames("harmony.engine?startactivity")) == 1
            gate.set()
        # run() asserts that no task at all is left.
    run(scenario)


async def _renew(browser, hold_id):
    while True:
        await browser.request("hold.renew", holdId=hold_id)
        await asyncio.sleep(0.03)


def test_a_new_browser_does_not_hide_a_pending_change_from_the_others():
    # open_session used to make its hello snapshot the broadcast baseline:
    # a state change not yet broadcast was then never sent to browsers
    # already connected, because the next broadcast looked like a repeat.
    async def scenario():
        async with environment() as env:
            first = await env.browser()
            await first.next("hello")
            # A state change the gateway hasn't broadcast yet (standing for any
            # field state() reads that changes outside a broadcast).
            env.gateway._config_error = {"code": "probe", "message": "pending change"}
            second = await env.browser()
            hello = await second.next("hello")
            assert hello["state"]["config"]["error"]["code"] == "probe"
            env.gateway._broadcast_state()
            seen = await first.next("state", lambda m: (m["state"]["config"]["error"] or {}).get("code") == "probe")
            assert seen["state"]["config"]["error"]["message"] == "pending change"
            env.gateway._config_error = None
    run(scenario)
