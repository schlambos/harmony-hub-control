#!/usr/bin/env python3
"""#352: the hub's home-control device list must reach the Devices page.

GET /api/home-control/devices answers with one entry per device in
AutomationConfig.json. The route read the offline writer's reply file with a
32 KB cap, and read_file_alloc() returns nothing at all for a file over its
cap: a hub with about 85 lights and scenes got no answer, waited two minutes
and then said the writer "did not answer", so the "Home control (added in the
Logitech app)" group never appeared. Hub 1's 57 devices already fill 22 KB of
that reply (tools/touch-validator/codexactivity-automation-devices-test.lua
measures it).

This pins the contract the fix relies on: the list route reads with a cap of
its own, large enough for a big hub, and the shared reader takes its cap from
the caller instead of a literal every route inherits.

Run from the repo root:
    python3 -m unittest tools.ci.test_home_control_reply
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ROUTES = REPO / "payload" / "source" / "webui" / "routes_tv_lan.c"
ENGINE = REPO / "payload" / "source" / "webui" / "engine.c"
ENGINE_H = REPO / "payload" / "source" / "webui" / "engine.h"

# Hub 1's 57 devices fill about 22 KB; 256 KB leaves room for roughly ten
# times that many, which no Harmony hub reaches.
MIN_LIST_CAP = 256 * 1024
OTHER_ROUTES_CAP = 32 * 1024


def define(source: str, name: str) -> int:
    match = re.search(rf"#define\s+{name}\s+(\d+)", source)
    return int(match.group(1)) if match else -1


class HomeControlReplyTests(unittest.TestCase):
    def setUp(self):
        self.routes = ROUTES.read_text()
        self.engine = ENGINE.read_text()
        self.header = ENGINE_H.read_text()

    def test_the_list_route_reads_a_reply_big_enough_for_a_large_hub(self):
        self.assertGreaterEqual(
            define(self.routes, "MAX_AUTOMATION_REPLY"),
            MIN_LIST_CAP,
            "the home-control list still fits only a small hub's reply",
        )

    def test_the_list_route_asks_for_that_cap(self):
        body = self.routes.split("void render_home_control_devices_json", 1)
        self.assertEqual(len(body), 2, "render_home_control_devices_json is gone")
        call = re.search(
            r"offline_writer_request_(?:sized|timed)\((.*?)\);",
            body[1],
            re.S,
        )
        self.assertIsNotNone(
            call,
            "the list route does not ask the writer for a reply of its own size",
        )
        self.assertIn("MAX_AUTOMATION_REPLY", call.group(1))

    def test_the_shared_reader_takes_its_cap_from_the_caller(self):
        # The polling read must not keep a literal cap every route inherits.
        self.assertFalse(
            "read_file_alloc(ACTIVITY_RESPONSE_FILE, 32768" in self.engine,
            "the writer's reply is still read with a fixed 32 KB cap",
        )
        self.assertIn(
            "read_file_alloc(ACTIVITY_RESPONSE_FILE, max_response",
            self.engine,
        )
        self.assertIn("offline_writer_request_sized", self.header)

    def test_every_other_route_still_reads_the_usual_size(self):
        # The define lives in engine.h since the 32 MB stage-1 save work
        # (routes_activities.c uses it too, so the header is its home);
        # accept it in either file, but pin the value wherever it is.
        cap = define(self.engine, "OFFLINE_WRITER_REPLY_MAX")
        if cap < 0:
            cap = define(self.header, "OFFLINE_WRITER_REPLY_MAX")
        self.assertEqual(
            cap,
            OTHER_ROUTES_CAP,
            "routes that never needed more must keep the 32 KB cap",
        )
        wrapper = re.search(
            r"int offline_writer_request\((.*?)\)\s*\{(.*?)\n\}",
            self.engine,
            re.S,
        )
        self.assertIsNotNone(wrapper)
        self.assertIn("OFFLINE_WRITER_REPLY_MAX", wrapper.group(2))


if __name__ == "__main__":
    unittest.main()
