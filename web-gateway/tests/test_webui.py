"""The browser UI's files (webui.py) and their routes (app.py)."""

import hashlib
import json
import posixpath
import re
import shutil
from pathlib import Path

import httpx
import pytest

from helpers import environment, run
from melodious_gateway import webui
from melodious_gateway.webui import WebUIError, build_assets, derive_index, load_staged, module_graph, stage

REPO = Path(__file__).resolve().parents[2]
HAVE_UI_SOURCES = (REPO / "tools" / "webui-sim" / "public" / "index.html").exists()
needs_sources = pytest.mark.skipif(not HAVE_UI_SOURCES, reason="needs tools/webui-sim/public (repository root not mounted)")


async def fetch(env, path, method="GET", headers=None):
    async with httpx.AsyncClient(base_url=f"http://127.0.0.1:{env.port}", trust_env=False) as client:
        return await client.request(method, path, headers=headers or {})


@needs_sources
def test_canonical_files_are_served_byte_for_byte_and_overlays_replace_only_their_paths():
    assets = build_assets()
    spec = webui.load_spec()
    for path in spec["canonical"]:
        assert assets[path].body == (webui.CANONICAL_DIR / path).read_bytes(), path
    for path in spec["overlay"]:
        assert assets[path].body == (webui.OVERLAY_DIR / path).read_bytes(), path
    assert set(spec["overlay"]) >= {"js/app.js", "js/api.js", "js/state.js", "js/views/key-repeat.js"}
    assert assets["js/views/key-repeat.hub.js"].body == (webui.CANONICAL_DIR / "js/views/key-repeat.js").read_bytes()
    # Only what the allowlist names is served: no editor, wizard, setup-page or simulator code.
    for absent in ("js/views/wizard.js", "js/views/activities.js", "js/views/settings.js", "js/views/favorites.js",
                   "vendor/activity-ui.js", "js/setup-parsers.js", "css/activity-overrides.css"):
        assert absent not in assets


@needs_sources
def test_index_is_derived_deterministically_and_preloads_the_whole_module_graph():
    first, second = build_assets(), build_assets()
    assert {p: a.etag for p, a in first.items()} == {p: a.etag for p, a in second.items()}
    page = first["index.html"].body.decode()
    assert "HARMONY_SIM" not in page and "sim-chip" not in page and "<script>" not in page
    assert "data:image" not in page and "simulated" not in page.lower()
    assert '<link rel="manifest" href="manifest.webmanifest">' in page
    modules = [p for p in first if p.endswith(".js")]
    for module in modules:
        assert f'<link rel="modulepreload" href="{module}">' in page
    assert first["icons/apple-touch-icon.png"].body[:8] == b"\x89PNG\r\n\x1a\n"
    # The rest of the canonical page passes through unchanged.
    canonical = (webui.CANONICAL_DIR / "index.html").read_text(encoding="utf-8")
    for line in canonical.splitlines():
        if any(marker in line for marker in ("<title>", "description", "HARMONY_SIM", "Runtime flag", "sim-chip",
                                             'rel="icon"', "apple-touch-icon", 'src="js/app.js"')):
            continue
        assert line in page, line
    for url in ("http://", "https://", "//fonts"):
        assert url not in page.replace("http://www.w3.org", "")


def test_index_transform_refuses_a_changed_canonical_page():
    with pytest.raises(WebUIError, match="sim-chip|expected one line"):
        derive_index('<link rel="icon" href="data:image/png;base64,iVBORw0KGgo=">\n', [])


def test_module_graph_refuses_unlisted_and_external_imports():
    files = {"js/app.js": b'import { a } from "./a.js";\nimport "./b.js";\n', "js/a.js": b"export const a = 1;\n"}

    def read(path):
        if path not in files:
            raise WebUIError(f"module {path} is imported but not listed")
        return files[path]

    with pytest.raises(WebUIError, match="js/b.js"):
        module_graph("js/app.js", read)
    files["js/b.js"] = b'import x from "https://cdn.example/x.js";\n'
    with pytest.raises(WebUIError, match="only relative imports"):
        module_graph("js/app.js", read)
    files["js/b.js"] = b'const m = import("./a.js");\n'
    with pytest.raises(WebUIError, match="dynamic import"):
        module_graph("js/app.js", read)
    files["js/b.js"] = b"// to import (later)\n"
    assert module_graph("js/app.js", read) == ["js/app.js", "js/a.js", "js/b.js"]


_COMMENT = re.compile(r"/\*.*?\*/|(?<![:\"'])//[^\n]*", re.S)
_EXPORTED_DECLARATION = re.compile(r"^export\s+(?:async\s+)?(?:function\*?|class|const|let|var)\s+([A-Za-z_$][\w$]*)", re.M)
_EXPORTED_LIST = re.compile(r"^export\s*\{([^}]*)\}", re.M)
_NAMED_IMPORT = re.compile(r"""^(?:import|export)\s*(?:[A-Za-z_$][\w$]*\s*,\s*)?\{([^}]*)\}\s*from\s*["']([^"']+)["']""", re.M)
_NAMESPACE_IMPORT = re.compile(r"""^import\s*\*\s*as\s+([A-Za-z_$][\w$]*)\s+from\s*["']([^"']+)["']""", re.M)


def _exported_names(source):
    names = set(_EXPORTED_DECLARATION.findall(source))
    for listed in _EXPORTED_LIST.findall(source):
        names |= {item.split(" as ")[-1].strip() for item in listed.split(",") if item.strip()}
    return names


@needs_sources
def test_overlays_export_every_name_the_served_modules_import_from_them():
    # The allowlist check proves every imported file is served. A browser also
    # refuses to link a page whose module imports a name an overlay lacks
    # (upstream #315's views import getPairing and the pairing calls from
    # js/api.js), so a gap here is a blank page, not a refused call.
    assets = build_assets()
    overlays = [p for p in webui.load_spec()["overlay"] if p.endswith(".js")]

    def source(path):
        return _COMMENT.sub("", assets[path].body.decode("utf-8"))

    exports = {path: _exported_names(source(path)) for path in overlays}
    checked = 0
    for path in (p for p in assets if p.endswith(".js")):
        text = source(path)
        for listed, spec in _NAMED_IMPORT.findall(text):
            target = posixpath.normpath(posixpath.join(posixpath.dirname(path), spec))
            for item in (i.split(" as ")[0].strip() for i in listed.split(",")):
                if item and target in exports:
                    assert item in exports[target], f"{path} imports {item!r}, which the overlay {target} doesn't export"
                    checked += 1
        code = _NAMED_IMPORT.sub("", _NAMESPACE_IMPORT.sub("", text))
        for alias, spec in _NAMESPACE_IMPORT.findall(text):
            target = posixpath.normpath(posixpath.join(posixpath.dirname(path), spec))
            for item in set(re.findall(rf"(?<![\w$./]){re.escape(alias)}\.([A-Za-z_$][\w$]*)", code)):
                if target in exports:
                    assert item in exports[target], f"{path} uses {alias}.{item}, which the overlay {target} doesn't export"
                    checked += 1
    assert checked > 50


@needs_sources
def test_a_missing_canonical_file_is_an_error_naming_it(tmp_path):
    canonical = tmp_path / "public"
    shutil.copytree(webui.CANONICAL_DIR, canonical)
    (canonical / "js" / "views" / "remote-pad.js").unlink()
    with pytest.raises(WebUIError, match="remote-pad.js"):
        build_assets(canonical_dir=canonical)


@needs_sources
def test_staged_directory_round_trips_and_detects_tampering(tmp_path):
    assets = build_assets()
    target = tmp_path / "ui"
    manifest = stage(target, assets)
    lines = manifest.read_text().splitlines()
    assert len(lines) == len(assets)
    for line in lines:
        digest, path = line.split("  ", 1)
        assert hashlib.sha256((target / path).read_bytes()).hexdigest() == digest
    loaded = load_staged(target)
    assert {p: a.body for p, a in loaded.items()} == {p: a.body for p, a in assets.items()}
    with pytest.raises(WebUIError, match="not empty"):
        stage(target, assets)
    (target / "js" / "api.js").write_text("tampered")
    with pytest.raises(WebUIError, match="js/api.js does not match"):
        load_staged(target)


@needs_sources
def test_routes_serve_the_ui_beside_an_unchanged_api():
    async def scenario():
        async with environment() as env:
            index = await fetch(env, "/")
            assert index.status_code == 200
            assert index.headers["content-type"] == "text/html; charset=utf-8"
            assert index.headers["cache-control"] == "no-cache"
            csp = index.headers["content-security-policy"]
            assert "script-src 'self';" in csp and "default-src 'none'" in csp and "frame-ancestors 'none'" in csp
            assert f"ws://127.0.0.1:{env.port}" in csp and "unsafe-eval" not in csp
            assert index.headers["x-content-type-options"] == "nosniff"
            etag = index.headers["etag"]
            again = await fetch(env, "/", headers={"If-None-Match": etag})
            assert again.status_code == 304 and again.content == b""
            same = await fetch(env, "/index.html")
            assert same.content == index.content

            module = await fetch(env, "/js/state.js")
            assert module.status_code == 200 and module.headers["content-type"] == "text/javascript; charset=utf-8"
            assert module.headers["cache-control"] == "no-cache" and "content-security-policy" not in module.headers
            head = await fetch(env, "/css/app.css", method="HEAD")
            assert head.status_code == 200
            manifest = await fetch(env, "/manifest.webmanifest")
            assert manifest.headers["content-type"] == "application/manifest+json"
            assert json.loads(manifest.content)["start_url"] == "/#remote"
            notice = await fetch(env, "/licenses/material-icons-license.txt")
            assert notice.status_code == 200 and b"Apache License" in notice.content

            # The API is what it was: JSON, no-store.
            for path in ("/api/state", "/api/catalog", "/healthz", "/readyz"):
                response = await fetch(env, path)
                assert response.status_code == 200, path
                assert response.headers["cache-control"] == "no-store", path
                assert response.headers["content-type"] == "application/json", path

            # Unknown API paths answer JSON 404; unknown files a plain 404; nothing falls back to the page.
            missing_api = await fetch(env, "/api/activity-config")
            assert missing_api.status_code == 404 and missing_api.json() == {"ok": False, "error": "not_found"}
            assert missing_api.headers["cache-control"] == "no-store"
            for path in ("/js/views/wizard.js", "/js/nothing.js", "/vendor/activity-ui.js", "/index.htm",
                         "/%2e%2e/LICENSE", "/js/%2e%2e/index.html", "/tools/webui-sim/public/index.html",
                         "/web-gateway/melodious_gateway/app.py", "/SHA256SUMS", "/docs", "/openapi.json"):
                response = await fetch(env, path)
                assert response.status_code == 404, path
                assert "<html" not in response.text.lower(), path
            post = await fetch(env, "/", method="POST")
            assert post.status_code == 405

            # The Host check still covers the UI.
            refused = await fetch(env, "/", headers={"Host": "rebind.example"})
            assert refused.status_code == 421
    run(scenario)


def test_web_ui_off_serves_no_page_and_a_broken_ui_does_not_stop_the_api(tmp_path):
    async def scenario():
        async with environment(web_ui="off") as env:
            assert (await fetch(env, "/")).status_code == 404
            assert (await fetch(env, "/js/app.js")).status_code == 404
            assert (await fetch(env, "/api/state")).status_code == 200
        broken = tmp_path / "staged"
        broken.mkdir()
        async with environment(web_ui_dir=broken) as env:
            response = await fetch(env, "/")
            assert response.status_code == 503
            assert "SHA256SUMS" in response.text and response.headers["cache-control"] == "no-store"
            assert (await fetch(env, "/readyz")).status_code == 200
            assert (await fetch(env, "/api/catalog")).status_code == 200
    run(scenario)


@needs_sources
def test_staged_ui_is_served_from_web_ui_dir(tmp_path):
    target = tmp_path / "ui"
    stage(target, build_assets())

    async def scenario():
        async with environment(web_ui_dir=target) as env:
            response = await fetch(env, "/js/api.js")
            assert response.status_code == 200
            assert response.content == (target / "js" / "api.js").read_bytes()
    run(scenario)


def test_catalog_text_reaches_browsers_as_data_never_as_markup():
    # Names from the hub travel as JSON strings; the web app escapes them
    # (ui/shell.js escapeHtml), which the browser tests check on screen.
    async def scenario():
        from fakehub import FakeHub
        hub = FakeHub()
        hub.config["deviceList"]["DevicesWithFeatures"][0]["Device"]["Name"] = '<img src=x onerror="alert(1)">TV'
        hub.config["activityList"]["Activities"][0]["Name"] = "</script><b>Watch</b>"
        async with environment(hub) as env:
            catalog = (await fetch(env, "/api/catalog")).json()
            names = {d["name"] for d in catalog["devices"]} | {a["name"] for a in catalog["activities"]}
            assert '<img src=x onerror="alert(1)">TV' in names and "</script><b>Watch</b>" in names
            page = (await fetch(env, "/")).text if HAVE_UI_SOURCES else ""
            assert "onerror" not in page and "<b>Watch</b>" not in page
    run(scenario)
