"""Check the served UI graph and overlay exports without gateway dependencies."""

import posixpath
import re
import unittest

from melodious_gateway import webui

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


@unittest.skipUnless(
    (webui.CANONICAL_DIR / "index.html").is_file(),
    "needs tools/webui-sim/public (repository root not mounted)",
)
class WebUIOverlayTests(unittest.TestCase):
    def test_overlays_export_every_name_the_served_modules_import_from_them(self):
        # build_assets checks the allowlist against the module graph. A browser
        # also needs every overlay to export the names its importers expect.
        assets = webui.build_assets()
        overlays = [p for p in webui.load_spec()["overlay"] if p.endswith(".js")]

        def source(path):
            return _COMMENT.sub("", assets[path].body.decode("utf-8"))

        exports = {path: _exported_names(source(path)) for path in overlays}
        checked = 0
        missing = []
        for path in (p for p in assets if p.endswith(".js")):
            text = source(path)
            for listed, spec in _NAMED_IMPORT.findall(text):
                target = posixpath.normpath(posixpath.join(posixpath.dirname(path), spec))
                for item in (i.split(" as ")[0].strip() for i in listed.split(",")):
                    if item and target in exports:
                        if item not in exports[target]:
                            missing.append(f"{path} imports {item!r} from {target}")
                        checked += 1
            code = _NAMED_IMPORT.sub("", _NAMESPACE_IMPORT.sub("", text))
            for alias, spec in _NAMESPACE_IMPORT.findall(text):
                target = posixpath.normpath(posixpath.join(posixpath.dirname(path), spec))
                for item in set(re.findall(rf"(?<![\w$./]){re.escape(alias)}\.([A-Za-z_$][\w$]*)", code)):
                    if target in exports:
                        if item not in exports[target]:
                            missing.append(f"{path} uses {alias}.{item} from {target}")
                        checked += 1
        self.assertGreater(checked, 50)
        self.assertFalse(missing, "Names not exported by gateway overlays:\n" + "\n".join(sorted(missing)))
