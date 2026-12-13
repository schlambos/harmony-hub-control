"""Exercise the native HTTP client and command queue without a hub or LAN."""
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
WEB = ROOT / "payload/source/webui"
BASE = "http://192.168.77.123:8081"
ON = {"name": "PowerOn", "method": "GET", "url": BASE + "/rpc/Switch.Set?id=0&on=true"}
OFF = {"name": "PowerOff", "method": "GET", "url": BASE + "/rpc/Switch.Set?id=0&on=false"}


class HttpDevices(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.cwd = Path(folder.name)
        cls.probe = cls.cwd / "probe"
        sources = [WEB / name for name in ("io.c", "json.c", "semjson.c", "http.c", "auth.c")]
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu99", "-I", WEB,
                        Path(__file__).with_name("probe.c"), *sources, "-o", cls.probe], check=True)
        config = {"devices": [{"entity": "http1234", "name": "Subwoofer", "commands": [ON, OFF]}]}
        (cls.cwd / "devices.json").write_text(json.dumps(config))

    def start(self, command, peers=1, route="test"):
        # Each probe behaves like a single forked codex_webui request child.
        clients, servers = [], []
        for _ in range(peers + 1):
            client, server = socket.socketpair()
            server.settimeout(4)
            self.addCleanup(server.close)
            clients.append(client)
            servers.append(server)
        fds = [sock.fileno() for sock in clients]
        env = dict(os.environ)
        for key, fd in zip(("FIRST", "SECOND"), fds[1:]):
            env[key] = str(fd)
        child = subprocess.Popen([self.probe, route, str(fds[0]), json.dumps(command)],
                                 cwd=self.cwd, pass_fds=fds, env=env, stderr=subprocess.PIPE)
        for client in clients:
            client.close()
        self.addCleanup(self.finish, child)
        return servers

    def finish(self, child):
        _, log = child.communicate(timeout=5)
        self.assertEqual(child.returncode, 0, log)
        self.assertNotIn(b"192.168", log)
        self.assertNotIn(b"Switch.Set", log)

    def result(self, hub):
        # Read to EOF: the engine needs a complete response, even while
        # the child still has an outbound request in progress.
        with hub.makefile("rb") as stream:
            headers, body = stream.read().split(b"\r\n\r\n", 1)
        self.assertIn(b"application/json", headers)
        return json.loads(body)

    def test_activity_power_order_and_early_ack(self):
        hub, first, second = self.start({"device": "http1234", "command": "PowerOn"}, 2, "command")
        hub.settimeout(0.5)
        self.assertTrue(self.result(hub)["ok"])
        self.assertIn(b"GET /rpc/Switch.Set?id=0&on=true HTTP/1.1", first.recv(4096))
        # Stop before the plug has answered start. A second child must
        # enqueue PowerOff and return immediately without sending it.
        stop, = self.start({"device": "http1234", "command": "PowerOff"}, 0, "command")
        stop.settimeout(0.5)
        self.assertTrue(self.result(stop)["ok"])
        second.settimeout(0.1)
        with self.assertRaises(socket.timeout):
            second.recv(4096)
        first.sendall(b"HTTP/1.1 500 Error\r\n\r\n")
        second.settimeout(2)
        self.assertIn(b"GET /rpc/Switch.Set?id=0&on=false HTTP/1.1", second.recv(4096))
        second.sendall(b"HTTP/1.1 200 OK\r\n\r\n")

    def test_timeout_closes_socket_and_releases_queued_power_off(self):
        hub, first, second = self.start({"device": "http1234", "command": "PowerOn"}, 2, "command")
        hub.settimeout(0.5)
        self.assertTrue(self.result(hub)["ok"])
        with first.makefile("rb") as request:
            self.assertIn(b"on=true", request.readline())
            while request.readline() not in (b"\r\n", b""):
                pass
            started = time.monotonic()
            stop, = self.start({"device": "http1234", "command": "PowerOff"}, 0, "command")
            stop.settimeout(0.5)
            self.assertTrue(self.result(stop)["ok"])
            # Withhold the reply. The client should close the first connection
            # itself and immediately drain the waiting command without a retry.
            self.assertEqual(request.read(1), b"")
            elapsed = time.monotonic() - started
            self.assertGreater(elapsed, 1.5)
            self.assertLess(elapsed, 3)
        second.settimeout(0.5)
        self.assertIn(b"on=false", second.recv(4096))
        second.sendall(b"HTTP/1.1 200 OK\r\n\r\n")

    def test_post_and_headers(self):
        hub, plug = self.start({"method": "POST", "url": BASE + "/power",
                                "body": '{"on":true}', "headers": {"Content-Type": "application/json"}})
        request = plug.recv(4096)
        self.assertIn(b"POST /power HTTP/1.1", request)
        self.assertIn(b"Content-Type: application/json", request)
        self.assertTrue(request.endswith(b'Content-Length: 11\r\n\r\n{"on":true}'))
        plug.sendall(b"HTTP/1.1 204 No Content\r\n\r\n")
        self.assertEqual(self.result(hub), {"ok": True, "status": 204})

    def test_errors_and_redirects_are_reported(self):
        for status in (302, 401, 500):
            hub, plug = self.start(ON)
            plug.recv(4096)
            plug.sendall(f"HTTP/1.1 {status} Error\r\nLocation: http://127.0.0.1/\r\n\r\n".encode())
            result = self.result(hub)
            self.assertFalse(result["ok"])
            self.assertEqual(result["status"], status)

    def test_unreachable_and_silent_devices(self):
        hub, = self.start(ON, 0)
        self.assertIn("Connection failed", self.result(hub)["error"])
        hub, plug = self.start(ON)
        plug.recv(4096)
        start = time.monotonic()
        self.assertIn("timed out", self.result(hub)["error"])
        self.assertLess(time.monotonic() - start, 3)

    def test_invalid_requests_never_connect(self):
        for url in ("http://127.0.0.1/", "http://169.254.1.1/", "http://8.8.8.8/",
                    "http://user:pass@192.168.1.1/", BASE + "/path\r\nX: value"):
            hub, = self.start(dict(ON, url=url), 0)
            self.assertIn("private IPv4", self.result(hub)["error"])
        for headers in ({"Host": "example"}, {"Authorization": "secret"}, {"Accept": "a\nb"}):
            hub, = self.start(dict(ON, headers=headers), 0)
            self.assertIn("header", self.result(hub)["error"])


if __name__ == "__main__":
    unittest.main()
