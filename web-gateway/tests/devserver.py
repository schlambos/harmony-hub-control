"""Development server: the gateway with its browser UI against the local fake hub.

For browser tests, screenshots and trying the UI. Never contacts a real
hub: the fake hub (fakehub.py) listens on 127.0.0.1 only.

    python tests/devserver.py --port 8090 --control-port 8091 \
        [--config ../tools/webui-sim/fixtures/activity-config.json]

The gateway uses its production timings and limits. The control API (on
--control-port, development only, never part of the gateway) drives the
fake hub the way a physical remote or another app would:

    GET  /control/frames            what the fake hub received (cmd, params, atMs: its loop clock)
    GET  /control/stats             config fetches, hub connections, frames
    POST /control/state             {"activityId", "activityStatus"[, "configVersion"]}: a hub notification
    POST /control/config            {"config": {...}} or {"fixture": "path"}: replace the hub's setup and
                                    move configVersion (the gateway then reloads it)
    POST /control/delay             {"cmd": "harmony.engine?holdaction", "ms": 2000}: delay the engine's replies
    POST /control/silence           {"cmd": "...", "on": true}: never answer that command
    POST /control/drop              drop the gateway's hub connection
    POST /control/config-gate       {"hold": bool, "status": n}: hold the hub's configuration answers back until
                                    released (a gateway that is still loading it), and/or answer them with that
                                    HTTP status (a load error); {} or "reset" puts both back
    POST /control/restart-gateway   stop and start the gateway process state (a gateway restart)
    POST /control/gateway-down      {"down": true}: stop the gateway (the page can't reach it); false: start it again
    POST /control/engine            {"cmd": "harmony.engine?holdaction", "code": 403, "msg": "...", "data": {...}}:
                                    the engine answers that command so (null code: normally again)
    POST /control/reset             clear frames, delays, silences and engine answers
    POST /control/ha-state          Home Assistant's push to the hub: {"states": [...], "stale": bool}, and
                                    {"api": bool}: false is an older hub without /api/ha-state; true again
                                    is an updated hub, so its connection restarts
    POST /control/images            activity icons on the fake hub (upstream PR #237 contract):
                                    {"icon": {"activityId", "name" or null, "rgb", "size"}}  the editor's save
                                    {"store": {"<name>": {"rgb", "size"}}}  an image sync (contentVersion only)
                                    {"api": bool, "versionRoute": bool, "delayMs": n, "auth": [user, pw] or null,
                                     "httpDown": bool, "answers": {"<name>": {"status", "contentType", "body",
                                     "repeat"}}, "reset": true}
"""

import argparse
import asyncio
import json
import signal
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from starlette.applications import Starlette  # noqa: E402
from starlette.requests import Request  # noqa: E402
from starlette.responses import JSONResponse  # noqa: E402
from starlette.routing import Route  # noqa: E402

from fakehub import FakeHub, make_png  # noqa: E402
from helpers import serve  # noqa: E402
from melodious_gateway.app import create_app  # noqa: E402
from melodious_gateway.config import Settings  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
SIM_FIXTURE = REPO / "tools" / "webui-sim" / "fixtures" / "activity-config.json"


class Dev:
    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        config = json.loads(Path(args.config).read_text(encoding="utf-8"))
        self.hub = FakeHub(config=config)
        self.hub.state.update(activityId="-1", activityStatus=0)
        self.delays: dict[str, float] = {}
        self.silenced: set[str] = set()
        self.answers: dict[str, tuple[int, str, object]] = {}
        self.gateway_down = False
        self.gateway_server = None
        self.gateway_app = None
        self.http_server = None
        self.settings: Settings | None = None

    async def handler(self, conn, frame) -> None:
        cmd = frame["hbus"]["cmd"]
        if cmd in self.silenced:
            return
        delay = self.delays.get(cmd)
        if delay:
            await asyncio.sleep(delay)
        if cmd in self.answers:
            code, msg, data = self.answers[cmd]
            await conn.reply(frame, code=code, msg=msg, data=data)
            return
        await self.hub._default(conn, frame)

    def install_handlers(self) -> None:
        for cmd in ("connect.statedigest?get", "harmony.engine?startactivity", "harmony.engine?holdaction"):
            self.hub.handlers[cmd] = self.handler

    async def start_gateway(self) -> None:
        app = create_app(self.settings)
        self.gateway_app = app
        self.gateway_server = await serve(app, lifespan="on", ws_max_size=self.settings.limits.browser_message_max_bytes,
                                          port=self.args.port)

    async def control_app(self) -> Starlette:
        hub = self.hub

        async def frames(request: Request) -> JSONResponse:
            return JSONResponse([{"cmd": f["cmd"], "params": f["params"], "conn": f["conn"],
                                 "atMs": round(f["at"] * 1000, 1)} for f in hub.received])

        async def stats(request: Request) -> JSONResponse:
            gateway = getattr(self.gateway_app.state, "gateway", None)
            return JSONResponse({"configRequests": hub.config_requests, "hubConnections": len(hub.connections),
                                 "frames": len(hub.received), "state": hub.state,
                                 "imageRequests": hub.image_requests, "versionRequests": hub.version_requests,
                                 "gatewayImages": gateway.images.snapshot() if gateway else None})

        async def images(request: Request) -> JSONResponse:
            body = await request.json()
            if body.get("reset"):
                hub.images.clear()
                hub.image_answers.clear()
                hub.image_requests.clear()
                hub.version_requests = 0
                hub.image_api = hub.version_route = True
                hub.image_delay = 0.0
                hub.required_auth = None
                await self.set_http_down(False)
            for key, attr in (("api", "image_api"), ("versionRoute", "version_route")):
                if key in body:
                    setattr(hub, attr, bool(body[key]))
            if "delayMs" in body:
                hub.image_delay = float(body["delayMs"]) / 1000
            if "auth" in body:
                hub.required_auth = tuple(body["auth"]) if body["auth"] else None
            if "httpDown" in body:
                await self.set_http_down(bool(body["httpDown"]))
            for name, answer in (body.get("answers") or {}).items():
                if answer is None:
                    hub.image_answers.pop(name, None)
                else:
                    raw = answer.get("body", "")
                    data = raw.encode() * int(answer.get("repeat", 1)) if isinstance(raw, str) else bytes(raw)
                    hub.image_answers[name] = (int(answer.get("status", 200)), answer.get("contentType", "image/png"),
                                               data)
            if "store" in body:
                await hub.store_images({name: make_png(*spec.get("size", (70, 70)), tuple(spec.get("rgb", (200, 60, 40))))
                                        for name, spec in body["store"].items()})
            if "icon" in body:
                icon = body["icon"]
                name = icon.get("name")
                data = make_png(*icon.get("size", (70, 70)), tuple(icon.get("rgb", (200, 60, 40)))) if name else None
                await hub.set_activity_icon(str(icon["activityId"]), name, data)
            return JSONResponse({"ok": True, "state": hub.state})

        async def state(request: Request) -> JSONResponse:
            body = await request.json()
            changes = {k: body[k] for k in ("activityId", "activityStatus", "configVersion") if k in body}
            await hub.notify_state(**changes)
            return JSONResponse({"ok": True, "state": hub.state})

        async def config(request: Request) -> JSONResponse:
            body = await request.json()
            if "fixture" in body:
                hub.config = json.loads(Path(body["fixture"]).read_text(encoding="utf-8"))
            else:
                hub.config = body["config"]
            await hub.notify_state(configVersion=int(hub.state["configVersion"]) + 1)
            return JSONResponse({"ok": True, "configVersion": hub.state["configVersion"]})

        async def delay(request: Request) -> JSONResponse:
            body = await request.json()
            self.delays[body["cmd"]] = float(body.get("ms", 0)) / 1000
            return JSONResponse({"ok": True})

        async def silence(request: Request) -> JSONResponse:
            body = await request.json()
            (self.silenced.add if body.get("on", True) else self.silenced.discard)(body["cmd"])
            return JSONResponse({"ok": True})

        async def engine(request: Request) -> JSONResponse:
            body = await request.json()
            if body.get("code") is None:
                self.answers.pop(body["cmd"], None)
            else:
                self.answers[body["cmd"]] = (int(body["code"]), str(body.get("msg", "")), body.get("data"))
            return JSONResponse({"ok": True})

        async def drop(request: Request) -> JSONResponse:
            await hub.drop_connections()
            return JSONResponse({"ok": True})

        async def config_gate(request: Request) -> JSONResponse:
            body = await request.json()
            if "hold" in body:
                if body["hold"] and hub.config_gate is None:
                    hub.config_gate = asyncio.Event()
                elif not body["hold"] and hub.config_gate is not None:
                    gate, hub.config_gate = hub.config_gate, None
                    gate.set()
            if "status" in body:
                hub.config_status = int(body["status"])
            return JSONResponse({"ok": True, "held": hub.config_gate is not None, "status": hub.config_status})

        async def restart(request: Request) -> JSONResponse:
            await self.gateway_server.stop()
            await self.start_gateway()
            return JSONResponse({"ok": True})

        async def gateway_down(request: Request) -> JSONResponse:
            down = bool((await request.json()).get("down"))
            if down and not self.gateway_down:
                await self.gateway_server.stop()
            elif not down and self.gateway_down:
                await self.start_gateway()
            self.gateway_down = down
            return JSONResponse({"ok": True})

        async def ha_state(request: Request) -> JSONResponse:
            body = await request.json()
            if "api" in body:
                updated = bool(body["api"]) and not hub.ha_api
                hub.ha_api = bool(body["api"])
                if updated:
                    await hub.drop_connections()
            if "states" in body:
                hub.push_ha_state(body["states"], stale=bool(body.get("stale")))
            return JSONResponse({"ok": True, "version": hub.ha_version, "reads": len(hub.ha_requests)})

        async def reset(request: Request) -> JSONResponse:
            hub.received.clear()
            if not hub.ha_api:
                await hub.drop_connections()  # an updated hub: asked about live state again
            hub.ha_api, hub.ha_states, hub.ha_stale = True, [], False
            if hub.config_gate is not None:
                gate, hub.config_gate = hub.config_gate, None
                gate.set()
            hub.config_status = 200
            self.delays.clear()
            self.silenced.clear()
            self.answers.clear()
            return JSONResponse({"ok": True})

        return Starlette(routes=[
            Route("/control/frames", frames),
            Route("/control/stats", stats),
            Route("/control/state", state, methods=["POST"]),
            Route("/control/config", config, methods=["POST"]),
            Route("/control/delay", delay, methods=["POST"]),
            Route("/control/silence", silence, methods=["POST"]),
            Route("/control/drop", drop, methods=["POST"]),
            Route("/control/config-gate", config_gate, methods=["POST"]),
            Route("/control/restart-gateway", restart, methods=["POST"]),
            Route("/control/gateway-down", gateway_down, methods=["POST"]),
            Route("/control/reset", reset, methods=["POST"]),
            Route("/control/ha-state", ha_state, methods=["POST"]),
            Route("/control/images", images, methods=["POST"]),
            Route("/control/engine", engine, methods=["POST"]),
        ])

    async def set_http_down(self, down: bool) -> None:
        """Stop or start the fake hub's web API on its port (an unreachable hub web server)."""
        if down and self.http_server is not None:
            await self.http_server.stop()
            self.http_server = None
        elif not down and self.http_server is None:
            self.http_server = await serve(self.hub.http_app(), port=self.settings.hub_http_port)

    async def run(self) -> None:
        self.install_handlers()
        hbus = await serve(self.hub.hbus_app())
        http = self.http_server = await serve(self.hub.http_app())
        self.settings = Settings(hub_host="127.0.0.1", hub_http_port=http.port, hub_hbus_port=hbus.port, hub_id="4242",
                                 listen_port=self.args.port)
        await self.start_gateway()
        control = await serve(await self.control_app(), port=self.args.control_port)
        print(f"gateway http://127.0.0.1:{self.args.port}/  control http://127.0.0.1:{control.port}/control/stats",
              flush=True)
        stop = asyncio.Event()
        loop = asyncio.get_running_loop()
        for sig in (signal.SIGINT, signal.SIGTERM):
            loop.add_signal_handler(sig, stop.set)
        await stop.wait()
        await self.gateway_server.stop()
        await control.stop()
        await self.hub.stop_tasks()
        await hbus.stop()
        await self.set_http_down(True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, default=8090)
    parser.add_argument("--control-port", type=int, default=8091)
    parser.add_argument("--config", default=str(SIM_FIXTURE))
    asyncio.run(Dev(parser.parse_args()).run())


if __name__ == "__main__":
    main()
