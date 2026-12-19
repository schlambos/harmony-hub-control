# Hub-less remotes: probe and backup (Phase 0/1)

Read and back up a Harmony remote (Touch, Ultimate, Ultimate One, 950)
directly over USB, with no hub. This phase is read-only: there is no write,
sync, restore, unpair or reboot command, and the tool opens files for read
only. Restore and generated writes are later phases.

In development. Stock-HID proof on a paired remote is still pending; see
"Confirmed and unconfirmed" below.

## Run the probe

Plug the remote into the computer over USB and wake it (tap its screen).
Then:

```sh
python3 tools/hubless/hubless.py probe
python3 tools/hubless/hubless.py probe --json
```

The probe is small and safe on a paired remote. It reads the model and
skin, the firmware, the provision mode, the power source, a directory
listing of `/proc/../data/resources`, and `index.json`. Nothing is written.
Account and remote IDs are never printed.

Example readout (values from the rooted 950 over the validation transport;
a stock-HID readout has the same shape):

```text
model: 950 (skin 112)
firmware: 4.15.330
mode: 4
power source: usb
resources: 22 files listed
index.json: 21 entries read
```

If the remote does not answer, the tool says it may be asleep. Tap the
screen and run the command again. If a path is refused, the tool says so
plainly and stops.

## Run a backup

```sh
python3 tools/hubless/hubless.py backup ~/harmony-backup
```

Each file is read on its own into the folder, mirroring its path under
`data/`, with a `manifest.json` beside it. The manifest names every file,
its source path, size, SHA-256 and status, plus whether the backup as a
whole is **complete** or **incomplete**:

- Complete means every discovered file, and every file named by
  `index.json`, was read and its hash recorded.
- Anything refused, missing, too large, or cut short by sleep leaves the
  backup incomplete. It is never silently short.

Run the same command again to resume: files already backed up and verified
against the manifest are skipped, and only the missing files are retried.
The backup covers the synced resources, the UI local state, the provision
preferences, the offline queue, and the diagnostic state files. Keep the
folder private: provision and account material is in the backed-up bytes,
even though the manifest itself holds only sizes and hashes.

Exit codes: `0` success (backup complete), `2` plain error (for example the
remote is asleep or a path was refused), `3` backup finished incomplete.

## Safety caps

- Probe reads are capped at 16,384 bytes each; the backup caps each file at
  65,536 bytes by default (`--max-file-bytes` changes the backup cap). A
  larger file is listed as `too_large` and is not read. Do not raise the cap
  to bulk-read a large file: the remote loads the whole file when it is
  opened, and a 363 KB HID read on the 950 was followed by a crash and a
  watchdog reboot. Large files wait for a bounded large-read test.
- Every read has an answer timeout (`--timeout-ms`, default 8000). There is
  no mid-file resume; resume is per file, by re-running the backup.
- The corrected route is `/proc/../data/...`. The `/proc/data/...`
  spelling does not exist on the remote.

## Validation transport (rooted remotes only)

```sh
python3 tools/hubless/hubless.py --transport ssh probe
python3 tools/hubless/hubless.py --transport ssh backup ~/harmony-backup-950
```

`--transport ssh` runs only `cat` and `ls` over an existing read-only SSH
login (default `root@192.168.2.1`, override with `--ssh-host` and
`--ssh-key`). It maps the same file paths onto the rooted remote so the
probe output, file list, sizes and manifest hashes can be checked against
the real files. It is not stock-HID proof.

## Confirmed and unconfirmed

- Confirmed on the rooted 950 over SSH (read-only): path shapes, the
  resource and local-state file list, file sizes, the provision mode, the
  power source (`usb` while tethered in USB-Ethernet mode), and manifest
  hashes cross-checked against the files themselves.
- Still to confirm on a stock-HID paired remote: the corrected
  `/proc/../data/...` listing and `index.json` read over HID, the HID power
  source per port and cable, behaviour while the remote sleeps, and any
  read larger than the caps above.

## Tests

```sh
python3 -m unittest discover -s tools/hubless/tests
```

Host tests only, against a fake transport: listing, index read, identity
and redaction, resume, manifest correctness, refusal, missing, corrupt and
too-large cases, the read cap, and that no code path opens for write.
