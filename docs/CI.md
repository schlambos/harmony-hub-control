# Continuous integration

## Branches and triggers

- `main` is Melodious 2.x. Target it for bug fixes, features, and framework
  improvements in 2.x.
- `next` is the long-lived 3.0-rc1 branch for Linux 6.18 and the larger
  architecture changes. Target `next` for 3.0 pull requests, merge `main`
  into `next` regularly, and merge `next` back only when 3.0 ships.

CI and Real MIPS backend run on pull requests into either branch and on
pushes to both. Android JVM runs on both branches' pushes and on PRs that
touch Android paths. Desktop (Windows) runs when its path filters match,
on PRs into either branch or on pushes to either branch. All four workflows
can also be started manually in Actions. Each workflow groups runs by PR
number or branch ref; newer PR runs cancel older ones for the same PR.

Workflow artifacts are kept for 3 days on PRs and 14 days on pushes to
`main` or `next` and on manual runs. The Windows workflow tests the built
app on PRs and uploads its installer, ZIP, and checksums only on pushes to
`main` or `next` and on manual runs. These are workflow artifacts; nothing
is signed or published.

## CI workflow

`.github/workflows/ci.yml` has four jobs. None touches a hub or uses a secret,
so pull requests from forks run it too.

| Job | What it proves | Runs |
| --- | --- | --- |
| Test suites | the suites that need no hub and no network pass | `sh tools/ci/run_suites.sh` on an Ubuntu runner |
| Pins and reproducible builds | every pin matches its committed file, and every committed binary is what its source builds | `python3 tools/ci/verify_pins.py`, then `sh tools/ci/rebuild_check.sh`, in a Debian container |
| Python 3.10 floor | the Python a user runs (installer, hub-root, catalog, Docker manager, hardware regression) compiles on the documented minimum, Python 3.10 | `python3 tools/ci/check_python_floor.py` under a real Python 3.10 |
| Web gateway (Python 3.15) | the optional web gateway's tests pass against a local fake hub | `python -m pytest` in `web-gateway/` under Python 3.15, with the pinned `requirements-test.txt` |
| Fuzz smoke | the seven webui parser fuzz targets survive a short libFuzzer run | `sh tools/fuzz/run_fuzz.sh --time 25` on PRs touching `payload/source/webui/` or `tools/fuzz/` (skipped otherwise) |

`.github/workflows/fuzz-nightly.yml` deep-fuzzes the same targets nightly
(600s each, 60 minutes total) with the evolved corpus cached and crash
files uploaded. Locally, `sh tools/fuzz/run_fuzz.sh --corpus-only` replays
the committed seed corpora under ASan+UBSan with any host compiler — that
also runs on every suites run as the `fuzz-corpus` suite. See
`tools/fuzz/README.md`.

The optional web gateway (`web-gateway/`) is the one part that needs
Python 3.15; it is deliberately not in the 3.10 floor check, and nothing
else in the repository moves to 3.15. Run its tests locally with
`sh web-gateway/scripts/test-in-docker.sh` (see `web-gateway/README.md`).

The design behind it, and what comes next, is in
[CI_BUILD_RELEASE_DESIGN.md](CI_BUILD_RELEASE_DESIGN.md).

On `windows-latest`, `.github/workflows/desktop-windows.yml` runs the
desktop unit and end-to-end tests, builds the Windows installer and ZIP,
and launches the built app against the simulator.

## Test suites

`tools/ci/run_suites.sh` runs the simulator and desktop tests,
the hygiene and shell checks, the installer contract, the BusyBox links, the
release tools, the Docker manager, `hub-root` and hardware-regression offline
tests, Bluetooth and Home Assistant checks, USB Ethernet, the HBus and activity
checks, and the Lua suites (`lua-*`, covering `codexactivity.lua`,
`netservicestarter.lua`, and `codexmqtt.lua`). Run it the same way before you
push:

```sh
sh tools/ci/run_suites.sh            # everything, about three minutes
sh tools/ci/run_suites.sh sim 'lua-*'   # only some
```

Every suite runs even after one fails, so one run shows every failure.

`engine-boot` (`tools/engine-boot-test/run.sh`) starts the hub's own Lua
engine with our Lua in it: the stock MIPS `/usr/bin/lua` and `/opt/luaworks`
from the 4.15.600 firmware under `qemu-mips`, in a chroot inside a Docker
container, with `netservicestarter.lua`, `codexactivity.lua` and
`codexmqtt.lua` installed where the installer puts them. It fails on any Lua
error in the engine log, on an engine that never opens its local API port
(8088), and when the shipped `codex_hbus` cannot load both plugins or read the
current activity. It takes about 15 seconds. The firmware is Logitech's and
is never in the repository, so **in CI, and in any checkout without
`re/rootfs-pristine` (or `STOCK_ROOTFS_DIR`), it reports SKIP and passes**: run
the suites on a machine that has the firmware before merging a change to
`payload/scripts/`, `payload/activity/` or `payload/mqtt/`. With the firmware
present it needs a running Docker, and fails without one. `hal` is not
running in it, so it shows nothing about IR, RF, Bluetooth or the LED.
`lua-sandbox-globals` is the part of the same guard that does run in CI: it
fails when `netservicestarter.lua` uses a global the engine's task sandbox
does not provide (issue #362). `lua-payload-globals` applies the same scan to
every payload Lua file, including `codexactivity.lua` and `codexmqtt.lua`,
and fails on a read of any global the engine's `_G` does not provide and the
file never assigns (issue #506).

`engine-boot-webui` (`sh tools/engine-boot-test/run.sh --webui`) is the same
boot plus the shipped MIPS `codex_webui` pointed at the real engine's 8088,
driven over HTTP by `tools/engine-boot-test/webui_checks.py`. The in-process
engine calls of Phase A (#375) were first tested against fakes, and fakes miss
what the real engine does. It checks, for the activity state, an activity
start, a tap, a hold and its release, the state-digest poll (20 in a row) and
the Bluetooth pairing calls, that the engine log shows the request id arriving
and the matching answer, that `codex_webui` returns that answer, and that no
`codex_hbus` was started for it (a wrapper counts every helper exec). Then it
stops the engine with a request waiting on it (the call has to end as "outcome
unknown", with no second connection and no helper exec) and kills it (each call
has to fall back to the helper exec once, and say so once a minute at most).
It takes about a minute, skips exactly like `engine-boot` does, and needs the
`python3` in the `melodious-engine-boot:2` image (built once on first run).
`--webui-baseline DIR` runs the same calls against another `codex_webui` and
`codex_hbus` found in `DIR` (the build from `main`, for example) and only counts
helper execs and engine connections, so a change can be compared before and
after. `hal` is still not running, so the LTCP side (`codex_webui` to `hal`)
stays with the fake-server tests, and without `hal` the engine cannot answer a
press: the hold check shows the requests arriving in order, not answers.
Three suites guard where Melodious logs and how `base64_decode_text` behaves:

- `log-paths` (`tools/ci/test_log_paths.py`): every Melodious log path is under
  `/var/volatile` with a cap and one rotation, the breadcrumb is the only file
  on flash and is capped at 32 KiB, and every reader (the Logs panel, the
  legacy panel, hw-regression, the emulator) uses the new paths.
- `breadcrumb` (`tools/ci/test_breadcrumb.py`): runs the real
  `payload/scripts/codex_breadcrumb.sh` against a scratch root and checks the
  first-boot migration (old flash logs folded in and deleted, a second boot
  does nothing), that an idle hub writes the file once per boot and never
  again, that a simulated hour of IR sends and state polls adds no write,
  and that the file never exceeds 32 KiB with the newest lines kept — plus
  the #575 rules: a 12 MB log is cut to the cap by a trim whose memory is
  bounded by the cap, not the file, and when the size cannot be read
  nothing at all is appended (fail closed).
- `webui-supervision` (`tools/ci/test_webui_supervision.py`): runs the real
  `payload/scripts/recovery_ap.sh` one supervision pass at a time against a
  scratch hub and checks that a dead `codex_webui` is restarted, that the
  installers' `/var/run/codex-webui-hold` stands it aside mid-update (and
  each installer writes and clears that hold), that a turned-off hub stays
  off, and that a server dying at start backs off and stops after five
  tries with one gave-up line.
- `flash-writers` (`tools/ci/check_flash_writers.py`): every path Melodious
  writes to `/data` or `/cache` must have a declared cap and enforcer in the
  check's registry (the machine-checked copy of the table in
  docs/ARCHITECTURE.md, "Files Melodious writes to hub flash"); a new flash
  writer without an entry fails (#575).
- `base64-ubsan` (`tools/webui-security-test/test_base64.c`): the decoder is
  built with ASan and UBSan fully on and `-fno-sanitize-recover=all`, so the
  signed left-shift this suite exists to catch fails the run.

The list also holds `hwreg-offline`, the hardware regression suite's offline
unit tests (`tools/hw-regression/`); they need no hub. The live suite itself
is a manual hardware gate — see `tools/hw-regression/README.md`.

The list also holds `python-floor`, which compiles the user-run Python
with whatever interpreter runs the suites; that keeps its file list
honest, and the CI job above runs the same script under Python 3.10
itself, which is the compile that counts.

`payload-budget` (`tools/ci/check_payload_budget.py`) runs the installers'
own capacity planner on this payload, upgrading 2.5.0 on the tightest hub
Melodious supports: 32 MB of RAM and Hub 1's flash filled to 106 KB free.
It fails a change that makes that update impossible, naming the files that
grew most, and otherwise prints how much the payload may still grow.

On the 3.0 tree (`next`, where Layout R's device tree is present) it models
Layout R instead: the files a 3.0 image installs, at their estimated JFFS2 size,
on an empty 5,696 KiB `mtd4`. It fails when the payload passes its recorded cap
(`LAYOUT_R_PAYLOAD_CAP`) or leaves less than the 1,536 KiB floor. That gates
payload growth only; whether a real hub's migrated data fits is measured by the
QEMU `mtd4-migrated` gate, which needs flash backups and is run by hand.
`--stock-2x` runs the 2.x model anyway and fails on this tree.
`payload-budget-test` grows a copy of the payload and expects the check to fail.

`idle-budget` (`tools/ci/check_idle_budget.py`) reads every place that starts
a Melodious program on the hub: `init.sh`, the restart step of the three
installers, and `codex_webui`'s start-up. It fails when one of them starts a
program the check does not declare, when a program that only some setups use
is started without its setup gate, or when the always-on programs' measured
RSS passes the stated budget. The 3.0 programs (`plugin-service`,
`hubd_service.sh`, `ble_service.sh`) are declared `k6-only`: each leaves at
once below its RAM floor or off Linux 6.18, the check fails if the line that
makes it leave goes missing, and their RSS is not in the 32 MB budget. What a
3.0 hub keeps running is measured by `qemu_test.sh idle-rss` (Layout R,
`mem=64M`), which passes its log to `--k6-log` and fails on a missing process,
an undeclared one, or one over its cap. It needs a flash backup, so it is run by
hand; CI checks that each 3.0 program is measured or gated. The table it guards is in
[ARCHITECTURE.md](ARCHITECTURE.md#what-runs-while-the-hub-is-idle).
`idle-budget-test` makes each of those changes in memory and expects the
check to name it.

`sh tools/ci/run_suites.sh gateway-assets` checks that the gateway's
`ui/assets.json` matches the served module graph and that overlays export
the names those modules import. It uses the Python standard library, so
there is no need to install the Python 3.15 gateway dependencies.

**Quarantine.** `tools/ci/quarantine.txt` lists any suites that already fail
on `main`. CI reports them and doesn't count them. When a listed suite
passes, CI fails until its line is deleted, so the list can't go stale. The
file is empty today (0 suites quarantined).

**Left out on Linux.** The suites are written on macOS and CI runs on
Linux, where 14 tests can't pass for reasons of the host. `run_suites.sh`
leaves them out on Linux and says so; on macOS it runs everything.

- `installer-contract`: the 14 tests that boot the hub's `rcS.local` with
  the host's tools (all of `SingleStateTurnOffOnFlow`, and one in
  `SingleStateBootAndDefenseInDepth`). Its stock lines use `${TDE:0:1}`,
  which dash rejects, and a `sed` script that GNU sed rejects; the hub's
  BusyBox and macOS accept both. The rest (about 150 tests) run.

Run the suites on a Mac before merging a change to the turn-off flow.
(GitHub's macOS runners were tried first: the job waited 15 minutes for a
runner and was dropped.)

**Flaky.** `usb-eth-service`, `usb-eth-cable`, and `usb-eth-guard` (about 80
Python tests across the three timing-sensitive USB Ethernet suites;
`usb-eth-logic` runs separately in C) wait on real time, and a test fails now
and then on a busy machine. A failed run is tried once more and reported as
`FLAKY`.

**Real MIPS backend:** the `emulator` job starts the pinned `codex_webui`
and `codex_hbus` under QEMU on its own hosted VM. Its loopback ports are
isolated from the sim suites; it does not start the front-end proxy. To
repeat locally, run `sh tools/hub-emu/run.sh --pinned`, then `node
tools/hub-emu/hub-update-qa.mjs`. The full `qa.mjs` contract suite runs on
pull requests too, against a fresh `--pinned` container started after the
updater QA. [#186](https://github.com/schlambos/harmony-hub-control/issues/186)
reconciled it with the pinned backend: form POSTs assert the documented
full-page result (`docs/API.md` "Form routes"), System status asserts the
current tailed-log headers against seeded fake logs, update-status expects
the nine shipped binaries, and the retired `--prune-backups` / Step 4A CLI
sections were removed (the binary has no command-line modes; retention is
count-based inside backup creation, still covered through the save path).
To reproduce, start a fresh `--pinned` container and run
`node tools/hub-emu/qa.mjs`.
The desktop `HUB_EMU_SSH` case remains manual: this image serves HTTP and
the fixture control API only. That test needs an SSH server on loopback
port 2222 with an authorized `HUB_EMU_KEY`, plus a matching release archive
(`HUB_ZIP` and `HUB_ZIP_VERSION`). The container-side updater QA needs none
of those.

**Android JVM tests:** From `Android/`, use JDK 17 and the Android SDK and run
`./gradlew :core-protocol:test
:core-ssh:test :app:testDebugUnitTest`. The Fix It test checks that the app
delegates the power/input diff to the engine with one Help request.

**Not in CI yet:** Android instrumented smoke tests (future nightly), the desktop
end-to-end tests (need Electron and a display), `hal_remotes` under Unicorn
(needs the stock `hal`, which is not in the repository), the Android TV
smoke tests (need a native worker), and `ir_database_smoke_test`
(needs the network).

**The runner.** `ubuntu-24.04`; Node 26 from `actions/setup-node`; `luajit`
and `ripgrep` from Ubuntu; bun 1.3.14 from `tools/ci/install_bun.sh`, which
checks the release zip's SHA-256.

## Pins

`tools/ci/verify_pins.py` reads the tree and nothing else. Each shipped binary
has a single home for its SHA-256 and size under `build/pins/<name>`:

- `build/pins/<name>`: `SHA256` and `SIZE` of each binary in `payload/bin/`
  plus `payload/helpers/codex_flash_free` (read directly by
  `build/build_harmony_tools_kali.sh`);
- `payload/bin/MANIFEST.txt`: deterministic size (`1970-01-01 00:00` fixed
  timestamp) and MD5 inventory in sorted order, checked byte-for-byte against
  `python3 tools/ci/verify_pins.py --write-manifest`;
- `build/build_harmony_tools_kali.sh` and `docs/BUILD.md`: checked to ensure
  duplicate inline `*_EXPECT_*` constants, digest tables, and source-blob
  hashes do not return;
- `payload/modules/usb-net/README.md`: size, SHA-256 and MD5 of each module.

It prints every stale pin, with the value the file really has.

## Repinning and absorbing `main`

`tools/repin.sh` rebuilds changed (or named) Zig binaries on macOS or Linux,
regenerates `harmony_shell_assets.h` and `activity_ui_assets.h` when web inputs
change, updates `build/pins/<name>` and `payload/bin/MANIFEST.txt`, and runs
`python3 tools/ci/verify_pins.py`:

```sh
sh tools/repin.sh                  # rebuild Zig binaries whose inputs changed
sh tools/repin.sh codex_webui      # rebuild a named binary (and web headers)
sh tools/repin.sh --all            # rebuild all 10 Zig binaries + web headers
```

`tools/absorb_main.sh` merges `main` into a feature branch (or a pull request
in a temporary worktree) and resolves derived conflicts automatically:

```sh
sh tools/absorb_main.sh                # merge origin/main into current branch
sh tools/absorb_main.sh --pr 134       # dry-run absorb main into PR #134
sh tools/absorb_main.sh --pr 134 --push # absorb main and push to PR #134
```

- If any **hand-written** file conflicts, `absorb_main.sh` stops immediately
  (exit != 0), lists the conflicting files, and aborts the merge cleanly.
- If **only derived files** conflict (`payload/bin/*`,
  `payload/helpers/codex_flash_free`, `build/pins/*`,
  `payload/bin/MANIFEST.txt`, `payload/source/harmony_shell_assets.h`,
  `payload/source/activity_ui_assets.h`, or legacy pre-Phase-2 inline pin hunks
  in `build/build_harmony_tools_kali.sh` and `docs/BUILD.md`), it resolves them
  automatically, runs `tools/repin.sh` for the binaries changed on the branch,
  verifies with `verify_pins.py`, and commits the merge while preserving
  contributor commit authorship.

## Reproducible builds

`tools/ci/rebuild_check.sh` builds from source and compares bytes:

1. It regenerates `harmony_shell_assets.h` (bun 1.3.14) and
   `activity_ui_assets.h`, and checks the `hal` edits for two remotes with screens
   (`tools/build_hal_remotes.py --check`). Each must come out as committed.
2. It runs `build/build_harmony_tools_kali.sh`, which stops on the first
   binary that misses its pin.
3. It compares each built file with the committed one: the eleven binaries
   in `payload/bin/` and `payload/helpers/codex_flash_free`.

A binary in `payload/bin/` that the build doesn't write fails the check, so a
new binary can't ship without a recipe.

The kernel modules in `payload/modules/usb-net/` are **not** rebuilt. Their
kernel tree and backport sources are not in the repository, so CI can only
check their pins.

**The container.** `debian:bookworm-slim`, pinned by digest in the workflow,
with `bzip2 ca-certificates file gcc git libc6-dev make patch python3
python3-pyelftools unzip wget xz-utils` from Debian. The host compiler only
builds BusyBox's configuration tool; nothing it produces ends up in a binary.

**The toolchains.** Each is downloaded once, checked against a pinned
SHA-256, and cached between runs:

| Toolchain | Used for | Pinned in |
| --- | --- | --- |
| Zig 0.16.0, official tarball | every binary but Dropbear | tarball: `tools/ci/rebuild_check.sh`; executable: the build script |
| Bootlin `mips32--uclibc--stable-2017.05-toolchains-1-1` | Dropbear | `tools/ci/rebuild_check.sh` |
| bun 1.3.14 | `harmony_shell_assets.h` | `tools/ci/install_bun.sh` |
| BusyBox 1.37.0, BearSSL 0.6, Dropbear 2025.89 sources | their binaries | the build script |

The build script accepts the official Zig 0.16.0 executable for aarch64
macOS, x86_64 Linux and aarch64 Linux. All three build the same bytes.

To run the same check yourself, with Docker:

```sh
sh tools/ci/rebuild_in_docker.sh          # checks HEAD, so commit first
```

It uses the same image, as `linux/amd64` because Bootlin's toolchain is
x86_64 only. On an Apple Silicon Mac that takes about 14 minutes; CI takes
about two.

## Making it the merge gate

CI reports on every pull request once this is merged. To make it block a
merge, add a branch protection rule for `main` that requires the checks
`Test suites`, `Pins and reproducible builds` and `Python 3.10 floor`.

## Actions used

Only GitHub's own, pinned by commit: `actions/checkout`,
`actions/setup-node`, `actions/setup-python`, `actions/cache` and
`actions/upload-artifact`. When
the build check fails, the built files are kept as the `rebuild-output`
artifact so they can be compared with the committed ones.
