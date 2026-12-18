#!/usr/bin/env python3
"""Replay a screen remote's requests against a hub's engine over LTCP.

A remote with a screen reaches the hub's engine through hal, which relays
each HOT request to the engine's LTCP server (127.0.0.1:16717) on one socket.
This client speaks the same framing (tools/engine-boot-test/
remote_image_probe.py) and sends the requests a remote makes, in the order
the remote makes them, so a virtual hub's provisioning answers can be
checked without RF hardware:

  pair         getProvisionInfo, then statedigest (current_version 0) -- the
               remote's first resync after "Pairing successful"
  first-sync   pair, then setup.sync?begin, the resource pull the remote's
               own engine makes (proxy.resource?get for ActivityList,
               DeviceList, MapList, Context, Settings, AutomationConfig,
               CapabilityList), then setup.sync?end
  check        statedigest with the version the remote holds: 304 or 200
  manual-sync  check with version 0 (the remote's Sync button), pull, end
  auto-sync    check with the held version; pull only on a 200

The remote's own decision rules are applied to each answer (firmware
references: re/touch-fw luaworks setup/apihandler/account.lua
autoProvisionFromHub, harmonywebservices/proxy/sync.lua syncJuniperWithHub,
and the 950's hops/resync.lua:547-560 account check recorded in
re/reports/two-screen-remotes.md):

  * getProvisionInfo must be 200 with the number 3 as mode; anything else is
    "Pimento is not in hub mode" (502) and the remote stops.
  * The digest must say isSetupComplete true, carry an account id and a
    discovery server that equal what getProvisionInfo said; a difference is
    the remote's "account conflict" screen.
  * Every config resource must come back 200 (or 304 with an etag held), or
    syncJuniperWithHub aborts the pull.

Every model is the same on this path (Elite, Ultimate, Touch and 950 run the
same juniper luaworks); --model only changes the source tag and the skin
logged. --client N opens N connections (two screen remotes): each is its own
LTCP client, which is how the engine sees two hal sockets.

Output is one JSON object per step on stdout, values masked: ids, tokens,
emails and URIs never leave this process.

  python3 tools/hub-vm/remote_replay.py --port 26717 pair
  python3 tools/hub-vm/remote_replay.py --port 26717 first-sync --model elite
"""
import argparse
import json
import socket
import sys
import time

MODELS = {"elite": 111, "950": 112, "ultimate": 105, "touch": 99, "smart": 0}
CONFIG = ["ActivityList", "DeviceList", "MapList", "Context", "Settings",
          "AutomationConfig", "CapabilityList"]
STOCK_DISCOVERY_TAIL = "/Discovery/Discovery.svc"


def recv_exact(conn, buf, n):
    while len(buf) < n:
        chunk = conn.recv(65536)
        if not chunk:
            raise ConnectionError("closed")
        buf += chunk
    return buf[:n], buf[n:]


class Ltcp:
    def __init__(self, host, port, source):
        deadline = time.time() + 30
        while True:
            try:
                self.conn = socket.create_connection((host, port), timeout=5)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.5)
        self.conn.settimeout(60)
        self.buf = b""
        self.mid = 1
        self.source = source

    def close(self):
        self.conn.close()

    def _packet(self, payload, mid):
        chunks = [payload[i:i + 16383] for i in range(0, len(payload), 16383)] or [b""]
        out = bytearray([255, 8, mid, 1, 1, 1 + len(chunks)])
        for seq, chunk in enumerate(chunks):
            ln = len(chunk)
            # The short form holds 0-62: the engine refuses 63 there
            # ("processSecondaryPacket: invalid data size 63").
            if ln >= 63:
                out += bytes([seq & 63, 128 | 64 | ((ln >> 8) & 63), ln & 255])
            else:
                out += bytes([seq & 63, 128 | ln])
            out += chunk
        return bytes(out)

    def _read(self):
        hdr, self.buf = recv_exact(self.conn, self.buf, 4)
        if hdr[0] != 255:
            raise ValueError("bad LTCP service %r" % hdr[0])
        packets = 0
        for _ in range(hdr[3] & 63):
            b, self.buf = recv_exact(self.conn, self.buf, 1)
            length = b[0] & 63
            if length == 0:
                while True:
                    c, self.buf = recv_exact(self.conn, self.buf, 1)
                    if c == b"\x00":
                        break
            else:
                data, self.buf = recv_exact(self.conn, self.buf, length)
                packets = int.from_bytes(data, "big")
        payload = b""
        for _ in range(max(0, packets - 1)):
            h, self.buf = recv_exact(self.conn, self.buf, 2)
            ln = h[1]
            if ln & 64:
                lsb, self.buf = recv_exact(self.conn, self.buf, 1)
                size = ((ln & 63) << 8) | lsb[0]
            else:
                size = ln & 63
            data, self.buf = recv_exact(self.conn, self.buf, size)
            payload += data
        return payload

    def call(self, cmd, params=None):
        rid = "replay-%d" % self.mid
        body = json.dumps({"id": rid, "cmd": cmd, "source": self.source,
                           "params": params or {}}, separators=(",", ":")).encode()
        self.conn.sendall(self._packet(body, self.mid & 0x7F))
        self.mid += 1
        text = self._read().decode("latin1")
        head, _ = json.JSONDecoder().raw_decode(text)
        data = head.get("data") if isinstance(head, dict) else None
        return data if isinstance(data, dict) else {}


def present(v):
    return isinstance(v, (int, float)) or (isinstance(v, str) and v != "")


def discovery_kind(uri):
    if not isinstance(uri, str) or not uri:
        return "missing"
    return "stock" if uri.endswith(STOCK_DISCOVERY_TAIL) else "custom"


def mode_word(m):
    if isinstance(m, bool) or m is None:
        return "missing" if m is None else "other"
    if isinstance(m, (int, float)):
        return "number%d" % m if m == int(m) else "other"
    if isinstance(m, str):
        return "string" + m if m in ("0", "1", "2", "3", "4") else "other"
    return "other"


class Remote:
    def __init__(self, link, model):
        self.link = link
        self.model = model
        self.prov = None
        self.version = 0
        self.config = None
        self.content = None
        self.moved = False
        self.offered = (None, None)
        self.steps = []

    def emit(self, step, **kw):
        kw["step"] = step
        kw["model"] = self.model
        self.steps.append(kw)
        print(json.dumps(kw, sort_keys=True))
        sys.stdout.flush()

    def provision(self):
        data = self.link.call("setup.account?getProvisionInfo")
        code = str(data.get("errorCode", ""))
        mode = data.get("mode")
        ok = code == "200" and mode == 3 and not isinstance(mode, bool)
        self.prov = data if ok else None
        self.emit("getProvisionInfo", code=code, mode=mode_word(mode),
                  accountId="present" if present(data.get("accountId")) else "missing",
                  accountIdType=type(data.get("accountId")).__name__,
                  discovery=discovery_kind(data.get("discoveryServer")),
                  outcome="ok" if ok else "remote_stops_not_hub_mode")
        return ok

    def digest(self, version):
        data = self.link.call("connect.statedigest?get",
                              {"current_version": version, "format": "json"})
        code = str(data.get("errorCode", ""))
        if code == "304":
            self.emit("statedigest", code=code, sent=version, outcome="unchanged")
            return "unchanged"
        if code != "200":
            self.emit("statedigest", code=code, sent=version, outcome="refused")
            return "refused"
        complete = data.get("isSetupComplete")
        problems = []
        if data.get("mode") != 3:
            problems.append("mode")
        # The remote's sync URIs are built from the account id
        # (getResourceListForHub: "harmony://Account/" .. accountId), so a
        # missing one can't sync whatever it compares.
        if not present(data.get("accountId")):
            problems.append("accountId_missing")
        # The remote compares the discovery server with the one it holds; a
        # custom address is a conflict only when it differs from that.
        if self.prov is not None:
            if str(data.get("accountId")) != str(self.prov.get("accountId")):
                problems.append("accountId_differs_from_provision")
            if data.get("discoveryServer") != self.prov.get("discoveryServer"):
                problems.append("discovery_differs_from_provision")
        outcome = "ok"
        if problems:
            outcome = "account_conflict"
        elif complete is not True:
            outcome = "setup_incomplete"
        def num(key):
            try:
                return int(data.get(key))
            except (TypeError, ValueError):
                return None
        self.version = num("stateVersion") or 0
        # hops syncConfig: a digest whose config and content versions equal
        # the ones the remote holds is adopted without fetching anything.
        cfg, cnt = num("configVersion"), num("contentVersion")
        self.moved = (cfg != self.config) or (cnt != self.content)
        self.offered = (cfg, cnt)
        self.emit("statedigest", code=code, sent=version, isSetupComplete=complete,
                  mode=mode_word(data.get("mode")), problems=problems, outcome=outcome,
                  configMoved=cfg != self.config, contentMoved=cnt != self.content)
        return outcome

    def adopt(self):
        self.config, self.content = self.offered

    def pull(self):
        account = str((self.prov or {}).get("accountId", ""))
        remote = str((self.prov or {}).get("activeRemoteId", ""))
        uris = {
            "ActivityList": "harmony://Account/%s/ActivityList" % account,
            "DeviceList": "harmony://Account/%s/DeviceList" % account,
            "MapList": "harmony://Account/%s/MapList?excludeFunctionMaps=true" % account,
            "Context": "harmony://Remote/%s/Context" % remote,
            "Settings": "harmony://Account/%s/Remote/%s/Settings" % (account, remote),
            "AutomationConfig": "dynamite://HomeAutomationService/Config/",
            "CapabilityList": "harmony://Account/%s/CapabilityList" % account,
        }
        failed = []
        for name in CONFIG:
            data = self.link.call("proxy.resource?get", {"uri": uris[name]})
            code = str(data.get("code", data.get("errorCode", "")))
            if code not in ("200", "304"):
                failed.append("%s:%s" % (name, code or "none"))
        self.emit("pull", failed=failed, outcome="ok" if not failed else "pull_aborted")
        return not failed

    def end(self):
        data = self.link.call("setup.sync?end")
        self.emit("sync_end", code=str(data.get("errorCode", "")))


def flow(remote, name):
    """Returns synced | unchanged | nothing_to_fetch | paired, or the failure."""
    if name in ("pair", "first-sync"):
        if not remote.provision():
            return "stops_at_provision"
        d = remote.digest(0)
        if d != "ok":
            return d
        if name == "pair":
            return "paired"
        if not remote.pull():
            return "pull_aborted"
        remote.end()
        remote.adopt()
        return "synced"
    if name == "check":
        return remote.digest(remote.version)
    if name in ("manual-sync", "auto-sync"):
        if remote.prov is None and not remote.provision():
            return "stops_at_provision"
        d = remote.digest(0 if name == "manual-sync" else remote.version)
        if d == "unchanged":
            return "unchanged"
        if d != "ok":
            return d
        if name == "auto-sync" and not remote.moved:
            return "nothing_to_fetch"
        if not remote.pull():
            return "pull_aborted"
        remote.end()
        remote.adopt()
        return "synced"
    raise SystemExit("unknown flow " + name)


def load_state(path, remotes):
    try:
        with open(path) as f:
            saved = json.load(f)
    except (OSError, ValueError):
        return
    for r, s in zip(remotes, saved):
        r.version, r.config, r.content = s.get("version", 0), s.get("config"), s.get("content")
        r.prov = s.get("prov")


def save_state(path, remotes):
    with open(path, "w") as f:
        json.dump([{"version": r.version, "config": r.config, "content": r.content,
                    "prov": r.prov} for r in remotes], f)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=16717)
    ap.add_argument("--model", default="elite", choices=sorted(MODELS))
    ap.add_argument("--clients", type=int, default=1)
    ap.add_argument("--version", type=int, default=None,
                    help="the stateVersion the remote already holds")
    ap.add_argument("--shared-link", action="store_true",
                    help="all --clients share one LTCP connection, as hal relays every "
                         "screen remote over its one socket (one engine clientId, #525)")
    ap.add_argument("--stuck", type=int, default=0,
                    help="client number that takes the digest but never fetches "
                         "(a link loss or a hub restart mid-sync)")
    ap.add_argument("--state", default="",
                    help="file keeping what each remote holds between runs "
                         "(private: it holds the hub's provision answer)")
    ap.add_argument("flows", nargs="+")
    args = ap.parse_args()
    remotes = []
    shared = Ltcp(args.host, args.port, 1) if args.shared_link else None
    for i in range(args.clients):
        r = Remote(shared or Ltcp(args.host, args.port, 1), args.model)
        if args.version is not None:
            r.version = args.version
        remotes.append(r)
    if args.state:
        load_state(args.state, remotes)
    for name in args.flows:
        for i, r in enumerate(remotes):
            if args.stuck == i + 1 and name in ("first-sync", "manual-sync", "auto-sync"):
                # Takes the digest, then the link drops before any fetch.
                if r.prov is None:
                    r.provision()
                res = r.digest(0 if name != "auto-sync" else r.version)
                res = "stuck_after_" + res
            else:
                res = flow(r, name)
            print(json.dumps({"flow": name, "client": i + 1, "result": res}))
    for r in {id(r.link): r.link for r in remotes}.values():
        r.close()
    if args.state:
        save_state(args.state, remotes)
    print(json.dumps({"versions": [r.version for r in remotes]}))


if __name__ == "__main__":
    main()
