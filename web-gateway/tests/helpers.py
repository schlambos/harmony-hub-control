"""Test harness: in-process uvicorn servers, a browser client, short timings and a leak check."""

import asyncio
import contextlib
import itertools
import json
import sys
from collections.abc import AsyncIterator, Awaitable, Callable
from dataclasses import dataclass, field, replace
from pathlib import Path
from typing import Any

import uvicorn
from websockets.asyncio.client import connect

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from melodious_gateway.app import create_app  # noqa: E402
from melodious_gateway.config import Limits, Settings, Timing  # noqa: E402
from melodious_gateway.service import Gateway  # noqa: E402

from fakehub import FakeHub  # noqa: E402

# Short deadlines instead of long real sleeps; the ratios match the real ones.
FAST = Timing(
    hub_connect_timeout=2.0,
    hub_ping_interval=5.0,
    hub_ping_timeout=5.0,
    backoff_min=0.05,
    backoff_max=0.2,
    request_timeout=0.5,
    activity_timeout=1.0,
    state_resync_interval=30.0,
    http_timeout=2.0,
    config_initial_wait=1.0,
    config_retry_min=0.05,
    config_retry_max=0.2,
    hold_repeat_after=0.06,
    hold_heartbeat=0.03,
    hold_lease=0.15,
    hold_max=0.8,
    hold_min_press=0.04,
    hold_refusal_wait=0.05,
    hold_reply_ttl=0.5,
    shutdown_grace=1.0,
    command_max_age=0.25,  # the production default
    activity_max_age=1.0,
    transition_timeout=1.5,
    transition_settle=0.2,
    hub_write_timeout=0.5,
)


def run(test: Callable[[], Awaitable[None]], timeout: float = 20.0) -> None:
    """Run one async test; fail if it leaves any task behind."""

    async def main() -> None:
        await asyncio.wait_for(test(), timeout)
        for _ in range(3):
            await asyncio.sleep(0)
        leftover = [t for t in asyncio.all_tasks() if t is not asyncio.current_task() and not t.done()]
        assert not leftover, f"tasks left running: {[t.get_name() for t in leftover]}"

    asyncio.run(main())


@dataclass
class Running:
    server: uvicorn.Server
    task: asyncio.Task
    port: int

    async def stop(self) -> None:
        self.server.should_exit = True
        await self.task


async def serve(app: Any, *, lifespan: str = "off", ws_max_size: int = 16 * 1024 * 1024, port: int = 0) -> Running:
    config = uvicorn.Config(
        app, host="127.0.0.1", port=port, lifespan=lifespan, log_level="warning", ws="websockets-sansio",
        ws_max_size=ws_max_size, ws_ping_interval=None, access_log=False, timeout_graceful_shutdown=2,
    )
    server = uvicorn.Server(config)
    server.install_signal_handlers = lambda: None  # type: ignore[method-assign]
    task = asyncio.get_running_loop().create_task(server.serve(), name="uvicorn")
    while not server.started:
        if task.done():
            task.result()
        await asyncio.sleep(0.01)
    port = server.servers[0].sockets[0].getsockname()[1]
    return Running(server, task, port)


@dataclass
class Env:
    hub: FakeHub
    settings: Settings
    app: Any
    port: int
    server: Running
    browsers: list["Browser"] = field(default_factory=list)

    @property
    def gateway(self) -> Gateway:
        return self.app.state.gateway

    @property
    def origin(self) -> str:
        return f"http://127.0.0.1:{self.port}"

    async def browser(self, **kwargs: Any) -> "Browser":
        browser = await Browser.open(self, **kwargs)
        self.browsers.append(browser)
        return browser

    async def wait(self, predicate: Callable[[], bool], timeout: float = 2.0) -> None:
        async def poll() -> None:
            while not predicate():
                await asyncio.sleep(0.005)
        await asyncio.wait_for(poll(), timeout)


def make_settings(hub_port: int, http_port: int, **overrides: Any) -> Settings:
    limits = overrides.pop("limits", Limits())
    timing = overrides.pop("timing", FAST)
    base = Settings(hub_host="127.0.0.1", hub_http_port=http_port, hub_hbus_port=hub_port,
                    timing=timing, limits=limits)
    return replace(base, **overrides)


@contextlib.asynccontextmanager
async def environment(hub: FakeHub | None = None, *, wait_ready: bool = True, **overrides: Any) -> AsyncIterator[Env]:
    hub = hub or FakeHub()
    hbus = await serve(hub.hbus_app())
    http = await serve(hub.http_app())
    settings = make_settings(hbus.port, http.port, **overrides)
    app = create_app(settings)
    gateway_server = await serve(app, lifespan="on", ws_max_size=settings.limits.browser_message_max_bytes)
    env = Env(hub, settings, app, gateway_server.port, gateway_server)
    try:
        if wait_ready:
            await env.wait(lambda: env.gateway.readiness()[0] and env.gateway.state()["activity"]["fresh"])
        yield env
    finally:
        for browser in env.browsers:
            await browser.close()
        if not gateway_server.task.done():
            await gateway_server.stop()
        assert env.gateway.open_tasks == 0, "gateway tasks left running"
        await hub.stop_tasks()
        await hbus.stop()
        await http.stop()


class Browser:
    _ids = itertools.count(1)

    def __init__(self, ws: Any) -> None:
        self.ws = ws
        self.inbox: list[dict] = []
        self._used: set[int] = set()
        self._event = asyncio.Event()
        self.closed: asyncio.Event = asyncio.Event()
        self._reader = asyncio.get_running_loop().create_task(self._read(), name="test-browser")

    @classmethod
    async def open(cls, env: Env, *, origin: str | None = None, path: str = "/ws") -> "Browser":
        ws = await connect(f"ws://127.0.0.1:{env.port}{path}", origin=origin or env.origin,
                           ping_interval=None, max_size=16 * 1024 * 1024)
        return cls(ws)

    async def _read(self) -> None:
        try:
            async for message in self.ws:
                self.inbox.append(json.loads(message))
                self._event.set()
        except Exception:
            pass
        finally:
            self.closed.set()
            self._event.set()

    async def next(self, kind: str, predicate: Callable[[dict], bool] = lambda m: True, timeout: float = 2.0) -> dict:
        async def find() -> dict:
            while True:
                for index, message in enumerate(self.inbox):
                    if index not in self._used and message.get("type") == kind and predicate(message):
                        self._used.add(index)
                        return message
                if self.closed.is_set():
                    raise ConnectionError(f"browser closed while waiting for {kind}")
                self._event.clear()
                await self._event.wait()
        return await asyncio.wait_for(find(), timeout)

    def seen(self, kind: str) -> list[dict]:
        return [m for m in self.inbox if m.get("type") == kind]

    async def send(self, payload: dict | str) -> None:
        await self.ws.send(payload if isinstance(payload, str) else json.dumps(payload))

    async def request(self, op: str, **args: Any) -> str:
        request_id = f"r{next(self._ids)}"
        await self.send({"id": request_id, "op": op, **args})
        return request_id

    async def ack(self, request_id: str, timeout: float = 2.0) -> dict:
        return await self.next("ack", lambda m: m.get("id") == request_id, timeout)

    async def call(self, op: str, timeout: float = 2.0, **args: Any) -> dict:
        return await self.ack(await self.request(op, **args), timeout)

    async def close(self) -> None:
        with contextlib.suppress(Exception):
            await self.ws.close()
        self._reader.cancel()
        with contextlib.suppress(asyncio.CancelledError, Exception):
            await self._reader
