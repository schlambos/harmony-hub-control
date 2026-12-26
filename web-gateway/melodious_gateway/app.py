"""HTTP and WebSocket endpoints.

GET /healthz      the process is alive (always 200)
GET /readyz       200 when the hub connection is up and the configuration is loaded, else 503
GET /api/state    gateway (with light counters), hub, activity and configuration state
GET /api/catalog  the minimal activity/device model (503 until loaded)
WS  /ws           the browser channel (ARCHITECTURE.md, "Browser contract")
GET /activity-images/<version>/<name>.png
                  an activity's own icon from the hub (images.py): only names in the
                  current catalog, only the current version; never a path or URL of the hub
GET /             the browser UI (webui.py), and one route per file it serves

There is no proxy route to the hub and no login page. Hosts and WebSocket
Origins are checked (security.py); X-Forwarded-* headers are ignored.
"""

import asyncio
import contextlib
import json
import logging
from collections.abc import AsyncIterator, Callable
from contextlib import asynccontextmanager

from fastapi import FastAPI, Request, WebSocket
from fastapi.responses import JSONResponse, PlainTextResponse, Response
from starlette.exceptions import HTTPException as StarletteHTTPException
from starlette.types import ASGIApp, Receive, Scope, Send
from starlette.websockets import WebSocketDisconnect, WebSocketState

from .config import Settings
from .protocol import INLINE_OPS, BadMessage, ack, nack, parse_message
from .security import OriginPolicy, split_host_header
from .images import NAME_RE, VERSION_RE, ImageUnavailable
from .service import ClientSession, Gateway, OpError
from .webui import Asset, content_security_policy, load_for_settings

log = logging.getLogger("melodious_gateway.app")

# Close codes sent to browsers.
CLOSE_POLICY = 1008  # Origin refused
CLOSE_TOO_BIG = 1009
CLOSE_GOING_AWAY = 1001  # gateway shutting down
CLOSE_TRY_LATER = 1013  # slow client or too many clients


class HostCheck:
    """Refuse requests for host names the gateway doesn't serve (DNS rebinding)."""

    def __init__(self, app: ASGIApp, policy: OriginPolicy) -> None:
        self.app = app
        self.policy = policy

    async def __call__(self, scope: Scope, receive: Receive, send: Send) -> None:
        if scope["type"] in {"http", "websocket"}:
            host = None
            for name, value in scope.get("headers", ()):
                if name == b"host":
                    host = value.decode("latin-1")
                    break
            if not self.policy.host_allowed(host):
                if scope["type"] == "http":
                    response = JSONResponse({"ok": False, "error": "host_not_allowed"}, status_code=421)
                    await response(scope, receive, send)
                else:
                    await send({"type": "websocket.close", "code": CLOSE_POLICY})
                return
        await self.app(scope, receive, send)


def create_app(settings: Settings, gateway_factory: Callable[[Settings], Gateway] | None = None) -> FastAPI:
    policy = OriginPolicy(settings)

    @asynccontextmanager
    async def lifespan(app: FastAPI) -> AsyncIterator[None]:
        gateway = (gateway_factory or Gateway)(settings)
        app.state.gateway = gateway
        await gateway.start()
        log.info("gateway started for %r", settings)
        try:
            yield
        finally:
            await gateway.close()
            log.info("gateway stopped")

    app = FastAPI(lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)
    app.add_middleware(HostCheck, policy=policy)
    headers = {"Cache-Control": "no-store"}

    @app.get("/healthz")
    async def healthz() -> JSONResponse:
        return JSONResponse({"ok": True}, headers=headers)

    @app.get("/readyz")
    async def readyz() -> JSONResponse:
        gateway: Gateway = app.state.gateway
        ready, reasons = gateway.readiness()
        return JSONResponse({"ready": ready, "notReady": reasons}, status_code=200 if ready else 503, headers=headers)

    @app.get("/api/state")
    async def api_state() -> JSONResponse:
        gateway: Gateway = app.state.gateway
        info = {**gateway.gateway_info(), "metrics": gateway.metrics_snapshot(), "images": gateway.images.snapshot(),
                "haState": gateway.ha_state.stats}
        return JSONResponse({"gateway": info, "state": gateway.state()}, headers=headers)

    @app.get("/api/catalog")
    async def api_catalog() -> JSONResponse:
        gateway: Gateway = app.state.gateway
        if gateway.catalog is None:
            return JSONResponse({"ok": False, "error": "config_unavailable"}, status_code=503, headers=headers)
        return JSONResponse(gateway.catalog.public, headers=headers)

    @app.api_route("/activity-images/{version}/{filename}", methods=["GET", "HEAD"], include_in_schema=False)
    async def activity_image(version: str, filename: str) -> Response:
        gateway: Gateway = app.state.gateway
        name = filename[:-4] if filename.endswith(".png") else ""
        refused = {"Cache-Control": "no-store", **_STATIC_HEADERS}
        if not VERSION_RE.fullmatch(version) or not NAME_RE.fullmatch(name):
            return PlainTextResponse("Not found", status_code=404, headers=refused)
        try:
            data = await gateway.images.get(version, name)
        except ImageUnavailable as error:
            # Every refusal is a plain 404: the page keeps the activity's symbol.
            return PlainTextResponse(f"No image ({error.code})", status_code=404, headers=refused)
        # The URL names one image generation, so the browser may keep it as long as it likes.
        return Response(data, media_type="image/png", headers={
            "Cache-Control": "private, max-age=31536000, immutable",
            "Content-Security-Policy": "default-src 'none'; sandbox",
            **_STATIC_HEADERS,
        })

    @app.exception_handler(StarletteHTTPException)
    async def http_error(request: Request, error: StarletteHTTPException) -> Response:
        # API paths answer JSON, everything else plain text; nothing is cached.
        if request.url.path.startswith("/api/") or request.url.path in {"/api", "/ws"}:
            code = "not_found" if error.status_code == 404 else "method_not_allowed" if error.status_code == 405 else "error"
            return JSONResponse({"ok": False, "error": code}, status_code=error.status_code, headers=headers)
        text = "Not found" if error.status_code == 404 else "Method not allowed" if error.status_code == 405 else "Error"
        return PlainTextResponse(text, status_code=error.status_code, headers={**headers, **_STATIC_HEADERS})

    _add_web_ui(app, settings)

    @app.websocket("/ws")
    async def ws_endpoint(websocket: WebSocket) -> None:
        gateway: Gateway = app.state.gateway
        if not policy.origin_allowed(websocket.headers.get("origin"), websocket.headers.get("host")):
            await websocket.close(code=CLOSE_POLICY)
            return
        try:
            session = gateway.open_session()
        except OpError:
            await websocket.close(code=CLOSE_TRY_LATER)
            return
        await websocket.accept()
        await _serve(websocket, gateway, session, settings.limits.browser_message_max_bytes)

    return app


_STATIC_HEADERS = {"X-Content-Type-Options": "nosniff", "Referrer-Policy": "no-referrer"}


def _ws_host(request: Request) -> str | None:
    """host[:port] of the request, rebuilt from the checked Host header, for the CSP."""
    parsed = split_host_header(request.headers.get("host"))
    if parsed is None:
        return None
    hostname, port = parsed
    host = f"[{hostname}]" if ":" in hostname else hostname
    return f"{host}:{port}" if port else host


def _add_web_ui(app: FastAPI, settings: Settings) -> None:
    """GET / and one explicit route per UI file (webui.py). Nothing else is served from disk."""
    assets, reason = load_for_settings(settings.web_ui, settings.web_ui_dir)
    app.state.web_ui = assets
    app.state.web_ui_reason = reason
    if assets is None:
        if settings.web_ui == "off":
            return

        @app.get("/")
        async def ui_unavailable() -> Response:
            return PlainTextResponse(f"The web UI is not available: {reason}", status_code=503,
                                     headers={"Cache-Control": "no-store", **_STATIC_HEADERS})
        return

    def serve(asset: Asset):
        async def endpoint(request: Request) -> Response:
            headers = {"Cache-Control": "no-cache", "ETag": asset.etag, **_STATIC_HEADERS}
            if asset.content_type.startswith("text/html"):
                headers["Content-Security-Policy"] = content_security_policy(_ws_host(request))
                headers["X-Frame-Options"] = "DENY"
            match = request.headers.get("if-none-match")
            if match and asset.etag in {tag.strip() for tag in match.split(",")}:
                return Response(status_code=304, headers=headers)
            return Response(asset.body, media_type=asset.content_type, headers=headers)
        return endpoint

    for path, asset in assets.items():
        endpoint = serve(asset)
        app.add_api_route(f"/{path}", endpoint, methods=["GET", "HEAD"], include_in_schema=False)
        if path == "index.html":
            app.add_api_route("/", endpoint, methods=["GET", "HEAD"], include_in_schema=False)


async def _serve(websocket: WebSocket, gateway: Gateway, session: ClientSession, max_bytes: int) -> None:
    loop = asyncio.get_running_loop()
    op_tasks: set[asyncio.Task] = set()
    close_code = CLOSE_GOING_AWAY

    async def writer() -> None:
        while True:
            event = await session.queue.get()
            await websocket.send_text(json.dumps(event, separators=(",", ":")))

    async def run_op(request_id: str, op: str, args: dict) -> None:
        try:
            result = await gateway.run_op(session, op, args)
            session.push(ack(request_id, result))
        except OpError as error:
            session.push(nack(request_id, error.as_dict()))
        except asyncio.CancelledError:
            raise
        except Exception:
            log.exception("operation %s failed", op)
            session.push(nack(request_id, {"code": "internal_error", "message": "the gateway hit an internal error"}))

    async def reader() -> str:
        nonlocal close_code
        while True:
            message = await websocket.receive()
            if message["type"] == "websocket.disconnect":
                return "client_gone"
            text = message.get("text")
            if text is None:
                session.push(nack(None, {"code": "bad_request", "message": "send JSON text frames"}))
                continue
            if len(text.encode("utf-8")) > max_bytes:
                close_code = CLOSE_TOO_BIG
                return "message_too_big"
            try:
                request_id, op, args = parse_message(text)
            except BadMessage as error:
                if session.take_token():
                    session.push(nack(error.request_id, {"code": error.code, "message": str(error)}))
                continue
            # A release must never be lost to a rate limit: it is exempt (and cheap).
            if op != "hold.release" and not session.take_token():
                gateway.metrics.count("ws.messagesRateLimited")
                session.push(nack(request_id, {"code": "rate_limited", "message": "too many messages; slow down",
                                               "scope": "messages"}))
                continue
            if op in INLINE_OPS:
                await run_op(request_id, op, args)
            else:
                task = loop.create_task(run_op(request_id, op, args), name=f"op-{op}")
                op_tasks.add(task)
                task.add_done_callback(op_tasks.discard)

    writer_task = loop.create_task(writer(), name=f"ws-writer-{session.id}")
    reader_task = loop.create_task(reader(), name=f"ws-reader-{session.id}")
    kill_task = loop.create_task(session.kill.wait(), name=f"ws-kill-{session.id}")
    reason = "client_gone"
    try:
        done, _ = await asyncio.wait({writer_task, reader_task, kill_task}, return_when=asyncio.FIRST_COMPLETED)
        if reader_task in done and not reader_task.cancelled() and reader_task.exception() is None:
            reason = reader_task.result()
        elif kill_task in done:
            reason = session.kill_reason or "closed"
            close_code = CLOSE_TRY_LATER if reason == "slow_client" else CLOSE_GOING_AWAY
    finally:
        for task in (writer_task, reader_task, kill_task):
            task.cancel()
        await asyncio.gather(writer_task, reader_task, kill_task, return_exceptions=True)
        await gateway.close_session(session, "client_gone" if reason in {"client_gone", "message_too_big"} else reason)
        for task in list(op_tasks):
            task.cancel()
        if op_tasks:
            await asyncio.gather(*op_tasks, return_exceptions=True)
        if websocket.application_state != WebSocketState.DISCONNECTED and reason != "client_gone":
            with contextlib.suppress(Exception, WebSocketDisconnect):
                await websocket.close(code=close_code)
