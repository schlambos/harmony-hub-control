# TinyCrypt (as bundled with Apache Mynewt NimBLE 1.8.0)

- Upstream: https://github.com/intel/tinycrypt (bundled copy in the NimBLE
  tarball under `ext/tinycrypt/`, pinned by the NimBLE SHA-256 in
  `../nimble-1.8.0/README.md`)
- Licence: BSD-3-Clause (see `LICENSE` in this directory)

Used as NimBLE's SMP crypto backend (LE Secure Connections ECDH/AES-CMAC)
for `payload/source/codex_ble/`. No separately downloaded copy exists: the
source is the one inside the pinned NimBLE tarball, so the NimBLE pin and
SHA-256 cover it exactly.

Owner approval: `MODERNIZATION_CORPUS.md` W7 (2026-12-08) approves
TinyCrypt (BSD-3-Clause) as the NimBLE crypto backend.
