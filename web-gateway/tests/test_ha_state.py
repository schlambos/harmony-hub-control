"""Home Assistant live state: read from the hub once for every browser (ha_state.py)."""

import asyncio
import json
from dataclasses import replace

import httpx

from fakehub import FakeHub, load_fixture
from helpers import FAST, environment, run
from melodious_gateway.catalog import build_catalog
from melodious_gateway.ha_state import public_states

HALL = "104"  # the fixture's Home Assistant light
TIMING = replace(FAST, ha_state_interval=0.05, ha_state_timeout=1.0, ha_state_unsupported_retry=30.0,
                 ha_state_error_retry_min=0.05, ha_state_error_retry_max=0.2)

ON = {
    "key": "light.hall", "available": True, "power": "on", "source": "Scene", "volume": 0.4, "muted": False,
    "playing": "idle", "activity": "Evening", "seq": 9, "updated": 1762500000,
    "entities": {"light.hall": "on", "switch.hall_secret": "on"},
}


def ha_config(key: str | None = "light.hall") -> dict:
    """The fixture, with the light's {d} token (the key Home Assistant pushes its state under)."""
    config = load_fixture()
    for entry in config["deviceList"]["DevicesWithFeatures"]:
        if str(entry["Device"]["Id-"]) == HALL and key is not None:
            entry["Device"]["Tokens"] = {"Parameters": [{"Key": "{d}", "Value": key}]}
    return config


def ha_hub(**kwargs) -> FakeHub:
    hub = FakeHub(config=ha_config(**kwargs))
    hub.push_ha_state([ON])
    return hub


# -- what reaches a browser ---------------------------------------------------------


def test_only_the_shown_fields_pass_and_the_home_assistant_key_becomes_the_hub_device():
    states = public_states([ON], {"light.hall": (HALL,)}, 64)
    assert states == [{"key": f"device:{HALL}", "available": True, "power": "on", "source": "Scene", "volume": 0.4,
                       "muted": False, "playing": "idle", "activity": "Evening"}]
    text = json.dumps(states)
    for absent in ("light.hall", "switch.hall_secret", "entities", "seq", "updated"):
        assert absent not in text


def test_bad_types_are_dropped_and_text_is_bounded():
    raw = {"key": "light.hall", "available": "yes", "power": "on" * 50, "volume": float("nan"), "muted": 0,
           "source": "  HDMI\x00 1  ", "activity": 7, "playing": None}
    assert public_states([raw, "junk", 3], {"light.hall": (HALL,)}, 64) == [
        {"key": f"device:{HALL}", "power": ("on" * 50)[:16], "source": "HDMI 1"}]


def test_a_state_without_a_hub_device_is_dropped_unless_it_links_hub_devices():
    tv = {"key": "media_player.lg", "power": "on",
          "theater": {"ports": [{"id": "HDMI_1", "label": "Shield", "connected": True, "signal": False,
                                 "cec_name": "SHIELD", "cec_type": 4, "extra": "x"}, {"label": "no id"}],
                      "active_input": {"id": "HDMI_1", "label": "Shield"},
                      "sound": {"output": "external_arc", "label": "Soundbar", "volume": 12, "muted": False},
                      "raw": {"anything": 1}},
          "theater_links": [{"device_id": 103, "port": "HDMI_1"}, {"device_id": "x", "port": "HDMI_2"},
                            {"device_id": "102"}]}
    assert public_states([{"key": "light.other", "power": "on"}, tv], {"light.hall": (HALL,)}, 64) == [{
        "key": None, "power": "on",
        "theater": {"ports": [{"id": "HDMI_1", "label": "Shield", "connected": True, "signal": False,
                               "cec_name": "SHIELD", "cec_type": 4}],
                    "active_input": {"id": "HDMI_1", "label": "Shield"},
                    "sound": {"output": "external_arc", "label": "Soundbar", "volume": 12, "muted": False}},
        "theater_links": [{"device_id": "103", "port": "HDMI_1"}],
    }]


def test_one_key_on_two_hub_devices_reaches_both_and_the_count_is_bounded():
    assert [s["key"] for s in public_states([ON], {"light.hall": ("104", "7")}, 64)] == ["device:104", "device:7"]
    many = [dict(ON, key=f"light.l{i}") for i in range(80)]
    assert len(public_states(many, {f"light.l{i}": (str(i),) for i in range(80)}, 64)) == 64


def test_the_catalog_keeps_only_home_assistant_keys_and_never_publishes_them():
    config = ha_config()
    for entry in config["deviceList"]["DevicesWithFeatures"]:
        if str(entry["Device"]["Id-"]) == "101":  # an IR device whose {d} is never read
            entry["Device"]["Tokens"]["Parameters"].append({"Key": "{d}", "Value": "not.home.assistant"})
    catalog = build_catalog(config, 1)
    assert catalog.ha_devices == {"light.hall": (HALL,)}
    text = json.dumps(catalog.public)
    assert "light.hall" not in text and "not.home.assistant" not in text and "Tokens" not in text


# -- the relay -----------------------------------------------------------------------


def test_nothing_is_read_from_the_hub_without_a_browser_or_a_home_assistant_device():
    async def main() -> None:
        hub = ha_hub()
        async with environment(hub, timing=TIMING) as env:
            await asyncio.sleep(0.2)
            assert hub.ha_requests == []  # no browser yet
        plain = FakeHub()  # the fixture's light has no state key
        async with environment(plain, timing=TIMING) as env:
            browser = await env.browser()
            hello = await browser.next("hello")
            await asyncio.sleep(0.2)
            assert plain.ha_requests == [] and hello["haState"] is None

    run(main)


def test_a_browser_gets_the_state_and_every_change_from_one_shared_read():
    async def main() -> None:
        hub = ha_hub()
        async with environment(hub, timing=TIMING) as env:
            first = await env.browser()
            await first.next("hello")
            event = await first.next("haState", lambda m: m["haState"] and not m["haState"]["stale"])
            assert event["haState"]["states"][0]["key"] == f"device:{HALL}"
            assert event["haState"]["states"][0]["power"] == "on"
            second = await env.browser()
            hello = await second.next("hello")
            assert hello["haState"]["states"] == event["haState"]["states"]
            # Later reads name the version they have; an unchanged state sends nothing.
            await env.wait(lambda: hub.ha_requests.count(str(hub.ha_version)) >= 3)
            assert len(first.seen("haState")) == 1
            hub.push_ha_state([dict(ON, power="off")])
            for browser in (first, second):
                changed = await browser.next("haState", lambda m: m["haState"]["states"][0]["power"] == "off")
                assert changed["haState"]["version"] == hub.ha_version
            state = (await first.call("state.get"))["result"]["state"]
            assert state["haState"] == {"status": "supported"}

    run(main)


def test_reads_stop_when_the_last_browser_leaves():
    async def main() -> None:
        hub = ha_hub()
        async with environment(hub, timing=TIMING) as env:
            browser = await env.browser()
            await browser.next("haState")
            await browser.close()
            await env.wait(lambda: not env.gateway._sessions)
            await asyncio.sleep(0.1)
            before = len(hub.ha_requests)
            await asyncio.sleep(0.3)
            assert len(hub.ha_requests) == before

    run(main)


def test_a_browser_that_comes_back_is_told_when_the_state_it_was_greeted_with_goes():
    async def main() -> None:
        hub = ha_hub()
        async with environment(hub, timing=TIMING) as env:
            first = await env.browser()
            await first.next("haState", lambda m: m["haState"] and not m["haState"]["stale"])
            await first.close()
            await env.wait(lambda: not env.gateway._sessions)
            hub.ha_api = False  # the hub was rolled back to a version without live state
            second = await env.browser()
            hello = await second.next("hello")
            assert hello["haState"]["states"]  # what the gateway last read
            event = await second.next("haState")
            assert event["haState"] is None

    run(main)


def test_a_stale_or_unreadable_state_is_never_shown_as_current():
    async def main() -> None:
        hub = ha_hub()
        async with environment(hub, timing=TIMING) as env:
            browser = await env.browser()
            await browser.next("haState", lambda m: m["haState"] and not m["haState"]["stale"])
            hub.push_ha_state([ON], stale=True)  # no push from Home Assistant for 90 s
            await browser.next("haState", lambda m: m["haState"]["stale"])
            hub.push_ha_state([ON])
            await browser.next("haState", lambda m: not m["haState"]["stale"])
            hub.ha_answer = (200, "text/html", b"<html>login</html>")
            event = await browser.next("haState", lambda m: m["haState"]["stale"])
            assert event["haState"]["states"]  # kept, but not as current
            assert (await browser.call("state.get"))["result"]["state"]["haState"] == {"status": "invalid"}
            hub.ha_answer = None
            await browser.next("haState", lambda m: not m["haState"]["stale"])
            # Controls are untouched by any of it.
            assert env.gateway.readiness() == (True, [])

    run(main)


def test_an_older_hub_without_live_state_is_asked_again_only_much_later():
    async def main() -> None:
        hub = ha_hub()
        hub.ha_api = False
        async with environment(hub, timing=TIMING) as env:
            browser = await env.browser()
            await browser.next("hello")
            await env.wait(lambda: env.gateway.state()["haState"]["status"] == "unsupported")
            await asyncio.sleep(0.3)
            assert len(hub.ha_requests) == 1
            assert browser.seen("haState") == [] or browser.seen("haState")[-1]["haState"] is None

    run(main)


def test_hub_credentials_go_with_the_read_and_a_refusal_is_told_apart():
    async def main() -> None:
        hub = ha_hub()
        hub.required_auth = ("admin", "s3cret-value")
        async with environment(hub, timing=TIMING, hub_http_user="admin", hub_http_password="s3cret-value") as env:
            browser = await env.browser()
            await browser.next("haState", lambda m: m["haState"] and not m["haState"]["stale"])
            hub.ha_answer = (401, "application/json", b"{}")
            await env.wait(lambda: env.gateway.state()["haState"]["status"] == "auth_failed")
            await browser.next("haState", lambda m: m["haState"]["stale"])
            async with httpx.AsyncClient() as client:
                answer = (await client.get(f"{env.origin}/api/state")).text
            assert "s3cret-value" not in answer
            assert json.loads(answer)["gateway"]["haState"]["failures"] >= 1

    run(main)


def test_the_state_the_configuration_carries_is_shown_at_once():
    async def main() -> None:
        hub = FakeHub(config=ha_config())
        hub.config["haState"] = {"version": 5, "stale": False, "states": [ON]}
        hub.ha_api = False  # only the configuration's copy
        async with environment(hub, timing=TIMING) as env:
            browser = await env.browser()
            hello = await browser.next("hello")
            assert hello["haState"]["version"] == 5
            assert hello["haState"]["states"][0]["key"] == f"device:{HALL}"

    run(main)


def test_a_new_catalog_maps_the_state_again():
    async def main() -> None:
        hub = ha_hub()
        async with environment(hub, timing=TIMING) as env:
            browser = await env.browser()
            await browser.next("haState", lambda m: m["haState"] and m["haState"]["states"])
            hub.config = ha_config(key="light.porch")  # the device now belongs to another entity
            await hub.notify_state(configVersion=8)
            event = await browser.next("haState", lambda m: m["haState"] is None or not m["haState"]["states"])
            assert event["haState"] is None or event["haState"]["states"] == []

    run(main)


def test_an_updated_hub_is_asked_again_on_its_new_connection():
    async def main() -> None:
        hub = ha_hub()
        hub.ha_api = False
        async with environment(hub, timing=TIMING) as env:
            browser = await env.browser()
            await browser.next("hello")
            await env.wait(lambda: env.gateway.state()["haState"]["status"] == "unsupported")
            hub.ha_api = True  # the hub was updated and restarted
            await hub.drop_connections()
            await browser.next("haState", lambda m: m["haState"] and not m["haState"]["stale"])
            assert env.gateway.state()["haState"] == {"status": "supported"}

    run(main)
