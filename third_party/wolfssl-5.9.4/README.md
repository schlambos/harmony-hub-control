# wolfSSL 5.9.4 (the `wpa_supplicant` backend in the Linux 6.18 hub image)

wolfSSL is built into the `wpa_supplicant` 2.11 binary that the experimental
Linux 6.18 hub image carries in its mtd5 module set (`CONFIG_TLS=wolfssl`,
`CONFIG_SAE=y`, `CONFIG_AP=y`), where it provides the SAE/ECC cryptography
that WPA3 and protected management frames need. The stock hub (Linux 2.6.31)
does not use it. The resulting binary is about 1.25 MB stripped, against
about 0.99 MB for the previous internal-TLS WPA2-only build.

wolfSSL is licensed under the GNU General Public License, version 3
([LICENSE](LICENSE), copied unchanged from the release tarball; see
[LICENSING](LICENSING) for the exception list — `wpa_supplicant` is not on
it, so the combined supplicant binary is distributed under GPLv3 with its
corresponding source, next to the binary that ships it).

## Corresponding source

The supplicant in the 6.18 module set is built from exactly these, and
nothing else:

| Part | Where |
| --- | --- |
| Upstream source | `https://codeload.github.com/wolfSSL/wolfssl/tar.gz/refs/tags/v5.9.4-stable`, SHA-256 `7256bfc89b183a75183806c7debfa203443873b0b4a562e1b80d68e01b45ac57` (the GitHub release tarball for v5.9.4-stable; the vendor zip `wolfssl-5.9.4.zip`, SHA-256 `9cd0d69d208d025b16836c177658cc0deebc2a85c4b60898c9bc546bc6cbdf18`, is the same release behind wolfSSL's download form) |
| wpa_supplicant source | `https://w1.fi/releases/wpa_supplicant-2.11.tar.gz`, SHA-256 `912ea06f74e30a8e36fbb68064d6cdff218d8d591db0fc5d75dee6c81ac7fc0a` (BSD-3-Clause) |
| Our changes | None to either upstream tree. Our supplicant `.config` fragments are `build/kernel6-sprint1/initramfs/wpa.config` plus the wolfSSL/SAE lines `build.sh` appends |
| Build | The `build_wolfssl()` and `build_supplicant()` functions in `build/kernel6-sprint1/build.sh`, run through `build/kernel6-sprint1/docker.sh` (pinned Ubuntu 24.04 cross image; GCC 13.3.0). The GitHub tarball ships no generated `configure`, so the build runs `./autogen.sh` first (autoconf/automake/libtool are in the image's Dockerfile) |
| wolfSSL configuration | `./configure --host=mips-linux-gnu --disable-shared --enable-static --enable-wpas --disable-examples --disable-crypttests --disable-benchmark`, cross CFLAGS `-Os -ffunction-sections -fdata-sections` against the pinned musl 1.2.5 sysroot the supplicant itself is built with |
| Compiler | GCC 13.3.0 (`mips-linux-gnu`, Ubuntu 24.04 cross), checked in `build.sh` |

If you received the 6.18 image without the source, the files above are in
this repository at the same commit as the image build, and the tarball
addresses stay valid upstream. A hub release that ships an image containing
this supplicant must carry the wolfSSL release tarball (or a pointer to
this entry plus the tarball) as a release asset beside the image, the same
way BusyBox and the hub kernel archive travel with the releases that ship
them (see `docs/RELEASING.md`).
