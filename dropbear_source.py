#!/usr/bin/env python3
"""Get the hub's Dropbear binary, in memory, only when it is needed.

Dropbear is the SSH server the hub runs. The Windows downloads no longer
carry it: Microsoft Defender and other antivirus products quarantine the
MIPS build inside the installer, which stops people installing Melodious.
The binary only ever runs on the hub, so this module fetches it from the
release when a hub actually needs it, checks its SHA-256 against the value
pinned in this file, and hands the bytes to the caller. Nothing is written
to this computer's disk.

Rules:
  - the release must be this repository's (repo id 1313194597);
  - the asset is named ``dropbearmulti``;
  - the SHA-256 must be ``DROPBEAR_SHA256`` below, or nothing is used;
  - a local file (--dropbearmulti / -DropbearMulti) is the offline fallback
    and is checked against the same SHA-256.

See docs/ANTIVIRUS.md.
"""

from __future__ import annotations

import hashlib
import json
import pathlib
import re
import urllib.error
import urllib.parse
import urllib.request

DROPBEAR_ASSET = "dropbearmulti"
DROPBEAR_SHA256 = "3403183654a48993dcf66d7180954c88664b7044747276b617640aebe7a43ff2"
DROPBEAR_SIZE = 535652
# Bytes this build takes on the hub's jffs2 as dropbearmulti.codex-new, as
# install_webui.flash_estimate computes it. Pinned so the installer can plan
# capacity before (and without) downloading the bytes.
DROPBEAR_FLASH_BYTES = 317624

REPOSITORY_ID = 1313194597
REPOSITORY_NAMES = ("schlambos/harmony-hub-control", "schlambos/Melodious")
RELEASES_URL = f"https://api.github.com/repositories/{REPOSITORY_ID}/releases"
RELEASE_TAG_URL = f"https://api.github.com/repositories/{REPOSITORY_ID}/releases/tags/"
ALLOWED_HOSTS = frozenset(
    {"github.com", "api.github.com", "objects.githubusercontent.com", "raw.githubusercontent.com", "release-assets.githubusercontent.com"}
)
MAX_BYTES = 2 * 1024 * 1024

DOWNLOAD_FAILED = (
    "Couldn't download the Dropbear SSH server from the Melodious release. "
    "Check this computer's internet connection, then try again. "
    "You can also choose a local dropbearmulti file."
)
CHECKSUM_MISMATCH = (
    "The Dropbear SSH server that was downloaded is not the build Melodious ships "
    "(SHA-256 mismatch). Nothing was used. Download Melodious again, or choose a "
    "local dropbearmulti file."
)
MISSING_ASSET = (
    "The Melodious release has no Dropbear SSH server to download. Download "
    "Melodious again, or choose a local dropbearmulti file."
)
LOCAL_FAILED = (
    "Couldn't read that dropbearmulti file. Choose the file again, or let "
    "Melodious download the one it ships."
)


class DropbearSourceError(RuntimeError):
    """A plain, user-facing failure. The message is the whole explanation."""


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def verify(data: bytes) -> bytes:
    """Return data when it is the pinned build; refuse anything else."""
    if not data or sha256(data) != DROPBEAR_SHA256:
        raise DropbearSourceError(CHECKSUM_MISMATCH)
    return data


def load_local(path: str | pathlib.Path) -> bytes:
    try:
        data = pathlib.Path(path).expanduser().read_bytes()
    except OSError as exc:
        raise DropbearSourceError(f"{LOCAL_FAILED} ({exc})") from exc
    return verify(data)


def check_url(raw: str) -> str:
    """Only https links to this project's GitHub hosts, on the default port."""
    try:
        url = urllib.parse.urlsplit(str(raw))
    except ValueError as exc:
        raise DropbearSourceError(DOWNLOAD_FAILED) from exc
    if (
        url.scheme != "https"
        or url.hostname not in ALLOWED_HOSTS
        or url.port is not None
        or url.username
        or url.password
    ):
        raise DropbearSourceError(DOWNLOAD_FAILED)
    path = url.path.lower()
    if url.hostname == "github.com" and not any(
        path.startswith(f"/{name.lower()}/") for name in REPOSITORY_NAMES
    ):
        raise DropbearSourceError(DOWNLOAD_FAILED)
    if url.hostname == "api.github.com" and not (
        path.startswith(f"/repositories/{REPOSITORY_ID}/")
        or any(path.startswith(f"/repos/{name.lower()}/") for name in REPOSITORY_NAMES)
    ):
        raise DropbearSourceError(DOWNLOAD_FAILED)
    return urllib.parse.urlunsplit(url)


def _read(url: str, opener, timeout: int) -> bytes:
    """Fetch one allowlisted URL, checking every redirect the opener lands on."""
    try:
        data, final_url = opener(check_url(url), timeout)
    except DropbearSourceError:
        raise
    except Exception as exc:  # network errors, HTTP errors, timeouts, redirects
        raise DropbearSourceError(f"{DOWNLOAD_FAILED} ({exc})") from exc
    if final_url:
        check_url(final_url)
    if len(data) > MAX_BYTES:
        raise DropbearSourceError(DOWNLOAD_FAILED)
    return data


def _opener(url: str, timeout: int) -> tuple[bytes, str]:
    request = urllib.request.Request(url, headers={"User-Agent": "Melodious", "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(request, timeout=timeout) as response:
        return response.read(), response.geturl()


def release_json(tag: str, opener=None, timeout: int = 30) -> dict:
    opener = opener or _opener
    url = RELEASE_TAG_URL + urllib.parse.quote(tag, safe="") if tag else RELEASES_URL + "?per_page=20"
    payload = _read(url, opener, timeout)
    try:
        parsed = json.loads(payload.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise DropbearSourceError(DOWNLOAD_FAILED) from exc
    if isinstance(parsed, list):
        for release in parsed:
            if isinstance(release, dict) and asset_url(release):
                return release
        raise DropbearSourceError(MISSING_ASSET)
    if not isinstance(parsed, dict):
        raise DropbearSourceError(DOWNLOAD_FAILED)
    return parsed


def asset_url(release: dict) -> str:
    """The allowlisted browser_download_url of the release's dropbearmulti, or ""."""
    for asset in release.get("assets") or []:
        if not isinstance(asset, dict) or asset.get("name") != DROPBEAR_ASSET:
            continue
        raw = str(asset.get("browser_download_url") or "")
        try:
            return check_url(raw)
        except DropbearSourceError:
            continue
    return ""


def fetch(tag: str = "", opener=None, timeout: int = 60) -> bytes:
    """Download the pinned Dropbear from a release and return its bytes."""
    opener = opener or _opener
    release = release_json(tag, opener=opener, timeout=min(30, timeout))
    url = asset_url(release)
    if not url:
        raise DropbearSourceError(MISSING_ASSET)
    return verify(_read(url, opener, timeout))


def load(
    local_path: str | pathlib.Path | None = None,
    tag: str = "",
    bundled_path: str | pathlib.Path | None = None,
    opener=None,
    timeout: int = 60,
) -> tuple[bytes, str]:
    """The Dropbear bytes and where they came from.

    Order: the chosen local file, then a bundled file (a source checkout or
    CI), then the release. A hub that already has the build must never reach
    this call; callers check that first, so nothing is downloaded for it.
    """
    if local_path:
        return load_local(local_path), str(local_path)
    if bundled_path and pathlib.Path(bundled_path).is_file():
        return load_local(bundled_path), str(bundled_path)
    return fetch(tag, opener=opener, timeout=timeout), "release"


def tag_for_version(version: str, series: str = "hub") -> str:
    """``2.6.0-rc4`` -> ``v2.6.0-rc4``; a desktop app -> ``desktop-v2.6.0-rc4``."""
    version = str(version or "").strip()
    if not version:
        return ""
    if version.startswith(("v", "desktop-v")):
        return version
    return f"desktop-v{version}" if series == "desktop" else f"v{version}"


def version_from_installer(script_path: str | pathlib.Path) -> str:
    """The hub version from a ``melodious-hub-<version>`` folder, when there is one."""
    name = pathlib.Path(script_path).resolve().parent.name
    match = re.match(r"^melodious-hub-(\d+\.\d+\.\d+(?:-rc[1-9]\d*(?:\.\d+)?)?)$", name)
    return match.group(1) if match else ""
