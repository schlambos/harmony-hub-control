from __future__ import annotations

import http.client
import http.server
import importlib.util
import json
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path


MANAGER_PATH = Path(__file__).resolve().parents[1] / "manager.py"
SPEC = importlib.util.spec_from_file_location("harmony_container_manager", MANAGER_PATH)
assert SPEC is not None and SPEC.loader is not None
manager = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = manager
SPEC.loader.exec_module(manager)


class ManagerTests(unittest.TestCase):
    def base_env(self, root: Path) -> dict[str, str]:
        return {
            "HUB_HOST": "192.168.1.44",
            "HUB_ID": "12345678",
            "SSH_KEY_PATH": str(root / "key"),
            "HARMONY_APP_ROOT": str(root / "app"),
            "HARMONY_CONFIG_ROOT": str(root / "config"),
            "HARMONY_RUNTIME_ROOT": str(root / "run"),
        }

    def test_boolean_parser_is_strict(self) -> None:
        self.assertTrue(manager.env_bool({"X": "YES"}, "X", False))
        self.assertFalse(manager.env_bool({"X": "off"}, "X", True))
        with self.assertRaises(manager.ConfigError):
            manager.env_bool({"X": "sometimes"}, "X", False)

    def test_host_validation_accepts_lan_names_and_ipv6(self) -> None:
        self.assertEqual(manager.normalize_host("Harmony-Hub.local"), "harmony-hub.local")
        self.assertEqual(manager.normalize_host("[fd00::44]"), "fd00::44")
        with self.assertRaises(manager.ConfigError):
            manager.normalize_host("http://192.168.1.44:8080/")

    def test_disabled_mqtt_does_not_require_broker(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            settings = manager.Settings.from_env(self.base_env(Path(temporary)))
            self.assertFalse(settings.mqtt_enabled)
            args = manager.installer_arguments(settings, Path("/run/key"))
            self.assertIn("--mqtt-disabled", args)
            self.assertNotIn("--mqtt-password", args)

    def test_enabled_mqtt_and_safe_cloud_flags(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            env = self.base_env(Path(temporary))
            env.update(
                {
                    "MQTT_ENABLED": "true",
                    "MQTT_BROKER": "192.168.1.10",
                    "MQTT_PASSWORD": "not-logged",
                    "CLOUD_BLOCKER_ENABLED": "true",
                    "REBOOT_HUB_AFTER_INSTALL": "false",
                }
            )
            settings = manager.Settings.from_env(env)
            args = manager.installer_arguments(settings, Path("/run/key"))
            self.assertIn("--mqtt-broker", args)
            self.assertIn("--mqtt-password", args)
            self.assertIn("--no-apply-cloud-restart", args)
            self.assertNotIn("--skip-cloud-suppression", args)

    def test_marker_prevents_repeat_install_for_same_target(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            app = root / "app"
            app.mkdir()
            (app / "UPSTREAM_REVISION").write_text("abc123\n", encoding="utf-8")
            settings = manager.Settings.from_env(self.base_env(root))
            manager.ensure_runtime_dirs(settings)
            needed, _ = manager.install_needed(settings)
            self.assertTrue(needed)
            manager.write_marker(settings)
            needed, reason = manager.install_needed(settings)
            self.assertFalse(needed)
            self.assertIn("matching", reason)
            marker = json.loads(settings.marker_path.read_text(encoding="utf-8"))
            self.assertNotIn("mqtt_password", marker)

    def test_target_change_requires_install(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            app = root / "app"
            app.mkdir()
            (app / "UPSTREAM_REVISION").write_text("abc123\n", encoding="utf-8")
            first = manager.Settings.from_env(self.base_env(root))
            manager.ensure_runtime_dirs(first)
            manager.write_marker(first)
            changed_env = self.base_env(root)
            changed_env["HUB_HOST"] = "192.168.1.45"
            changed = manager.Settings.from_env(changed_env)
            needed, reason = manager.install_needed(changed)
            self.assertTrue(needed)
            self.assertEqual(reason, "HUB_HOST changed")

    def test_nginx_proxy_targets_hub_and_preserves_auth_header(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            settings = manager.Settings.from_env(self.base_env(Path(temporary)))
            config = manager.nginx_config(settings)
            self.assertIn("proxy_pass http://192.168.1.44:8080;", config)
            self.assertIn("proxy_set_header Host $http_host;", config)
            self.assertNotIn("$proxy_host", config)
            self.assertIn("proxy_set_header Authorization $http_authorization;", config)
            self.assertIn("location = /container-health", config)

    def test_proxy_host_model_keeps_same_site_saves_and_refuses_cross_site(self) -> None:
        # A model of what the hub sees through the generated config: the Host
        # nginx forwards, checked the way the hub checks a POST's Origin.
        with tempfile.TemporaryDirectory() as temporary:
            settings = manager.Settings.from_env(self.base_env(Path(temporary)))
            config = manager.nginx_config(settings)
        browser_host = "tower.local:8088"
        hub_sees = forwarded_host(config, browser_host, "192.168.1.44:8080")
        self.assertTrue(hub_origin_matches_host("http://tower.local:8088", hub_sees))
        self.assertFalse(hub_origin_matches_host("http://evil.example", hub_sees))
        self.assertFalse(hub_origin_matches_host("http://tower.local", hub_sees))
        self.assertFalse(hub_origin_matches_host("null", hub_sees))
        self.assertTrue(hub_origin_matches_host(None, hub_sees))

    @unittest.skipUnless(shutil.which("nginx"), "nginx is not installed")
    def test_real_nginx_passes_same_site_post_and_refuses_cross_site(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            hub = http.server.ThreadingHTTPServer(("127.0.0.1", 0), HubOriginStub)
            threading.Thread(target=hub.serve_forever, daemon=True).start()
            listen = free_port()
            env = self.base_env(root)
            env["HUB_HOST"] = "127.0.0.1"
            env["HUB_WEB_PORT"] = str(hub.server_address[1])
            config = manager.nginx_config(manager.Settings.from_env(env))
            config = (
                config.replace("listen 8080;", f"listen 127.0.0.1:{listen};")
                .replace("/run/harmony/nginx.pid", str(root / "nginx.pid"))
                .replace("/var/lib/nginx/tmp", str(root / "tmp"))
                .replace("access_log /dev/stdout;", "access_log off;")
            )
            (root / "tmp").mkdir()
            (root / "nginx.conf").write_text(config, encoding="utf-8")
            proc = subprocess.Popen(
                ["nginx", "-p", str(root), "-c", str(root / "nginx.conf"), "-g", "daemon off;"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
            )
            try:
                wait_for_port(listen, proc)
                public = f"127.0.0.1:{listen}"
                self.assertEqual(post_status(listen, f"http://{public}"), 200)
                self.assertEqual(post_status(listen, "http://evil.example"), 403)
                self.assertEqual(post_status(listen, None), 200)
            finally:
                proc.terminate()
                proc.wait(timeout=10)
                proc.stderr.close()
                hub.shutdown()
                hub.server_close()


def forwarded_host(config: str, browser_host: str, upstream: str) -> str:
    match = re.search(r"proxy_set_header Host (\S+);", config)
    assert match is not None, "config sets no Host header"
    value = match.group(1)
    if value == "$http_host":
        return browser_host
    if value == "$host":
        return browser_host.rsplit(":", 1)[0]
    if value == "$proxy_host":
        return upstream
    raise AssertionError(f"unmodelled Host value {value}")


def hub_origin_matches_host(origin: str | None, host: str) -> bool:
    """Python copy of request_origin_matches_host in payload/source/webui/http.c."""
    if origin is None:
        return True
    lowered = origin.lower()
    if lowered.startswith("http://"):
        rest = origin[7:]
    elif lowered.startswith("https://"):
        rest = origin[8:]
    else:
        return False
    rest = rest.split("/", 1)[0]
    return bool(host) and rest.lower() == host.lower()


class HubOriginStub(http.server.BaseHTTPRequestHandler):
    def do_POST(self) -> None:  # noqa: N802 (http.server API)
        length = int(self.headers.get("Content-Length") or 0)
        self.rfile.read(length)
        ok = hub_origin_matches_host(self.headers.get("Origin"), self.headers.get("Host") or "")
        body = b"ok\n" if ok else b"cross-site request refused\n"
        self.send_response(200 if ok else 403)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args: object) -> None:
        pass


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def wait_for_port(port: int, proc: subprocess.Popen) -> None:
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise AssertionError(f"nginx exited: {proc.stderr.read().decode(errors='replace')}")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                return
        except OSError:
            time.sleep(0.05)
    raise AssertionError("nginx did not start listening")


def post_status(port: int, origin: str | None) -> int:
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    headers = {"Content-Type": "application/json"}
    if origin is not None:
        headers["Origin"] = origin
    try:
        connection.request("POST", "/api/save", body=b"{}", headers=headers)
        response = connection.getresponse()
        response.read()
        return response.status
    finally:
        connection.close()

    def test_perform_install_writes_marker_and_removes_runtime_key(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            app = root / "app"
            app.mkdir()
            (app / "UPSTREAM_REVISION").write_text("abc123\n", encoding="utf-8")
            (app / "install_webui.py").write_text(
                "def main(args):\n"
                "    assert '--no-prompt' in args\n"
                "    assert '--mqtt-disabled' in args\n"
                "    return 0\n",
                encoding="utf-8",
            )
            (root / "key").write_text("test-private-key\n", encoding="utf-8")
            settings = manager.Settings.from_env(self.base_env(root))
            manager.perform_install(settings)
            self.assertTrue(settings.marker_path.is_file())
            self.assertFalse((settings.runtime_root / "deploy_key").exists())

    def test_failed_install_does_not_write_marker(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            app = root / "app"
            app.mkdir()
            (app / "UPSTREAM_REVISION").write_text("abc123\n", encoding="utf-8")
            (app / "install_webui.py").write_text(
                "def main(args):\n"
                "    raise SystemExit(7)\n",
                encoding="utf-8",
            )
            (root / "key").write_text("test-private-key\n", encoding="utf-8")
            settings = manager.Settings.from_env(self.base_env(root))
            with self.assertRaises(RuntimeError):
                manager.perform_install(settings)
            self.assertFalse(settings.marker_path.exists())
            self.assertFalse((settings.runtime_root / "deploy_key").exists())


if __name__ == "__main__":
    unittest.main()
