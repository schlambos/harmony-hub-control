"""The browser UI: the original Melodious web app, served by the gateway.

The pages, styles, icons and views are the repository's own web app
(``tools/webui-sim/public/``, the same sources ``tools/package_harmony_shell.sh``
packages for the hub). They are served unchanged. A few modules are
replaced at their own paths by gateway versions from ``web-gateway/ui/``:
the transport (``js/api.js``), the shared state (``js/state.js``), the shell
(``js/app.js``) and the hold transport (``js/views/key-repeat.js``). Every
other module keeps importing them by their usual names, so no canonical file
is edited or copied with changes.

``web-gateway/ui/assets.json`` is the allowlist:

- ``canonical``: files served byte for byte from ``tools/webui-sim/public/``;
- ``overlay``: gateway files from ``web-gateway/ui/``, served at the same path;
- ``copies``: a canonical file served under a second name
  (``js/views/key-repeat.hub.js`` for the gateway's key-repeat module);
- ``notices``: licence files from the repository, served under ``licenses/``.

``index.html`` and the two app icons are derived from the canonical
``index.html`` by a fixed, line-based transform (``derive_index``) that
fails when a line it expects is missing, so a change to the canonical page
is noticed instead of passed through half-adapted. The module graph is
walked from ``js/app.js``: a module that is imported but not allowlisted, or
allowlisted but never imported, is an error. The page preloads the whole
graph (``modulepreload``), so a view change never waits for a script.

Nothing is cached in a way that could replay a command: the API answers
``no-store``; static files answer ``no-cache`` with an ETag, so a browser
revalidates them on each load and gets ``304`` while they are unchanged.

``python -m melodious_gateway.webui stage DIR`` writes the same files and a
``SHA256SUMS`` manifest into ``DIR`` (for an image without the repository);
``WEB_UI_DIR=DIR`` serves such a directory after checking every hash.
"""

import base64
import hashlib
import json
import logging
import re
import sys
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

log = logging.getLogger("melodious_gateway.webui")

GATEWAY_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = GATEWAY_DIR.parent
OVERLAY_DIR = GATEWAY_DIR / "ui"
CANONICAL_DIR = REPO_ROOT / "tools" / "webui-sim" / "public"
MANIFEST_NAME = "SHA256SUMS"

CONTENT_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".png": "image/png",
    ".webmanifest": "application/manifest+json",
    ".txt": "text/plain; charset=utf-8",
}

# Served paths: lowercase letters, digits, '-', '_', '.' and '/', no '..'.
_PATH_RE = re.compile(r"^[a-z0-9_][a-z0-9_.-]*(/[a-z0-9_][a-z0-9_.-]*)*$")
# Module-level import/export-from statements (they start a line in these
# files). Dynamic import() is refused: it can't be checked or preloaded.
_IMPORT_RE = re.compile(
    r"""^(?:import|export)\b[^;'"`]*?\bfrom\s*["']([^"']+)["']\s*;"""
    r"""|^import\s*["']([^"']+)["']\s*;""",
    re.M,
)
_DYNAMIC_IMPORT_RE = re.compile(r"""\bimport\s*\(\s*["'`]""")
_DATA_PNG_RE = re.compile(r'href="data:image/png;base64,([A-Za-z0-9+/=]+)"')


class WebUIError(Exception):
    """The UI's files can't be prepared; the message says which file or rule."""


@dataclass(frozen=True, slots=True)
class Asset:
    path: str
    body: bytes
    content_type: str
    etag: str
    source: str  # where it came from, for the stage manifest and the docs


def _etag(body: bytes) -> str:
    return '"' + hashlib.sha256(body).hexdigest()[:32] + '"'


def _asset(path: str, body: bytes, source: str) -> Asset:
    suffix = PurePosixPath(path).suffix
    if suffix not in CONTENT_TYPES:
        raise WebUIError(f"{path}: no content type for {suffix or 'files without a suffix'}")
    return Asset(path=path, body=body, content_type=CONTENT_TYPES[suffix], etag=_etag(body), source=source)


def _check_path(path: str) -> str:
    if not isinstance(path, str) or not _PATH_RE.fullmatch(path) or ".." in path.split("/"):
        raise WebUIError(f"invalid served path {path!r}")
    return path


def _read(base: Path, relative: str) -> bytes:
    file = base / relative
    try:
        return file.read_bytes()
    except OSError as error:
        raise WebUIError(f"{relative}: cannot be read from {base.name}/ ({error.__class__.__name__})") from None


def _replace_line(lines: list[str], marker: str, replacement: list[str]) -> None:
    hits = [i for i, line in enumerate(lines) if marker in line]
    if len(hits) != 1:
        raise WebUIError(f"index.html: expected one line with {marker!r}, found {len(hits)}")
    lines[hits[0]:hits[0] + 1] = replacement


def derive_index(canonical: str, modules: list[str]) -> tuple[str, dict[str, bytes]]:
    """The gateway's index.html and its icon files from the canonical index.html.

    The same kind of change tools/package_harmony_shell.sh makes for the hub
    (title, description, no simulator flag or chip), plus: the data-URI
    icons become files, a manifest link, the gateway's stylesheet (after the
    web app's own) and module preloads. Everything else
    passes through unchanged.
    """
    lines = canonical.split("\n")
    icons: dict[str, bytes] = {}

    def icon_line(marker: str, path: str) -> None:
        hits = [i for i, line in enumerate(lines) if marker in line]
        if len(hits) != 1:
            raise WebUIError(f"index.html: expected one line with {marker!r}, found {len(hits)}")
        line = lines[hits[0]]
        match = _DATA_PNG_RE.search(line)
        if match is None:
            raise WebUIError(f"index.html: {marker!r} has no PNG data URI")
        try:
            icons[path] = base64.b64decode(match.group(1), validate=True)
        except ValueError:
            raise WebUIError(f"index.html: {marker!r} holds invalid base64") from None
        lines[hits[0]] = line[:match.start()] + f'href="{path}"' + line[match.end():]

    icon_line('rel="icon"', "icons/icon-64.png")
    icon_line('rel="apple-touch-icon"', "icons/apple-touch-icon.png")
    _replace_line(lines, "<title>Melodious", ["  <title>Melodious</title>"])
    _replace_line(lines, "Melodious: control a simulated Harmony hub", [
        '  <meta name="description" content="Melodious: control your Harmony hub from your browser.'
        ' Activities, remote and devices.">',
    ])
    _replace_line(lines, "Runtime flag: this page is the simulation", [
        "  <!-- Served by the Melodious web gateway: web-gateway/melodious_gateway/webui.py derives this page"
        " from tools/webui-sim/public/index.html. -->",
    ])
    _replace_line(lines, "window.HARMONY_SIM = true;", [])
    _replace_line(lines, '<span class="sim-chip">Simulated hub</span>', [])
    _replace_line(lines, '<link rel="stylesheet" href="css/devices.css">', [
        '  <link rel="stylesheet" href="css/devices.css">',
        '  <link rel="stylesheet" href="css/gateway.css">',
    ])
    _replace_line(lines, '<script type="module" src="js/app.js"></script>', [
        '  <link rel="manifest" href="manifest.webmanifest">',
        *[f'  <link rel="modulepreload" href="{module}">' for module in modules],
        '  <script type="module" src="js/app.js"></script>',
    ])
    return "\n".join(lines), icons


def module_graph(entry: str, read) -> list[str]:
    """Every module reachable from ``entry`` by relative imports, entry first, then sorted."""
    seen: set[str] = set()
    todo = [entry]
    while todo:
        path = todo.pop()
        if path in seen:
            continue
        seen.add(path)
        source = read(path).decode("utf-8")
        if _DYNAMIC_IMPORT_RE.search(source):
            raise WebUIError(f"{path}: dynamic import() can't be allowlisted or preloaded")
        for match in _IMPORT_RE.finditer(source):
            spec = match.group(1) or match.group(2)
            if not spec.startswith("."):
                raise WebUIError(f"{path}: imports {spec!r}; only relative imports of served files are allowed")
            parts: list[str] = list(PurePosixPath(path).parent.parts)
            for part in PurePosixPath(spec).parts:
                if part == "..":
                    if not parts:
                        raise WebUIError(f"{path}: import {spec!r} leaves the UI directory")
                    parts.pop()
                elif part != ".":
                    parts.append(part)
            todo.append("/".join(parts))
    return [entry, *sorted(seen - {entry})]


def load_spec(overlay_dir: Path = OVERLAY_DIR) -> dict:
    try:
        spec = json.loads((overlay_dir / "assets.json").read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise WebUIError(f"ui/assets.json cannot be read ({error.__class__.__name__})") from None
    for key in ("canonical", "overlay", "copies", "notices"):
        if key not in spec:
            raise WebUIError(f"ui/assets.json lacks {key!r}")
    return spec


def build_assets(
    canonical_dir: Path = CANONICAL_DIR,
    overlay_dir: Path = OVERLAY_DIR,
    repo_root: Path = REPO_ROOT,
) -> dict[str, Asset]:
    """All served files, by path, from the repository. Raises WebUIError."""
    spec = load_spec(overlay_dir)
    canonical = [_check_path(p) for p in spec["canonical"]]
    overlay = [_check_path(p) for p in spec["overlay"]]
    copies = {_check_path(k): _check_path(v) for k, v in spec["copies"].items()}
    notices = {_check_path(k): v for k, v in spec["notices"].items()}
    clash = set(canonical) & set(overlay)
    if clash:
        raise WebUIError(f"listed as both canonical and overlay: {sorted(clash)}")

    files: dict[str, tuple[bytes, str]] = {}
    for path in canonical:
        files[path] = (_read(canonical_dir, path), f"tools/webui-sim/public/{path}")
    for path in overlay:
        files[path] = (_read(overlay_dir, path), f"web-gateway/ui/{path}")
    for path, original in copies.items():
        if path in files:
            raise WebUIError(f"copy {path} would replace another file")
        files[path] = (_read(canonical_dir, original), f"tools/webui-sim/public/{original}")
    for path, source in notices.items():
        if not path.startswith("licenses/") or path in files:
            raise WebUIError(f"notice {path} must be a new file under licenses/")
        files[path] = (_read(repo_root, source), source)

    def read_module(path: str) -> bytes:
        if path not in files:
            raise WebUIError(f"module {path} is imported but not listed in ui/assets.json")
        return files[path][0]

    modules = module_graph("js/app.js", read_module)
    listed = {p for p in files if p.endswith(".js")}
    unused = listed - set(modules)
    if unused:
        raise WebUIError(f"listed modules nothing imports: {sorted(unused)}")

    page, icons = derive_index(_read(canonical_dir, "index.html").decode("utf-8"), modules)
    for path in ("index.html", *icons):
        if path in files:
            raise WebUIError(f"{path} is generated and must not be listed")
    files["index.html"] = (page.encode("utf-8"), "derived from tools/webui-sim/public/index.html")
    for path, body in icons.items():
        files[path] = (body, "decoded from the data URI in tools/webui-sim/public/index.html")
    return {path: _asset(path, body, source) for path, (body, source) in sorted(files.items())}


def stage(target: Path, assets: dict[str, Asset]) -> Path:
    """Write the assets and their SHA256SUMS into an empty (or absent) directory."""
    target.mkdir(parents=True, exist_ok=True)
    if any(target.iterdir()):
        raise WebUIError(f"{target} is not empty")
    lines = []
    for path, asset in sorted(assets.items()):
        file = target / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(asset.body)
        lines.append(f"{hashlib.sha256(asset.body).hexdigest()}  {path}")
    manifest = target / MANIFEST_NAME
    manifest.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return manifest


def load_staged(directory: Path) -> dict[str, Asset]:
    """The assets of a staged directory; every file must match SHA256SUMS."""
    try:
        text = (directory / MANIFEST_NAME).read_text(encoding="utf-8")
    except OSError as error:
        raise WebUIError(f"{MANIFEST_NAME} cannot be read in WEB_UI_DIR ({error.__class__.__name__})") from None
    assets: dict[str, Asset] = {}
    for line in text.splitlines():
        if not line.strip():
            continue
        digest, sep, path = line.partition("  ")
        if not sep or not re.fullmatch(r"[0-9a-f]{64}", digest):
            raise WebUIError(f"{MANIFEST_NAME}: malformed line")
        _check_path(path)
        body = _read(directory, path)
        if hashlib.sha256(body).hexdigest() != digest:
            raise WebUIError(f"{path} does not match {MANIFEST_NAME}")
        assets[path] = _asset(path, body, f"WEB_UI_DIR/{path}")
    if "index.html" not in assets:
        raise WebUIError("WEB_UI_DIR has no index.html")
    return assets


def load_for_settings(mode: str, directory: Path | None) -> tuple[dict[str, Asset] | None, str | None]:
    """(assets, None) when the UI is served; (None, reason) when it isn't."""
    if mode == "off":
        return None, "disabled (WEB_UI=off)"
    try:
        if directory is not None:
            return load_staged(directory), None
        return build_assets(), None
    except WebUIError as error:
        log.error("the web UI is not served: %s", error)
        return None, str(error)


def content_security_policy(ws_host: str | None) -> str:
    """The page's CSP. Scripts and styles from this origin only (no inline
    script); style attributes are allowed because the views set CSS custom
    properties inline (ui/shell.js iconTile). The WebSocket is same-origin;
    ws:/wss: of the request's own host are named explicitly for browsers
    whose 'self' doesn't cover WebSocket schemes."""
    connect = "'self'" + (f" ws://{ws_host} wss://{ws_host}" if ws_host else "")
    return (
        "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; "
        f"connect-src {connect}; manifest-src 'self'; base-uri 'none'; form-action 'none'; "
        "frame-ancestors 'none'"
    )


def main(argv: list[str]) -> int:
    if len(argv) == 2 and argv[0] == "stage":
        try:
            manifest = stage(Path(argv[1]), build_assets())
        except WebUIError as error:
            print(f"webui: {error}", file=sys.stderr)
            return 1
        print(f"staged {len(manifest.read_text().splitlines())} files; manifest {manifest}")
        return 0
    if len(argv) == 1 and argv[0] == "list":
        try:
            assets = build_assets()
        except WebUIError as error:
            print(f"webui: {error}", file=sys.stderr)
            return 1
        for path, asset in assets.items():
            print(f"{hashlib.sha256(asset.body).hexdigest()}  {len(asset.body):>7}  {path}  <- {asset.source}")
        return 0
    print("usage: python -m melodious_gateway.webui stage DIR | list", file=sys.stderr)
    return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
