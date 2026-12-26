"""A local fake Harmony Hub: the HBus WebSocket (with the provision POST) and the web API.

The web API part also implements the remote-images contract of upstream
PR #237 (docs/API.md "Remote images" at 1960b2b): ``GET /api/version``
lists ``remote-images``, ``GET /api/remote-images/image?name=`` serves a
stored PNG (400 for a bad name, 404 when not stored) and storing images
moves the state digest's ``contentVersion``. ``GET /api/ha-state?since=``
answers as codex_webui's render_ha_state_get_json does: always HTTP 200,
``code`` 304 and ``changed: false`` when ``since`` is the current version
and the snapshot isn't stale, and the states either way.

Only what the gateway touches is emulated. Replies use the engine envelope
``{"cmd", "id", "code", "msg", "data"}``; notifications use
``{"type": "connect.stateDigest?notify", "data": {...}}``.
"""

import asyncio
import base64
import copy
import json
import re
import struct
import zlib
from collections.abc import Awaitable, Callable
from pathlib import Path
from typing import Any

from starlette.applications import Starlette
from starlette.requests import Request
from starlette.responses import JSONResponse, Response
from starlette.routing import Route, WebSocketRoute
from starlette.websockets import WebSocket, WebSocketDisconnect

FIXTURE = Path(__file__).parent / "fixtures" / "activity-config.json"
HBUS_ORIGIN = "http://sl.dhg.myharmony.com"

Handler = Callable[["FakeConn", dict], Awaitable[None]]


def load_fixture() -> dict:
    return json.loads(FIXTURE.read_text(encoding="utf-8"))


def make_png(width: int = 70, height: int = 70, rgb: tuple[int, int, int] = (200, 60, 40)) -> bytes:
    """A plain, valid RGB PNG with a lighter frame, as the activity editor would store."""
    def chunk(kind: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    light = bytes(min(255, c + 60) for c in rgb)
    rows = b""
    for y in range(height):
        rows += b"\x00" + b"".join(light if x < 4 or y < 4 or x >= width - 4 or y >= height - 4 else bytes(rgb)
                                    for x in range(width))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


_IMAGE_NAME_RE = re.compile(r"^[A-Za-z0-9_-]{1,96}$")


class FakeConn:
    def __init__(self, hub: "FakeHub", websocket: WebSocket, index: int) -> None:
        self.hub = hub
        self.websocket = websocket
        self.index = index
        self.lock = asyncio.Lock()
        self.open = True

    async def send(self, frame: dict | str) -> None:
        text = frame if isinstance(frame, str) else json.dumps(frame)
        async with self.lock:
            if self.open:
                await self.websocket.send_text(text)

    async def reply(self, frame: dict, code: Any = 200, msg: str = "OK", data: Any = None) -> None:
        await self.send({"cmd": frame["hbus"]["cmd"], "id": frame["hbus"]["id"], "code": code, "msg": msg,
                         "data": {} if data is None else data})

    async def close(self, code: int = 1011) -> None:
        if self.open:
            self.open = False
            try:
                await self.websocket.close(code=code)
            except Exception:
                pass


class FakeHub:
    def __init__(self, hub_id: str = "4242", config: dict | None = None) -> None:
        self.hub_id = hub_id
        self.config = config if config is not None else load_fixture()
        self.config_status = 200
        self.config_gate: asyncio.Event | None = None
        self.config_requests = 0
        self.required_auth: tuple[str, str] | None = None
        self.auth_headers_seen: list[str | None] = []
        self.provision_calls = 0
        self.handshakes: list[dict] = []
        self.reject_handshakes = False
        self.connections: list[FakeConn] = []
        self.received: list[dict] = []  # {"conn": index, "cmd", "id", "params"}
        self.received_event = asyncio.Event()
        self.state = {"activityId": "-1", "activityStatus": 0, "stateVersion": 10, "configVersion": 7,
                      "contentVersion": 3}
        # Remote images (upstream PR #237).
        self.images: dict[str, bytes] = {}
        self.image_api = True  # /api/version lists "remote-images" and the image route exists
        self.version_route = True  # False: an old hub without /api/version (404)
        self.image_requests: list[str] = []
        self.version_requests = 0
        self.image_delay = 0.0
        self.image_gate: asyncio.Event | None = None
        # name -> (status, content type, body): a broken answer for that name.
        self.image_answers: dict[str, tuple[int, str, bytes]] = {}
        # Home Assistant live state (docs/API.md "ha-state").
        self.ha_api = True  # False: an older hub without /api/ha-state (404)
        self.ha_states: list = []
        self.ha_version = 0
        self.ha_stale = False
        self.ha_requests: list[str | None] = []  # the since= of each read
        self.ha_answer: tuple[int, str, bytes] | None = None  # a broken answer instead
        self.handlers: dict[str, Handler] = {}
        self.switch_delay = 0.02  # seconds between "starting" and "on" in the default engine
        self._tasks: set[asyncio.Task] = set()

    # -- helpers for tests ------------------------------------------------------

    @property
    def live(self) -> list[FakeConn]:
        return [c for c in self.connections if c.open]

    def frames(self, cmd: str | None = None, status: str | None = None, conn: int | None = None) -> list[dict]:
        out = []
        for frame in self.received:
            if cmd is not None and frame["cmd"] != cmd:
                continue
            if status is not None and frame["params"].get("status") != status:
                continue
            if conn is not None and frame["conn"] != conn:
                continue
            out.append(frame)
        return out

    async def wait_for_frames(self, predicate: Callable[[], bool], timeout: float = 2.0) -> None:
        async def waiter() -> None:
            while not predicate():
                self.received_event.clear()
                await self.received_event.wait()
        await asyncio.wait_for(waiter(), timeout)

    async def notify_state(self, **changes: Any) -> None:
        self.state.update(changes)
        self.state["stateVersion"] = int(self.state["stateVersion"]) + 1
        for conn in self.live:
            await conn.send({"type": "connect.stateDigest?notify", "data": dict(self.state)})

    async def store_images(self, images: dict[str, bytes], *, config: bool = False) -> None:
        """Store images as the hub does (CommitRemoteImages / an activity save with a new
        icon): contentVersion moves, with configVersion when the configuration changed."""
        self.images.update(images)
        changes: dict[str, Any] = {"contentVersion": int(self.state["contentVersion"]) + 1}
        if config:
            changes["configVersion"] = int(self.state["configVersion"]) + 1
        await self.notify_state(**changes)

    async def set_activity_icon(self, activity_id: str, name: str | None, image: bytes | None = None) -> None:
        """The activity editor's save: a new ImageKey (or none) and the stored icon."""
        for activity in self.config["activityList"]["Activities"]:
            if str(activity.get("Id-")) == str(activity_id):
                if name is None:
                    activity.pop("ImageKey", None)
                else:
                    activity["ImageKey"] = f"Activity/{name}.png"
        await self.store_images({name: image} if name and image is not None else {}, config=True)

    def push_ha_state(self, states: list, *, stale: bool = False) -> None:
        """What a Home Assistant push to POST /api/ha-state leaves on the hub."""
        self.ha_states = copy.deepcopy(states)
        self.ha_version += 1
        self.ha_stale = stale

    async def drop_connections(self) -> None:
        for conn in self.live:
            await conn.close(1011)

    async def stop_tasks(self) -> None:
        for task in list(self._tasks):
            task.cancel()
        if self._tasks:
            await asyncio.gather(*self._tasks, return_exceptions=True)

    # -- default engine behaviour --------------------------------------------------

    async def _default(self, conn: FakeConn, frame: dict) -> None:
        cmd = frame["hbus"]["cmd"]
        params = frame["hbus"].get("params") or {}
        if cmd == "connect.statedigest?get":
            await conn.reply(frame, data=dict(self.state))
        elif cmd == "harmony.engine?startactivity":
            # Like the engine: the ACK first (accepted), then the switch shows in the state digests.
            activity = str(params.get("activityId"))
            await conn.reply(frame)
            if activity == "-1":
                if self.state["activityStatus"] != 0:
                    await self.notify_state(activityStatus=3)
                    await asyncio.sleep(self.switch_delay)
                    await self.notify_state(activityId="-1", activityStatus=0)
            else:
                await self.notify_state(activityId=activity, activityStatus=1)
                await asyncio.sleep(self.switch_delay)
                await self.notify_state(activityId=activity, activityStatus=2)
        elif cmd == "harmony.engine?holdaction":
            await conn.reply(frame)
        else:
            await conn.reply(frame, code=500, msg="Unknown command")

    # -- the two apps ---------------------------------------------------------------

    def hbus_app(self) -> Starlette:
        async def provision(request: Request) -> Response:
            self.provision_calls += 1
            if request.headers.get("origin") != HBUS_ORIGIN:
                return Response(status_code=403)
            body = await request.json()
            return JSONResponse({"id": body.get("id"), "code": 200, "msg": "OK",
                                 "data": {"activeRemoteId": int(self.hub_id)}})

        async def ws(websocket: WebSocket) -> None:
            info = {"origin": websocket.headers.get("origin"), "query": dict(websocket.query_params)}
            self.handshakes.append(info)
            if (self.reject_handshakes or info["origin"] != HBUS_ORIGIN
                    or info["query"].get("hubId") != self.hub_id
                    or info["query"].get("domain") != "svcs.myharmony.com"):
                await websocket.close(code=1008)
                return
            await websocket.accept()
            conn = FakeConn(self, websocket, len(self.connections))
            self.connections.append(conn)
            try:
                while True:
                    text = await websocket.receive_text()
                    frame = json.loads(text)
                    hbus = frame["hbus"]
                    self.received.append({"conn": conn.index, "cmd": hbus["cmd"], "id": hbus["id"],
                                          "params": hbus.get("params") or {}, "hubId": frame.get("hubId"),
                                          "at": asyncio.get_running_loop().time()})
                    self.received_event.set()
                    handler = self.handlers.get(hbus["cmd"], self._default)
                    task = asyncio.get_running_loop().create_task(handler(conn, frame))
                    self._tasks.add(task)
                    task.add_done_callback(self._tasks.discard)
            except (WebSocketDisconnect, RuntimeError):
                pass
            finally:
                conn.open = False

        return Starlette(routes=[Route("/", provision, methods=["POST"]), WebSocketRoute("/", ws)])

    def http_app(self) -> Starlette:
        async def activity_config(request: Request) -> Response:
            self.config_requests += 1
            header = request.headers.get("authorization")
            self.auth_headers_seen.append(header)
            if self.required_auth is not None:
                expected = "Basic " + base64.b64encode(":".join(self.required_auth).encode()).decode()
                if header != expected:
                    return JSONResponse({"ok": False}, status_code=401)
            if self.config_gate is not None:
                await self.config_gate.wait()
            if self.config_status != 200:
                return JSONResponse({"ok": False, "error": "resource unreadable"}, status_code=self.config_status)
            return JSONResponse(copy.deepcopy(self.config))

        def refused(request: Request) -> Response | None:
            header = request.headers.get("authorization")
            if self.required_auth is not None:
                expected = "Basic " + base64.b64encode(":".join(self.required_auth).encode()).decode()
                if header != expected:
                    return JSONResponse({"ok": False}, status_code=401)
            return None

        async def version(request: Request) -> Response:
            self.version_requests += 1
            if not self.version_route:
                return Response("Not found\n", status_code=404, media_type="text/plain")
            if (answer := refused(request)) is not None:
                return answer
            features = ["activity-save", "device-commands", "remote-background"]
            if self.image_api:
                features.append("remote-images")
            return JSONResponse({"ok": True, "product": "melodious", "version": "test", "api": 1,
                                 "features": features})

        async def remote_image(request: Request) -> Response:
            name = request.query_params.get("name", "")
            self.image_requests.append(name)
            if not self.image_api:
                return Response("Not found\n", status_code=404, media_type="text/plain")
            if (answer := refused(request)) is not None:
                return answer
            if self.image_gate is not None:
                await self.image_gate.wait()
            if self.image_delay:
                await asyncio.sleep(self.image_delay)
            if not _IMAGE_NAME_RE.fullmatch(name):
                return Response("Give a picture name: letters, digits, _ and -.\n", status_code=400,
                                media_type="text/plain")
            if name in self.image_answers:
                status, content_type, body = self.image_answers[name]
                return Response(body, status_code=status, headers={"Content-Type": content_type})
            data = self.images.get(name)
            if data is None:
                return Response("That picture isn't saved on this hub.\n", status_code=404, media_type="text/plain")
            return Response(data, media_type="image/png", headers={"Cache-Control": "private, max-age=86400"})

        async def ha_state(request: Request) -> Response:
            since = request.query_params.get("since")
            self.ha_requests.append(since)
            if not self.ha_api:
                return Response("Not found\n", status_code=404, media_type="text/plain")
            if (answer := refused(request)) is not None:
                return answer
            if self.ha_answer is not None:
                status, content_type, body = self.ha_answer
                return Response(body, status_code=status, headers={"Content-Type": content_type})
            unchanged = since is not None and since.isdigit() and int(since) == self.ha_version and not self.ha_stale
            return JSONResponse({"ok": True, "code": 304 if unchanged else 200, "version": self.ha_version,
                                 "changed": not unchanged, "stale": self.ha_stale,
                                 "states": copy.deepcopy(self.ha_states)})

        return Starlette(routes=[Route("/api/activity-config", activity_config), Route("/api/version", version),
                                 Route("/api/remote-images/image", remote_image), Route("/api/ha-state", ha_state)])
