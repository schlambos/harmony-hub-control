# Remote setup and sync: every hub state

How a remote with a screen (Touch, Ultimate, Elite, 950) gets its setup from a
Melodious hub, every provisioning state that breaks it, and what the hub does
about each one. Measured on the Path A virtual hub (`tools/hub-vm`, Logitech's
Linux 2.6.31 kernel, a copy of Hub 1's flash, firmware 4.15.600).

## Run it

```sh
# once: boot a copy of Hub 1's flash and install the build under test
HUBVM_SSH_PORT=12241 HUBVM_WEB_PORT=18141 sh tools/hub-vm/run.sh --reset --mode ide --name base
python3 install_webui.py --hub-host 127.0.0.1 --port 12241 --no-prompt
sh tools/hub-vm/run.sh --stop --name base
cp tools/hub-vm/work/base/flash.bin tools/hub-vm/work/base/image.bin

python3 tools/hub-vm/remote_matrix.py --list                                     # the states
python3 tools/hub-vm/remote_matrix.py --base tools/hub-vm/work/base/image.bin mode0   # one state
python3 tools/hub-vm/remote_matrix.py --base tools/hub-vm/work/base/image.bin --all --jobs 3
python3 tools/hub-vm/remote_matrix_report.py                                     # matrix.md
```

Each state is one scripted change to a copy of the work image; the Hub 1 dump
is never written and no firmware is committed. `remote_replay.py` plays a
screen remote's own requests to the engine's LTCP server (127.0.0.1:16717,
the socket hal relays the remote over), with the remote firmware's decision
rules (below). Output never carries an id, token, email or URI from the hub.

## What a screen remote checks (Logitech's code)

Remote side: `re/touch-fw/luaworks-dec/luaworks` (the same juniper luaworks
on the Touch, Ultimate, Elite and 950). Hub side: `re/luaworks`.

1. **Hub mode.** `setup/apihandler/account.lua` `autoProvisionFromHub` asks
   the hub `hot.1.setup.account?getProvisionInfo` and refuses anything but
   the number 3 (`502 "Pimento is not in hub mode"`).
2. **Account.** `cleanDataFolder` compares `accountId`, `mode`,
   `discoveryServer` and `activeRemoteId` with what it holds. A difference
   erases the remote's data folder and adopts the hub's (mode 4). This runs on
   charger power, 5 s after it arrives (`hops/init.lua:813-860`,
   re/reports/two-screen-remotes.md).
3. **Setup complete.** The statedigest's `isSetupComplete` must be true. The
   hub sets it in `resourcemanager.updateSetUpSession` from
   `Context.SetupSession.Type == 0`, at every boot.
4. **The pull.** `harmonywebservices/proxy/sync.lua` `syncJuniperWithHub`
   fetches ActivityList, DeviceList, MapList, Context, Settings,
   AutomationConfig and CapabilityList, each URI built from `accountId` and
   `remoteId`. Any one failing aborts the sync.
5. **When to pull again.** The hub's `connect.statedigest?get` answers 304
   while the remote's `current_version` equals `stateVersion`. On a 200 the
   remote fetches only if `configVersion` or `contentVersion` moved.

## Account conflict (#380): every path

The screen says "An account conflict between your Harmony Remote and hub has
been detected" when the digest the remote is sent differs from the account it
was set up with. The paths there:

| Path | Cause | Verdict | Fix |
|---|---|---|---|
| A | The remote was set up with another hub or account (a second-hand remote, a hub that was factory reset, as in #380) | `account_conflict`, from the digest the hub sent | Lift it off the cradle, wait 5 s, set it back: on charger power it adopts this hub (step 2 above) with no cloud. Factory reset only if that fails. |
| B | The hub has no account id | was `account_conflict` with factory-reset advice (wrong) | Hub doctor rule `account`; the check says `hub_state_invalid` and offers Repair hub setup. |
| C | The hub's mode is not the number 3 | the remote stops before any digest ("not in hub mode") | Hub doctor rule `mode`. |
| D | The hub's discovery server is custom or missing | was `account_conflict` from the hub's file alone (wrong: the remote takes the hub's address in step 2, and the VM synced) | No verdict from the file alone; a digest the remote was sent that differs is still path A. |
| E | A 304 or a refused digest | never a conflict (#525, #532) | unchanged |

`remote_diag.c` `rd_finish_conflict` now gives path A's steps in that order.

## The hub doctor

One normaliser for provisioning state, at boot (`payload/scripts/
netservicestarter.lua`, `offlineSetup`), with the cloud blocker on. The
remote setup check (`remote_diag.c` `rdiag_doctor_rules`) reads the same
rules, so the check and the boot can't disagree; its Repair hub setup button
restarts the hub so the boot applies them.

| Rule | When | What it changes | Copy kept |
|---|---|---|---|
| `account` | no account id, `remoteId` a positive whole number | adds `hub-local-<remoteId>` (the Setup Wizard's id for a fresh hub) | `provision/preferences.account.bak` |
| `mode` | mode 0, 1, 2, 4, the text "3" or none, with an account | the number 3 | `provision/preferences.mode<N>.bak` (`mode2`, `modetext3`, `modeunset`, ...) |
| `session` | `Context.SetupSession.Type` not 0 | `Type` 0 | `resources/Context.json.doctor.bak` |
| seed | Context, Settings or CapabilityList missing, or the setup flag not true, on mode 3 | adds what is missing (#300, existing records never replaced) | nothing replaced |

Each rule reads the file back, puts the copy back if anything but its own
value changed, logs `codex hub doctor: <rule>: ...`, appends one line to
`/data/codex/hub-doctor.log`, and restarts the hub once when provision
changed. The check shows that log under "Repairs the hub made". No rule ever
removes an account, a remote or a config. With the cloud blocker off no rule
runs and the check says to turn it on first.

The doctor restarts the hub at most once an hour, so a repair that something
undoes after every restart cannot reboot the hub forever. Before a restart it
writes `/data/codex/hub-doctor-reboot` (one JSON line: `rule`, `time`,
`uptime`, `skips`) and reads it back; if the record cannot be read or written
(for example a full flash), the doctor does not restart. A record less than an
hour old makes it skip every restart-needing rule on that boot (the rules that
need no restart still run) and write one `reboot-cap` note. When the clock is
unset at boot (1970, before NTP), a record written at uptime under ten minutes
counts as just now; each skipped boot increments `skips`, and after the bounded
number of deferrals (or an hour on a valid clock) one retry is allowed.

When the cap holds, the remote setup check hides Repair hub setup
(`reason: doctor_reboot_capped`) and says: "The hub tried to repair its setup
(`<rule>`) and the repair didn't stick, so it stopped restarting. Restart the
hub once by hand; if this message comes back, post the remote setup check's
report on GitHub."

## Resyncs nobody asked for (#163, #306)

What bumps the versions (`re/luaworks`): `stateVersion` on every activity
start or stop, sleep timer, time zone, sync status and digest update;
`configVersion` on a resource save or an AutomationConfig put;
`contentVersion` on ContentUser/CD_ saves and `setup.sync?contentChanged`. A
restart sets `stateVersion` to a random 50-100 (`resetVersions`), and the
config and content versions survive on flash. Melodious bumps them on a web
UI save (`codexactivity.lua` `bumpRevision`) and on the #525 re-offer.

Two triggers fired with nothing changed, both in the #525 re-offer:

1. **A hub restart.** The offer baselines were RAM only, so the first 200
   after a restart counted config and content as moved, armed a re-offer, and
   the remote's next check bumped both: one full pull per restart. The hub now
   keeps the last offer's versions and whether it was consumed in
   `/data/codex/statedigest-offer` (written only when it changes). A consumed
   offer seeds the baselines after a restart; an outstanding one keeps its one
   re-offer (#525's hub that restarted mid-sync).
2. **Two remotes on hal's one socket.** hal relays every screen remote over
   one hlapi socket, so the engine gives them one `clientId` (#525's limit:
   confirmed). The second remote handed the same version re-armed the spent
   offer, and the next check resynced both. Re-handing a version with nothing
   moved now leaves the offer as it was.

## Cradle and restart order

Shown at the moment of pairing, open, in the web app (Settings, Remotes:
the pairing window and the first-sync card), the desktop Setup Wizard's last
screen, and Android (Settings, Remotes help). One text in all three
(`remotes-model.js` `CRADLE_SEQUENCE`, `ScreenRemotePairingHelp.kt`,
`desktop/src/wizard/flow.js`; `remotes-model.test.mjs` checks they match):

1. Pair: hold Menu and Mute for about 5 seconds. The screen says Pairing
   successful, then Set up remote using Harmony app (or an account conflict
   message). Both are normal here.
2. Lift the remote off its charging cradle (or unplug its charger) and wait
   5 seconds.
3. Set it back on the cradle, close to the hub, and leave it awake. About 5
   seconds after it feels power it asks the hub for its setup, and the screen
   shows the sync and its percentage.
4. Wait for it to finish: the screen then shows your activities. If the
   percentage stops for more than a few minutes, run Remote setup
   diagnostics.

## On-demand remote read-back

Remote setup diagnostics has a **Check remote** button. It takes one small,
read-only sample only when that button is pressed. Opening the card, refreshing
it, polling a capture, and downloading a report do not contact the remote.
There is no polling loop, daemon, background task, remote write, or forced sync.

The hub uses a direct client on its local hal LTCP socket. Each HBus read has a
2,000 ms client deadline and a 1,500 ms HOT timeout. A failed ping stops the
check. If the remote answers ping but a later read times out, later reads are
skipped and the report says that the remote was awake. A failed or skipped
value is **unknown**, never guessed.

| Read | Byte cap | What diagnostics shows |
| --- | ---: | --- |
| Remote and hub `index.json` | 8,192 each | Whether committed `etag` and `hetag` values match, with match, difference, missing and unknown counts. Raw values are withheld because some contain personal data. |
| `SyncCounter.json` | 4,096 | Last successful sync time, labelled as remote local time. |
| Remote UI `statedigest.json` | 4,096 | Config, content and state versions, mode, setup and sync status, labelled **remote UI copy**. |
| Remote engine `statedigest` | 4,096 | The same fields, labelled **remote engine copy**. Different version numbers do not by themselves prove staleness. |
| Hub engine `statedigest` | 4,096 | The hub's current versions beside the remote copies. |
| Cached `hubsysinfo.json` | 4,096 | Firmware, skin and link type, labelled **cached hub record; it may describe a different hub**. Serial number, Bluetooth address and other identifiers are not shown. |
| `hot.stats` | 4,096 | RF counters and per-slot link flags when the hal exposes them. Stock single-remote counters are not presented as a current-link flag; ping is separate. |
| PMIC and fuel-gauge sysfs files | 4,096 each | Battery voltage, fuel-gauge SoC, charge current, temperature and power source. Only the leading text token is used because sysfs reports a 4,096-byte size. |
| Backlight and LED sysfs files | 4,096 each | Actual and maximum backlight and LED values, with a timestamp for each read. |
| `usb0/operstate` | 4,096 | USB-Ethernet detection. When present, diagnostics warns that stock services on 5222 and 8088 listen on all interfaces and says to use a trusted network only. No bind or firewall setting is changed. A failed read leaves exposure unknown. |
| `/cache` directory listing | 4,096 | Crash-log names and filename-derived dates. Sizes are unknown because the stock listing has no size metadata and opening a log would read the whole file. No crash log is opened or downloaded. |

Each HBus read uses a fresh bounded connection and at most 21,505 bytes of
workspace, including JSON-head and framing allowances. The directory listing
uses one bounded open/read/close connection and a smaller workspace. Results
are returned in the response and are not stored on the hub.

## Not testable in the VM

- Firmware 4.11.6: Hub 1's root is 4.15.600 and no 4.11.6 root image exists
  locally (`re/luaworks-4.11.6` is the engine Lua only).
- The radio: the VM has no CC2544, so pairing, link loss and the remote's own
  screen are not run; the replay starts where hal hands the engine a request.
- The remote's firmware: its decision rules are applied by `remote_replay.py`
  from the code above, not run.
