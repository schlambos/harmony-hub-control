# Apache Mynewt NimBLE 1.8.0

- Upstream: https://github.com/apache/mynewt-nimble
- Release: `nimble_1_8_0_tag` (host-only build; no controller code is linked)
- Tarball: https://github.com/apache/mynewt-nimble/archive/refs/tags/nimble_1_8_0_tag.tar.gz
- SHA-256: `e12534499f30739a582020f17bd594186e7dc6b7f2d9a03d6b37c34c907590ad`
- Licence: Apache-2.0 (see `LICENSE` in this directory)

Used by `payload/source/codex_ble/` (the W7 USB BLE daemon on `hci1`).
`tools/repin.sh` downloads the pinned tarball, verifies the SHA-256 above,
and cross-compiles the host stack with the repo's pinned Zig toolchain.
Only the Linux NPL, the socket HCI transport (`HCI_CHANNEL_USER`), the
GAP/GATT host, and the GAP/GATT services are linked; mesh, the controller,
and the example services (ANS/IAS/LLS/TPS/BAS/DIS) are not.

Owner approval: `MODERNIZATION_CORPUS.md` W7 (2026-12-08) approves Apache
Mynewt NimBLE (Apache-2.0) for this daemon.
