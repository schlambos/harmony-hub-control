#!/usr/bin/env python3
"""The Samsung worker under the PRODUCTION jail: chroot, no /proc, no /dev,
an unprivileged UID, 8 MiB of address space and 24 descriptors, run by the
shipped plugin-service.

The fake TV listens only on the secure WebSocket port (8002), so pairing and
key sending exercise the SDK's TLS/WebSocket path with the jail's hello
entropy (there is no /dev/urandom) and the worker's real production command
line (the supervisor passes no test port flags). The REST and IP Control
paths are covered by tools/samsung/samsung_smoke.py.

Run in Linux as root, in CI's container or any container with qemu-user:

    cc -static -Os -w -DWORKER_HTTP_TLS -DWORKER_WATCH_SLOTS=48 \
      -I payload/source -I bearssl-0.6/inc -I bearssl-0.6/src \
      -o /tmp/samsung-worker payload/source/samsung_worker.c \
      payload/source/plugins/sdk/worker_util.c \
      payload/source/plugins/sdk/worker_json.c \
      payload/source/plugins/sdk/worker_runtime.c \
      payload/source/plugins/sdk/worker_tls.c \
      payload/source/plugins/sdk/worker_ws.c \
      payload/source/plugins/sdk/worker_http.c $(find bearssl-0.6/src -name '*.c' | LC_ALL=C sort)
    python3 tools/samsung/samsung_jail_test.py --worker /tmp/samsung-worker \
      qemu-mips payload/bin/plugin-service

Only loopback and a disposable plugin root are used; no hub or TV is
contacted.
"""
from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PLUGIN = "com.melodious.samsung"
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent.parent))
from fake_samsung_tv import FakeSamsungTV  # noqa: E402
from tools.plugins.testkit.jail_harness import (  # noqa: E402
    check_jail, check_vault_record, check_vm_peak, ctl, eventually,
    install_worker, run_jail_test)


def rpc(path, method, params=None, timeout_ms=8000):
    return ctl(path, {"op": "rpc", "plugin": PLUGIN, "method": method,
                      "params": params or {}, "timeoutMs": timeout_ms})


def make_fake():
    # Production defaults: wss :8002 only. No REST :8001, plain WS :8001,
    # IP Control :1516 or UPnP :9197 listeners exist in this test.
    return FakeSamsungTV(ws_port=8002, ws1_port=None, ip_ports=(),
                         rest_port=None, upnp_port=None)


def check(args, root, ctl_path, vault, fake):
    install_worker(root, ctl_path, PLUGIN, args.worker)
    pid = check_jail(ctl_path, PLUGIN)

    started = rpc(ctl_path, "pair.start", {"host": "127.0.0.1", "name": "Jail TV"})
    assert started["ok"], started
    done = eventually(lambda: (lambda r: r if r["result"]["state"] in
                               ("paired", "denied", "failed") else None)(
                                   rpc(ctl_path, "pair.status")))
    assert done["result"]["state"] == "paired", done
    tv_id = done["result"]["tvId"]
    assert tv_id.startswith("samsung"), done
    print("pairing over wss in the jail: ok (TLS seeded by the hub, no /dev/urandom)")

    record = vault / "tvs.tsv"
    check_vault_record(record)
    saved = record.read_text()
    assert "127.0.0.1" in saved
    assert fake.ws_token and fake.ws_token in saved
    print("vault record 0600 with the WS token: ok")

    state = rpc(ctl_path, "state.get", {"deviceId": tv_id})["result"]
    assert state["paired"] is True, state
    eventually(lambda: (lambda s: s if s.get("connected") else None)(
        rpc(ctl_path, "state.get", {"deviceId": tv_id})["result"]))
    assert fake.ws_token not in json.dumps(state)
    assert fake.ws_token not in json.dumps(rpc(ctl_path, "pair.status"))

    sent = rpc(ctl_path, "send", {"deviceId": tv_id, "commandId": "directionup",
                                   "phase": "fire", "deadlineMs": 1500,
                                   "configuration": {}})
    assert sent["ok"], sent
    assert fake.wait_for_key("KEY_UP", "Click"), fake.keys
    print("supervisor send -> jailed worker -> fake TV over wss: ok")

    assert done["result"].get("error", "") == "", done
    check_vm_peak(pid)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("service", nargs="+")
    args = parser.parse_args()
    if os.getuid() != 0:
        parser.error("root is needed for the production privilege drop and jail")
    run_jail_test(PLUGIN, args.service, make_fake,
                  lambda root, ctl_path, vault, fake: check(args, root, ctl_path, vault, fake),
                  name="Samsung")


if __name__ == "__main__":
    main()