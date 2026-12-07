"""Activity icons through the gateway (images.py, the /activity-images route).

The fake hub implements the remote-images contract of upstream PR #237
(see fakehub.py). No real hub is contacted.
"""

import asyncio
import struct
import zlib
from dataclasses import replace

import httpx
import pytest

from fakehub import FakeHub, make_png
from helpers import FAST, environment, run
from melodious_gateway.catalog import build_catalog
from melodious_gateway.config import Limits
from melodious_gateway.images import check_png, image_name

ICON = "1700000000_0f3e9a2b-4c11-4d6e-9a51-2b6f0e1c7d3a"
OTHER = "1700000000_aa11bb22-0000-4000-8000-000000000001"


def hub_with_icon(name: str = ICON, *, stored: bool = True, activity: str = "2001") -> FakeHub:
    hub = FakeHub()
    for a in hub.config["activityList"]["Activities"]:
        if str(a["Id-"]) == activity:
            a["ImageKey"] = f"Activity/{name}.png"
    if stored:
        hub.images[name] = make_png()
        hub.images[f"{name}_small"] = make_png(38, 38)
    return hub


async def get(env, path: str, headers: dict | None = None) -> httpx.Response:
    async with httpx.AsyncClient(base_url=env.origin, trust_env=False) as client:
        return await client.get(path, headers=headers or {})


def url(env, name: str = ICON) -> str:
    return env.gateway.images.url_path(name)


def chunk(kind: bytes, body: bytes) -> bytes:
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


# -- the contract's formats -----------------------------------------------------------------------


def test_image_names_follow_the_hubs_imagekey_format():
    assert image_name(f"Activity/{ICON}.png") == ICON
    assert image_name("Activity/a.png") == "a"
    assert image_name("Activity/" + "x" * 96 + ".png") == "x" * 96
    for refused in (f"Activity/{ICON}_small.png", "Activity/" + "x" * 97 + ".png", "Activity/../etc/passwd.png",
                    "Activity/a b.png", "Activity/a.PNG", "activity/a.png", "Activity/a.png?x=1", "Activity/a%2e.png",
                    "https://images.myharmony.com/Activity/a.png", "/api/remote-images/image?name=a",
                    "Activity/a.jpg", "Activity/.png", "Activity/a/b.png", "Activity/ä.png", "", None, 7, ["a"]):
        assert image_name(refused) is None, refused


def test_png_check_accepts_only_complete_reasonable_pngs():
    good = make_png()
    assert check_png(good, 512) == (70, 70)
    assert check_png(make_png(38, 38), 512) == (38, 38)
    with pytest.raises(ValueError):
        check_png(b"<html><body>Sign in</body></html>", 512)
    with pytest.raises(ValueError):
        check_png(good[:-5], 512)  # truncated
    with pytest.raises(ValueError):
        check_png(good + b"x", 512)  # trailing data
    broken = bytearray(good)
    broken[40] ^= 0xFF  # inside IDAT
    with pytest.raises(ValueError):
        check_png(bytes(broken), 512)
    with pytest.raises(ValueError):
        check_png(make_png(600, 10), 512)
    ihdr = chunk(b"IHDR", struct.pack(">IIBBBBB", 0, 10, 8, 2, 0, 0, 0))
    with pytest.raises(ValueError):
        check_png(b"\x89PNG\r\n\x1a\n" + ihdr + chunk(b"IEND", b""), 512)
    with pytest.raises(ValueError):
        check_png(b"\x89PNG\r\n\x1a\n" + chunk(b"tEXt", b"a") + good[8:], 512)


def test_catalog_keeps_only_a_valid_image_name():
    hub = hub_with_icon()
    activities = hub.config["activityList"]["Activities"]
    activities[1]["ImageKey"] = "https://example.invalid/Activity/x.png"
    activities[2]["ImageKey"] = f"Activity/{ICON}_small.png"
    catalog = build_catalog(hub.config, 1, ("16417", "16414"))
    images = {a["id"]: a["image"] for a in catalog.public["activities"]}
    assert images["2001"] == ICON
    assert images["2002"] is None and images["2003"] is None
    assert catalog.image_names == frozenset({ICON})
    assert "ImageKey" not in str(catalog.public) and "myharmony" not in str(catalog.public)


# -- serving ------------------------------------------------------------------------------------------


def test_icon_is_served_once_from_the_hub_and_shared_by_every_request():
    async def scenario():
        hub = hub_with_icon()
        hub.image_delay = 0.05
        async with environment(hub) as env:
            browser = await env.browser()
            hello = await browser.next("hello")
            assert hello["state"]["images"] == {"version": env.gateway.images.version, "status": "unknown"}
            assert [a["image"] for a in hello["catalog"]["activities"] if a["image"]] == [ICON]
            connections = len(hub.connections)
            responses = await asyncio.gather(*(get(env, url(env)) for _ in range(6)))
            for response in responses:
                assert response.status_code == 200
                assert response.content == hub.images[ICON]
                assert response.headers["content-type"] == "image/png"
                assert response.headers["cache-control"] == "private, max-age=31536000, immutable"
                assert response.headers["x-content-type-options"] == "nosniff"
            for _ in range(5):
                assert (await get(env, url(env))).status_code == 200
            assert hub.image_requests == [ICON], "one upstream fetch"
            assert hub.version_requests == 1, "one feature check"
            stats = env.gateway.images.snapshot()
            assert stats["upstreamFetches"] == 1 and stats["joined"] >= 4 and stats["cacheHits"] == 5
            assert len(hub.connections) == connections, "no extra hub connection"
            state = await browser.next("state", lambda m: m["state"]["images"]["status"] == "supported")
            assert state["state"]["images"]["version"] == env.gateway.images.version
            assert hub.auth_headers_seen == [None, *([None] * (len(hub.auth_headers_seen) - 1))]
    run(scenario)


def test_only_catalog_names_and_the_current_version_are_ever_asked_for():
    async def scenario():
        hub = hub_with_icon()
        hub.images["secret"] = make_png()
        async with environment(hub) as env:
            version = env.gateway.images.version
            for path in (f"/activity-images/{version}/secret.png", f"/activity-images/{version}/{ICON}_small.png",
                         f"/activity-images/{version}/..%2Fapi%2Factivity-config.png",
                         f"/activity-images/{version}/{ICON}.jpg", f"/activity-images/{version}/{ICON}",
                         f"/activity-images/x/{ICON}.png", f"/activity-images/{version}-1/{ICON}.png",
                         f"/activity-images/0-0/{ICON}.png", f"/activity-images/{version}/%2e%2e.png",
                         f"/activity-images/{version}/a%20b.png", "/activity-images/", f"/activity-images/{version}/",
                         f"/activity-images/{version}/https:%2F%2Fexample.invalid%2Fa.png",
                         f"/api/remote-images/image?name={ICON}", "/api/remote-images"):
                response = await get(env, path)
                assert response.status_code == 404, path
                assert response.headers["cache-control"] == "no-store", path
                assert response.headers.get("content-type", "").split(";")[0] != "image/png", path
            assert hub.image_requests == [], "nothing reached the hub"
            assert hub.version_requests == 0
    run(scenario)


def test_hub_credentials_go_to_the_configured_hub_with_the_image_request():
    async def scenario():
        hub = hub_with_icon()
        hub.required_auth = ("owner", "s3cret")
        async with environment(hub, hub_http_user="owner", hub_http_password="s3cret") as env:
            assert (await get(env, url(env))).status_code == 200
            assert hub.image_requests == [ICON]
            assert all(h and h.startswith("Basic ") for h in hub.auth_headers_seen)
    run(scenario)


@pytest.mark.parametrize("answer, expected", [
    ((200, "text/html; charset=utf-8", b"<!doctype html><title>Sign in</title>"), "invalid"),
    ((200, "image/png", b"\x89PNG\r\n\x1a\n" + b"\x00" * 30), "invalid"),
    ((200, "image/png", make_png(600, 600)), "invalid"),
    ((200, "image/png", make_png() + b"<script>"), "invalid"),
    ((200, "application/octet-stream", make_png()), "invalid"),
    ((200, "image/png", make_png()[:200] * 3000), "invalid"),  # 600 KB: over the 512 KB limit while streaming
    ((302, "text/plain", b"elsewhere"), "invalid"),
    ((500, "text/plain", b"oops"), "invalid"),
    ((404, "text/plain", b"That picture isn't saved on this hub."), "missing"),
])
def test_a_bad_answer_is_never_served_and_is_not_asked_for_again_at_once(answer, expected):
    async def scenario():
        hub = hub_with_icon()
        hub.image_answers[ICON] = answer
        async with environment(hub) as env:
            texts = []
            for _ in range(4):
                response = await get(env, url(env))
                assert response.status_code == 404
                assert response.headers["content-type"].startswith("text/plain")
                texts.append(response.text)
            # The first answer says what was wrong; later ones come from the gateway's memory.
            assert texts == [f"No image ({expected})"] + ["No image (missing)"] * 3
            assert hub.image_requests == [ICON], "remembered, with a backoff"
            # The control path is untouched.
            assert env.gateway.readiness() == (True, [])
            assert env.gateway.state()["images"]["status"] == "supported"
    run(scenario)


def test_hub_states_without_images_are_told_apart_and_backed_off():
    async def scenario():
        timing = replace(FAST, image_error_retry_min=0.2, image_error_retry_max=0.4, image_unsupported_retry=0.3)
        # Older hub software: /api/version lists no remote-images.
        hub = hub_with_icon()
        hub.image_api = False
        async with environment(hub, timing=timing) as env:
            for _ in range(3):
                assert (await get(env, url(env))).text == "No image (unsupported)"
            assert hub.image_requests == [] and hub.version_requests == 1
            assert env.gateway.state()["images"]["status"] == "unsupported"
            # The gateway asks again itself after the backoff; the hub was updated meanwhile.
            hub.image_api = True
            await env.wait(lambda: env.gateway.state()["images"]["status"] == "supported", timeout=2.0)
            assert (await get(env, url(env))).status_code == 200
        # A hub without /api/version at all.
        hub = hub_with_icon()
        hub.version_route = False
        async with environment(hub, timing=timing) as env:
            assert (await get(env, url(env))).text == "No image (unsupported)"
            assert hub.image_requests == []
        # The hub refuses the configured sign-in: not "unsupported", and the hub stays online.
        hub = hub_with_icon()
        async with environment(hub, timing=timing) as env:
            hub.required_auth = ("owner", "other")
            assert (await get(env, url(env))).text == "No image (auth_failed)"
            assert (await get(env, url(env))).text == "No image (auth_failed)"
            assert hub.version_requests == 1
            state = env.gateway.state()
            assert state["images"]["status"] == "auth_failed" and state["hub"]["connection"] == "online"
            hub.required_auth = None
            await env.wait(lambda: env.gateway.state()["images"]["status"] == "supported", timeout=2.0)
    run(scenario)


def test_an_unreachable_hub_web_server_is_temporary_and_controls_keep_working():
    async def scenario():
        timing = replace(FAST, image_error_retry_min=0.2, image_error_retry_max=0.4)
        hub = hub_with_icon()
        async with environment(hub, timing=timing) as env:
            # The hub's web API is gone (port closed); the HBus connection is not.
            broken = replace(env.settings, hub_http_port=1)
            env.gateway.images._hub_http._settings = broken
            assert (await get(env, url(env))).text == "No image (unreachable)"
            assert (await get(env, url(env))).text == "No image (unreachable)"
            assert env.gateway.state()["images"]["status"] == "unreachable"
            assert env.gateway.readiness() == (True, [])
            browser = await env.browser()
            await browser.next("hello")
            await browser.send({"id": "c1", "op": "command.send", "deviceId": "101", "command": "Mute"})
            ack = await browser.next("ack", lambda m: m["id"] == "c1")
            assert ack["ok"] is True
            env.gateway.images._hub_http._settings = env.settings
            await env.wait(lambda: env.gateway.state()["images"]["status"] == "supported", timeout=2.0)
            assert (await get(env, url(env))).status_code == 200
    run(scenario)


# -- changes ------------------------------------------------------------------------------------------


def test_content_changes_under_the_same_name_reach_every_browser_with_a_new_version():
    async def scenario():
        hub = hub_with_icon(stored=False)  # Logitech's icon, not synced yet
        async with environment(hub) as env:
            browsers = [await env.browser() for _ in range(3)]
            for browser in browsers:
                await browser.next("hello")
            first = env.gateway.images.version
            assert (await get(env, url(env))).text == "No image (missing)"
            assert (await get(env, url(env))).text == "No image (missing)"
            assert hub.image_requests == [ICON]
            # The desktop app syncs it: contentVersion moves, the name stays.
            await hub.store_images({ICON: make_png(rgb=(10, 120, 200))})
            for browser in browsers:
                message = await browser.next("state", lambda m: m["state"]["images"]["version"] != first)
                assert message["state"]["images"]["version"] == env.gateway.images.version
            assert env.gateway.config_fetches == 1, "no configuration reload for an image change"
            assert (await get(env, f"/activity-images/{first}/{ICON}.png")).text == "No image (stale_version)"
            fresh = await get(env, url(env))
            assert fresh.status_code == 200 and fresh.content == hub.images[ICON]
            # Same name again, other content (a store that replaces it): another version, other bytes.
            second = env.gateway.images.version
            await hub.store_images({ICON: make_png(rgb=(30, 160, 60))})
            await env.wait(lambda: env.gateway.images.version != second)
            assert (await get(env, url(env))).content == hub.images[ICON]
            assert hub.image_requests == [ICON, ICON, ICON]
    run(scenario)


def test_a_replaced_or_removed_icon_follows_the_catalog():
    async def scenario():
        hub = hub_with_icon()
        async with environment(hub) as env:
            browser = await env.browser()
            await browser.next("hello")
            assert (await get(env, url(env))).status_code == 200
            await hub.set_activity_icon("2001", OTHER, make_png(rgb=(250, 200, 0)))
            catalog = await browser.next("catalog", lambda m: m["catalog"]["activities"][0]["image"] == OTHER
                                         or any(a["image"] == OTHER for a in m["catalog"]["activities"]))
            assert ICON not in {a["image"] for a in catalog["catalog"]["activities"]}
            assert (await get(env, url(env, ICON))).text == "No image (not_listed)"
            assert (await get(env, url(env, OTHER))).content == hub.images[OTHER]
            await hub.set_activity_icon("2001", None)
            catalog = await browser.next("catalog", lambda m: all(a["image"] is None for a in m["catalog"]["activities"]))
            assert (await get(env, url(env, OTHER))).text == "No image (not_listed)"
            assert env.gateway.images.snapshot()["cached"] == 0
    run(scenario)


def test_a_new_hub_connection_starts_a_new_generation_and_asks_about_support_again():
    async def scenario():
        hub = hub_with_icon()
        async with environment(hub) as env:
            assert (await get(env, url(env))).status_code == 200
            before = env.gateway.images.version
            epoch = env.gateway.bus.epoch
            await hub.drop_connections()
            await env.wait(lambda: env.gateway.bus.epoch != epoch and env.gateway.state()["activity"]["fresh"])
            await env.wait(lambda: env.gateway.images.version != before)
            assert env.gateway.state()["images"]["status"] == "unknown"
            assert (await get(env, f"/activity-images/{before}/{ICON}.png")).status_code == 404
            assert (await get(env, url(env))).status_code == 200
            assert hub.image_requests == [ICON, ICON] and hub.version_requests == 2
    run(scenario)


def test_a_late_answer_for_an_old_version_is_not_kept_for_the_new_one():
    async def scenario():
        hub = hub_with_icon()
        hub.image_gate = asyncio.Event()
        old_bytes = hub.images[ICON]
        async with environment(hub) as env:
            old_url = url(env)
            pending = asyncio.ensure_future(get(env, old_url))
            await env.wait(lambda: hub.image_requests == [ICON])
            new_bytes = make_png(rgb=(0, 0, 0))
            await hub.store_images({ICON: new_bytes})
            await env.wait(lambda: url(env) != old_url)
            # The hub answers the old request only now, with the content it has now or had.
            hub.images[ICON] = old_bytes
            hub.image_gate.set()
            await pending
            assert env.gateway.images.snapshot()["cached"] == 0, "the old generation's answer isn't cached"
            hub.images[ICON] = new_bytes
            fresh = await get(env, url(env))
            assert fresh.content == new_bytes
    run(scenario)


def test_the_caches_are_bounded():
    async def scenario():
        hub = FakeHub()
        names = []
        for i, activity in enumerate(hub.config["activityList"]["Activities"][:3]):
            activity["ImageKey"] = f"Activity/img{i}.png"
            hub.images[f"img{i}"] = make_png(64, 64, (i * 60, 20, 30))
            names.append(f"img{i}")
        limits = Limits(image_cache_entries=2, image_missing_entries=2)
        async with environment(hub, limits=limits) as env:
            for name in names:
                assert (await get(env, url(env, name))).status_code == 200
            snapshot = env.gateway.images.snapshot()
            assert snapshot["cached"] == 2 and snapshot["upstreamFetches"] == 3, snapshot
            # The oldest was dropped and is fetched again; the others come from the cache.
            await get(env, url(env, names[2]))
            await get(env, url(env, names[0]))
            assert hub.image_requests == [*names, names[0]]
            # Missing images are remembered up to their bound too.
            hub.images.clear()
            env.gateway.images._cache.clear()
            env.gateway.images._cache_bytes = 0
            for name in names:
                await get(env, url(env, name))
            assert env.gateway.images.snapshot()["missingRemembered"] == 2
        # A byte bound smaller than one image keeps nothing.
        async with environment(hub_with_icon(), limits=Limits(image_cache_bytes=100)) as env:
            assert (await get(env, url(env))).status_code == 200
            assert env.gateway.images.snapshot()["cached"] == 0
    run(scenario)


def test_one_download_at_a_time_reaches_the_hub():
    async def scenario():
        hub = FakeHub()
        activities = hub.config["activityList"]["Activities"]
        activities[0]["ImageKey"] = "Activity/first.png"
        activities[1]["ImageKey"] = "Activity/second.png"
        hub.images.update(first=make_png(), second=make_png())
        hub.image_gate = asyncio.Event()
        async with environment(hub) as env:
            a = asyncio.ensure_future(get(env, url(env, "first")))
            b = asyncio.ensure_future(get(env, url(env, "second")))
            await env.wait(lambda: len(hub.image_requests) == 1)
            await asyncio.sleep(0.1)
            assert len(hub.image_requests) == 1, "the second download waits for the first"
            hub.image_gate.set()
            assert (await a).status_code == 200 and (await b).status_code == 200
            assert sorted(hub.image_requests) == ["first", "second"]
    run(scenario)
