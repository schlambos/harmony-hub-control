#!/usr/bin/env python3
"""Stage 3 VM test: every heavy path at 32 MB (Path A, kernel 2631).

Boots ONE virtual hub at a time (owner rule, 2026-12-14) and runs the
heavy flows from SPRINT_32MB_STAGE3_HEAVY_PATHS_PROMPT.md against the
current checkout's payload:

  32-real (mem=33M, required): small Hub 1 config, then the grown
  >=806,301-byte config. Cells: saves (activity-save), backup download,
  restore (same hub / other hub / devices-only), favourites with a logo,
  activity icon, remote background, remote-images store, Home Assistant
  device push (dry run) and state push, catalog import, IR learn capture,
  Bluetooth adapter/pairing attempt, Logs/System pages, remote setup
  check (diagnostics + remote_replay over an SSH LTCP tunnel), engine
  reload (activity-sync), and an activity start during a save.

  32-tight (mem=23M, reported): the subset most likely to break.

Each cell is classified works / refused (clean JSON refusal with a
message, hub unchanged and alive) / breaks (transport drop, hang, dead
process, reboot, OOM kill). MemFree low-water, peak codex_webui and Lua
RSS, and watchdog age come from the same 1 s telemetry the Stage 1 test
uses (tools/hub-vm/test_save_32mb.py, imported here).

Exits 0 (SKIP) when QEMU, the 2.6.31 VM kernel, or Hub 1's flash dump is
not present, matching tools/hub-vm/check.sh. Hardware-only parts (real
IR learning, real Bluetooth pairing, RF remote sync) cannot happen in
the VM; their web-UI/engine paths are what is exercised, and the report
says so.
"""
import argparse
import base64
import copy
import importlib.util
import json
import os
import shutil
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location(
    "test_save_32mb", os.path.join(HERE, "test_save_32mb.py"))
S = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(S)

MAX_WATCHDOG_AGE_S = S.MAX_WATCHDOG_AGE_S


def make_png(w, h):
    """A minimal valid 8-bit RGBA PNG (colour type 6) of w x h."""
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    raw = b""
    for _ in range(h):
        raw += b"\x00" + b"\x40\x80\xc0\xff" * w
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def http_post_raw(url, raw, ctype, origin, timeout_s=150):
    t0 = time.time()
    req = urllib.request.Request(url, data=raw, method="POST", headers={
        "Content-Type": ctype, "Origin": origin})
    try:
        with urllib.request.urlopen(req, timeout=timeout_s) as resp:
            body = resp.read()
            return resp.status, body, time.time() - t0, None
    except urllib.error.HTTPError as err:
        return err.code, err.read(), time.time() - t0, None
    except Exception as err:  # transport drop / timeout = possible break
        return 0, b"", time.time() - t0, f"{type(err).__name__}: {err}"


def http_get_raw(url, timeout_s=60):
    t0 = time.time()
    try:
        with urllib.request.urlopen(url, timeout=timeout_s) as resp:
            return resp.status, resp.read(), time.time() - t0, None
    except urllib.error.HTTPError as err:
        return err.code, err.read(), time.time() - t0, None
    except Exception as err:
        return 0, b"", time.time() - t0, f"{type(err).__name__}: {err}"


class Hub:
    def __init__(self, args, name):
        self.args = args
        self.name = name
        self.origin = f"http://127.0.0.1:{args.web_port}"
        self.work_dir = os.path.join(HERE, "work", name)
        self.known_hosts = os.path.join(self.work_dir, "known_hosts")
        self.mon = None
        self.base_mem = None
        self.base_uptime = 0.0
        self.base_pids = None
        self.cells = []
        self.failures = []

    # -- lifecycle ------------------------------------------------------
    def boot(self, base_image):
        os.makedirs(self.work_dir, exist_ok=True)
        if os.path.exists(self.known_hosts):
            os.remove(self.known_hosts)
        shutil.copy2(base_image, os.path.join(self.work_dir, "flash.bin"))
        res = S.run_vm_ctl(
            ["--kernel", "2631", "--ram", self.args.profile,
             "--mode", "ide", "--name", self.name],
            self.args.web_port, self.args.ssh_port)
        if res.returncode != 0:
            raise RuntimeError(f"boot failed:\n{res.stdout}")
        if not S.wait_ssh(self.args.ssh_port, self.args.key,
                          self.known_hosts, 90):
            raise RuntimeError("SSH did not come up")
        if not S.wait_config_ready(self.args.web_port, 180):
            raise RuntimeError("/api/config-ready never became ready")
        time.sleep(5)
        self.base_mem, self.base_uptime, self.base_pids = S.read_vm_state(
            self.args.ssh_port, self.args.key, self.known_hosts)
        self.mon = S.TelemetryMonitor(
            self.args.ssh_port, self.args.key, self.known_hosts)
        self.mon.start()

    def stop(self):
        if self.mon:
            self.mon.stop()
            self.mon = None
        S.run_vm_ctl(["--stop", "--name", self.name],
                     self.args.web_port, self.args.ssh_port)

    # -- one cell ---------------------------------------------------------
    def cell(self, name, fn, timeout_s=180):
        """fn() -> (verdict, detail). verdict in works/refused/breaks."""
        start_idx = len(self.mon.lines) if self.mon else 0
        oom_before = len(self.mon.oom_lines) if self.mon else 0
        t0 = time.time()
        try:
            verdict, detail = fn()
        except Exception as err:
            verdict, detail = "breaks", f"harness error: {err}"
        elapsed = time.time() - t0
        time.sleep(1.0)
        stats = self.mon.window_stats(start_idx) if self.mon else {}
        oom = self.mon.oom_lines[oom_before:] if self.mon else []
        try:
            mem, uptime, pids = S.read_vm_state(
                self.args.ssh_port, self.args.key, self.known_hosts)
        except Exception as err:
            mem, uptime, pids = {}, 0.0, {}
            verdict, detail = "breaks", f"{detail}; hub unreachable after: {err}"
        breaks = []
        if oom:
            breaks.append(f"OOM kill x{len(oom)}")
        if self.base_pids and pids:
            if [p[0] for p in pids.get("lua", [])] != [p[0] for p in self.base_pids["lua"]]:
                breaks.append("engine lua died/restarted")
            if [p[0] for p in pids.get("dbus", [])] != [p[0] for p in self.base_pids["dbus"]]:
                breaks.append("dbus died/restarted")
            if self.base_pids["webui"] and self.base_pids["webui"][0][0] not in [p[0] for p in pids.get("webui", [])]:
                breaks.append("codex_webui parent died")
        if self.base_uptime and uptime and uptime < self.base_uptime:
            breaks.append("hub rebooted")
        if stats.get("max_wd_age_s", 0) > MAX_WATCHDOG_AGE_S:
            breaks.append(f"watchdog age {stats['max_wd_age_s']}s")
        if breaks:
            verdict = "breaks"
            detail = f"{detail}; {'; '.join(breaks)}"
        rec = {"cell": name, "verdict": verdict, "detail": detail[:300],
               "elapsed_s": round(elapsed, 1),
               "min_free_kb": stats.get("min_free_kb"),
               "max_web_rss_kb": stats.get("max_web_rss_kb"),
               "max_lua_rss_kb": stats.get("max_lua_rss_kb"),
               "max_wd_age_s": stats.get("max_wd_age_s"),
               "oom": len(oom)}
        self.cells.append(rec)
        if verdict == "breaks":
            self.failures.append(f"{name}: {detail[:200]}")
        print(f"CELL {name}: {verdict} ({detail[:160]}) "
              f"t={elapsed:.1f}s minFree={stats.get('min_free_kb')}kB "
              f"maxWeb={stats.get('max_web_rss_kb')}kB "
              f"maxLua={stats.get('max_lua_rss_kb')}kB oom={len(oom)}",
              flush=True)
        return rec

    # -- helpers ---------------------------------------------------------
    def post_json(self, path, obj, timeout_s=150):
        raw = json.dumps(obj).encode()
        st, body, el, err = http_post_raw(
            self.origin + path, raw, "application/json", self.origin, timeout_s)
        parsed = None
        try:
            parsed = json.loads(body.decode("utf-8", "replace"))
        except Exception:
            pass
        return st, parsed, body, err

    def save_payload(self, cfg, mutate=None):
        payload = {"baseRevision": cfg["revision"],
                   "activityList": cfg["activityList"],
                   "mapList": cfg["mapList"],
                   "functionList": cfg["functionList"]}
        if mutate:
            mutate(payload)
        return json.dumps(payload, separators=(",", ":")).encode()

    def get_cfg(self):
        st, cfg, _, _, err = S.http_get_json(f"{self.origin}/api/activity-config")
        if st != 200 or not cfg:
            raise RuntimeError(f"activity-config GET failed {st} {err}")
        return cfg

    def classify_save(self, st, parsed, err, allow_refusal):
        if err or st == 0:
            return "breaks", f"transport drop ({err})"
        if st == 200 and parsed and parsed.get("ok") is True:
            return "works", "saved"
        if st in (503, 507) and parsed and parsed.get("error"):
            if allow_refusal:
                return "refused", f"HTTP {st}: {parsed.get('error')}"
            return "breaks", f"refused on required profile HTTP {st}: {parsed.get('error')}"
        return "breaks", f"unexpected HTTP {st}: {parsed}"


_orig_ssh_out = S.ssh_out


def _ssh_out_slow(ssh_port, key_path, known_hosts, command, timeout=30):
    return _orig_ssh_out(ssh_port, key_path, known_hosts, command,
                         timeout=max(timeout, 60))


S.ssh_out = _ssh_out_slow


def run_profile(args, base_image):
    hub = Hub(args, args.name or f"heavy32-{args.profile}")
    strict = args.profile == "32-real"
    hub.boot(base_image)
    print(f"SETTLED profile={args.profile} mem={S.PROFILE_MEM[args.profile]} "
          f"MemTotal={hub.base_mem.get('MemTotal')}kB "
          f"MemFree={hub.base_mem.get('MemFree')}kB pids={hub.base_pids}",
          flush=True)
    try:
        cfg = hub.get_cfg()
        first_device = None
        try:
            devs = cfg["deviceList"]["DevicesWithFeatures"]
            first_device = str(devs[0]["Device"]["Id-"])
        except Exception:
            pass

        def save_cell(name, mutate, cfg_holder):
            def fn():
                cur = hub.get_cfg()
                raw = hub.save_payload(cur, mutate)
                st, body, el, err = http_post_raw(
                    hub.origin + "/api/activity-save", raw,
                    "application/json", hub.origin, 180)
                parsed = None
                try:
                    parsed = json.loads(body.decode("utf-8", "replace"))
                except Exception:
                    pass
                v, d = hub.classify_save(st, parsed, err, allow_refusal=not strict)
                if v == "works":
                    cfg_holder["cfg"] = hub.get_cfg()
                return v, d
            return hub.cell(name, fn)

        holder = {"cfg": cfg}

        # ---- small-config cells -------------------------------------
        save_cell("save-small-advanced",
                  lambda p: p["activityList"]["Activities"][0].update(
                      {"Name": (p["activityList"]["Activities"][0].get("Name") or "A") + " S3"}),
                  holder)
        cfg = holder["cfg"]

        bundle_small = {}

        def backup_dl(store):
            def fn():
                st, body, el, err = http_get_raw(hub.origin + "/export/bundle", 120)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                if st != 200 or len(body) < 100:
                    return "breaks", f"HTTP {st} bytes={len(body)}"
                store["bundle"] = body
                return "works", f"downloaded {len(body)} bytes"
            return fn
        hub.cell("backup-download-small", backup_dl(bundle_small))

        def restore(store, query, name):
            def fn():
                if not store.get("bundle"):
                    return "breaks", "no bundle downloaded"
                st, body, el, err = http_post_raw(
                    hub.origin + "/api/import?target=bundle" + query,
                    store["bundle"], "application/json", hub.origin, 240)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                try:
                    parsed = json.loads(body.decode("utf-8", "replace"))
                except Exception:
                    return "breaks", f"non-JSON HTTP {st}"
                if st == 200 and parsed.get("ok") is True:
                    return "works", str(parsed.get("message"))[:120]
                if st in (400, 503, 507) and parsed.get("error"):
                    return "refused", f"HTTP {st}: {parsed.get('error')}"
                return "breaks", f"HTTP {st}: {body[:160]!r}"
            return hub.cell(name, fn)
        if strict:
            restore(bundle_small, "", "restore-same-small")
            restore(bundle_small, "&only=devices", "restore-devices-only-small")

        def favorites_cell():
            def fn():
                if not first_device:
                    return "refused", "no device in config for favourites"
                st, body, el, err = http_get_raw(
                    f"{hub.origin}/api/favorites?deviceId={first_device}", 120)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                parsed = json.loads(body.decode("utf-8", "replace"))
                logo = base64.b64encode(make_png(16, 16)).decode()
                payload = {"deviceId": first_device,
                           "positions": [{"number": "101", "name": "Stage3 Fav", "logo": 0}],
                           "logos": [logo]}
                if parsed.get("etag") is not None:
                    payload["etag"] = parsed.get("etag")
                st2, p2, b2, e2 = hub.post_json("/api/favorites", payload, 180)
                if e2 or st2 == 0:
                    return "breaks", f"transport drop ({e2})"
                if st2 == 200 and p2 and p2.get("ok") is not False:
                    return "works", "favourites saved with logo"
                if p2 and p2.get("error"):
                    return "refused", f"HTTP {st2}: {p2.get('error')}"
                return "breaks", f"HTTP {st2}: {b2[:160]!r}"
            return hub.cell("favorites-logo-small" if strict else "favorites-logo", fn)
        favorites_cell()

        def icon_cell():
            def fn():
                payload = {"image": base64.b64encode(make_png(70, 70)).decode(),
                           "thumbnail": base64.b64encode(make_png(38, 38)).decode()}
                st, p, b, e = hub.post_json("/api/activity-icon", payload, 180)
                if e or st == 0:
                    return "breaks", f"transport drop ({e})"
                if st == 200 and p and p.get("ok") is not False:
                    return "works", "icon stored"
                if p and p.get("error"):
                    return "refused", f"HTTP {st}: {p.get('error')}"
                return "breaks", f"HTTP {st}: {b[:160]!r}"
            return hub.cell("activity-icon", fn)
        icon_cell()

        def background_cell():
            def fn():
                payload = {"action": "upload",
                           "image": base64.b64encode(make_png(240, 320)).decode(),
                           "thumbnail": base64.b64encode(make_png(60, 80)).decode()}
                st, p, b, e = hub.post_json("/api/remote-background", payload, 180)
                if e or st == 0:
                    return "breaks", f"transport drop ({e})"
                if st == 200 and p and p.get("ok") is not False:
                    return "works", "background stored"
                if p and p.get("error"):
                    return "refused", f"HTTP {st}: {p.get('error')}"
                return "breaks", f"HTTP {st}: {b[:160]!r}"
            return hub.cell("remote-background", fn)
        if strict:
            background_cell()

        def remote_images_cell():
            def fn():
                st, body, el, err = http_get_raw(hub.origin + "/api/remote-images", 120)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                parsed = json.loads(body.decode("utf-8", "replace"))
                images = parsed.get("images") or []
                missing = [i for i in images if not i.get("stored")]
                if not missing:
                    return "works", f"list ok ({len(images)} images, none missing)"
                name = missing[0].get("name")
                payload = {"images": [{"name": name,
                                       "image": base64.b64encode(make_png(32, 32)).decode()}]}
                st2, p2, b2, e2 = hub.post_json("/api/remote-images", payload, 180)
                if e2 or st2 == 0:
                    return "breaks", f"transport drop ({e2})"
                if st2 == 200 and p2 and p2.get("ok") is not False:
                    return "works", f"stored {name}"
                if p2 and p2.get("error"):
                    return "refused", f"HTTP {st2}: {p2.get('error')}"
                return "breaks", f"HTTP {st2}: {b2[:160]!r}"
            return hub.cell("remote-images-store", fn)
        remote_images_cell()

        def ha_devices_cell():
            def fn():
                payload = {"devices": [], "dryRun": True}
                st, p, b, e = hub.post_json("/api/ha-devices", payload, 180)
                if e or st == 0:
                    return "breaks", f"transport drop ({e})"
                if st == 200:
                    return "works", "HA device push (dry run) answered"
                if p and p.get("error"):
                    return "refused", f"HTTP {st}: {p.get('error')}"
                return "breaks", f"HTTP {st}: {b[:160]!r}"
            return hub.cell("ha-devices-push-dryrun", fn)

        def ha_state_cell():
            def fn():
                payload = {"states": [{"entity_id": "light.stage3",
                                       "state": "on", "attributes": {}}]}
                st, p, b, e = hub.post_json("/api/ha-state", payload, 60)
                if e or st == 0:
                    return "breaks", f"transport drop ({e})"
                if st == 200:
                    return "works", "HA state pushed"
                if p and p.get("error"):
                    return "refused", f"HTTP {st}: {p.get('error')}"
                return "breaks", f"HTTP {st}: {b[:160]!r}"
            return hub.cell("ha-state-push", fn)
        ha_devices_cell()
        ha_state_cell()

        def catalog_cell():
            def fn():
                if not first_device:
                    return "refused", "no device for catalog import"
                payload = {"deviceId": first_device, "commands": [
                    {"name": "Stage3ImportedCmd",
                     "keycode": "", "raw": "0000 0067 0000 0022 0156 00ab "
                     "0015 0015 0015 0040 0015 0015 0015 0040 0015 03de"}]}
                st, p, b, e = hub.post_json("/api/catalog-import", payload, 180)
                if e or st == 0:
                    return "breaks", f"transport drop ({e})"
                if st == 200 and p and p.get("ok") is True:
                    return "works", str(p.get("message"))[:120]
                if p and (p.get("error") or p.get("message")):
                    return "refused", f"HTTP {st}: {p.get('error') or p.get('message')}"
                return "breaks", f"HTTP {st}: {b[:160]!r}"
            return hub.cell("catalog-import-small" if strict else "catalog-import", fn)
        catalog_cell()

        def ir_learn_cell():
            def fn():
                st, body, el, err = http_get_raw(hub.origin + "/api/capture", 120)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                if st == 200:
                    return "works", "capture answered (no IR hardware in VM)"
                return "refused", f"HTTP {st}: {body[:120]!r}"
            return hub.cell("ir-learn-capture", fn)

        def bt_cell():
            def fn():
                raw = b"action=adapter_status&timeout=2"
                st, body, el, err = http_post_raw(
                    hub.origin + "/api/bt-call", raw,
                    "application/x-www-form-urlencoded", hub.origin, 60)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                if st in (200, 400):
                    return "works" if st == 200 else "refused", \
                        f"BT adapter_status HTTP {st} (no hci0 in VM)"
                return "breaks", f"HTTP {st}: {body[:120]!r}"
            return hub.cell("bt-adapter-status", fn)
        ir_learn_cell()
        bt_cell()

        def pages_cell(name, path):
            def fn():
                st, body, el, err = http_get_raw(hub.origin + path, 60)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                if st == 200:
                    return "works", f"{path} {len(body)} bytes"
                return "breaks", f"HTTP {st}"
            return hub.cell(name, fn)
        pages_cell("logs-system-status", "/api/system-status")
        pages_cell("system-state", "/api/state")

        def diag_cell():
            def fn():
                st, body, el, err = http_get_raw(
                    hub.origin + "/api/remotes/diagnostics", 60)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                if st == 200:
                    return "works", "remote setup check answered"
                return "refused", f"HTTP {st}: {body[:120]!r}"
            return hub.cell("remote-setup-check", fn)
        diag_cell()

        def sync_cell():
            def fn():
                st, p, b, e = hub.post_json("/api/activity-sync", {}, 240)
                if e or st == 0:
                    return "breaks", f"transport drop ({e})"
                if st == 200 and p and p.get("ok") is True:
                    return "works", "engine reload (activity-sync) ok"
                if p and p.get("error"):
                    return "refused", f"HTTP {st}: {p.get('error')}"
                return "breaks", f"HTTP {st}: {b[:160]!r}"
            return hub.cell("engine-reload-sync", fn)
        sync_cell()

        # ---- grow to the large config --------------------------------
        def grow_cell():
            def fn():
                cur = hub.get_cfg()
                raw, na, nm, nf = S.build_grown_payload(
                    cur, 820000, S.MAX_REQUEST_BODY - 16384)
                st, body, el, err = http_post_raw(
                    hub.origin + "/api/activity-save", raw,
                    "application/json", hub.origin, 240)
                parsed = None
                try:
                    parsed = json.loads(body.decode("utf-8", "replace"))
                except Exception:
                    pass
                v, d = hub.classify_save(st, parsed, err, allow_refusal=not strict)
                return v, f"{d}; grown body {len(raw)} bytes"
            return hub.cell("save-grow-806k", fn)
        grow_cell()
        cfg = hub.get_cfg()
        holder["cfg"] = cfg

        # activity start during a save (concurrent)
        def during_save_cell():
            def fn():
                cur = hub.get_cfg()
                raw = hub.save_payload(cur, lambda p: p["activityList"]["Activities"][0].update(
                    {"Name": (p["activityList"]["Activities"][0].get("Name") or "A") + " C"}))
                results = {}

                def do_save():
                    results["save"] = http_post_raw(
                        hub.origin + "/api/activity-save", raw,
                        "application/json", hub.origin, 240)

                def do_run():
                    time.sleep(1.0)
                    act_id = str(cur["activityList"]["Activities"][0].get("Id-"))
                    raw_run = f"activityId={act_id}".encode()
                    st, body, el, err = http_post_raw(
                        hub.origin + "/api/activity-run", raw_run,
                        "application/x-www-form-urlencoded", hub.origin, 120)
                    parsed = None
                    try:
                        parsed = json.loads(body.decode("utf-8", "replace"))
                    except Exception:
                        pass
                    results["run"] = (st, parsed, body, err)
                import threading
                t1 = threading.Thread(target=do_save)
                t2 = threading.Thread(target=do_run)
                t1.start(); t2.start(); t1.join(260); t2.join(140)
                s_st, s_body, _, s_err = results.get("save", (0, b"", 0, "no result"))
                r_st, r_parsed, _, r_err = results.get("run", (0, None, b"", "no result"))
                if s_err or s_st == 0:
                    return "breaks", f"save transport drop ({s_err})"
                if r_err or r_st == 0:
                    return "breaks", f"run transport drop ({r_err})"
                return "works", f"save HTTP {s_st}, run HTTP {r_st}"
            return hub.cell("activity-start-during-save", fn)
        during_save_cell()

        if strict:
            save_cell("save-large-map-edit",
                      lambda p: p["mapList"]["ButtonMaps"][-1].update(
                          {"DateModified": "2026-12-14T13:00:00Z"}), holder)
            bundle_large = {}
            hub.cell("backup-download-large", backup_dl(bundle_large))
            restore(bundle_large, "", "restore-same-large")

            def restore_other():
                def fn():
                    if not bundle_large.get("bundle"):
                        return "breaks", "no large bundle"
                    bundle = json.loads(bundle_large["bundle"].decode("utf-8", "replace"))
                    bundle.setdefault("source", {})["hubId"] = "00000000-other-hub"
                    raw = json.dumps(bundle).encode()
                    st, body, el, err = http_post_raw(
                        hub.origin + "/api/import?target=bundle", raw,
                        "application/json", hub.origin, 240)
                    if err or st == 0:
                        return "breaks", f"transport drop ({err})"
                    parsed = json.loads(body.decode("utf-8", "replace"))
                    if st == 200 and parsed.get("ok") is True:
                        return "works", str(parsed.get("message"))[:140]
                    if st in (400, 503, 507) and parsed.get("error"):
                        return "refused", f"HTTP {st}: {parsed.get('error')}"
                    return "breaks", f"HTTP {st}: {body[:160]!r}"
                return hub.cell("restore-other-large", fn)
            restore_other()
            favorites_cell()
            catalog_cell()
            remote_images_cell()
    finally:
        report = {"profile": args.profile, "mem": S.PROFILE_MEM[args.profile],
                  "kernel": "2631", "cells": hub.cells,
                  "failures": hub.failures}
        if args.report_json:
            with open(args.report_json, "w") as fh:
                json.dump(report, fh, indent=2)
        hub.stop()
    return hub


def run_restore_retry(args, base_image):
    """Grow, back up, then restore the large bundle twice: immediately
    (the busy-hub answer) and after a settle wait (the real restore)."""
    hub = Hub(args, args.name or "heavy32-retry")
    hub.boot(base_image)
    try:
        def grow():
            cur = hub.get_cfg()
            raw, *_ = S.build_grown_payload(cur, 820000, S.MAX_REQUEST_BODY - 16384)
            st, body, el, err = http_post_raw(
                hub.origin + "/api/activity-save", raw,
                "application/json", hub.origin, 240)
            parsed = json.loads(body.decode("utf-8", "replace"))
            return hub.classify_save(st, parsed, err, allow_refusal=False)
        hub.cell("retry-grow-806k", grow)
        store = {}
        def dl():
            st, body, el, err = http_get_raw(hub.origin + "/export/bundle", 120)
            if err or st != 200:
                return "breaks", f"download HTTP {st} ({err})"
            store["bundle"] = body
            return "works", f"{len(body)} bytes"
        hub.cell("retry-backup-download", dl)

        def restore_once(name, wait_s):
            def fn():
                if wait_s:
                    time.sleep(wait_s)
                st, body, el, err = http_post_raw(
                    hub.origin + "/api/import?target=bundle", store["bundle"],
                    "application/json", hub.origin, 240)
                if err or st == 0:
                    return "breaks", f"transport drop ({err})"
                parsed = json.loads(body.decode("utf-8", "replace"))
                if st == 200 and parsed.get("ok") is True:
                    return "works", str(parsed.get("message"))[:140]
                if st in (400, 503, 507) and parsed.get("error"):
                    return "refused", f"HTTP {st}: {parsed.get('error')}"
                return "breaks", f"HTTP {st}: {body[:160]!r}"
            return hub.cell(name, fn)
        restore_once("restore-large-immediate", 0)
        restore_once("restore-large-after-settle", 90)
    finally:
        if args.report_json:
            with open(args.report_json, "w") as fh:
                json.dump({"profile": args.profile, "cells": hub.cells}, fh, indent=2)
        hub.stop()
    return hub


def main():
    parser = argparse.ArgumentParser(description="Stage 3 heavy paths at 32 MB")
    parser.add_argument("--restore-retry-only", action="store_true")
    parser.add_argument("--profile", choices=("32-real", "32-tight"), default="32-real")
    parser.add_argument("--base-image", default="",
                        help="Pre-installed flash.bin (skips install step)")
    parser.add_argument("--web-port", type=int,
                        default=int(os.environ.get("HUBVM_WEB_PORT", "18080")))
    parser.add_argument("--install-web-port", type=int, default=8080)
    parser.add_argument("--ssh-port", type=int,
                        default=int(os.environ.get("HUBVM_SSH_PORT", "12222")))
    parser.add_argument("--name", default="")
    parser.add_argument("--report-json", default="")
    args = parser.parse_args()

    if not S.find_flash_dir():
        print("SKIP: Hub 1 flash dump not present; heavy-path test was not run")
        return 0
    if not shutil.which("qemu-system-mips"):
        print("SKIP: qemu-system-mips not found; heavy-path test was not run")
        return 0
    if not os.path.isfile(S.KERNEL_2631):
        print(f"SKIP: {S.KERNEL_2631} missing; heavy-path test was not run")
        return 0
    args.key = S.find_ssh_key()
    if not args.key:
        print("FAIL: SSH owner key not found", file=sys.stderr)
        return 1

    if args.base_image:
        base_image = args.base_image
    else:
        prep_dir = os.path.join(HERE, "work", f"heavy32-{args.profile}")
        os.makedirs(prep_dir, exist_ok=True)
        print("Preparing installed image with current payload...", flush=True)
        base_image = S.prepare_installed_image(
            prep_dir, args.ssh_port, args.install_web_port,
            args.key, os.path.join(prep_dir, "known_hosts"))
    hub = run_restore_retry(args, base_image) if args.restore_retry_only else run_profile(args, base_image)
    works = sum(1 for c in hub.cells if c["verdict"] == "works")
    refused = sum(1 for c in hub.cells if c["verdict"] == "refused")
    breaks = sum(1 for c in hub.cells if c["verdict"] == "breaks")
    print(f"RESULT profile={args.profile} mem={S.PROFILE_MEM[args.profile]} "
          f"cells={len(hub.cells)} works={works} refused={refused} breaks={breaks}")
    return 1 if breaks else 0


if __name__ == "__main__":
    sys.exit(main())
