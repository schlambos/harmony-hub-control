"""The plain-HTTP calls the gateway makes to the hub. There is no general proxy.

- ``GET /api/activity-config`` on codex_webui (port 8080): the activity,
  map, function and device resources (docs/API.md "Activities").
- ``GET /api/version`` on codex_webui: its ``features`` list says whether
  the hub serves activity icons (``remote-images``).
- ``GET /api/remote-images/image?name=<name>`` on codex_webui: one stored
  activity icon (upstream PR #237, docs/REMOTE_IMAGES.md), for a name
  images.py has already checked against the catalog.
- ``GET /api/ha-state?since=<version>`` on codex_webui: the live Home
  Assistant device state the Melodious integration pushes to the hub
  (docs/API.md, docs/HOME_ASSISTANT.md), read-only, for ha_state.py.

The optional HTTP Basic credentials go only to these codex_webui calls on
the configured hub.
- ``POST /`` on the HBus port (8088) with ``setup.account?getProvisionInfo``,
  read-only, to learn the hub ID (``data.activeRemoteId``) when HUB_ID isn't
  set (Android HBusWebSocketClient.fetchHubId).
"""

import asyncio
import json
from typing import Any

import httpx

from .config import Settings


class HubHttpError(Exception):
    def __init__(self, code: str, message: str, status: int | None = None) -> None:
        super().__init__(message)
        self.code = code
        self.status = status


class HubHttp:
    def __init__(self, settings: Settings, transport: httpx.AsyncBaseTransport | None = None) -> None:
        self._settings = settings
        self._client = httpx.AsyncClient(
            timeout=settings.timing.http_timeout,
            follow_redirects=False,
            trust_env=False,
            transport=transport,
            headers={"User-Agent": "melodious-web-gateway"},
        )

    async def aclose(self) -> None:
        await self._client.aclose()

    async def fetch_activity_config(self) -> dict[str, Any]:
        url = f"{self._settings.hub_http_base}/api/activity-config"
        body, _ = await self._get_limited(url, auth=self._auth(), limit=self._settings.limits.config_max_bytes,
                                          too_large="config_too_large")
        try:
            payload = json.loads(body)
        except ValueError:
            raise HubHttpError("invalid_config", "the hub's activity configuration is not valid JSON") from None
        if not isinstance(payload, dict):
            raise HubHttpError("invalid_config", "the hub's activity configuration is not a JSON object")
        return payload

    async def fetch_features(self) -> list[str]:
        """The hub's feature list from /api/version. A hub without that route answers 404."""
        url = f"{self._settings.hub_http_base}/api/version"
        body, _ = await self._get_limited(url, auth=self._auth(), limit=64 * 1024,
                                          timeout=self._settings.timing.image_timeout, too_large="invalid_version")
        try:
            payload = json.loads(body)
        except ValueError:
            raise HubHttpError("invalid_version", "the hub's version answer is not JSON") from None
        features = payload.get("features") if isinstance(payload, dict) else None
        if not isinstance(features, list):
            raise HubHttpError("invalid_version", "the hub's version answer has no feature list")
        return [f for f in features if isinstance(f, str)]

    async def fetch_remote_image(self, name: str) -> tuple[bytes, str]:
        """One stored remote image: (bytes, content type). ``name`` must already be validated."""
        url = f"{self._settings.hub_http_base}/api/remote-images/image?name={name}"
        return await self._get_limited(url, auth=self._auth(), limit=self._settings.limits.image_max_bytes,
                                       timeout=self._settings.timing.image_timeout, too_large="image_too_large")

    async def fetch_ha_state(self, since: int | None) -> dict[str, Any]:
        """The hub's Home Assistant state envelope. A hub without that route answers 404."""
        query = f"?since={since}" if since is not None and since > 0 else ""
        url = f"{self._settings.hub_http_base}/api/ha-state{query}"
        body, _ = await self._get_limited(url, auth=self._auth(), limit=self._settings.limits.ha_state_max_bytes,
                                          timeout=self._settings.timing.ha_state_timeout, too_large="invalid_ha_state")
        try:
            payload = json.loads(body)
        except ValueError:
            raise HubHttpError("invalid_ha_state", "the hub's Home Assistant state is not JSON") from None
        if not isinstance(payload, dict) or not isinstance(payload.get("states"), list):
            raise HubHttpError("invalid_ha_state", "the hub's Home Assistant state has no states list")
        return payload

    def _auth(self) -> httpx.Auth | None:
        auth = self._settings.basic_auth
        return httpx.BasicAuth(*auth) if auth else None

    async def fetch_hub_id(self) -> str:
        url = f"{self._settings.hub_hbus_http_base}/"
        body = {"id": 1, "cmd": "setup.account?getProvisionInfo", "params": {}}
        try:
            response = await self._client.post(url, json=body, headers={"Origin": self._settings.hbus_origin})
        except httpx.HTTPError as error:
            raise HubHttpError("unreachable", f"cannot reach the hub ({error.__class__.__name__})") from None
        if response.status_code != 200:
            raise HubHttpError("provision_failed", f"hub ID lookup answered HTTP {response.status_code}",
                               response.status_code)
        try:
            payload = response.json()
        except ValueError:
            raise HubHttpError("provision_failed", "hub ID lookup answered no JSON") from None
        data = payload.get("data") if isinstance(payload, dict) else None
        value = data.get("activeRemoteId") if isinstance(data, dict) else None
        hub_id = str(value).strip() if value is not None else ""
        if not hub_id.isdigit():
            raise HubHttpError("provision_failed", "the hub did not report a numeric hub ID")
        return hub_id

    async def _get_limited(self, url: str, auth: httpx.Auth | None, *, limit: int, too_large: str,
                           timeout: float | None = None) -> tuple[bytes, str]:
        """A GET whose body may not exceed ``limit``, counted while it arrives.

        Redirects are not followed (one is an error), so nothing but the
        configured hub is ever asked, with or without the credentials.
        ``timeout`` bounds the whole exchange, not each read.
        """
        try:
            async with asyncio.timeout(timeout):
                async with self._client.stream("GET", url, auth=auth) as response:
                    if response.status_code == 401:
                        raise HubHttpError("hub_auth_failed", "the hub refused the configured sign-in", 401)
                    if response.status_code != 200:
                        raise HubHttpError("hub_http_error", f"the hub answered HTTP {response.status_code}",
                                           response.status_code)
                    declared = response.headers.get("content-length")
                    if declared and declared.isdigit() and int(declared) > limit:
                        raise HubHttpError(too_large, "the hub's answer is too large")
                    chunks: list[bytes] = []
                    size = 0
                    async for chunk in response.aiter_bytes():
                        size += len(chunk)
                        if size > limit:
                            raise HubHttpError(too_large, "the hub's answer is too large")
                        chunks.append(chunk)
                    return b"".join(chunks), response.headers.get("content-type", "")
        except TimeoutError:
            raise HubHttpError("unreachable", "the hub's web API did not answer in time") from None
        except httpx.HTTPError as error:
            raise HubHttpError("unreachable", f"cannot reach the hub's web API ({error.__class__.__name__})") from None
