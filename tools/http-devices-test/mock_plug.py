"""A local, in-memory Shelly-style switch adapted from drpauldixon's PR #558.

Use only as a fake device in offline tests. It never controls a real relay.
"""
import argparse
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import math
import select
import threading
import time
from urllib.parse import parse_qs, urlsplit


def log(message):
    print(datetime.now().strftime("%H:%M:%S.%f")[:-3], message, flush=True)


class MockPlug(ThreadingHTTPServer):
    def __init__(self, address, delay_on, delay_off):
        super().__init__(address, PlugHandler)
        self.delays = {True: delay_on, False: delay_off}
        self.power = False
        self.lock = threading.Lock()


class PlugHandler(BaseHTTPRequestHandler):
    timeout = 15

    def log_message(self, format, *args):
        # Avoid printing entire URLs or headers from unexpected requests.
        pass

    def reply(self, status, result):
        body = json.dumps(result).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        url = urlsplit(self.path)
        params = parse_qs(url.query)
        if url.path == "/rpc/Switch.GetStatus":
            self.reply(200, {"id": 0, "output": self.server.power})
            return
        if url.path != "/rpc/Switch.Set" or params.get("id") != ["0"]:
            self.reply(404, {"error": "Use /rpc/Switch.Set?id=0&on=true or false"})
            return
        if params.get("on") not in (["true"], ["false"]):
            self.reply(400, {"error": "Expected on=true or on=false"})
            return

        # A real relay may switch even if its reply never reaches the hub.
        # Release the lock before waiting so we can see an overlapping Off.
        started = time.monotonic()
        power = params["on"] == ["true"]
        delay = self.server.delays[power]
        label = self.client_address[0] + (" PowerOn" if power else " PowerOff")
        with self.server.lock:
            previous = self.server.power
            self.server.power = power
            duplicate = " (duplicate)" if previous == power else ""
            log(f"{label}{duplicate}, delaying reply {delay:g}s")

        # Melodious sends a single GET and closes the socket at its deadline.
        # Watch for EOF rather than guessing a timeout from a late write.
        try:
            readable, _, _ = select.select([self.connection], [], [], delay)
            if readable and not self.connection.recv(1):
                log(f"{label} client closed after {time.monotonic() - started:.3f}s")
                return
            self.reply(200, {"was_on": previous})
            log(f"{label} HTTP 200 after {time.monotonic() - started:.3f}s")
        except (BrokenPipeError, ConnectionResetError):
            log(f"{label} disconnected after {time.monotonic() - started:.3f}s")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="0.0.0.0", help="IPv4 address to listen on (default %(default)s, all interfaces)")
    parser.add_argument("--port", type=int, default=8888)
    parser.add_argument("--delay-on", type=float, default=0, help="Seconds before replying to PowerOn")
    parser.add_argument("--delay-off", type=float, default=0, help="Seconds before replying to PowerOff")
    args = parser.parse_args()
    for delay in (args.delay_on, args.delay_off):
        if not math.isfinite(delay) or not 0 <= delay <= 60:
            parser.error("Use delays between 0 and 60 seconds.")
    with MockPlug((args.bind, args.port), args.delay_on, args.delay_off) as server:
        host = "<computer-lan-ip>" if args.bind == "0.0.0.0" else args.bind
        base = f"http://{host}:{server.server_port}/rpc"
        log("Mock plug initially OFF. Press Ctrl+C to stop.")
        print(f"PowerOn   {base}/Switch.Set?id=0&on=true")
        print(f"PowerOff  {base}/Switch.Set?id=0&on=false")
        print(f"Status    {base}/Switch.GetStatus?id=0", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
