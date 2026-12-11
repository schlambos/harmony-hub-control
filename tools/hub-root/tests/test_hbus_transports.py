"""Offline framing and isolation tests for fresh-hub root transports."""
import contextlib
import io
import json
import unittest
from unittest.mock import Mock, patch

import harmony_usb_bridge as usb
import harmony_xmpp_root_shell as lan
import run_harmony_hub_tool as tool


class HbusTransportTests(unittest.TestCase):
    def test_explicit_hidapi_path_is_bytes(self):
        backend = object.__new__(usb.HidApiBackend)
        backend._raw_paths = {}
        backend._hid = Mock()
        device = usb.DeviceInfo(backend="hidapi", path="chosen", vendor_id=0x046D, product_id=0xC129)
        with patch.object(usb, "HidApiHandle") as opened:
            backend.open(device)
        opened.assert_called_once_with(backend._hid, b"chosen")

    def test_post_framing_and_close(self):
        connection = Mock()
        response = connection.getresponse.return_value
        response.status = 200
        response.read.return_value = b'{"id":"6161616161616161","code":200,"data":{}}'
        with patch.object(lan.http.client, "HTTPConnection", return_value=connection) as factory, patch.object(lan.os, "urandom", return_value=b"a" * 8):
            reply = lan.HttpPostTransport("192.0.2.1").call("harmony.log?put", {"resource": []}, 30)
        self.assertEqual(reply["code"], 200)
        factory.assert_called_once_with("192.0.2.1", 8088, timeout=38)
        method, path, body, headers = connection.request.call_args.args
        self.assertEqual((method, path), ("POST", "/"))
        self.assertEqual(json.loads(body), {"id": "6161616161616161", "cmd": "harmony.log?put", "params": {"resource": []}, "timeout": 30})
        self.assertEqual(headers["Origin"], "http://sl.dhg.myharmony.com")
        connection.close.assert_called_once()

    def test_post_rejects_status_mismatch_truncation_without_retry(self):
        for status, raw in ((302, b"redirect"), (200, b'{"id":"other","code":200}'), (200, b'{'), (200, b"x" * 2_000_001)):
            connection = Mock()
            connection.getresponse.return_value.status = status
            connection.getresponse.return_value.read.return_value = raw
            with self.subTest(status=status, size=len(raw)), patch.object(lan.http.client, "HTTPConnection", return_value=connection), self.assertRaises((RuntimeError, ValueError)):
                lan.HttpPostTransport("192.0.2.1").call("test", {})
            connection.request.assert_called_once()
            connection.close.assert_called_once()

    def test_json_adapter_preserves_raw_content_and_engine_errors(self):
        backend = Mock()
        backend.call.return_value = {"code": 200, "data": {"errorCode": "594", "errorString": "production"}}
        adapter = lan.JsonRootTransport(backend)
        response = adapter.call("connect.jsonfiletransfer?put", lan.jft_put_body("../../pkg/test", "manifest.json", 'a&b="☃"'))
        self.assertEqual(response.code, "594")
        self.assertEqual(backend.call.call_args.args[1], {"path": "../../pkg/test", "file": "manifest.json", "content": 'a&b="☃"'})
        backend.call.return_value = {"id": "x", "code": 417, "msg": "not allowed", "data": {}}
        self.assertEqual(adapter.call("test", {}).code, "417")

    def test_command_framing_and_fragmented_response(self):
        for size in (1, 50, 60, 64, 200, 1400):
            message = {"id": "wanted", "code": 200, "data": "x" * size}
            frames = usb.hbus_command_frames(message, 7)
            self.assertTrue(all(len(frame) == 64 for frame in frames))
            self.assertEqual(frames[0][:5], bytes([255, 8, 7, 1, 2]))
            raw = b"".join(frames)
            self.assertEqual(usb.hbus_response_messages(raw), [message])
            for end in range(0, len(raw), 64):
                self.assertEqual(usb.hbus_response_messages(raw[:end]), [])

    def test_separately_padded_primary_and_notifications(self):
        message = {"id": "wanted", "code": 200}
        frames = usb.hbus_command_frames(message, 4)
        raw = b"".join(frames)
        payload = json.dumps(message, separators=(",", ":")).encode()
        packed = bytes([255, 8, 0x84, 1, 1, 2, 1, 0x80 | len(payload)]) + payload
        self.assertEqual(usb.hbus_response_messages(packed.ljust(64, b"\x00")), [message])
        self.assertEqual(usb.hbus_response_messages(raw + raw), [message, message])
        with self.assertRaises(usb.UsbBridgeError):
            usb.hbus_response_messages(bytes([255, 8, 255, 1]).ljust(64, b"\x00"))

    def test_command_bounds(self):
        for message, sequence in (({"data": "x" * 16384}, 1), ({}, 64), ({}, -1)):
            with self.assertRaises(usb.UsbBridgeError):
                usb.hbus_command_frames(message, sequence)

    def test_usb_transport_matches_json_id_not_notifications(self):
        handle = Mock()
        device = usb.DeviceInfo(backend="hidapi", path="chosen", vendor_id=0x046D, product_id=0xC129)
        transport = usb.UsbHbusTransport(usb.parse_args(["--device-path", "chosen"]))
        def exchange(handle, device, frames, timeout, expect, stop, **kwargs):
            request = usb.hbus_response_messages(b"".join(frames))[0]
            notification = b"".join(usb.hbus_command_frames({"id": "other", "code": 200}, 0))
            response = b"".join(usb.hbus_command_frames({"id": request["id"], "code": 200, "data": {}}, 0))
            self.assertFalse(stop(notification))
            self.assertTrue(stop(notification + response))
            return notification + response, []
        with patch.object(transport.bridge, "open_handle", return_value=(handle, device)), patch.object(transport.bridge, "exchange_reports", side_effect=exchange), patch.object(usb, "usb_process_lock", return_value=contextlib.nullcontext()):
            self.assertEqual(transport.call("connect.sysinfo?get", {})["code"], 200)
        handle.close.assert_called_once()

    def test_usb_ambiguous_device_fails_before_open(self):
        transport = usb.UsbHbusTransport(usb.parse_args([]))
        with patch.object(transport.bridge, "enumerate_devices", return_value=[Mock(), Mock()]), patch.object(transport.bridge, "open_handle") as opened, patch.object(usb, "usb_process_lock", return_value=contextlib.nullcontext()), self.assertRaises(usb.UsbBridgeError):
            transport.call("connect.sysinfo?get", {})
        opened.assert_not_called()

    def test_json_root_never_refreshes_xmpp_or_uses_fallback_for_tde(self):
        adapter = lan.JsonRootTransport(Mock())
        with patch.object(lan, "wait_for_port", side_effect=AssertionError):
            lan.refresh_xmpp_session(adapter, "unused", 5222, "unused")
        with patch.object(lan, "log_put"), patch.object(lan.time, "sleep"), patch.object(lan, "tde_readback", return_value=(False, lan.XmppResponse("", "594", "production", ""))), patch.object(lan, "collect_hub_ids", side_effect=AssertionError), contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit):
            lan.open_tde_gate(adapter, "unused", 5222, 8088, "domain", "")

    def test_empty_tde_marker_is_filled_without_log_write(self):
        # Hal's /tde/enable write creates /etc/tdeenable empty: jsonfiletransfer
        # then answers 598, which means the gate verifier already passed. The
        # tool fills the marker content instead of demanding a log-write.
        adapter = lan.JsonRootTransport(Mock())
        empty = lan.XmppResponse("", "598", "Empty file", "")
        filled = lan.XmppResponse("", "200", "OK", '{"1":""}')
        with patch.object(lan, "tde_readback", side_effect=[(False, empty), (True, filled)]) as readback, patch.object(lan, "json_put") as put, patch.object(lan, "log_put", side_effect=AssertionError), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            lan.open_tde_gate(adapter, "unused", 5222, 8088, "domain", "")
        put.assert_called_once_with(adapter, "../../etc", "tdeenable", "1", "write empty /etc/tdeenable marker content")
        self.assertEqual(readback.call_count, 2)

    def test_fw_status_parsing_takes_the_top_level_status(self):
        # setup.firmware?status answers with fwStatus, whose packages each
        # carry their own "status"; only the outer one gates harmony.log?put.
        outer = '{"packageId":"","totalBytes":0,"packages":{"heos":{"status":0}},"expectedStages":0,"status":4}'
        self.assertEqual(lan.parse_fw_status(outer), 4)
        self.assertEqual(lan.parse_fw_status(json.dumps(outer)), 4)
        self.assertEqual(lan.parse_fw_status('{"status":"5"}'), 5)
        self.assertEqual(lan.parse_fw_status('{"status":0}'), 0)
        for junk in ("", "not json", "{}", '{"status":true}', '{"status":"x"}'):
            with self.subTest(payload=junk):
                self.assertIsNone(lan.parse_fw_status(junk))

    def test_fw_status_info_reports_wedged_5_and_busy_packages(self):
        # The #377 field shape: status 5, nothing staged, packages idle.
        wedged = '{"packageId":"","totalBytes":0,"packages":{"heos":{"status":0},"caseta":{"status":0}},"expectedStages":0,"status":5}'
        info = lan.parse_fw_status_info(wedged)
        self.assertEqual(info, {"status": 5, "package": "caseta", "busy_packages": []})
        busy = '{"status":5,"packages":{"heos":{"status":1},"caseta":{"status":0}}}'
        self.assertEqual(lan.parse_fw_status_info(busy)["busy_packages"], ["heos"])
        self.assertIsNone(lan.parse_fw_status_info("not json"))

    def _fw_info(self, status, busy=()):
        return {"status": status, "package": "caseta", "busy_packages": list(busy)}

    def test_settle_status_5_nothing_staged_uses_retry0_check(self):
        # Regression for #377/@cascodigital and #402: status 5, packageId "",
        # totalBytes 0, packageremove policy-denied (401.2). The settle must
        # not touch packageremove or reboot; one impersonated check with
        # retryCount 0 makes the engine run resetStatus() (5 -> 0).
        transport = Mock(spec=lan.XmppTransport)
        transport.call.return_value = lan.XmppResponse("", "200", "OK", "{\"status\":0}")
        with patch.object(lan, "read_fw_status_info", side_effect=[self._fw_info(5), self._fw_info(0)]) as read, patch.object(lan, "reopen_xmpp_after_app_restart", side_effect=AssertionError), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(lan.settle_fw_download_status(transport, "192.0.2.1", 5222))
        transport.call.assert_called_once_with(
            "setup.firmware?check",
            {"caller": "packagemgr", "retryCount": 0, "package": ["caseta"]},
            lan.FW_SETTLE_TIMEOUT,
        )
        self.assertEqual(read.call_count, 2)
        called_cmds = [c.args[0] for c in transport.call.call_args_list]
        self.assertNotIn("harmony.firmware?packageremove", called_cmds)

    def test_settle_status_4_triggers_a_check_first(self):
        # At 4 the settle call alone only restores 4, so a trigger check
        # (retryCount 1) runs first; once the status reads 5 the settle lands.
        transport = Mock(spec=lan.XmppTransport)
        transport.call.return_value = lan.XmppResponse("", "200", "OK", "")
        reads = [self._fw_info(4), self._fw_info(5), self._fw_info(0)]
        with patch.object(lan, "read_fw_status_info", side_effect=reads), patch.object(lan, "reopen_xmpp_after_app_restart", side_effect=AssertionError), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(lan.settle_fw_download_status(transport, "192.0.2.1", 5222))
        retry_counts = [c.args[1]["retryCount"] for c in transport.call.call_args_list]
        self.assertEqual(retry_counts, [1, 0])

    def test_settle_leaves_a_running_download_and_settled_statuses_alone(self):
        transport = Mock()
        for status, expected in ((2, False), (0, True), (1, True), (3, True), (None, False)):
            info = None if status is None else self._fw_info(status)
            with self.subTest(status=status), patch.object(lan, "read_fw_status_info", return_value=info), patch.object(lan, "fw_firmware_check", side_effect=AssertionError), patch.object(lan, "reopen_xmpp_after_app_restart", side_effect=AssertionError), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(lan.settle_fw_download_status(transport, "192.0.2.1", 5222), expected)

    def test_settle_reports_busy_packages_when_resetstatus_cannot_settle(self):
        adapter = lan.JsonRootTransport(Mock())
        busy = self._fw_info(5, busy=("heos",))
        with patch.object(lan, "read_fw_status_info", side_effect=[busy, busy]), patch.object(lan, "fw_firmware_check", return_value=True), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertFalse(lan.settle_fw_download_status(adapter, "unused", 5222))
        self.assertIn("heos", out.getvalue())

    def test_settle_falls_back_to_one_restart_on_xmpp(self):
        # First settle does not answer (check wedged in its service-discovery
        # lookup): restart once, then settle while the boot check is in flight.
        xmpp = Mock(spec=lan.XmppTransport)
        reads = [self._fw_info(5), self._fw_info(5), self._fw_info(5), self._fw_info(0)]
        with patch.object(lan, "read_fw_status_info", side_effect=reads), patch.object(lan, "fw_firmware_check", side_effect=[False, True]) as check, patch.object(lan, "reopen_xmpp_after_app_restart") as restart, patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(lan.settle_fw_download_status(xmpp, "192.0.2.1", 5222))
        restart.assert_called_once()
        self.assertEqual(check.call_count, 2)

    def test_persistent_203_settles_then_opens_the_gate(self):
        xmpp = Mock(spec=lan.XmppTransport)
        closed = lan.XmppResponse("", "594", "production", "")
        opened = lan.XmppResponse("", "200", "OK", "1")
        err203 = SystemExit("write /etc/tdeenable failed: code=203 error=Firmware download in progress")
        with patch.object(lan, "tde_readback", side_effect=[(False, closed), (False, closed), (True, opened)]), patch.object(lan, "log_put", side_effect=[err203, err203, None]) as put, patch.object(lan, "settle_fw_download_status", return_value=True) as settle, patch.object(lan, "collect_hub_ids", side_effect=AssertionError), patch.object(lan.time, "sleep"), patch.object(lan, "FW_DOWNLOAD_WAIT_ATTEMPTS", 1), contextlib.redirect_stdout(io.StringIO()):
            lan.open_tde_gate(xmpp, "192.0.2.1", 5222, 8088, "domain", "")
        settle.assert_called_once()
        self.assertEqual(put.call_count, 3)

    def test_persistent_203_on_json_transport_also_settles(self):
        # USB/POST root (JsonRootTransport) got no 203 recovery at all before;
        # the settle needs no reboot, so it applies there too (#402 usb-root).
        adapter = lan.JsonRootTransport(Mock())
        closed = lan.XmppResponse("", "594", "production", "")
        opened = lan.XmppResponse("", "200", "OK", "1")
        err203 = SystemExit("write /etc/tdeenable failed: code=203 error=Firmware download in progress")
        with patch.object(lan, "tde_readback", side_effect=[(False, closed), (False, closed), (True, opened)]), patch.object(lan, "log_put", side_effect=[err203, err203, None]), patch.object(lan, "settle_fw_download_status", return_value=True) as settle, patch.object(lan.time, "sleep"), patch.object(lan, "FW_DOWNLOAD_WAIT_ATTEMPTS", 1), contextlib.redirect_stdout(io.StringIO()):
            lan.open_tde_gate(adapter, "unused", 5222, 8088, "domain", "")
        settle.assert_called_once()

    def test_persistent_203_on_a_running_download_keeps_the_old_guidance(self):
        xmpp = Mock(spec=lan.XmppTransport)
        closed = lan.XmppResponse("", "594", "production", "")
        err203 = SystemExit("write /etc/tdeenable failed: code=203 error=Firmware download in progress")
        with patch.object(lan, "tde_readback", return_value=(False, closed)), patch.object(lan, "log_put", side_effect=err203), patch.object(lan, "settle_fw_download_status", return_value=False), patch.object(lan, "reopen_xmpp_after_app_restart"), patch.object(lan, "collect_hub_ids", return_value=[]), patch.object(lan.time, "sleep"), patch.object(lan, "FW_DOWNLOAD_WAIT_ATTEMPTS", 1), contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as ctx:
            lan.open_tde_gate(xmpp, "192.0.2.1", 5222, 8088, "domain", "")
        self.assertIn("no factory reset is needed for 203", str(ctx.exception).lower())

    def test_fw_download_203_marker_write_waits_and_retries(self):
        adapter = lan.JsonRootTransport(Mock())
        closed = lan.XmppResponse("", "594", "production", "")
        opened = lan.XmppResponse("", "200", "OK", "1")
        err203 = SystemExit("write /etc/tdeenable failed: code=203 error=Firmware download in progress")
        with patch.object(lan, "tde_readback", side_effect=[(False, closed), (True, opened)]), patch.object(lan, "log_put", side_effect=[err203, None]) as put, patch.object(lan.time, "sleep") as sleep, patch.object(lan, "FW_DOWNLOAD_WAIT_SECONDS", 7), contextlib.redirect_stdout(io.StringIO()):
            lan.open_tde_gate(adapter, "unused", 5222, 8088, "domain", "")
        self.assertEqual(put.call_count, 2)
        sleep.assert_any_call(7)

    def test_fw_download_203_persistent_reports_status_guidance(self):
        adapter = lan.JsonRootTransport(Mock())
        closed = lan.XmppResponse("", "594", "production", "")
        err203 = SystemExit("write /etc/tdeenable failed: code=203 error=Firmware download in progress")
        with patch.object(lan, "tde_readback", return_value=(False, closed)), patch.object(lan, "log_put", side_effect=err203), patch.object(lan.time, "sleep"), patch.object(lan, "FW_DOWNLOAD_WAIT_ATTEMPTS", 2), patch.object(lan, "FW_DOWNLOAD_WAIT_SECONDS", 1), contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as ctx:
            lan.open_tde_gate(adapter, "unused", 5222, 8088, "domain", "")
        msg = str(ctx.exception)
        self.assertIn("203", msg)
        self.assertIn("setup.firmware?status", msg)
        self.assertIn("tempOta", msg)
        self.assertIn("no factory reset is needed for 203", msg.lower())

    def test_empty_marker_still_empty_reports_gate_open(self):
        adapter = lan.JsonRootTransport(Mock())
        empty = lan.XmppResponse("", "598", "Empty file", "")
        with patch.object(lan, "tde_readback", return_value=(False, empty)), patch.object(lan, "json_put", side_effect=SystemExit("write empty /etc/tdeenable marker content failed: code=500 error=x")), patch.object(lan, "log_put"), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as ctx:
            lan.open_tde_gate(adapter, "unused", 5222, 8088, "domain", "")
        self.assertIn("gate is open but /etc/tdeenable is still empty", str(ctx.exception))

    def test_unified_cli_forwards_transport_and_dry_run_stays_offline(self):
        for name in ("post", "usb"):
            with patch.object(lan, "main") as run, contextlib.redirect_stdout(io.StringIO()):
                tool.main(["--action", "lan-root", "--transport", name, "--dry-run", "--ignore-saved-hub-id"])
            args = lan.parse_args(run.call_args.args[0])
            self.assertEqual(args.transport, name)
            self.assertTrue(args.ignore_saved_hub_id)
            with patch("socket.create_connection", side_effect=AssertionError), patch.object(usb, "HarmonyUsbBridge", side_effect=AssertionError), contextlib.redirect_stdout(io.StringIO()):
                lan.main(run.call_args.args[0])

    def test_json_upload_chain_never_uses_lan_fallback_or_hub_ids(self):
        backend = Mock()
        def reply(cmd, params, timeout):
            data = {}
            if cmd.endswith("?get"):
                data = {"tdeenable": "1", "manifest.json": 'testpkg /data/test_stage rootssh-lan-xmpp', "testpkg.lua": "/data/test_stage", "result.json": {"ok": True}}.get(params["file"], {})
            return {"id": "x", "code": 200, "data": data}
        backend.call.side_effect = reply
        adapter = lan.JsonRootTransport(backend)
        with patch.object(lan, "WebSocketTransport", side_effect=AssertionError), patch.object(lan, "collect_hub_ids", side_effect=AssertionError), patch.object(lan, "refresh_xmpp_session", side_effect=lambda *a: None), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(lan.upload_and_install(adapter, "unused", 5222, 8088, "domain", "testpkg", "/data/test_stage", {"version": "rootssh-lan-xmpp"}, {"f1.1": "YWJj"}, ""), ("", []))
        calls = [call.args[0] for call in backend.call.call_args_list]
        self.assertIn("harmony.log?put", calls)
        self.assertIn("connect.jsonfiletransfer?put", calls)
        self.assertIn("harmony.automation?discover", calls)
