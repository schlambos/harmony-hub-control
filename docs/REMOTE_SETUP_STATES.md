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
| A | The remote was set up with another hub or account (a second-hand remote or a hub that was factory reset) | `account_conflict`, from the digest the hub sent | Wake it and keep it near the hub, then use **Send hub account to remote** in Remote setup diagnostics; no cradle is needed and a running check does not block it. The remote may clear its local setup data and sync again. Restart it if the conflict remains. A working cradle remains a stock alternative, not a required cable or charger workaround. |
| B | The hub has no account id | was `account_conflict` with factory-reset advice (wrong) | Hub doctor rule `account`; the check says `hub_state_invalid` and offers Repair hub setup. |
| C | The hub's mode is not the number 3 | the remote stops before any digest ("not in hub mode") | Hub doctor rule `mode`. |
| D | The hub's discovery server is custom or missing | was `account_conflict` from the hub's file alone (wrong: the remote takes the hub's address in step 2, and the VM synced) | No verdict from the file alone; a digest the remote was sent that differs is still path A. |
| E | A 304 or a refused digest | never a conflict (#525, #532) | unchanged |

`remote_diag.c` `rd_finish_conflict` offers the explicit send first and warns
that the stock handler can clear local setup data.

### Send the hub account without a cradle

**Send hub account to remote** in Settings, Remotes, Remote setup diagnostics
is the no-cradle path for path A. It is only a button action: boot, sync and
statedigest paths never send it. The confirmation says that the hub sends its
account to the chosen remote, the remote may clear its local setup data and
sync again, the remote must be awake and near the hub, and no cradle is needed.

The implementation and firmware evidence line up as follows:

1. The route reads the current radio table and requires the selected slot to
   contain `EquadID` 16417. It refuses an invalid or unpaired slot, another
   kind of remote, an unreadable table or a pairing window. A running 5-minute
   check does not stop it: the capture only follows the log, so the button
   works in the session the check leaves the person in.
2. It asks the hub engine for `setup.account?getProvisionInfo` with `{}`. The
   live answer must be successful, have the number 3 as `mode`, and contain
   `accountId` and `activeRemoteId`; saved files alone are not enough.
3. It makes one direct in-process hal LTCP call to that slot only:
   `hot.1N.setup.account?provision`, where `N` is the slot number. For example,
   slot 2 uses `hot.12.setup.account?provision`. The data shape is
   `{"provisionInfo":{...}}`: the live answer's data object is preserved field
   for field, its `mode` changes from 3 to the number 4, and `errorCode` is
   omitted. This is what `autoProvisionFromHub` does in
   `re/touch-fw/luaworks-dec/luaworks/tasks/setup/apihandler/account.lua`
   (`response.data.mode = 4`, `response.data.errorCode = nil`, then
   `{provisionInfo = provisionInfo}`). The same file's `handleProvision`
   accepts that object and `handleJuniperProvision` saves mode 4 and broadcasts
   the provision event. `tasks/apilistener.lua` registers
   `setup.account?provision` to that handler.
4. Slot addressing comes from `payload/source/hal_remotes/hal_remotes.c`
   `explicit_slot`: with the two-screen gate active, `hot.<n>.<cmd>` means slot
   `n - 10` and each screen slot has its own context. Stock hal keeps one screen
   remote, so its single target is the selected one; multiple screen remotes use
   the per-slot path. Direct in-process hal LTCP is intentional and keeps the
   account fields out of fallback shell arguments: the hub engine's
   `tasks/hal/core/hbus.lua` `canForwardToHal` whitelist covers
   only `bthid.`, `ir.`, `rf.`, `sys.`, `wifi.` and `hid.`, and would reject this
   `setup.account` command before hal saw it. No Logitech runtime file changes.
5. Both the transport code and the remote handler's `data.errorCode` must be
   200 before the route says the account was sent. Failures and timeouts say
   that sending failed or was not confirmed. Account ids, email addresses,
   tokens, full provision data and raw replies are not logged or returned.
6. After a confirmed send the hub asks its engine for
   `connect.statedigest?update` with `{"digest":{}}`. The engine raises its
   state version and broadcasts `connect.stateDigest?notify` with its digest
   (`re/luaworks/tasks/connectserver/apihandler/statedigest.lua`
   `processCmdUpdate`, registered at `re/luaworks/tasks/apilistener.lua:353`),
   and hal sends that notify to every linked screen remote. The remote's UI
   takes it in `resyncNotifyCallback` (`appscommon/harmony.lua:4582`): it drops
   the notify while it is not in surface mode or a USB cable is attached, and
   otherwise runs `resync("auto")` when its versions differ from the hub's,
   which a provision resets (`juniper/statedigest.lua:133-136`). Its account
   check then passes and it pulls the hub's setup. The conflict screen itself
   stays up until the remote restarts, or until its UI rebuilds its screens
   when a USB cable is unplugged (`juniper/init.lua:1168-1170`, `:231-245`,
   `draws/widgets/carousel.lua:200-201`): the remote's own handler that closes
   it on a provision runs only on cradle or wall adapter power
   (`juniper/init.lua:1530-1549`), and after this send its charger pickup finds
   nothing to change (`account.lua:320-322`). The hub never restarts the
   remote. The result message says that the hub asked the remote to sync
   again, that the remote does that while it is awake and not charging over
   USB, and to restart the remote with a 15-second Off hold if the conflict
   remains. When the hub could not ask for the notify, the message says so.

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

## Not testable in the VM

- Firmware 4.11.6: Hub 1's root is 4.15.600 and no 4.11.6 root image exists
  locally (`re/luaworks-4.11.6` is the engine Lua only).
- The radio: the VM has no CC2544, so pairing, link loss and the remote's own
  screen are not run; the replay starts where hal hands the engine a request.
- The remote's firmware: its decision rules are applied by `remote_replay.py`
  from the code above, not run.
- The explicit hub-account send still needs a real awake screen remote to prove
  radio delivery, account pickup, any local setup clearing and resync, and that
  the conflict screen clears or needs the documented restart. Stubbed tests
  verify the command, selected slot, fields and refusals, not those physical
  outcomes.
