# Security Notes

This project changes a Harmony Hub into a local-control appliance. Treat it as
trusted-LAN equipment.

## HTTP devices

Users with access to the web app can make the hub send HTTP GET and POST
requests to private IPv4 addresses, including other internal services.
Restrict access to trusted users and enable sign-in. Only the local engine
can call the saved-command route. The editor and test routes follow normal
web authentication and same-origin JSON rules for changes.

Use [HTTP devices](HTTP_DEVICES.md) only for endpoints that need no secrets.
URLs, headers and bodies travel in clear text and are visible to web app
users and in owner backups. They are stored separately from Harmony resources
in `/data/codex/http-devices.json` (0600). Authentication headers are unsupported.

## Current Policy

- Web UI sign-in (HTTP Basic Auth over the whole `:8080` surface) is optional
  and off by default; enable it under Settings → System → Sign-in.
- The web UI should only be reachable from a trusted local network.
- **Exports redact secrets while sign-in is off.** `GET /export/wifi`,
  `/export/mqtt`, and `/export/bundle` serve the Wi-Fi PSK and MQTT password
  as `__REDACTED__` whenever web UI sign-in is disabled, so another device on
  an IoT VLAN cannot scrape them. With sign-in enabled the caller has
  authenticated, and exports include the real passwords for full backups.
  Restoring a redacted export keeps the password already stored on the hub
  instead of overwriting it with the placeholder. The bundle's Logitech-era
  account files (`account/…`, including the sign-in tokens in `preferences`)
  are omitted entirely while sign-in is off, and the bundle records
  `"accountFiles":"omitted-signin-off"` so a restore can say why they are
  missing; turn web sign-in on to include them in a backup.
- **SSH password login is on by default.** The payload's Dropbear runs
  without `-s -g`, so root can log in with a password as well as a key. That
  is the way back in if the SSH key is lost. Key-only SSH is a setting
  ([SSH logins](#ssh-logins)). The hub has no `passwd` command; to set a root
  password, see [Root password](#root-password).
- **The Wi-Fi recovery portal needs physical access.** `recovery_ap.sh` only
  starts `codex_portal` after the hub's reset button is held for 5 seconds
  (station mode is torn down first); join the `Harmony-Recovery-xxxxxx`
  network and open `http://192.168.76.1/`. The portal binds only to the recovery
  AP address (`192.168.76.1`), times idle clients out after 5 seconds, and
  validates SSID/password before writing `wpa_supplicant.conf` (control
  characters are stripped, so a submitted value cannot inject config lines).
- MQTT credentials are provided at install time or from the web UI and must not
  be committed.
- The hub installs software only through the installer, over SSH. Hub 1.2.0
  and older also accepted binaries over HTTP (`/api/update-begin`, `-chunk`,
  `-apply`) with a checksum list the client supplied. On a hub with sign-in
  off, any device on the network could replace a hub program that way. 1.3.0
  removed those routes, so update older hubs with the installer.

## Safety and limits

- **Trusted LAN only:** plain HTTP, optional sign-in (off by default), no origin checks — never
  expose the hub to the internet.
- **Secret-safe exports:** with sign-in off, MQTT/Wi-Fi passwords export as `__REDACTED__` (restores
  keep the hub's); with it on, treat exports as secrets. SSH keeps password login as lockout
  recovery unless you turn on [key-only SSH](#ssh-logins); set a strong [root password](#root-password).
- **MQTT/HA webhooks are control channels** over plain HTTP (webhook ID = only secret): use an
  authenticated broker and keep HA on the LAN.
- **Unsigned updates:** install only from a repo copy or release you trust. Wi-Fi
  changes/reboots/restores interrupt the room (confirmed in-app).
- **Small hub:** back up before big imports. Limits: 32 devices · 2,048 commands/device ·
  1,024/import. Offline is the supported mode — Logitech app/cloud use can overwrite local edits.
- **Catalog lookup** uses your Logitech account under their terms (one device at a time; a
  device that needs a protocol your account lacks is added briefly with your OK, then removed);
  IRDB/files/learning still work if that path closes. App/hub self-updates are opt-in and
  checksum-checked.
- **Locked out?** Android SSH recovery, or delete `/data/codex/webui_auth.conf` via SSH and restart
  `codex_webui`.
- **Hand-edited JSON** must follow the remote's rules ([API.md](API.md)) — an action-less
  button can freeze the remote. Audit with `node tools/activity_graph_repair.mjs --base-url
  http://<hub-ip>:8080` (read-only without `--apply`).

## SSH logins

By default the hub's SSH server, Dropbear, accepts keys and passwords, so a
lost key isn't a lockout as long as root has a password. Key-only SSH starts
Dropbear with `-s -g`, which refuses password logins for every account, root
included.

Turn it on from the installer:

```bash
python3 install_webui.py --hub-host <hub-ip> --ssh-key-only on
```

```powershell
.\install_webui.ps1 -HubHost <hub-ip> -SshKeyOnly on
```

`--ssh-key-only off` (`-SshKeyOnly off`) allows password logins again. The
installer writes the setting to `/data/codex/ssh_key_only.conf` (`1` on, `0`
off) and reboots the hub so Dropbear starts with it. Reboots and updates keep
the file; the SSH start script (`/usr/sbin/dropbear`) reads it each time
Dropbear starts. Without the option, the installer leaves the setting as it
is. There is no web app switch for it.

**With key-only SSH on, keep your SSH key safe.** If you lose it, a password
won't get you in, and the only way back is the root tool
([tools/hub-root/README.md](../tools/hub-root/README.md)), which roots the hub
again and installs a new key.

## Root password

The hub has no `passwd` command. Its own BusyBox (1.13.4) has no password
commands, and Melodious's extra BusyBox is built without them
(`third_party/busybox-1.37.0/busybox.config`).

**An empty root password doesn't log you in over SSH.** Harmony-NG's root
tool empties it, so a hub that ran Harmony-NG may have `root::` in
`/etc/passwd`. The bundled Dropbear refuses that:

- with a password, a blank password is rejected
  (`src/svr-authpasswd.c`, lines 100 to 106, in Dropbear 2025.89);
- without one, a blank password is accepted only when Dropbear is started
  with `-B` (`src/svr-auth.c`, lines 126 to 138; `allowblankpass` is off by
  default, `src/svr-runopts.c` line 171). Melodious never passes `-B`.

**To set a root password,** make the hash on your computer and write it into
`/etc/passwd` on the hub. Dropbear checks passwords against that file; the
hub has no `/etc/shadow`.

1. On your computer, make a SHA-512 crypt hash. It asks for the password
   twice and prints a line that starts with `$6$`:

   ```bash
   openssl passwd -6
   ```

   On Windows, `openssl` comes with Git for Windows (Git Bash). The bundled
   Dropbear also checks `$5$` and `$1$` hashes; Logitech's own root entry is
   a `$1$` hash.
2. Over SSH on the hub, keep a copy of the file, replace root's password
   field with your hash, and check the result:

   ```sh
   cp /etc/passwd /etc/passwd.before-password
   sed -i 's|^root:[^:]*:|root:<your-hash>:|' /etc/passwd
   grep '^root:' /etc/passwd
   ```

   Paste the whole hash in place of `<your-hash>`, inside the single quotes
   as shown. The line should read `root:$6$...:0:0:root:/home/root:/bin/sh`.
3. Before you close that session, open a new one and log in with the
   password. If it doesn't work, put the copy back:
   `cp /etc/passwd.before-password /etc/passwd`.

## Antivirus detections

Some antivirus products flag the bundled Dropbear and the Windows installer
that contains it. What is known, how the file is built and checked, and how
to install without the Windows installer: [ANTIVIRUS.md](ANTIVIRUS.md).

## Checking a download

Releases are not signed. Each release's `SHA256SUMS.txt` lists the SHA-256 of
every asset, so `shasum -a 256 -c SHA256SUMS.txt` proves a download is intact.
It doesn't prove who published it: anyone who can publish on the GitHub repo
can replace both the files and the checksums. The Android APK is the
exception, because Android only installs an update signed with the same key
as the installed app (certificate SHA-256 `b2215874…ec52da`).

## Never Commit

- SSH private keys or `authorized_keys`
- MQTT passwords
- Home Assistant long-lived tokens
- Real hub backups
- Firmware dumps
- Rooting tools or vulnerability writeups
- Local IPs if they reveal a private deployment you do not want shared

## Before Sharing

Run a quick scan from the repo root:

```powershell
rg -n "PRIVATE KEY|BEGIN OPENSSH|password|authorized_keys|token|secret|credential" .
```

Review any hits before pushing or zipping the repository.

The installer intentionally writes `/etc/tdeenable` because the post-root
runtime expects the local service mode to remain enabled. That is runtime setup,
not a rooting method.
