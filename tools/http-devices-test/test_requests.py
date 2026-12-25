#!/usr/bin/env python3
"""Fake-HTTP tests for the generic HTTP plugin worker; no LAN is used."""

import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
PROBE_SOURCE = Path(__file__).with_name("probe.c")
SDK = ROOT / "payload/source/plugins/sdk"


def configuration(host="192.168.77.123", port=8101, on="/on", off="/off", commands=None):
    return {
        "typeId": "httpdevice",
        "values": {
            "host": host,
            "port": port,
            "poweronmethod": "get",
            "poweronpath": on,
            "poweroffmethod": "get",
            "poweroffpath": off,
            "commands": commands or [],
        },
    }


def custom(slot="cmd1", label="Custom", method="get", path="/custom", **extra):
    row = {"slot": slot, "label": label, "method": method, "path": path}
    row.update(extra)
    return row


def recv_exact(sock, size):
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise OSError("short frame")
        data += chunk
    return data


def read_request(sock):
    data = b""
    while b"\r\n\r\n" not in data:
        data += sock.recv(4096)
    head, body = data.split(b"\r\n\r\n", 1)
    length = 0
    for line in head.split(b"\r\n"):
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1].strip())
    while len(body) < length:
        body += sock.recv(4096)
    return head + b"\r\n\r\n" + body


def respond(sock, status=200, extra=""):
    reason = {200: "OK", 204: "No Content", 302: "Found", 401: "Unauthorized", 500: "Error"}[status]
    sock.sendall(f"HTTP/1.1 {status} {reason}\r\n{extra}Content-Length: 3\r\n\r\nxyz".encode())


class Worker:
    def __init__(self, probe, peers):
        self.probe = probe
        self.hub, child = socket.socketpair()
        self.hub.settimeout(5)
        self.servers = []
        clients = []
        for _ in range(peers):
            client, server = socket.socketpair()
            client.settimeout(5)
            server.settimeout(5)
            clients.append(client)
            self.servers.append(server)
        fds = [child.fileno(), *(client.fileno() for client in clients)]
        self.process = subprocess.Popen(
            [str(probe), *(str(fd) for fd in fds)],
            pass_fds=fds,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        child.close()
        for client in clients:
            client.close()
        self.next_id = 1
        self.events = []
        self.closed = False
        self.log = ""

    def rpc(self, method, params=None):
        request_id = self.next_id
        self.next_id += 1
        payload = json.dumps(
            {"id": request_id, "method": method, "params": params or {}},
            separators=(",", ":"),
            ensure_ascii=False,
        ).encode()
        self.hub.sendall(struct.pack(">I", len(payload)) + payload)
        while True:
            size = struct.unpack(">I", recv_exact(self.hub, 4))[0]
            message = json.loads(recv_exact(self.hub, size))
            if message.get("event"):
                self.events.append(message)
                continue
            if message.get("id") == request_id:
                return message

    def send(self, device, command, config):
        started = time.monotonic()
        reply = self.rpc("send", {
            "deviceId": device,
            "commandId": command,
            "phase": "fire",
            "deadlineMs": 2000,
            "configuration": config,
        })
        return reply, time.monotonic() - started

    def state(self, device, predicate, timeout=4):
        deadline = time.monotonic() + timeout
        last = None
        while time.monotonic() < deadline:
            reply = self.rpc("state.get", {"deviceId": device})
            last = reply.get("result", reply)
            if predicate(last):
                return last
            time.sleep(0.02)
        self.fail_state(last)

    def fail_state(self, last):
        raise AssertionError(f"state did not reach expected outcome: {last!r}; events={self.events!r}")

    def close(self):
        if self.closed:
            return self.log
        self.closed = True
        try:
            if self.process.poll() is None:
                self.rpc("stop")
        except (OSError, ValueError, struct.error):
            pass
        self.hub.close()
        try:
            _, stderr = self.process.communicate(timeout=4)
        except subprocess.TimeoutExpired:
            self.process.kill()
            _, stderr = self.process.communicate(timeout=2)
            raise AssertionError("worker did not stop")
        finally:
            for server in self.servers:
                server.close()
        self.log = stderr.decode(errors="replace")
        if self.process.returncode != 0:
            raise AssertionError(f"worker exited {self.process.returncode}: {self.log}")
        for private in (b"192.168.", b"Switch.Set", b"application/json", b'{"on":true', b"secret"):
            if private in stderr:
                raise AssertionError(f"private request data reached the log: {private!r}: {self.log}")
        return self.log

    def connect_count(self):
        marker = "mock-connects="
        line = next(line for line in self.log.splitlines() if line.startswith(marker))
        return int(line[len(marker):])


class HttpWorkerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory(prefix="http-worker-test-")
        cls.probe = Path(cls.folder.name) / "probe"
        subprocess.run(
            [os.environ.get("CC", "cc"), "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Werror",
             "-DWORKER_PROTOCOL_MINOR=2", str(PROBE_SOURCE), str(SDK / "worker_util.c"),
             str(SDK / "worker_json.c"), "-o", str(cls.probe)],
            cwd=ROOT,
            check=True,
        )
        subprocess.run([str(cls.probe), "--self-test"], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()

    def start(self, peers=1):
        worker = Worker(self.probe, peers)
        self.addCleanup(worker.close)
        hello = worker.rpc("hello", {"major": 1, "minMinor": 0, "maxMinor": 2})
        self.assertEqual(hello["result"], {"major": 1, "minor": 2})
        self.assertEqual(worker.rpc("health")["result"], {"ready": True})
        return worker

    def test_get_and_final_state(self):
        worker = self.start()
        config = configuration(port=8101.0, on="/rpc/Switch.Set?id=0&on=true")
        reply, elapsed = worker.send("plug1", "poweron", config)
        self.assertEqual(reply["result"], {"outcome": "queued"})
        self.assertLess(elapsed, 0.5)
        request = read_request(worker.servers[0])
        self.assertTrue(request.startswith(b"GET /rpc/Switch.Set?id=0&on=true HTTP/1.1\r\n"))
        self.assertIn(b"Host: 192.168.77.123:8101\r\n", request)
        self.assertIn(b"Content-Length: 0\r\n\r\n", request)
        respond(worker.servers[0], 204)
        state = worker.state("plug1", lambda value: value.get("keys_sent") == 1)
        self.assertTrue(state["reachable"])
        self.assertEqual(state["connects"], 1)
        self.assertEqual(state["error"], "poweron: HTTP 204; success")
        worker.close()
        self.assertEqual(worker.connect_count(), 1)

    def test_post_headers_body_and_literal_utf8(self):
        worker = self.start()
        body = '{"on":true,"label":"caf\u00e9"}'
        row = custom(method="post", path="/power?x=1", contenttype="application/json",
                     accept="application/json", body=body)
        config = configuration(commands=[row])
        valid = worker.rpc("settings.validate", {"configuration": config})
        self.assertEqual(valid["result"], {"valid": True})
        reply, _ = worker.send("plug1", "cmd1", config)
        self.assertEqual(reply["result"], {"outcome": "queued"})
        request = read_request(worker.servers[0])
        self.assertTrue(request.startswith(b"POST /power?x=1 HTTP/1.1\r\n"))
        self.assertIn(b"Content-Type: application/json\r\n", request)
        self.assertIn(b"Accept: application/json\r\n", request)
        self.assertIn(f"Content-Length: {len(body.encode())}\r\n".encode(), request)
        self.assertTrue(request.endswith(body.encode()))
        self.assertNotIn(b"Authorization", request)
        respond(worker.servers[0], 200)
        state = worker.state("plug1", lambda value: value.get("keys_sent") == 1)
        self.assertEqual(state["error"], "cmd1: HTTP 200; success")
        worker.close()

    def test_non_2xx_and_redirects_are_not_followed(self):
        for status in (302, 401, 500):
            with self.subTest(status=status):
                worker = self.start()
                reply, _ = worker.send("plug1", "poweron", configuration())
                self.assertEqual(reply["result"], {"outcome": "queued"})
                request = read_request(worker.servers[0])
                self.assertNotIn(b"Authorization", request)
                respond(worker.servers[0], status, "Location: http://8.8.8.8/\r\n")
                state = worker.state("plug1", lambda value: f"HTTP {status}; failed" in value.get("error", ""))
                self.assertTrue(state["reachable"])
                self.assertEqual(state["keys_sent"], 0)
                self.assertEqual(state["connects"], 1)
                worker.close()
                self.assertEqual(worker.connect_count(), 1)

    def test_refused_connection(self):
        worker = self.start(peers=0)
        reply, _ = worker.send("plug1", "poweron", configuration(port=8104))
        self.assertEqual(reply["result"], {"outcome": "queued"})
        state = worker.state("plug1", lambda value: "Connection failed" in value.get("error", ""))
        self.assertFalse(state["reachable"])
        self.assertEqual(state["connects"], 0)
        self.assertEqual(state["keys_sent"], 0)
        worker.close()
        self.assertEqual(worker.connect_count(), 1)

    def test_connect_timeout_is_one_second(self):
        worker = self.start(peers=0)
        started = time.monotonic()
        reply, _ = worker.send("plug1", "poweron", configuration(port=8103))
        self.assertEqual(reply["result"], {"outcome": "queued"})
        state = worker.state("plug1", lambda value: "Connection timed out" in value.get("error", ""), timeout=3)
        elapsed = time.monotonic() - started
        self.assertGreaterEqual(elapsed, 0.7)
        self.assertLess(elapsed, 1.8)
        self.assertIn("HTTP 0; failed", state["error"])
        worker.close()
        self.assertEqual(worker.connect_count(), 1)

    def test_total_timeout_releases_next_command_without_retry(self):
        worker = self.start(peers=2)
        config = configuration(on="/a-on", off="/a-off")
        worker.send("plug1", "poweron", config)
        first = worker.servers[0]
        self.assertIn(b"GET /a-on ", read_request(first))
        started = time.monotonic()
        reply, elapsed = worker.send("plug1", "poweroff", config)
        self.assertEqual(reply["result"], {"outcome": "queued"})
        self.assertLess(elapsed, 0.5)
        second = worker.servers[1]
        second.settimeout(0.2)
        with self.assertRaises(socket.timeout):
            second.recv(1)
        second.settimeout(5)
        first.settimeout(4)
        self.assertEqual(first.recv(1), b"")
        elapsed = time.monotonic() - started
        self.assertGreater(elapsed, 1.5)
        self.assertLess(elapsed, 3.0)
        self.assertIn(b"GET /a-off ", read_request(second))
        respond(second, 200)
        state = worker.state("plug1", lambda value: value.get("error") == "poweroff: HTTP 200; success")
        self.assertEqual(state["keys_sent"], 1)
        self.assertEqual(state["connects"], 2)
        self.assertTrue(any("poweron: HTTP 0; failed (Response timed out.)" in
                            event.get("params", {}).get("error", "") for event in worker.events))
        worker.close()
        self.assertEqual(worker.connect_count(), 2)

    def test_slow_plug_does_not_hold_up_another_device(self):
        worker = self.start(peers=3)
        config_a = configuration(port=8101, on="/a-on", off="/a-off")
        config_b = configuration(port=8102, on="/b-on", off="/b-off")
        worker.send("a", "poweron", config_a)
        self.assertIn(b"GET /a-on ", read_request(worker.servers[0]))
        worker.send("a", "poweroff", config_a)
        reply, elapsed = worker.send("b", "poweron", config_b)
        self.assertEqual(reply["result"], {"outcome": "queued"})
        self.assertLess(elapsed, 0.5)
        self.assertIn(b"GET /b-on ", read_request(worker.servers[1]))
        worker.servers[2].settimeout(0.2)
        with self.assertRaises(socket.timeout):
            worker.servers[2].recv(1)
        worker.servers[2].settimeout(5)
        respond(worker.servers[1], 200)
        worker.state("b", lambda value: value.get("error") == "poweron: HTTP 200; success")
        respond(worker.servers[0], 500)
        self.assertIn(b"GET /a-off ", read_request(worker.servers[2]))
        respond(worker.servers[2], 200)
        worker.state("a", lambda value: value.get("error") == "poweroff: HTTP 200; success")
        worker.close()
        self.assertEqual(worker.connect_count(), 3)

    def test_four_waiting_commands_then_queue_full(self):
        worker = self.start()
        rows = [custom(slot=f"cmd{index}", label=f"Command {index}", path=f"/c{index}")
                for index in range(1, 6)]
        config = configuration(commands=rows)
        for command in ("poweron", "cmd1", "cmd2", "cmd3", "cmd4"):
            reply, _ = worker.send("plug1", command, config)
            self.assertEqual(reply["result"], {"outcome": "queued"})
        reply, _ = worker.send("plug1", "cmd5", config)
        self.assertEqual(reply["error"]["code"], "busy")
        read_request(worker.servers[0])
        worker.close()
        self.assertEqual(worker.connect_count(), 1)

    def test_invalid_destinations_never_connect(self):
        for host in ("8.8.8.8", "169.254.1.1", "127.0.0.1", "172.32.1.1", "192.168.001.1"):
            with self.subTest(host=host):
                worker = self.start(peers=0)
                reply, _ = worker.send("plug1", "poweron", configuration(host=host))
                self.assertEqual(reply["error"]["code"], "invalid")
                worker.close()
                self.assertEqual(worker.connect_count(), 0)

    def test_hub_own_private_address_never_connects(self):
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            # UDP connect selects a local interface without sending a packet.
            probe.connect(("192.168.77.123", 9))
            host = probe.getsockname()[0]
        finally:
            probe.close()
        worker = self.start(peers=0)
        reply, _ = worker.send("plug1", "poweron", configuration(host=host))
        self.assertEqual(reply["error"]["code"], "invalid")
        self.assertIn("hub", reply["error"]["message"].lower())
        worker.close()
        self.assertEqual(worker.connect_count(), 0)

    def test_invalid_commands_never_connect(self):
        cases = []
        cases.append(configuration(port="bad"))
        cases.append(configuration(on="http://192.168.1.1/"))
        cases.append(configuration(on="/bad\r\nX-Test: value"))
        cases.append(configuration(commands=[custom(method="put")]))
        cases.append(configuration(commands=[custom(method="get", body="not-allowed")]))
        cases.append(configuration(commands=[custom(contenttype="application/json\r\nAuthorization: secret")]))
        cases.append(configuration(commands=[custom(contenttype="x" * 1000, accept="y" * 100)]))
        for config in cases:
            with self.subTest(config=config):
                worker = self.start(peers=0)
                command = "cmd1" if config["values"]["commands"] else "poweron"
                reply, _ = worker.send("plug1", command, config)
                self.assertEqual(reply["error"]["code"], "invalid")
                worker.close()
                self.assertEqual(worker.connect_count(), 0)

    def test_oversized_ids_are_rejected_without_a_crash(self):
        worker = self.start(peers=0)
        for device, command in (("x" * 100, "poweron"), ("plug1", "x" * 100)):
            reply, _ = worker.send(device, command, configuration())
            self.assertEqual(reply["error"]["code"], "invalid")
        worker.close()
        self.assertEqual(worker.connect_count(), 0)

    def test_all_30_slots_and_duplicate_label_validation(self):
        worker = self.start(peers=0)
        rows = [custom(slot=f"cmd{index}", label=f"Command {index}", path=f"/c{index}")
                for index in range(1, 31)]
        config = configuration(commands=rows)
        reply = worker.rpc("settings.validate", {"configuration": config})
        self.assertEqual(reply["result"], {"valid": True})
        rows[1]["label"] = rows[0]["label"]
        reply = worker.rpc("settings.validate", {"configuration": config})
        self.assertEqual(reply["error"]["code"], "invalid")
        worker.close()
        self.assertEqual(worker.connect_count(), 0)

    def test_device_and_whole_set_limits(self):
        worker = self.start(peers=0)
        config = configuration()
        for index in range(16):
            reply = worker.rpc("settings.apply", {
                "deviceId": f"dev{index}", "revision": f"r{index}", "configuration": config,
            })
            self.assertIn("result", reply, reply)
        reply = worker.rpc("settings.apply", {"deviceId": "dev16", "configuration": config})
        self.assertEqual(reply["error"]["code"], "conflict")
        saved = worker.rpc("settings.get", {"deviceId": "dev0"})
        self.assertEqual(saved["result"]["values"]["host"], "192.168.77.123")
        worker.close()

        worker = self.start(peers=0)
        for index in range(9):
            large = configuration()
            large["values"]["pad"] = "x" * 7800
            reply = worker.rpc("settings.apply", {"deviceId": f"large{index}", "configuration": large})
            if index < 8:
                self.assertIn("result", reply, reply)
            else:
                self.assertEqual(reply["error"]["code"], "conflict")
        worker.close()
        self.assertEqual(worker.connect_count(), 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
