# Hub-type matrix

`run_matrix.py` puts a spare hub into each state real user hubs are in,
runs both installers' decision paths against that state, then undoes
the simulation and verifies the undo by reading the hub back.

| Case | Simulation | Decision expected after it |
| --- | --- | --- |
| `clean` | none | Python preflight `ALLOWED`, desktop status finds the Hub ID |
| `moosehead` | dummy package at `/pkg/moosehead` | Python preflight measures and reports it, never removes it |
| `nglink` | Harmony-NG style symlink at `/usr/sbin/dropbearkey` | Python preflight lists the leftover link |
| `flash` | `/data` filled to about 260 KB free | Python preflight decision matches the measured numbers: `BLOCKED_CAPACITY` when the install needs more than is free, `ALLOWED` when it fits (via a clean-install preflight when the hub already runs this exact payload and nothing needs writing) |
| `ram` | `memtester` holding memory to about 5 MB free | `BLOCKED_ROLLBACK_CAPACITY` or `ALLOWED` (the pass rule in `run_matrix.py`; `/cache` staging is on `main` from #528 and #573) |

Decision runs are read-only: the Python installer runs with
`--preflight-only`, and the desktop path runs `hub_update.sh status`
from a RAM stage, the read-only half of the desktop updater. With
`--apply`, the script additionally runs one real clean upgrade at the
end, first with the Python installer and then with the desktop updater
(`desktop-update.cjs`, the same `updateHub` the app uses), against a
hub zip built from this repo's payload. Simulations are undone before
the upgrade. Installed software is never rolled back by this script.

Rules the script keeps:

- Every hub write is appended to the write log (default
  `../onboarding-matrix/WRITES.md` next to the repo, override with
  `--write-log`). Full installer and updater outputs land beside it
  under `runs/<timestamp>/`.
- A simulation refuses to start when its target already exists (a real
  Extender package, an existing filler file, a symlink already at
  `/usr/sbin/dropbearkey`), so undo can never delete a user's file.
- Undo runs in a `finally` per case and is verified by reading the hub
  back (filler gone and flash restored, link restored from its RAM
  backup with its content, `memtester` dead and memory back).
- No activities are started and no devices are powered.

This is a required step before every publish (see
[RELEASING.md](../../docs/RELEASING.md)): run it against the spare hub
(Hub 1, `192.168.0.123`) on the release commit, with `--apply` for the
clean upgrade, and keep the write log with the release evidence. The
RAM case passes when the Python preflight verdict is
`BLOCKED_ROLLBACK_CAPACITY` or `ALLOWED`; that is the exact rule in
`run_matrix.py`. `/cache` staging is on `main` (#528, then #573), so
`ALLOWED` is possible now. Nobody has run the RAM case on Hub 1 since
`/cache` staging landed, so do not assume it passes there; run it and
report the outcome instead of hiding it.

```sh
python3 tools/hub1-matrix/run_matrix.py --apply
python3 tools/hub1-matrix/test_run_matrix.py   # offline helper tests, no hub
```
