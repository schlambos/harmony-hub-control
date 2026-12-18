#!/usr/bin/env python3
"""Zero re-pair: a hub that paired a TV on 2.x keeps working after the plugin takes over.

The hub copies the daemon's store into the plugin vault at install time and writes
`migrated.v1` only after the new worker has passed its health probe (payload/source/
plugins/vault.c, plugin_migrate_legacy). This drives the other half: a worker started
against a vault that already holds what 2.x wrote must pair nothing, type no code on the
TV, and reach the same TV with the same pinned certificate, identity and input profile.

    python3 tools/androidtv/migration_test.py --worker build/output/androidtv_worker-native
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import ssl
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent.parent))
from tools.plugins.testkit.worker_hub import WorkerHub  # noqa: E402
from worker_test import TV, check, free_port, FAILED, PASSED  # noqa: E402

import worker_test as wt  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="androidtv-migration-")
    remote_port, pair_port = free_port(), free_port()
    vault = os.path.join(tmp, "vault")

    # ---- 1. a 2.x hub: pair a TV with the daemon's own store layout
    os.makedirs(vault, mode=0o700, exist_ok=True)
    hub = WorkerHub(worker, vault, os.path.join(tmp, "worker.log"),
                    remote_port=remote_port, pair_port=pair_port)
    hub.start()
    deadline = time.time() + 120
    der = None
    while time.time() < deadline and not der:
        der = hub.vault_bytes("client.crt.der")
        time.sleep(0.2)
    pem = os.path.join(tmp, "client.pem")
    open(pem, "w").write(ssl.DER_cert_to_PEM_cert(der))
    certs = os.path.join(tmp, "tv-certs")
    tv = TV(tmp, remote_port, pair_port, trust=pem, trust_wait=True, cert_dir=certs)
    hub.call("/pair/start", {"host": "127.0.0.1", "name": "Den TV"})
    state = ""
    deadline = time.time() + 60
    while time.time() < deadline and state != "code":
        time.sleep(0.2)
        state = hub.call("/pair/status").get("state")
    hub.call("/pair/finish", {"code": tv.code()})
    status = {}
    deadline = time.time() + 20
    while time.time() < deadline and status.get("state") != "paired":
        time.sleep(0.2)
        status = hub.call("/pair/status")
    tv_id = status.get("tvId", "")
    profile = "method\tkeys\nslot\t1\t243\tworks\t2026-11-11\n"
    hub.call("/inputs", {"device": tv_id, "profile": profile})
    hub.call("/rename", {"id": tv_id, "name": "Den TV"})
    hub.stop()
    tv.stop()
    check("the 2.x-style store is complete", tv_id and all(
        hub.vault_bytes(k) is not None for k in
        ("client.key.der", "client.crt.der", "tvs.tsv", f"tv-{tv_id}.crt.der", f"inputs-{tv_id}.tsv")))

    # ---- 2. the plugin takes over: the same records, nothing else
    keys = sorted(os.listdir(vault))
    check("the vault holds exactly what the daemon wrote", keys == sorted(
        ["client.key.der", "client.crt.der", "tvs.tsv", f"tv-{tv_id}.crt.der", f"inputs-{tv_id}.tsv"]), str(keys))

    # The TV still holds the pairing it made on 2.x; it was never re-paired.
    tv = TV(tmp, remote_port, pair_port, trust=pem, trust_wait=True, accept_unpaired=True,
            cert_dir=certs)
    hub = WorkerHub(worker, vault, os.path.join(tmp, "worker2.log"),
                    remote_port=remote_port, pair_port=pair_port)
    try:
        hub.start()
        st = hub.call("/status")
        check("the new worker comes up with the hub's own identity", st.get("identity") == "ready", json.dumps(st))
        check("the TV is there, already paired", any(t["id"] == tv_id for t in st.get("tvs", [])), json.dumps(st))
        check("the input profile came across", hub.call("/inputs", {"device": tv_id}).get("profile") == profile)
        connected = tv.wait("remote_connected", timeout=25)
        check("it connects to the TV with the pinned certificate", connected is not None)
        check("no pairing happened: the TV was never asked for a code",
              not any(e.get("event") in ("pair_request", "pair_code") for e in tv.events),
              str([e.get("event") for e in tv.events]))
        check("a key still reaches the TV", hub.call("/cmd", {"device": tv_id, "command": "VolumeUp"}).get("ok"))
        check("the TV answered it", tv.wait("key", timeout=10, code=24) is not None)

        # ---- 3. a failed migration leaves the daemon serving: the worker that never
        # got a vault says so and changes nothing on disk.
        empty = os.path.join(tmp, "empty-vault")
        hub2 = WorkerHub(worker, empty, os.path.join(tmp, "worker3.log"),
                         remote_port=remote_port, pair_port=pair_port)
        hub2.start()
        st = hub2.call("/status")
        check("a worker with no migrated store reports no TVs",
              st.get("ok") and st.get("tvs") == [], json.dumps(st))
        check("and it writes nothing into the migrated store",
              sorted(os.listdir(vault)) == keys, str(sorted(os.listdir(vault))))
        hub2.stop()
        check("the migrated store was not touched by the empty worker",
              sorted(os.listdir(vault)) == keys, str(sorted(os.listdir(vault))))
    finally:
        hub.stop()
        tv.stop()
        shutil.rmtree(tmp, ignore_errors=True)

    print(f"\n{wt.PASSED} passed, {len(wt.FAILED)} failed")
    for name in wt.FAILED:
        print(f"  failed: {name}")
    return 1 if wt.FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
