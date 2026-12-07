"""Activity icons for the web app: fetched from the hub once, checked, cached and shared.

The hub contract is upstream PR #237 (feat/remote-user-images, inspected at
1960b2b9f3a9e7a694299e965340c8b783657e1d; docs/REMOTE_IMAGES.md and
docs/API.md "Remote images" there). This module is written for the gateway
against that contract; no code of the PR is copied.

- An activity's own icon is its ``ImageKey`` ``Activity/<name>.png``, where
  ``<name>`` is 1 to 96 letters, digits, ``_`` and ``-``. ``<name>_small`` is
  the remote's 38x38 thumbnail, never an activity's icon.
- The hub serves a stored image at ``GET /api/remote-images/image?name=<name>``
  (``image/png``, ``404`` when it doesn't hold it) and lists ``remote-images``
  in ``GET /api/version`` ``features`` when it has that API.
- Stored images move the state digest's ``contentVersion``. A name never
  gets other content, but an image can appear under a name the hub didn't
  hold before (an image sync from Logitech).

Browsers ask the gateway, never the hub: ``/activity-images/<version>/<name>.png``
for a name in the current catalog. ``version`` names one generation of
images: it changes when ``contentVersion`` moves, on every new hub connection
(nothing learned from an earlier one is trusted) and with every gateway
start. A browser's cached copy therefore never outlives its content, and a
late answer for an old version can't stand for a newer one.

Requests for one image are joined into one fetch; downloads run one at a
time; the cache and the memory of missing images are bounded; a hub without
the API, a refused sign-in and an unreachable hub are told apart and each is
asked again only after a backoff. None of it touches the control path.
"""

import asyncio
import logging
import re
import time
import zlib
from collections import OrderedDict
from collections.abc import Callable, Iterable
from typing import Any

from .config import Settings
from .hubhttp import HubHttp, HubHttpError

log = logging.getLogger("melodious_gateway.images")

IMAGE_KEY_RE = re.compile(r"^Activity/([A-Za-z0-9_-]{1,96})\.png$")
NAME_RE = re.compile(r"^[A-Za-z0-9_-]{1,96}$")
VERSION_RE = re.compile(r"^[0-9a-z]{1,16}-[0-9]{1,12}$")
FEATURE = "remote-images"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"

# What the gateway knows about the hub's image API.
UNKNOWN = "unknown"  # not asked yet on this hub connection
SUPPORTED = "supported"
UNSUPPORTED = "unsupported"  # the hub has no image API (older software)
AUTH_FAILED = "auth_failed"  # the hub refused the configured sign-in
UNREACHABLE = "unreachable"  # the hub's web API didn't answer


class ImageUnavailable(Exception):
    """No image to serve. ``code`` says why; the browser shows the activity's symbol either way."""

    def __init__(self, code: str) -> None:
        super().__init__(code)
        self.code = code


def image_name(image_key: Any) -> str | None:
    """The stored name of an activity's own icon, from its ImageKey, or None."""
    if not isinstance(image_key, str):
        return None
    match = IMAGE_KEY_RE.fullmatch(image_key)
    if match is None or match.group(1).endswith("_small"):
        return None
    return match.group(1)


def check_png(data: bytes, max_side: int) -> tuple[int, int]:
    """(width, height) of a complete, well-formed PNG; ValueError otherwise.

    Every chunk's length and CRC is checked, IHDR must come first and IEND
    last with nothing after it, so an HTML page, a truncated download or a
    corrupt file is never served as an image.
    """
    if not data.startswith(PNG_SIGNATURE):
        raise ValueError("not a PNG")
    offset = len(PNG_SIGNATURE)
    size: tuple[int, int] | None = None
    while True:
        if offset + 12 > len(data):
            raise ValueError("truncated")
        length = int.from_bytes(data[offset:offset + 4], "big")
        kind = data[offset + 4:offset + 8]
        end = offset + 12 + length
        if length > 0x7FFFFFFF or end > len(data):
            raise ValueError("truncated chunk")
        body = data[offset + 8:offset + 8 + length]
        if zlib.crc32(kind + body) != int.from_bytes(data[end - 4:end], "big"):
            raise ValueError("bad chunk checksum")
        if size is None:
            if kind != b"IHDR" or length != 13:
                raise ValueError("IHDR is not first")
            width, height = int.from_bytes(body[0:4], "big"), int.from_bytes(body[4:8], "big")
            if not (1 <= width <= max_side and 1 <= height <= max_side):
                raise ValueError("unreasonable size")
            size = (width, height)
        if kind == b"IEND":
            if end != len(data):
                raise ValueError("data after IEND")
            return size
        offset = end


class ActivityImages:
    def __init__(self, settings: Settings, hub_http: HubHttp, *, started_at_ms: int,
                 on_change: Callable[[], None] = lambda: None) -> None:
        self._timing = settings.timing
        self._limits = settings.limits
        self._hub_http = hub_http
        self._on_change = on_change
        self._boot = _base36(started_at_ms)
        self._generation = 1
        self._key: tuple[int, int | None] | None = None  # (hub connection epoch, contentVersion)
        self._known: frozenset[str] = frozenset()
        self._cache: OrderedDict[str, bytes] = OrderedDict()
        self._cache_bytes = 0
        self._missing: OrderedDict[str, tuple[float, int]] = OrderedDict()  # name -> (ask again at, misses)
        self._inflight: dict[tuple[int, str], asyncio.Task] = {}
        self._downloads = asyncio.Semaphore(max(1, self._limits.image_downloads))
        self._support = UNKNOWN
        self._support_failures = 0
        self._support_retry_at = 0.0
        self._support_task: asyncio.Task | None = None
        self._recheck: asyncio.TimerHandle | None = None
        self.stats = {
            "requests": 0,  # browser requests for an image
            "served": 0,
            "cacheHits": 0,
            "joined": 0,  # requests that waited for a fetch already running
            "upstreamFetches": 0,  # image requests sent to the hub
            "featureChecks": 0,  # /api/version requests sent to the hub
            "missing": 0,  # hub answered 404 for an image
            "invalid": 0,  # hub answered something that isn't an acceptable PNG
            "refused": 0,  # requests answered without an image, for any reason
            "generations": 1,
        }

    # -- what browsers see --------------------------------------------------------

    @property
    def version(self) -> str:
        return f"{self._boot}-{self._generation}"

    def public(self) -> dict:
        """For the state snapshot: the URL version, and whether icons can be expected at all."""
        return {"version": self.version, "status": self._support}

    def url_path(self, name: str) -> str:
        return f"/activity-images/{self.version}/{name}.png"

    # -- inputs from the gateway ------------------------------------------------------

    def set_known(self, names: Iterable[str]) -> None:
        """The icon names of the current catalog; nothing else is fetched or served."""
        self._known = frozenset(n for n in names if NAME_RE.fullmatch(n))
        for name in [n for n in self._cache if n not in self._known]:
            self._cache_bytes -= len(self._cache.pop(name))
        for name in [n for n in self._missing if n not in self._known]:
            del self._missing[name]

    def observe(self, epoch: int, content_version: int | None) -> bool:
        """A state digest from hub connection ``epoch``. True when the image generation moved."""
        if self._key is not None and self._key[0] == epoch and (content_version is None or self._key[1] is None):
            # A partial digest (no contentVersion), or the first contentVersion of this
            # connection: nothing moved since the generation this connection began.
            if content_version is not None:
                self._key = (epoch, content_version)
            return False
        key = (epoch, content_version)
        if key == self._key:
            return False
        first = self._key is None
        new_connection = not first and self._key[0] != epoch
        self._key = key
        if first:
            return False  # the gateway's own start already began a generation
        self._new_generation(reset_support=new_connection)
        return True

    def _new_generation(self, *, reset_support: bool) -> None:
        self._generation += 1
        self.stats["generations"] += 1
        self._cache.clear()
        self._cache_bytes = 0
        self._missing.clear()
        # Fetches still running belong to the old generation: their result is
        # handed to whoever asked for it then, and not kept.
        self._inflight = {k: t for k, t in self._inflight.items() if k[0] == self._generation}
        if reset_support and self._support != UNKNOWN:
            # The hub may have been updated; ask it again on the next request.
            if self._recheck is not None:
                self._recheck.cancel()
                self._recheck = None
            self._support = UNKNOWN
            self._support_failures = 0
            self._support_retry_at = 0.0

    # -- serving -------------------------------------------------------------------

    async def get(self, version: str, name: str) -> bytes:
        self.stats["requests"] += 1
        try:
            data = await self._get(version, name)
        except ImageUnavailable:
            self.stats["refused"] += 1
            raise
        self.stats["served"] += 1
        return data

    async def _get(self, version: str, name: str) -> bytes:
        if version != self.version:
            raise ImageUnavailable("stale_version")
        if name not in self._known:
            raise ImageUnavailable("not_listed")
        cached = self._cache.get(name)
        if cached is not None:
            self._cache.move_to_end(name)
            self.stats["cacheHits"] += 1
            return cached
        missing = self._missing.get(name)
        if missing is not None and time.monotonic() < missing[0]:
            raise ImageUnavailable("missing")
        await self._check_support()
        key = (self._generation, name)
        task = self._inflight.get(key)
        if task is None:
            task = asyncio.get_running_loop().create_task(self._fetch(self._generation, name),
                                                          name=f"activity-image-{name}")
            self._inflight[key] = task
            task.add_done_callback(lambda t, k=key: self._fetched(k, t))
        else:
            self.stats["joined"] += 1
        # One browser leaving doesn't cancel the fetch the others wait for.
        return await asyncio.shield(task)

    def _fetched(self, key: tuple[int, str], task: asyncio.Task) -> None:
        if self._inflight.get(key) is task:
            del self._inflight[key]
        if not task.cancelled():
            task.exception()  # retrieved: a refusal is the waiters' to report

    async def _fetch(self, generation: int, name: str) -> bytes:
        async with self._downloads:
            if generation != self._generation:
                raise ImageUnavailable("stale_version")
            self.stats["upstreamFetches"] += 1
            try:
                data, content_type = await self._hub_http.fetch_remote_image(name)
            except HubHttpError as error:
                if error.status == 404:
                    self.stats["missing"] += 1
                    if generation == self._generation:
                        self._remember_missing(name)
                    raise ImageUnavailable("missing") from None
                if error.code == "hub_auth_failed":
                    self._support_failed(AUTH_FAILED)
                    raise ImageUnavailable(AUTH_FAILED) from None
                if error.code == "unreachable":
                    self._support_failed(UNREACHABLE)
                    raise ImageUnavailable(UNREACHABLE) from None
                self.stats["invalid"] += 1
                if generation == self._generation:
                    self._remember_missing(name)
                raise ImageUnavailable("invalid") from None
            media_type = content_type.split(";", 1)[0].strip().lower()
            try:
                if media_type != "image/png":
                    raise ValueError(f"content type {media_type or 'none'}")
                check_png(data, self._limits.image_max_side)
            except ValueError as error:
                log.info("activity image %s refused: %s", name, error)
                self.stats["invalid"] += 1
                if generation == self._generation:
                    self._remember_missing(name)
                raise ImageUnavailable("invalid") from None
            if generation == self._generation and name in self._known:
                self._store(name, data)
            return data

    def _store(self, name: str, data: bytes) -> None:
        if len(data) > self._limits.image_cache_bytes:
            return
        self._missing.pop(name, None)
        old = self._cache.pop(name, None)
        if old is not None:
            self._cache_bytes -= len(old)
        self._cache[name] = data
        self._cache_bytes += len(data)
        while len(self._cache) > self._limits.image_cache_entries or self._cache_bytes > self._limits.image_cache_bytes:
            _, dropped = self._cache.popitem(last=False)
            self._cache_bytes -= len(dropped)

    def _remember_missing(self, name: str) -> None:
        _, misses = self._missing.pop(name, (0.0, 0))
        misses += 1
        wait = min(self._timing.image_missing_retry_max,
                   self._timing.image_missing_retry_min * (2 ** min(misses - 1, 16)))
        self._missing[name] = (time.monotonic() + wait, misses)
        while len(self._missing) > self._limits.image_missing_entries:
            self._missing.popitem(last=False)

    # -- does this hub serve images? -------------------------------------------------

    async def _check_support(self) -> None:
        if self._support == SUPPORTED:
            return
        if self._support != UNKNOWN and time.monotonic() < self._support_retry_at:
            raise ImageUnavailable(self._support)
        if self._support_task is None or self._support_task.done():
            self._support_task = asyncio.get_running_loop().create_task(self._ask_support(self._generation),
                                                                        name="activity-image-support")
        await asyncio.shield(self._support_task)
        if self._support != SUPPORTED:
            raise ImageUnavailable(self._support)

    async def _ask_support(self, generation: int) -> None:
        self.stats["featureChecks"] += 1
        try:
            features = await self._hub_http.fetch_features()
        except HubHttpError as error:
            if generation != self._generation and self._support == UNKNOWN:
                return
            if error.status == 404:
                self._set_support(UNSUPPORTED, self._timing.image_unsupported_retry)
            elif error.code == "hub_auth_failed":
                self._support_failed(AUTH_FAILED)
            elif error.code == "unreachable":
                self._support_failed(UNREACHABLE)
            else:  # an answer that isn't the documented one: treat the API as absent for a while
                self._set_support(UNSUPPORTED, self._timing.image_unsupported_retry)
            return
        if FEATURE in features:
            self._support_failures = 0
            self._set_support(SUPPORTED, 0.0)
        else:
            self._set_support(UNSUPPORTED, self._timing.image_unsupported_retry)

    def _support_failed(self, status: str) -> None:
        self._support_failures += 1
        wait = min(self._timing.image_error_retry_max,
                   self._timing.image_error_retry_min * (2 ** min(self._support_failures - 1, 16)))
        self._set_support(status, wait)

    def _set_support(self, status: str, retry_after: float) -> None:
        self._support_retry_at = time.monotonic() + retry_after
        if self._recheck is not None:
            self._recheck.cancel()
            self._recheck = None
        if status != SUPPORTED and self._known:
            # Browsers don't ask while the status says no images; the gateway
            # asks the hub again itself, once per backoff step.
            self._recheck = asyncio.get_running_loop().call_later(retry_after, self._recheck_support)
        if status != self._support:
            log.info("activity images: %s", status)
            self._support = status
            self._on_change()

    def _recheck_support(self) -> None:
        self._recheck = None
        if self._support_task is None or self._support_task.done():
            self._support_task = asyncio.get_running_loop().create_task(self._ask_support(self._generation),
                                                                        name="activity-image-support")

    def close(self) -> None:
        if self._recheck is not None:
            self._recheck.cancel()
            self._recheck = None
        for task in [*self._inflight.values(), self._support_task]:
            if task is not None and not task.done():
                task.cancel()

    # -- inspection ---------------------------------------------------------------------

    def snapshot(self) -> dict:
        return {**self.stats, "version": self.version, "status": self._support, "cached": len(self._cache),
                "cachedBytes": self._cache_bytes, "missingRemembered": len(self._missing),
                "downloadsRunning": sum(1 for t in self._inflight.values() if not t.done())}


def _base36(value: int) -> str:
    digits = "0123456789abcdefghijklmnopqrstuvwxyz"
    value = abs(int(value))
    out = ""
    while True:
        value, rest = divmod(value, 36)
        out = digits[rest] + out
        if not value:
            return out[-16:]
