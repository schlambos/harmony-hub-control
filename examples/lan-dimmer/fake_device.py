"""A loopback LAN dimmer fixture using the example worker's HTTP contract."""

from http.server import BaseHTTPRequestHandler, HTTPServer
import json


class Dimmer(BaseHTTPRequestHandler):
    level = 50

    def send_level(self):
        data = json.dumps({"level": Dimmer.level}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path == "/level":
            self.send_level()
        else:
            self.send_error(404)

    def do_POST(self):
        if self.path == "/toggle":
            Dimmer.level = 0 if Dimmer.level else 50
        elif self.path == "/raise":
            Dimmer.level = min(100, Dimmer.level + 10)
        elif self.path == "/lower":
            Dimmer.level = max(0, Dimmer.level - 10)
        else:
            self.send_error(404)
            return
        self.send_level()


if __name__ == "__main__":
    HTTPServer(("127.0.0.1", 8383), Dimmer).serve_forever()
