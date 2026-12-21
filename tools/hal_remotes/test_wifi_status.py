#!/usr/bin/env python3
"""Off-hub tests of the wifi.status hook (issue #705).

hal's own libhal_wifi_status, its resolver and its TCP connect run under
Unicorn (emu.py), stock and patched, with what is under them modelled here:
wpa_supplicant, the wired interface, the files and the loopback sink.

    HAL_STOCK=/path/to/stock/hal  python3 tools/hal_remotes/test_wifi_status.py

Needs HAL_STOCK (md5 a3fdd823...), unicorn and pyelftools, like
test_hal_remotes.py.
"""
from __future__ import annotations

import io
import socket
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_hal_remotes as base  # noqa: E402

emu, STOCK, PATCHED = base.emu, base.STOCK, base.PATCHED

HANDLER_SLOT = 0x4629BC  # the handler table's pointer for wifi.status
STOCK_HANDLER = 0x43EC0C
HAL_GP = 0x46B520
LIBRARY_GP = 0x0BAD0000  # what a library function leaves in $gp
GATEWAY_FN, SIGNAL_FN = 0x43CFA8, 0x43D320
WIRED_IP, ROUTER = "192.168.1.20", "192.168.1.1"


def scenario(**change) -> dict:
    """Wi-Fi suspended for a working cable, cloud blocker on: the case in #705."""
    s = {
        "wpa": "DISCONNECTED",  # "COMPLETED", or None: wpa_supplicant isn't there
        "networks": "network id / ssid / bssid / flags\n0\tHomeNet\tany\t[DISABLED]\n",
        "lan_dev": "eth0\n",
        "flags": 0x1043,  # UP BROADCAST RUNNING MULTICAST
        "wired_ip": WIRED_IP,
        "carrier": "1\n",
        "blocker": "1\n",
        "hosts": {"ping.myharmony.com": "127.0.0.1"},
        "listening": {("127.0.0.1", 80), ("127.0.0.1", 443)},
    }
    s.update(change)
    return s


if emu and STOCK:

    class WifiHal(emu.Hal):
        """hal with jansson, the resolver, sockets and files modelled, and $gp
        held to account: every import call must come with hal's own, since an
        import that isn't bound yet is resolved through it."""

        def __init__(self, image: bytes, gates: str | None, s: dict):
            self.s = s
            super().__init__(emu.World(), image, "hub", "hub", gates=gates)
            self.values: dict[int, object] = {}
            self.strings: dict[int, int] = {}
            self.connects: list[tuple[str, int]] = []
            self.resolved: list[str] = []
            self.fds: dict[int, list] = {}
            self.next_fd = 100
            self.token: int = 0
            self.true, self.false = self.new(True), self.new(False)
            names = {
                sym.name: sym["st_value"]
                for sym in emu.ELFFile(io.BytesIO(STOCK)).get_section_by_name(".dynsym").iter_symbols()
            }
            for addr, fn in (
                (names["wpa_ctrl_open"], self.h_wpa_open),
                (names["wpa_ctrl_request"], self.h_wpa_request),
                (names["wpa_ctrl_close"], lambda t, a: 0),
                (GATEWAY_FN, self.h_gateway),
                (SIGNAL_FN, self.h_signal),
            ):
                self.internal[addr] = fn
                self.uc.mem_write(addr, bytes.fromhex("03e0000800000000"))
                self.uc.hook_add(emu.UC_HOOK_CODE, self._on_code, begin=addr, end=addr)

        def _on_code(self, uc, address, size, user) -> None:
            t = self.cur
            if address not in self.stub or t.skip:
                return super()._on_code(uc, address, size, user)
            gp = uc.reg_read(emu.GPR[28])
            if gp != HAL_GP:
                self.error = AssertionError(f"import {self.stub[address]} called with $gp={gp:#x}")
                uc.emu_stop()
                return None
            self.blocked = False
            super()._on_code(uc, address, size, user)
            if t.state != "blocked" and address < emu.STUBS[1]:
                uc.reg_write(emu.GPR[28], LIBRARY_GP)
            return None

        def stack_arg(self, n: int) -> int:
            """Argument n (from 0) of the call being modelled."""
            if n < 4:
                return self.uc.reg_read(emu.GPR[emu.A0 + n])
            return self.u32(self.uc.reg_read(emu.GPR[emu.SP]) + 4 * n)

        def text(self, addr: int) -> str:
            return self.cstr(addr).decode("latin1")

        def put_text(self, addr: int, text: str) -> None:
            self.uc.mem_write(addr, text.encode("latin1") + b"\0")

        def new_text(self, text: str) -> int:
            return self.alloc(len(text) + 1, text.encode("latin1"))

        # -- files and sockets, by system call (the added code) --

        def files(self) -> dict[str, str | None]:
            return {
                emu.GATES_PATH.decode(): self.gates.decode() if self.gates is not None else None,
                "/var/run/codex-lan-dev": self.s["lan_dev"],
                "/data/codex/cloud_blocker.conf": self.s["blocker"],
                "/sys/class/net/eth0/carrier": self.s["carrier"],
            }

        def _syscall(self, uc, intno) -> None:
            nr, a0, a1, a2 = (uc.reg_read(emu.GPR[r]) for r in (emu.V0, emu.A0, emu.A1, emu.A2))
            if intno != 17 or nr not in (4003, 4005, 4006, 4054, 4183):
                return super()._syscall(uc, intno)
            err, ret = 0, 0
            if nr == 4005:  # open
                data = self.files().get(self.text(a0))
                if data is None:
                    err, ret = 1, 2
                else:
                    ret, self.next_fd = self.next_fd, self.next_fd + 1
                    self.fds[ret] = data.encode()
            elif nr == 4003:  # read
                chunk, self.fds[a0] = self.fds[a0][:a2], self.fds[a0][a2:]
                uc.mem_write(a1, chunk)
                ret = len(chunk)
            elif nr == 4006:
                del self.fds[a0]
            elif nr == 4183:  # socket
                assert (a0, a1) == (2, 1), "AF_INET, SOCK_DGRAM (1 on MIPS)"
                ret, self.next_fd = self.next_fd, self.next_fd + 1
                self.fds[ret] = b""
            else:  # ioctl on a struct ifreq
                name = self.text(a2)
                if name != "eth0" or (a1 == 0x8915 and not self.s["wired_ip"]):
                    err, ret = 1, 19
                elif a1 == 0x8913:
                    uc.mem_write(a2 + 16, struct.pack(">H", self.s["flags"]))
                elif a1 == 0x8915:
                    uc.mem_write(a2 + 16, struct.pack(">HH", 2, 0) + socket.inet_aton(self.s["wired_ip"]))
                else:
                    raise AssertionError(f"ioctl {a1:#x}")
            uc.reg_write(emu.GPR[emu.V0], ret)
            uc.reg_write(emu.GPR[emu.A3], err)

        # -- wpa_supplicant, netlink, /proc/net/wireless --

        def h_wpa_open(self, t, a):
            return 0 if self.s["wpa"] is None else self.alloc(8)

        def h_wpa_request(self, t, a):
            command = self.text(a[1])[: a[2]]
            if command == "STATUS":
                reply = f"wpa_state={self.s['wpa']}\n"
                if self.s["wpa"] == "COMPLETED":
                    reply += "ssid=HomeNet\nip_address=192.168.1.50\n"
            else:
                reply = self.s["networks"]
            out, length = a[3], self.stack_arg(4)
            self.uc.mem_write(out, reply.encode())
            self.w32(length, len(reply))
            return 0

        def h_gateway(self, t, a):
            self.put_text(a[0], ROUTER)
            return 0

        def h_signal(self, t, a):
            if self.s["wpa"] != "COMPLETED":
                return -1
            self.put_text(a[0], "-50")
            return 0

        # -- jansson --

        def new(self, value) -> int:
            self.json_next += 16
            self.values[self.json_next] = value
            return self.json_next

        def plain(self, h: int):
            v = self.values[h]
            return {k: self.plain(x) for k, x in v.items()} if isinstance(v, dict) else v

        def build(self, value) -> int:
            if isinstance(value, dict):
                return self.new({k: self.build(v) for k, v in value.items()})
            return self.new(value)

        def i_json_unpack(self, t, a):
            assert self.text(a[1]) == "{s?i}"
            obj, key = self.values.get(a[0]), self.text(a[2])
            if not isinstance(obj, dict):
                return -1
            if key in obj:
                value = self.values[obj[key]]
                if type(value) is not int:
                    return -1
                self.w32(a[3], value)
            return 0

        def i_json_pack(self, t, a):
            fmt, n = self.text(a[0]), [0, 0]

            def take() -> int:
                n[1] += 1
                return self.stack_arg(n[1])

            def value() -> int:
                c = fmt[n[0]]
                n[0] += 1
                if c == "{":
                    out = {}
                    while fmt[n[0]] != "}":
                        if fmt[n[0]] in ",:":
                            n[0] += 1
                            continue
                        assert fmt[n[0]] == "s", fmt
                        n[0] += 2  # "s:"
                        key = self.text(take())
                        out[key] = value()
                    n[0] += 1
                    return self.new(out)
                if c == "s":
                    return self.new(self.text(take()))
                if c == "o":
                    return take()
                if c == "b":
                    return self.true if take() else self.false
                raise AssertionError(f"json_pack format {fmt!r}")

            return value()

        def i_json_object_get(self, t, a):
            obj = self.values.get(a[0])
            return obj.get(self.text(a[1]), 0) if isinstance(obj, dict) else 0

        def i_json_string_value(self, t, a):
            value = self.values.get(a[0])
            return self.new_text(value) if isinstance(value, str) else 0

        def i_json_string(self, t, a):
            return self.new(self.text(a[0]))

        def i_json_true(self, t, a):
            return self.true

        def i_json_false(self, t, a):
            return self.false

        def i_json_object_set_new_nocheck(self, t, a):
            obj = self.values.get(a[0])
            if not isinstance(obj, dict) or a[2] not in self.values:
                return -1
            obj[self.text(a[1])] = a[2]
            return 0

        # -- libc --

        def i_strlen(self, t, a):
            return len(self.cstr(a[0]))

        def i_strcpy(self, t, a):
            self.uc.mem_write(a[0], self.cstr(a[1]) + b"\0")
            return a[0]

        def i_strncpy(self, t, a):
            self.uc.mem_write(a[0], self.cstr(a[1])[: a[2]].ljust(a[2], b"\0"))
            return a[0]

        def i_strncmp(self, t, a):
            x, y = self.cstr(a[0])[: a[2]], self.cstr(a[1])[: a[2]]
            return (x > y) - (x < y)

        def i_strstr(self, t, a):
            at = self.cstr(a[0]).find(self.cstr(a[1]))
            return 0 if at < 0 else a[0] + at

        def i_strtok(self, t, a):
            delim = self.cstr(a[1])
            at = a[0] or self.token
            while self.u8(at) and bytes([self.u8(at)]) in delim:
                at += 1
            if not self.u8(at):
                self.token = at
                return 0
            end = at
            while self.u8(end) and bytes([self.u8(end)]) not in delim:
                end += 1
            self.token = end + 1 if self.u8(end) else end
            self.uc.mem_write(end, b"\0")
            return at

        def i_fopen(self, t, a):
            assert self.text(a[0]) == "/etc/resolv.conf"
            self.resolv_at = 0
            return self.alloc(8)

        def i_fseek(self, t, a):
            self.resolv_at = 0
            self.resolv_end = a[2] == 2
            return 0

        def i_ftell(self, t, a):
            return len(f"nameserver {ROUTER}\n")

        def i_fread(self, t, a):
            data = f"nameserver {ROUTER}\n".encode()
            self.uc.mem_write(a[0], data)
            return len(data)

        def i_fclose(self, t, a):
            return 0

        def i___errno_location(self, t, a):
            return self.alloc(4)

        def i_pthread_attr_init(self, t, a):
            return 0

        def i_pthread_attr_setdetachstate(self, t, a):
            return 0

        def i_pthread_cond_broadcast(self, t, a):
            for waiter in self.cond.pop(a[0], []):
                waiter.cw["signaled"] = True
                self.wake(waiter)
            return 0

        def i__pthread_cleanup_push(self, t, a):
            self.cleanup = a[2]
            return 0

        def i__pthread_cleanup_pop(self, t, a):
            if a[1] and self.cleanup:
                self.free.pop(self.cleanup, None)
            return 0

        def i_pthread_testcancel(self, t, a):
            return 0

        def i___res_init(self, t, a):
            return 0

        def i_gethostbyname_r(self, t, a):
            name = self.text(a[0])
            self.resolved.append(name)
            result, herrno = self.stack_arg(4), self.stack_arg(5)
            ip = self.s["hosts"].get(name)
            if not ip:
                self.w32(result, 0)
                self.w32(herrno, 1)
                return 1
            addr = self.alloc(4, socket.inet_aton(ip))
            addr_list = self.alloc(8, struct.pack(">II", addr, 0))
            self.uc.mem_write(a[1], struct.pack(">5I", a[0], 0, 2, 4, addr_list))
            self.w32(result, a[1])
            return 0

        def i_inet_ntop(self, t, a):
            self.put_text(a[2], socket.inet_ntoa(self.read(a[1], 4)))
            return a[2]

        def i_inet_pton(self, t, a):
            self.uc.mem_write(a[2], socket.inet_aton(self.text(a[1])))
            return 1

        def i_socket(self, t, a):
            assert (a[0], a[1]) == (2, 2), "AF_INET, SOCK_STREAM (2 on MIPS)"
            return 7

        def i_connect(self, t, a):
            port = struct.unpack(">H", self.read(a[1] + 2, 2))[0]
            to = (socket.inet_ntoa(self.read(a[1] + 4, 4)), port)
            self.connects.append(to)
            return 0 if to in self.s["listening"] else -1

        def i_close(self, t, a):
            return 0

        # -- asking --

        def ask(self, params=None) -> tuple[int, dict | None]:
            """(handler's return, reply data) for wifi.status with these arguments."""
            request = self.alloc(0x40)
            if params is not None:
                self.w32(request + 0xC, self.build(params))
            rc = self.call(self.u32(HANDLER_SLOT), request)
            data = self.u32(request + 0x10)
            return rc - (1 << 32) if rc & 0x80000000 else rc, self.plain(data) if data else None


@unittest.skipUnless(STOCK and emu, "needs HAL_STOCK (stock hal 4.15.600), unicorn and pyelftools")
class WifiStatus(unittest.TestCase):
    GATE_ON = "0001\n"

    def ask(self, s: dict, params=None, gates: str | None = GATE_ON, image=None):
        hal = WifiHal(image or PATCHED, gates, s)
        return hal.ask(params), hal

    def stock(self, s: dict, params=None):
        return self.ask(s, params, None, STOCK)

    def assert_stock(self, s: dict, params=None, gates: str | None = GATE_ON):
        want, _ = self.stock(s, params)
        got, hal = self.ask(s, params, gates)
        self.assertEqual(got, want)
        return hal

    def assert_wired(self, reply, ssid="HomeNet", http=True, https=True, server="127.0.0.1"):
        rc, data = reply
        self.assertEqual(rc, 0)
        self.assertEqual(
            data,
            {
                "wlan": {"ssid": ssid, "status": "connected", "address": WIRED_IP, "gateway": ROUTER,
                         "nameserver": data["wlan"]["nameserver"], "signal_strength": "0"},
                "servers": {"ping.myharmony.com": {"address": server, "http": http, "https": https}},
            },
        )

    def test_the_hook_is_the_handler_pointer(self):
        self.assertEqual(struct.unpack(">I", STOCK[0x529BC:0x529C0])[0], STOCK_HANDLER)
        self.assertNotEqual(struct.unpack(">I", PATCHED[0x529BC:0x529C0])[0], STOCK_HANDLER)

    def test_stock_says_inactive_with_wifi_suspended(self):
        """The failure: what the remote's Sync gets from stock hal."""
        (rc, data), hal = self.stock(scenario())
        self.assertEqual(rc, 0)
        self.assertEqual(data["wlan"]["status"], "inactive")
        self.assertEqual(data["servers"]["ping.myharmony.com"], {"address": "0.0.0.0", "http": False, "https": False})
        self.assertEqual(hal.connects, [])

    def test_wifi_suspended_and_cable_live(self):
        for params in (None, {}, {"donotresolve": 0}):
            with self.subTest(params=params):
                reply, hal = self.ask(scenario(), params)
                self.assert_wired(reply)
                self.assertEqual(hal.resolved, ["ping.myharmony.com"])
                self.assertEqual(hal.connects, [("127.0.0.1", 80), ("127.0.0.1", 443)])

    def test_one_port_answering_is_reported_as_it_is(self):
        reply, _ = self.ask(scenario(listening={("127.0.0.1", 443)}))
        self.assert_wired(reply, http=False)

    def test_no_wifi_network_configured(self):
        reply, _ = self.ask(scenario(networks="network id / ssid / bssid / flags\n"))
        self.assert_wired(reply, ssid="Ethernet")

    def test_wifi_on_is_stock(self):
        for params in (None, {"donotresolve": 1}):
            with self.subTest(params=params):
                self.assert_stock(scenario(wpa="COMPLETED"), params)
                self.assert_stock(scenario(wpa="COMPLETED", listening=set()), params)

    def test_probe_fails(self):
        for why, s in (("sink down", scenario(listening=set())), ("not resolved", scenario(hosts={}))):
            with self.subTest(why):
                self.assert_stock(s)

    def test_blocker_on_never_connects_past_the_sink(self):
        public = {"ping.myharmony.com": "203.0.113.9"}
        listening = {("203.0.113.9", 80), ("203.0.113.9", 443)}
        for blocker in ("1\n", "", None):
            with self.subTest(blocker=blocker):
                hal = self.assert_stock(scenario(hosts=public, listening=listening, blocker=blocker))
                self.assertEqual(hal.connects, [])
        reply, _ = self.ask(scenario(hosts=public, listening=listening, blocker="0\n"))
        self.assert_wired(reply, server="203.0.113.9")

    def test_cable_dead(self):
        for why, change in (
            ("no cable interface", {"lan_dev": None}),
            ("Wi-Fi carries local traffic", {"lan_dev": "ath0\n"}),
            ("no carrier", {"carrier": "0\n"}),
            ("carrier unreadable", {"carrier": None}),
            ("interface down", {"flags": 0x1002}),
            ("not running", {"flags": 0x1003}),
            ("no address", {"wired_ip": ""}),
        ):
            for params in (None, {"donotresolve": 1}):
                with self.subTest(why, params=params):
                    hal = self.assert_stock(scenario(**change), params)
                    self.assertEqual(hal.connects, [])

    def test_gate_off(self):
        for gates in (None, "000\n", "010\n", "100\n", "110\n", "101\n", "0000"):
            for params in (None, {"donotresolve": 1}):
                with self.subTest(gates=gates, params=params):
                    hal = self.assert_stock(scenario(), params, gates)
                    self.assertEqual((hal.connects, hal.resolved), ([], []))

    def test_gate_with_two_screen_and_multi_remote(self):
        for gates in ("1001\n", "0101\n", "1101\n", "1011\n"):
            with self.subTest(gates=gates):
                reply, _ = self.ask(scenario(), gates=gates)
                self.assert_wired(reply)

    def test_donotresolve_reports_the_link_and_probes_nothing(self):
        (rc, data), hal = self.ask(scenario(), {"donotresolve": 1})
        (_, stock), _ = self.stock(scenario(), {"donotresolve": 1})
        self.assertEqual(rc, 0)
        self.assertEqual(data["servers"], stock["servers"])  # 0.0.0.0, false, false
        self.assertEqual(
            {k: data["wlan"][k] for k in ("ssid", "status", "address", "gateway", "signal_strength")},
            {"ssid": "HomeNet", "status": "connected", "address": WIRED_IP, "gateway": ROUTER, "signal_strength": "0"},
        )
        self.assertEqual((hal.connects, hal.resolved), ([], []))

    def test_no_wpa_supplicant(self):
        s = scenario(wpa=None)
        self.assertEqual(self.stock(s)[0], (-1, None))
        reply, _ = self.ask(s)
        self.assert_wired(reply, ssid="Ethernet")
        (rc, data), hal = self.ask(s, {"donotresolve": 1})
        self.assertEqual(rc, 0)
        self.assertEqual(data["servers"]["ping.myharmony.com"], {"address": "0.0.0.0", "http": False, "https": False})
        self.assertEqual(hal.connects, [])
        self.assert_stock(scenario(wpa=None, carrier="0\n"))
        self.assert_stock(scenario(wpa=None, listening=set()))

    def test_bad_arguments_stay_refused(self):
        for wpa in ("DISCONNECTED", None):
            with self.subTest(wpa=wpa):
                self.assert_stock(scenario(wpa=wpa), {"donotresolve": "yes"})

    def test_unplugged_between_two_calls(self):
        s = scenario()
        hal = WifiHal(PATCHED, self.GATE_ON, s)
        self.assert_wired(hal.ask())
        s["carrier"] = "0\n"
        self.assertEqual(hal.ask()[1]["wlan"]["status"], "inactive")


if __name__ == "__main__":
    unittest.main(verbosity=2)
