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

    def _pair_transport(self):
        transport = Mock(spec=lan.XmppTransport)
        ok = lan.XmppResponse("", "200", "OK", "{\"status\":0}")
        transport.call_pair.return_value = (ok, ok)
        return transport

    def test_settle_status_5_nothing_staged_uses_retry0_check(self):
        # Regression for #377/@cascodigital and #402: status 5, packageId "",
        # totalBytes 0, packageremove policy-denied (401.2). The settle must
        # not touch packageremove or reboot; the impersonated retryCount 0
        # check makes the engine run resetStatus() (5 -> 0).
        transport = self._pair_transport()
        with patch.object(lan, "read_fw_status_info", side_effect=[self._fw_info(5), self._fw_info(0)]) as read, patch.object(lan, "reopen_xmpp_after_app_restart", side_effect=AssertionError), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(lan.settle_fw_download_status(transport, "192.0.2.1", 5222))
        transport.call_pair.assert_called_once()
        args = transport.call_pair.call_args.args
        self.assertEqual(args[0], "setup.firmware?check")
        self.assertEqual(args[1]["retryCount"], lan.FW_SETTLE_TRIGGER_RETRY)
        self.assertEqual(args[3]["retryCount"], 0)
        self.assertEqual(args[3]["package"], ["caseta"])
        self.assertEqual(read.call_count, 2)
        transport.call.assert_not_called()

    def test_settle_status_4_parked_hub_settles(self):
        # #402 (@Pffzzhh): a hub parked at status 4 never settled before,
        # because the settle check only resets when it starts at 5. The
        # trigger and settle checks now go in flight together, so the settle
        # enters at 5 and resetStatus() clears the parked 4.
        transport = self._pair_transport()
        reads = [self._fw_info(4), self._fw_info(0)]
        with patch.object(lan, "read_fw_status_info", side_effect=reads), patch.object(lan, "reopen_xmpp_after_app_restart", side_effect=AssertionError), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(lan.settle_fw_download_status(transport, "192.0.2.1", 5222))
        transport.call_pair.assert_called_once()
        args = transport.call_pair.call_args.args
        self.assertEqual([args[1]["retryCount"], args[3]["retryCount"]], [lan.FW_SETTLE_TRIGGER_RETRY, 0])

    def test_settle_leaves_a_running_download_and_settled_statuses_alone(self):
        transport = Mock()
        for status, expected in ((2, False), (0, True), (1, True), (3, True), (None, False)):
            info = None if status is None else self._fw_info(status)
            with self.subTest(status=status), patch.object(lan, "read_fw_status_info", return_value=info), patch.object(lan, "fw_firmware_check", side_effect=AssertionError), patch.object(lan, "reopen_xmpp_after_app_restart", side_effect=AssertionError), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(lan.settle_fw_download_status(transport, "192.0.2.1", 5222), expected)

    def test_settle_reports_busy_packages_when_resetstatus_cannot_settle(self):
        backend = Mock()
        backend.call_pair.return_value = ({"code": 200, "data": {}}, {"code": 200, "data": {}})
        adapter = lan.JsonRootTransport(backend)
        busy = self._fw_info(5, busy=("heos",))
        reads = [busy] * (1 + lan.FW_SETTLE_ROUNDS)
        with patch.object(lan, "read_fw_status_info", side_effect=reads), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertFalse(lan.settle_fw_download_status(adapter, "unused", 5222))
        self.assertIn("heos", out.getvalue())

    def test_settle_falls_back_to_one_restart_on_xmpp(self):
        # First settle does not answer (check wedged in its service-discovery
        # lookup): restart once, then settle while the boot check is in flight.
        xmpp = Mock(spec=lan.XmppTransport)
        ok = lan.XmppResponse("", "200", "OK", "{\"status\":0}")
        xmpp.call_pair.side_effect = [TimeoutError("timed out"), (ok, ok)]
        reads = [self._fw_info(5), self._fw_info(5), self._fw_info(5), self._fw_info(0)]
        with patch.object(lan, "read_fw_status_info", side_effect=reads), patch.object(lan, "reopen_xmpp_after_app_restart") as restart, patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(lan.settle_fw_download_status(xmpp, "192.0.2.1", 5222))
        restart.assert_called_once()
        self.assertEqual(xmpp.call_pair.call_count, 2)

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
        with patch.object(lan, "tde_readback", return_value=(False, closed)), patch.object(lan, "log_put", side_effect=err203), patch.object(lan, "settle_fw_download_status", return_value=False), patch.object(lan, "read_fw_status_info", return_value=self._fw_info(2)), patch.object(lan, "reopen_xmpp_after_app_restart"), patch.object(lan, "collect_hub_ids", return_value=[]), patch.object(lan.time, "sleep"), patch.object(lan, "FW_DOWNLOAD_WAIT_ATTEMPTS", 1), contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as ctx:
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
        with patch.object(lan, "tde_readback", return_value=(False, closed)), patch.object(lan, "log_put", side_effect=err203), patch.object(lan, "read_fw_status_info", return_value=self._fw_info(2)), patch.object(lan.time, "sleep"), patch.object(lan, "FW_DOWNLOAD_WAIT_ATTEMPTS", 2), patch.object(lan, "FW_DOWNLOAD_WAIT_SECONDS", 1), contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as ctx:
            lan.open_tde_gate(adapter, "unused", 5222, 8088, "domain", "")
        msg = str(ctx.exception)
        self.assertIn("203", msg)
        self.assertIn("setup.firmware?status", msg)
        self.assertIn("tempOta", msg)
        self.assertIn("no factory reset is needed for 203", msg.lower())

    def test_melodious_hub_with_tde_already_open_is_unaffected(self):
        xmpp = Mock(spec=lan.XmppTransport)
        opened = lan.XmppResponse("", "200", "OK", "1")
        with (
            patch.object(lan, "tde_readback", return_value=(True, opened)),
            patch.object(lan, "log_put", side_effect=AssertionError),
            patch.object(lan, "settle_fw_download_status", side_effect=AssertionError),
            patch.object(lan, "recover_from_wedged_boot", side_effect=AssertionError),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            lan.open_tde_gate(xmpp, "192.0.2.1", 5222, 8088, "domain", "")

    def test_reboot_race_succeeds_on_first_second_and_third_boot(self):
        for winning_boot in (1, 2, 3):
            with self.subTest(winning_boot=winning_boot):
                xmpp = Mock(spec=lan.XmppTransport)
                outcomes = ["wedged"] * (winning_boot - 1) + ["opened"]
                with (
                    patch.object(lan, "_quick_hub_ids_http", return_value=["12345678"]),
                    patch.object(lan, "_restart_hub_for_wedge_recovery", return_value=True) as restart,
                    patch.object(lan, "_wait_for_hub_reboot_and_port", return_value=True) as wait_up,
                    patch.object(lan, "_race_boot_window", side_effect=outcomes) as race,
                    patch.object(lan, "wait_for_port", return_value=True),
                    contextlib.redirect_stdout(io.StringIO()) as out,
                ):
                    result = lan.recover_from_wedged_boot(xmpp, "192.0.2.1", 5222, 8088, "domain", "12345678")
                self.assertEqual(result, "opened")
                self.assertEqual(restart.call_count, winning_boot)
                self.assertEqual(wait_up.call_count, winning_boot)
                self.assertEqual(race.call_count, winning_boot)
                xmpp.open.assert_called_once()
                self.assertIn(f"boot {winning_boot}/3", out.getvalue())

    def test_reboot_race_exhausted_reports_plain_failure_message(self):
        xmpp = Mock(spec=lan.XmppTransport)
        closed = lan.XmppResponse("", "594", "production", "")
        err203 = SystemExit("write /etc/tdeenable failed: code=203 error=Firmware download in progress")
        with (
            patch.object(lan, "tde_readback", return_value=(False, closed)),
            patch.object(lan, "log_put", side_effect=err203),
            patch.object(lan, "settle_fw_download_status", return_value=False),
            patch.object(lan, "read_fw_status_info", return_value=self._fw_info(5)),
            patch.object(lan, "_quick_hub_ids_http", return_value=["12345678"]),
            patch.object(lan, "_restart_hub_for_wedge_recovery", return_value=True) as restart,
            patch.object(lan, "_wait_for_hub_reboot_and_port", return_value=True),
            patch.object(lan, "_race_boot_window", return_value="wedged"),
            patch.object(lan.time, "sleep"),
            patch.object(lan, "FW_DOWNLOAD_WAIT_ATTEMPTS", 1),
            contextlib.redirect_stdout(io.StringIO()),
            self.assertRaises(SystemExit) as ctx,
        ):
            lan.open_tde_gate(xmpp, "192.0.2.1", 5222, 8088, "domain", "12345678")
        self.assertEqual(restart.call_count, 3)
        msg = str(ctx.exception)
        self.assertIn("stuck waiting on logitech's servers", msg.lower())
        self.assertIn("nothing on the hub was changed", msg.lower())
        self.assertIn("run setup again later", msg.lower())

    def test_open_tde_gate_enters_reboot_race_when_hub_stops_answering(self):
        xmpp = Mock(spec=lan.XmppTransport)
        with (
            patch.object(lan, "tde_readback", side_effect=TimeoutError("timed out")),
            patch.object(lan, "recover_from_wedged_boot", return_value="opened") as recover,
            contextlib.redirect_stdout(io.StringIO()),
        ):
            lan.open_tde_gate(xmpp, "192.0.2.1", 5222, 8088, "domain", "12345678")
        recover.assert_called_once()

    def test_race_boot_window_fires_status_settle_marker_back_to_back(self):
        ws_calls = []

        class FakeWs:
            def __init__(self, host, hub_id, port, domain):
                pass

            def call(self, cmd, params, timeout=20):
                ws_calls.append((cmd, params))
                if cmd == "setup.firmware?status":
                    status = 0 if any(c[0] == "setup.firmware?check" for c in ws_calls) else 5
                    return {"code": "200", "data": {"status": status, "packages": {"caseta": {"status": 0}}}}
                if cmd == "setup.firmware?check":
                    return {"code": "200", "data": {"status": 0}}
                if cmd == "harmony.log?put":
                    return {"code": "200", "data": {"errorCode": "200"}}
                if cmd == "connect.jsonfiletransfer?get":
                    return {"code": "200", "data": "1\n"}
                raise AssertionError(cmd)

        with patch.object(lan, "WebSocketTransport", FakeWs), patch.object(lan.time, "sleep"):
            outcome = lan._race_boot_window("192.0.2.1", 8088, "domain", ["12345678"])
        self.assertEqual(outcome, "opened")
        self.assertEqual(
            [c[0] for c in ws_calls],
            [
                "setup.firmware?status",
                "setup.firmware?check",
                "setup.firmware?status",
                "harmony.log?put",
                "connect.jsonfiletransfer?get",
            ],
        )
        self.assertEqual(ws_calls[1][1], {"caller": "packagemgr", "retryCount": 0, "package": ["caseta"]})

    def test_race_boot_window_at_status_4_overlaps_trigger_and_settle(self):
        # A hub parked at 4 during the race: trigger and settle must be in
        # flight together, in the first window, or the window is wasted.
        ws_calls = []
        pairs = []

        class FakeWs:
            def __init__(self, host, hub_id, port, domain):
                pass

            def call(self, cmd, params, timeout=20):
                ws_calls.append((cmd, params))
                if cmd == "setup.firmware?status":
                    status = 0 if pairs else 4
                    return {"code": "200", "data": {"status": status, "packages": {"caseta": {"status": 0}}}}
                if cmd == "harmony.log?put":
                    return {"code": "200", "data": {"errorCode": "200"}}
                if cmd == "connect.jsonfiletransfer?get":
                    return {"code": "200", "data": "1\n"}
                raise AssertionError(cmd)

            def call_pair(self, cmd_a, params_a, cmd_b, params_b, timeout_a=20, timeout_b=20):
                pairs.append((params_a, params_b))
                return {"code": "200", "data": {}}, {"code": "200", "data": {}}

        with patch.object(lan, "WebSocketTransport", FakeWs), patch.object(lan.time, "sleep"):
            outcome = lan._race_boot_window("192.0.2.1", 8088, "domain", ["12345678"])
        self.assertEqual(outcome, "opened")
        self.assertEqual(len(pairs), 1)
        self.assertEqual(pairs[0][0]["retryCount"], lan.FW_SETTLE_TRIGGER_RETRY)
        self.assertEqual(pairs[0][1]["retryCount"], 0)

    def test_websocket_log_put_settles_on_203_then_retries(self):
        # lan-root-xmpp used to die at "write package loader lua" with no
        # settle attempted on the WebSocket path.
        calls = {"log_put": 0}

        class FakeWs:
            def __init__(self, host, hub_id, port, domain):
                pass

            def call(self, cmd, params, timeout=20):
                if cmd == "harmony.log?put":
                    calls["log_put"] += 1
                    code = "203" if calls["log_put"] <= 3 else "200"
                    return {"code": code, "data": {"errorCode": code}}
                raise AssertionError(cmd)

        with patch.object(lan, "WebSocketTransport", FakeWs), patch.object(lan, "settle_fw_download_status", return_value=True) as settle, patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            ok = lan.websocket_log_put("192.0.2.1", 8088, "domain", ["12345678"], "../pkg/x.lua", "data", "write package loader lua")
        self.assertTrue(ok)
        settle.assert_called_once()
        self.assertEqual(calls["log_put"], 4)

    def test_reboot_wait_refuses_to_race_a_hub_that_never_went_down(self):
        # #402: attempt 1 never saw the hub go down (the 15s down-wait expired
        # while the old instance still answered), so the first window was
        # always wasted. The wait must report the hub never went away.
        with (
            patch.object(lan, "is_port_open", return_value=True),
            patch.object(lan.HttpPostTransport, "call", return_value={"code": 200, "data": {"status": 4}}),
            patch.object(lan.time, "sleep"),
            patch.object(lan, "FW_REBOOT_DOWN_WAIT_SECONDS", 0.05),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            self.assertFalse(lan._wait_for_hub_reboot_and_port("192.0.2.1", 8088, True))

    def test_reboot_wait_succeeds_once_the_hub_actually_goes_down(self):
        with (
            patch.object(lan, "is_port_open", side_effect=[True, False, True]),
            patch.object(lan.HttpPostTransport, "call", return_value={"code": 200, "data": {"status": 4}}),
            patch.object(lan.time, "sleep"),
            patch.object(lan, "FW_REBOOT_DOWN_WAIT_SECONDS", 5.0),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            self.assertTrue(lan._wait_for_hub_reboot_and_port("192.0.2.1", 8088, True))

    def test_restart_helper_uses_usb_raw_reboot_when_hbus_wedged(self):
        usb_backend = Mock()
        usb_backend.bridge = Mock(args=Mock())
        usb_backend.call.side_effect = TimeoutError("USB hbus timed out")
        adapter = lan.JsonRootTransport(usb_backend)
        with patch.object(lan, "_usb_raw_reboot", return_value=True) as raw_reboot, contextlib.redirect_stdout(io.StringIO()):
            sent = lan._restart_hub_for_wedge_recovery(adapter, "", 8088, "domain", [], usb_args=usb_backend.bridge.args)
        self.assertTrue(sent)
        raw_reboot.assert_called_once()

    def test_no_tool_203_or_wedge_message_suggests_router_dns_firewall_or_power_cycle(self):
        forbidden = ("router", "dns", "firewall", "power-cycle", "power cycle", "unplug", "myharmony")
        samples = [
            lan.FW_DOWNLOAD_203_GUIDANCE,
            lan.FW_WEDGE_FAILED_MESSAGE,
        ]
        # Capture all 203 / 594 / wedge SystemExit messages from open_tde_gate
        closed = lan.XmppResponse("", "594", "production", "")
        err203 = SystemExit("write /etc/tdeenable failed: code=203 error=Firmware download in progress")
        for transport in (Mock(spec=lan.XmppTransport), lan.JsonRootTransport(Mock())):
            with (
                patch.object(lan, "tde_readback", return_value=(False, closed)),
                patch.object(lan, "log_put", side_effect=err203),
                patch.object(lan, "settle_fw_download_status", return_value=False),
                patch.object(lan, "read_fw_status_info", return_value=self._fw_info(2)),
                patch.object(lan, "reopen_xmpp_after_app_restart"),
                patch.object(lan, "collect_hub_ids", return_value=[]),
                patch.object(lan.time, "sleep"),
                patch.object(lan, "FW_DOWNLOAD_WAIT_ATTEMPTS", 1),
                contextlib.redirect_stdout(io.StringIO()),
            ):
                with self.assertRaises(SystemExit) as ctx:
                    lan.open_tde_gate(transport, "192.0.2.1", 5222, 8088, "domain", "")
                samples.append(str(ctx.exception))
        for msg in samples:
            low = msg.lower()
            for term in forbidden:
                self.assertNotIn(term, low, f"Forbidden guidance term {term!r} found in: {msg!r}")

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

    # -- #402 rc4: first USB staging write after the race reboot -------------

    def _usb_staging_backend(self, fail_puts: int):
        import harmony_usb_bridge as _usb

        class FakeUsbBackend:
            def __init__(self):
                self.put_calls = 0
                self.reopens = 0
                self.calls: list[str] = []

            def begin_session(self):
                pass

            def close_session(self):
                pass

            def reopen_session(self):
                self.reopens += 1

            def call(self, cmd, params, timeout=20):
                self.calls.append(cmd)
                if cmd == "connect.jsonfiletransfer?put":
                    self.put_calls += 1
                    if self.put_calls <= fail_puts:
                        raise _usb.UsbBridgeError(
                            "HID write failed at output report 1/3: [Errno 1167] HID synchronous write failed"
                        )
                data = {}
                if cmd.endswith("?get"):
                    data = {"tdeenable": "1", "manifest.json": 'testpkg /data/test_stage rootssh-lan-xmpp', "testpkg.lua": "/data/test_stage", "result.json": {"ok": True}}.get(params["file"], {})
                return {"id": "x", "code": 200, "data": data}

        return FakeUsbBackend()

    def test_usb_first_staging_write_1167_then_succeeds_after_reopen(self):
        # rc4 #402: the first staging write after the race reboot fails with
        # 1167 while the HID gadget re-settles; re-opening the device and
        # retrying the same (idempotent) staging write lets the run finish.
        backend = self._usb_staging_backend(fail_puts=1)
        adapter = lan.JsonRootTransport(backend)
        with patch.object(lan, "WebSocketTransport", side_effect=AssertionError), patch.object(lan, "collect_hub_ids", side_effect=AssertionError), patch.object(lan.time, "sleep") as sleep, contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(lan.upload_and_install(adapter, "unused", 5222, 8088, "domain", "testpkg", "/data/test_stage", {"version": "rootssh-lan-xmpp"}, {"f1.1": "YWJj"}, ""), ("", []))
        self.assertEqual(backend.reopens, 1)
        self.assertIn("re-opening the HID device and retrying", out.getvalue())
        # The settle warm-up ran before the first staging write.
        sleep.assert_any_call(lan.USB_STAGING_SETTLE_SECONDS)
        self.assertIn("harmony.automation?discover", backend.calls)

    def test_usb_staging_write_failing_every_time_stops_cleanly(self):
        # Every retry fails: the run stops before the installer is triggered
        # (hub unchanged, wizard can start over) with the Wi-Fi retry message.
        backend = self._usb_staging_backend(fail_puts=999)
        adapter = lan.JsonRootTransport(backend)
        with patch.object(lan, "WebSocketTransport", side_effect=AssertionError), patch.object(lan.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaises(SystemExit) as ctx:
                lan.upload_and_install(adapter, "unused", 5222, 8088, "domain", "testpkg", "/data/test_stage", {"version": "rootssh-lan-xmpp"}, {"f1.1": "YWJj"}, "")
        msg = str(ctx.exception)
        self.assertEqual(msg, lan.USB_STAGING_FAILED_MESSAGE)
        self.assertIn("Nothing was installed", msg)
        self.assertIn("LAN Root", msg)
        self.assertEqual(backend.put_calls, lan.USB_STAGING_RETRY_ATTEMPTS)
        self.assertEqual(backend.reopens, lan.USB_STAGING_RETRY_ATTEMPTS - 1)
        self.assertNotIn("harmony.automation?discover", backend.calls)

    def test_non_usb_staging_write_is_not_retried(self):
        # LAN/POST transports keep their existing behaviour: a transient-
        # looking first staging write is raised as-is, once, with no USB
        # settle, no re-open and no new message.
        backend = Mock(spec=["call"])
        backend.call.side_effect = usb.UsbBridgeError("HID write failed at output report 1/3: [Errno 1167] HID synchronous write failed")
        adapter = lan.JsonRootTransport(backend)
        opened = lan.XmppResponse("", "200", "OK", "1")
        with patch.object(lan, "tde_readback", return_value=(True, opened)), patch.object(lan.time, "sleep") as sleep, contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaises(usb.UsbBridgeError):
                lan.upload_and_install(adapter, "unused", 5222, 8088, "domain", "testpkg", "/data/test_stage", {"version": "rootssh-lan-xmpp"}, {"f1.1": "YWJj"}, "")
        self.assertEqual(backend.call.call_count, 1)
        sleep.assert_not_called()

    def test_transient_usb_write_errno_classification(self):
        for exc in (
            OSError(1167, "device not connected"),
            OSError(995, "operation aborted"),
            OSError(19, "no such device"),
            usb.UsbBridgeError("HID write failed at output report 1/2: [Errno 995] HID synchronous write failed"),
        ):
            self.assertTrue(usb.is_transient_usb_write_error(exc), exc)
        self.assertFalse(usb.is_transient_usb_write_error(usb.UsbBridgeError("USB hbus timed out without matching response")))

    def test_websocket_log_put_retries_timeout_on_a_fresh_connection(self):
        events = []

        class FakeWs:
            def __init__(self, host, hub_id, port, domain):
                events.append("open")

            def call(self, cmd, params, timeout=20):
                events.append("call")
                if events.count("call") == 1:
                    raise TimeoutError("timed out")
                return {"code": "200", "data": {}}

        with patch.object(lan, "WebSocketTransport", FakeWs), contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(lan.websocket_log_put("192.0.2.1", 8088, "domain", ["hub"], "../pkg/x", "data", "chunk"))
        self.assertEqual(events, ["open", "call", "open", "call"])

    def test_websocket_log_put_timeout_retries_are_bounded(self):
        events = []

        class FakeWs:
            def __init__(self, host, hub_id, port, domain):
                events.append("open")

            def call(self, cmd, params, timeout=20):
                events.append("call")
                raise TimeoutError("timed out")

        with patch.object(lan, "WebSocketTransport", FakeWs), contextlib.redirect_stdout(io.StringIO()):
            self.assertFalse(lan.websocket_log_put("192.0.2.1", 8088, "domain", ["hub"], "../pkg/x", "data", "chunk"))
        self.assertEqual(events.count("open"), 3)
        self.assertEqual(events.count("call"), 3)

    def test_lan_upload_survives_idle_xmpp_drop_and_websocket_timeout(self):
        clock = [0.0]

        class FakeXmpp:
            def __init__(self):
                self.connected = True
                self.last_activity = 0.0
                self.drops = 0

            def open(self):
                self.connected = True
                self.last_activity = clock[0]

            def close(self):
                self.connected = False

            def idle_check(self):
                if self.connected and clock[0] - self.last_activity >= 60:
                    self.connected = False
                    self.drops += 1

            def call(self, cmd, params, timeout=20):
                self.idle_check()
                if not self.connected:
                    raise ConnectionError("idle XMPP dropped")
                self.last_activity = clock[0]
                payload = '{"ok":true}' if cmd == "connect.jsonfiletransfer?get" else "OK"
                return lan.XmppResponse("", "200", "OK", payload)

        xmpp = FakeXmpp()

        class FakeWs:
            timeouts = 0
            chunk_calls = 0

            def __init__(self, host, hub_id, port, domain):
                pass

            def call(self, cmd, params, timeout=20):
                if cmd == "harmony.log?put":
                    file_name = params["resource"][0]["fileName"]
                    if "/chunks/" in file_name:
                        FakeWs.chunk_calls += 1
                        clock[0] += 1
                        xmpp.idle_check()
                        if FakeWs.chunk_calls == 61:
                            FakeWs.timeouts += 1
                            raise TimeoutError("timed out")
                return {"code": "200", "data": {}}

        chunks = {f"f1.{index}": "YWJj" for index in range(1, 71)}

        def readback(*args):
            return lan.XmppResponse("", "200", "OK", "testpkg /data/test_stage rootssh-lan-xmpp")

        with (
            patch.object(lan, "open_tde_gate"),
            patch.object(lan, "collect_hub_ids", return_value=["hub"]),
            patch.object(lan, "json_get", side_effect=readback),
            patch.object(lan, "build_loader_lua", return_value="x"),
            patch.object(lan, "build_stager_lua", return_value="x"),
            patch.object(lan, "WebSocketTransport", FakeWs),
            patch.object(lan, "wait_for_port", return_value=True),
            patch.object(lan.time, "monotonic", side_effect=lambda: clock[0]),
            patch.object(lan.time, "sleep"),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            result = lan.upload_and_install(
                xmpp, "unused", 5222, 8088, "domain", "testpkg", "/data/test_stage",
                {"version": "rootssh-lan-xmpp"}, chunks, "",
            )
        self.assertEqual(result, ("hub", ["hub"]))
        self.assertEqual(FakeWs.timeouts, 1)
        self.assertEqual(xmpp.drops, 0)
