# Agent Docker Slots on unRAID

Status: **built and ready on slots 1–3, 2026-12-18.** Three rootless Docker
slots exist on the unRAID server. The server side is complete except the
reboot proof, which has not been run (owner decision, see "Open items").
This document records what was built, the decisions behind it, every
problem found while building it and how each was solved, the fence test
evidence, and the trial results for this repo's Docker flows.

The design document is `REVIEW_REMOTE_DOCKER_FOR_AGENTS.md` (Path B, 3.0,
section 4) in the workspace root; the build was run from
`SETUP_UNRAID_AGENT_DOCKER_SLOTS_PROMPT.md`. This file is the record of
what actually happened, which in three places differs from what the
design expected. Those places are called out, not smoothed over.

---

## 1. Goal and design

Agents get their own containers on unRAID instead of the Mac's Colima,
without root on unRAID and without any reach to the production Docker
daemon or its containers.

Design (one rootless Docker daemon per agent slot, each under its own
non-root Linux user on the unRAID host):

- Each slot is a **different daemon**: own socket, data-root, images,
  volumes, networks. Production objects are not in that daemon at all,
  so "own containers only" is the daemon boundary, not an allow-list.
- The daemon runs as the unprivileged slot user. Container root (UID 0)
  maps to that user on the host; the rest of the container's UIDs map
  into a 65,536-wide subordinate range from `/etc/subuid`/`/etc/subgid`.
  Capabilities such as `SYS_ADMIN` then apply only inside the
  container's user namespace.
- No agent holds any credential for the production daemon, for unRAID
  root, or for another slot. Each agent holds one SSH key for its slot
  user only.
- Nothing was changed on the production daemon, its containers, or the
  owner's socket proxy (`docker-socket-proxy`, port 2375).

### Decisions made by the owner (2026-12-18)

| Question | Decision |
|---|---|
| How many slots | 3 |
| Which pool holds slot data | `/mnt/app_data` (btrfs, 505 GiB free at the time) |
| Agent access | Yes: one slot-only SSH key per agent, running commands as its `agentdockN` user |
| Daemon start | Automatically, via a User Scripts script at array start |
| NFS on unRAID | Not in use; the `nfsd` `/proc` mounts could be unmounted (section 7.2) |
| Network residual (slot containers can reach unRAID's LAN address and the read-only 2375 proxy) | Accepted, left open (section 8.3) |
| Per-slot disk cap | 20 GiB, via btrfs quotas (section 9) |
| Reboot proof | Not to be run |

---

## 2. Server facts (verified on the server, 2026-12-18)

| Fact | Value |
|---|---|
| unRAID | 6.12.13 |
| Kernel | 6.1.106-Unraid, x86_64 |
| CPU / RAM | AMD Ryzen 7 3700X, 8 cores / 16 threads; 31 GiB RAM, no swap |
| Docker (production) | 24.0.9, containerd 1.7.13, data-root `/var/lib/docker`, storage driver `btrfs`, cgroup v2 |
| Pools | `/mnt/app_data` btrfs 932G (505G free); `/mnt/cache` btrfs 932G (273G free); array disks XFS ~97% full (slots kept off them) |
| User namespaces | enabled, `user.max_user_namespaces=127996` |
| cgroup | v2, mounted read-write |
| Present before setup | `newuidmap`, `newgidmap` (setuid root), `dockerd`, `containerd`, `/dev/net/tun`, `git`, `rsync`, `python3`, `curl` |
| Missing before setup | `rootlesskit`, `slirp4netns`, `dockerd-rootless.sh`, `fuse-overlayfs` (not needed: kernel 6.1 has native unprivileged overlay) |
| `/boot/config` | `drwx------ root root` (unreadable to slot users, as the fence needs) |
| Production socket | `/var/run/docker.sock`, `root:docker`, mode `srw-rw----` |
| sshd | `AllowUsers root` initially; `UsePAM yes`; `AuthorizedKeysFile .ssh/authorized_keys`; global `AllowTcpForwarding no` (root excepted by `Match Group root`) |

---

## 3. Layout

Everything persistent lives on the pool. unRAID's `/usr` and `/etc` are
RAM and are rebuilt at boot; the array-start script (section 6) puts
the RAM-side state back.

```
/mnt/app_data/agentdock/            root:root 755 (was drwxrwxrwx; tightened)
  bin/                              persistent rootless binaries (section 5)
    rootlesskit            1.1.1
    rootlesskit-docker-proxy
    dockerd-rootless.sh
    slirp4netns            1.3.3
    qemu-mips-static       7.2.22 (static; copied to /usr/local/bin/qemu-mips-static in RAM at array start)
  agentdock1/                       btrfs subvolume, agentdock1:agentdock1 700, 20 GiB qgroup limit
    .ssh/authorized_keys            600, the slot 1 key only
    .config/docker/daemon.json      data-root, overlay2, log rotation (section 6)
    start-dockerd.sh                per-slot daemon start script (section 6)
    run/                            XDG_RUNTIME_DIR; docker.sock lives here
    docker-data/                    the slot daemon's data-root
    work/<worktree>/                synced worktrees (wrapper, section 10)
    git/<worktree>.git              bare repo pushed by wrapper `commit`
    kbuild6/                        kernel build download cache (DL)
    backup/  hub1-backup/           flash backups for the kernel QEMU gates
    rootfs-pristine/                Logitech firmware root for engine-boot
    tools/                          host-side tools for flows (section 5.2)
  agentdock2/                       same shape, own subvolume
  agentdock3/                       same shape, own subvolume
```

### Slot identities

| Slot | User | UID/GID | Home | Socket | subuid/subgid range |
|---|---|---|---|---|---|
| 1 | `agentdock1` | 2001 | `/mnt/app_data/agentdock/agentdock1` | `$HOME/run/docker.sock` | `100000:65536` |
| 2 | `agentdock2` | 2002 | `/mnt/app_data/agentdock/agentdock2` | `$HOME/run/docker.sock` | `165536:65536` |
| 3 | `agentdock3` | 2003 | `/mnt/app_data/agentdock/agentdock3` | `$HOME/run/docker.sock` | `231072:65536` |

UIDs 2001–2003 were pinned so unRAID share users (1000–1007 today, next
would be 1008) can never collide with them. Each slot user has only its
own group: no `docker` group, no `users` group, no sudo, password field
`*` (key-only login).

UID mapping, verified in a running container on every slot:

```
uid=0(root) gid=0(root) groups=0(root),10(wheel)
/proc/self/uid_map:
         0       2001          1        (2002, 2003 on slots 2, 3)
         1     100000      65536        (165536, 231072 on slots 2, 3)
```

---

## 4. What the daemon runs

One `dockerd-rootless.sh` per slot, running as the slot user, inside a
RootlessKit user namespace, with slirp4netns user-mode networking
(built-in port driver, host loopback disabled), native `overlay2`
storage (kernel 6.1 ≥ 5.11), and log rotation from the slot's
`daemon.json`. No TCP listener; socket only. `docker info` on every slot
reports:

```
security=[name=seccomp,profile=builtin name=rootless name=cgroupns]
root=/mnt/app_data/agentdock/agentdockN/docker-data
```

Two daemon warnings are expected on this host and are recorded here so
they are not rediscovered as faults:

- "Not using native diff for overlay2 … running in a user namespace" —
  builds may be slower than rootful.
- "Running in rootless-mode without cgroups. Systemd is required to
  enable cgroups in rootless-mode." — per-container `--memory`/`--cpus`
  limits do not apply (no systemd on unRAID). The whole-slot disk cap
  exists (section 9); CPU/RAM caps do not.

---

## 5. What was installed

### 5.1 Rootless pieces (all slots share them, read-only)

Missing pieces were installed once, to `/mnt/app_data/agentdock/bin/`
(on the pool, so they survive reboot; nothing was copied into the RAM
`/usr`). The array-start script puts that directory on the daemon's
`PATH`.

| Binary | Source | Version | SHA-256 verified |
|---|---|---|---|
| `rootlesskit`, `rootlesskit-docker-proxy`, `dockerd-rootless.sh` | Docker official static `docker-rootless-extras-24.0.9.tgz` (matches the installed dockerd 24.0.9) | rootlesskit 1.1.1 | tarball `6e5f7e2b2d21ddbf11e265486c25e5f8aea87e5de88e9f9835f18e8c08b2885c` |
| `slirp4netns` | rootless-containers release, x86_64 | 1.3.3 (libslirp 4.9.1) | `5618887b671a30a2f7548f2bdf7fba98a53981abc80cfd3183cd28b4dc8b2b97` |
| `qemu-mips-static` | extracted from `melodious-engine-boot:2` (Debian bookworm `qemu-user-static`) | 7.2.22 (statically linked) | `a2956a2a10ea76552c3d67c889f1f40883753dbf150b99f6ce0647801e1cd30f` |

`dockerd-rootless-setuptool.sh` was deliberately not used: it only
writes a systemd user unit, and unRAID has no systemd. The User Scripts
script does that job. `fuse-overlayfs` was not installed: kernel 6.1
uses native rootless overlay2.

### 5.2 Host-side tools for the repo's flows (slots 1–3)

Several flows run Zig, Node, or other tools on the host before they
call Docker. These were installed into slot 1's home as `agentdock1`
(no root install) and then copied to slots 2 and 3 with per-slot
ownership. Verified on all three slots (`zig 0.16.0`, `node v26.15.1`,
`bun 1.3.14`, `cc` -> `clang version 21.1.0` via `zig cc`).

| Tool | Location | Version | Why |
|---|---|---|---|
| Zig | `~/tools/zig/zig` | 0.16.0 (repo pin) | cross-compiles; also the pinned build tool |
| Node | `~/tools/node/bin/node` | v26.15.1 (repo uses Node 26) | hub-emu seed and QA scripts |
| Bun | `~/tools/bun-bin/bun` | 1.3.14 (repo pin, installed with `tools/ci/install_bun.sh`) | hub-emu `make-seed.mjs` shells out to it |
| `cc` shim | `~/tools/shims/cc` | `zig cc` wrapper | unRAID has no host C compiler; `tools/http-devices-test/projection_test.sh` compiles a native test binary with `cc` |

The shim is two lines (`exec "$HOME/tools/zig/zig" cc "$@"`). It is
slot environment, not a repo change.

---

## 6. Persistence: how the slots survive a reboot

unRAID rebuilds `/etc/passwd`, `/etc/subuid`, `/etc/ssh/sshd_config`
and `/usr` from RAM at every boot. Only `/boot` and `/mnt` persist.
One User Scripts script holds all of the RAM-side state.

- Script: `/boot/config/plugins/user.scripts/scripts/agentdock_slots/script`
  (with a `name` file containing `agentdock_slots`).
- Schedule: **At Startup of Array**, set in the WebGUI
  (`schedule.json` entry `"frequency": "start"` — verified present).
- The slot users and starts are also recreated or checked on every run
  of the script; the script is idempotent and safe to run by hand.

What the script does, in order:

1. Refuses to continue if any binary in `/mnt/app_data/agentdock/bin/`
   is missing (logs via `logger -t agentdock`).
2. Tightens `/mnt/app_data/agentdock` to `root:root 755`.
3. Unmounts `/proc/fs/nfsd` and `/proc/fs/nfs` if mounted
   (mandatory before any slot daemon starts; section 7.2).
4. Loads `binfmt_misc`, mounts `/proc/sys/fs/binfmt_misc` if needed,
   copies `$BASE/bin/qemu-mips-static` to RAM
   (`/usr/local/bin/qemu-mips-static` so the `F`-flag open file handle
   cannot keep `/mnt/app_data` busy on array stop), and registers
   `:qemu-mips:...:/usr/local/bin/qemu-mips-static:F` if not already
   registered (same magic/mask as `tools/engine-boot-test/boot.sh`,
   masking ELF OS ABI / ABI version bytes 7–8 so both stock firmware
   and musl binaries match; section 7.7).
5. If `agentdock1` is not in sshd's `AllowUsers`, rewrites the line to
   `AllowUsers root agentdock1 agentdock2 agentdock3` and restarts
   sshd (listener only; root sessions survive).
6. Per slot: creates the group and user if missing (pinned UID, own
   group, `/bin/bash`, password `*`), appends the subuid/subgid line
   if missing, creates `~/.ssh` and `~/work`, fixes ownership and
   modes on the home, `.ssh`, `work` tops and `authorized_keys`.
7. Per slot: creates `$HOME/run` (700), and starts the daemon via the
   slot's `start-dockerd.sh` **only if no `dockerd` process for that
   user is already running** (process check, see section 7.5 for why
   it is not a socket check).

The persistence script as installed:

```bash
#!/bin/bash
# agentdock rootless Docker slots: recreate users and start one rootless daemon per slot at array start.
# Slot homes, binaries, keys and daemon config live on /mnt/app_data/agentdock (persistent).
# The nfsd /proc mounts block rootless containers on this kernel (mount_too_revealing). NFS is not used on this server.
BASE=/mnt/app_data/agentdock

for b in rootlesskit rootlesskit-docker-proxy slirp4netns dockerd-rootless.sh; do
  [ -x "$BASE/bin/$b" ] || { logger -t agentdock "missing $BASE/bin/$b, slots not started"; exit 1; }
done

chown root:root "$BASE"; chmod 755 "$BASE"

mountpoint -q /proc/fs/nfsd && umount /proc/fs/nfsd
mountpoint -q /proc/fs/nfs && umount /proc/fs/nfs

if [ -x "$BASE/bin/qemu-mips-static" ]; then
  modprobe binfmt_misc 2>/dev/null || true
  mountpoint -q /proc/sys/fs/binfmt_misc || mount -t binfmt_misc binfmt_misc /proc/sys/fs/binfmt_misc
  if [ ! -f /proc/sys/fs/binfmt_misc/qemu-mips ]; then
    install -m 755 "$BASE/bin/qemu-mips-static" /usr/local/bin/qemu-mips-static
    printf '%s' ':qemu-mips:M::\x7fELF\x01\x02\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x08:\xff\xff\xff\xff\xff\xff\xff\x00\x00\xff\xff\xff\xff\xff\xff\xff\xff\xfe\xff\xff:/usr/local/bin/qemu-mips-static:F' \
      > /proc/sys/fs/binfmt_misc/register
    logger -t agentdock "registered host binfmt_misc qemu-mips (F)"
  fi
fi

if ! grep -qw agentdock1 /etc/ssh/sshd_config; then
  sed -i 's/^AllowUsers .*/AllowUsers root agentdock1 agentdock2 agentdock3/' /etc/ssh/sshd_config
  /etc/rc.d/rc.sshd restart
fi

for spec in "1 2001 100000" "2 2002 165536" "3 2003 231072"; do
  set -- $spec; n=$1; uid=$2; sub=$3; u=agentdock$n; home=$BASE/$u
  getent group "$u" >/dev/null || groupadd -g "$uid" "$u"
  id "$u" >/dev/null 2>&1 || useradd -u "$uid" -g "$uid" -d "$home" -s /bin/bash -p '*' "$u"
  grep -q "^$u:" /etc/subuid || echo "$u:$sub:65536" >> /etc/subuid
  grep -q "^$u:" /etc/subgid || echo "$u:$sub:65536" >> /etc/subgid
  mkdir -p "$home/.ssh" "$home/work"
  chown $uid:$uid "$home" "$home/.ssh" "$home/work"
  chmod 700 "$home" "$home/.ssh"
  [ -f "$home/.ssh/authorized_keys" ] && chown $uid:$uid "$home/.ssh/authorized_keys" && chmod 600 "$home/.ssh/authorized_keys"
  if pgrep -u "$u" -x dockerd >/dev/null; then
    logger -t agentdock "$u daemon already running"
  else
    mkdir -p "$home/run"; chown $uid:$uid "$home/run"; chmod 700 "$home/run"
    runuser -u "$u" -- nohup "$home/start-dockerd.sh" > "$home/dockerd.log" 2>&1 &
    logger -t agentdock "$u daemon start requested"
  fi
done
```

Per-slot daemon start script (`agentdock1` shown; 2 and 3 differ only
in home and runtime path):

```bash
#!/bin/bash
export HOME=/mnt/app_data/agentdock/agentdock1
export XDG_RUNTIME_DIR=/mnt/app_data/agentdock/agentdock1/run
export PATH=/mnt/app_data/agentdock/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
export DOCKERD_ROOTLESS_ROOTLESSKIT_NET=slirp4netns
export DOCKERD_ROOTLESS_ROOTLESSKIT_PORT_DRIVER=builtin
export DOCKERD_ROOTLESS_ROOTLESSKIT_SLIRP4NETNS_SANDBOX=false
export DOCKER_RAMDISK=true
exec /mnt/app_data/agentdock/bin/dockerd-rootless.sh
```

Per-slot `~/.config/docker/daemon.json` (`agentdock1` shown):

```json
{
  "data-root": "/mnt/app_data/agentdock/agentdock1/docker-data",
  "storage-driver": "overlay2",
  "log-driver": "json-file",
  "log-opts": { "max-size": "10m", "max-file": "3" }
}
```

### SSH keys

One ED25519 keypair per slot, generated on the Mac (no passphrase, so
agents can use them non-interactively):

- Private: `~/.ssh/agentdock{1,2,3}_ed25519` on the Mac, never copied
  to unRAID.
- Public: the matching single line in that slot user's
  `~/.ssh/authorized_keys` (600, owned by the slot user).
- Fingerprints: slot 1 `SHA256:07uPzF/89SY3CVOoAPWLb1wqpLPe8DaCJgjM8GRkaCA`,
  slot 2 `SHA256:66fkc2GNgG/HD9j3tULIAVHuCngDhLTEA6H9wc0T88I`,
  slot 3 `SHA256:2IDZmjNtSgDAalzpC4WVc3yKrxXfGVHD/xxFC6ffBTk`.

Verified: each key logs in only as its own user (slot 1 key as
`agentdock2` is refused), and a slot session reaches only its own
Docker socket. Known weakness, unchanged from the design: all agents
run as the Mac user `matt`, so any agent process can read every slot
key in `~/.ssh`. Per-slot keys give per-key revocation and per-slot
server logs; they do not separate agents from each other on the Mac.

---

## 7. Problems found while building, and how each was solved

These are the reason this document exists. Each cost real diagnosis;
two of them were first chased in wrong directions before the evidence
pinned them, and that is recorded too, briefly.

### 7.1 slirp4netns sandbox makes RootlessKit fail

First daemon start failed with `slirp4netns failed` (ready-fd EOF) from
RootlessKit. Isolating the flags showed: RootlessKit + slirp4netns
works with seccomp on, fails only with the slirp **sandbox** on
(`--slirp4netns-sandbox`). Fix: `DOCKERD_ROOTLESS_ROOTLESSKIT_SLIRP4NETNS_SANDBOX=false`
in each `start-dockerd.sh`; seccomp stays on. Recorded plainly: slirp
loses its extra mount-namespace sandbox; it still runs as the slot
user inside the slot's user namespace. The fence does not rest on the
slirp sandbox.

### 7.2 `nfsd` mounts on `/proc/fs` block every rootless container

Containers failed at `error mounting "proc" to rootfs … operation not
permitted`. This was the longest diagnosis.

Established by research (sources in section 15), then proven on this
server:

- Since Linux 4.2 the kernel only allows a new `proc`/`sysfs` mount in
  a non-init user namespace when an already-visible `proc` mount is
  **fully visible** — no locked child mounts covering any part of it
  (`mount_too_revealing()` in `fs/namespace.c`). Child mounts owned by
  the init user namespace become locked in a user namespace's mount
  copy.
- On this server the only child mounts over `/proc` were the NFS
  server's control mounts: `nfsd on /proc/fs/nfs` and
  `nfsd on /proc/fs/nfsd`. Exact precedent: Flatpak issue #538,
  "Can't mount proc … if /proc/fs/nfsd is mounted"; `sudo umount
  /proc/fs/nfsd` fixed it there.
- The `subset=pid` escape does not exist on kernel 6.1: the patch
  series relaxing the visibility check for `subset=pid` mounts is a
  2026 LKML proposal, not in 6.1. `mount -t proc -o subset=pid` was
  tested here and also failed, as that predicts.
- An unRAID forum user hit the identical `error mounting "proc"` with
  Docker user namespaces on unRAID in May 2025 and never solved it
  (forums.unraid.net/topic/152340).

Proof on this server: `umount /proc/fs/nfsd; umount /proc/fs/nfs`,
after which `unshare -Urmpf` + `mount -t proc` as `agentdock1` printed
`PROC_OK`, and containers ran (after a daemon restart, because a
daemon started before the unmount keeps its old mount namespace —
see also 7.5).

Consequences, all owner-approved: NFS is not in use on this server, so
the array-start script unmounts both `nfsd` mounts before starting the
slot daemons. If NFS is ever turned on again on this box, its service
will remount them and rootless containers will fail again at the
`proc` mount; the two cannot coexist on kernel 6.1 without a kernel
change. That is a server fact, not a configuration preference.

### 7.3 `pivot_root` fails because unRAID's root is a ramdisk

After 7.2, containers failed one step later:
`error jailing process inside rootfs: pivot_root .: invalid argument`.
unRAID runs from RAM: `/proc/mounts` shows `rootfs / rootfs`.
`pivot_root(2)` refuses when the current root is on the rootfs
(initramfs) filesystem. Docker's documented switch for exactly this is
`DOCKER_RAMDISK`: the `dockerd` reference says "If set this disables
pivot_root" (the runtime then uses `MS_MOVE` instead; containerd's
`no_pivot` option is described as "required when running a container
in a RamDisk"). Fix: `export DOCKER_RAMDISK=true` in each
`start-dockerd.sh`. Plainly: slot containers jail with `MS_MOVE` +
chroot instead of `pivot_root`, which is Docker's supported setting
for a RAM-root host.

### 7.4 elogind deletes `/run/user/<uid>` at SSH logout

With daemons running and containers passing, slot 1's daemon became
unreachable after an SSH session as `agentdock1` ended. Evidence:
`/etc/pam.d/sshd` includes `pam_elogind.so`; elogind creates
`/run/user/<uid>` at login and removes it when the user's last session
closes. `/run/user` changed at the minute the session closed; slots 2
and 3 (never SSH'd into) were unaffected. The daemon process kept
running with its socket path deleted.

Fix: `XDG_RUNTIME_DIR` moved out of the elogind-managed tree to
`$HOME/run` on the pool (700, slot user). Docker's non-systemd
guidance likewise puts the runtime directory in a user-owned
directory. Socket paths everywhere (wrapper, tests, this document)
are therefore `unix:///mnt/app_data/agentdock/agentdockN/run/docker.sock`,
not `/run/user/<uid>/…`. Regression test passed: SSH in, run a
container, SSH out, SSH in again, daemon still answers.

### 7.5 A second daemon start deletes the running daemon's socket

The first version of the persistence script checked "is the daemon
up" with `docker info` run from root's environment through `runuser`.
That check answered wrong, the script started a second dockerd per
slot, the second one timed out on the containerd boltdb lock held by
the running containerd, exited — and removed the shared socket file
on exit, leaving the real daemons listening on deleted sockets.

Fix, in the installed script: check for a running `dockerd` **process**
for the slot user (`pgrep -u "$u" -x dockerd`), and when one is
running, touch nothing for that slot (no `chown -R` of the home or
runtime directory either — an earlier version of the script also did
a recursive chown of the whole home including `docker-data`, which
would get slower as data grows; removed). Idempotence test passed:
re-running the script logs "daemon already running" three times and
containers still run.

Operational lesson, for the runbook (section 13): never start a
second daemon for a slot whose daemon is already running. If a
slot's processes exist but its socket is missing, kill the slot's
processes (`pkill -u agentdockN`, as root) and start it once through
the script.

### 7.6 sshd only allowed root

First SSH tests with the slot keys were refused. The log said why, in
one line: `User agentdock1 … not allowed because not listed in
AllowUsers`. unRAID's generated sshd config had `AllowUsers root`.
Fix: the three slot users were added (`AllowUsers root agentdock1
agentdock2 agentdock3`) and sshd restarted (listener only). There is
no persistent `sshd_config` on the flash (`/boot/config/ssh/` holds
host keys, no config), so the array-start script re-applies the
`AllowUsers` line after every boot and restarts sshd if it had to
change it (section 6, step 4).

Also noted from the same config: global `AllowTcpForwarding no`,
with TCP forwarding allowed only for root (`Match Group root`).
Running commands needs no forwarding. The wrapper's `tunnel`
subcommand (hub-emu ports) will not work for slot users unless the
owner later allows forwarding for them; the QA flows run on the
server and do not need the tunnel.

### 7.7 `engine-boot` private `binfmt_misc` mount needs Linux 6.7+

`tools/engine-boot-test/boot.sh` failed at line 67 (`cannot mount a
private binfmt_misc (needs Linux 6.7 or newer)`, exit 90) on kernel
6.1.106.

Fix: host `binfmt_misc` registration on unRAID (`qemu-mips`, `F` flag,
interpreter copied from `/mnt/app_data/agentdock/bin/qemu-mips-static`
to RAM `/usr/local/bin/qemu-mips-static`), persisted in the array-start
script (section 6). `tools/engine-boot-test/boot.sh` keeps the private
`binfmt_misc` mount on Linux 6.7+ and falls back on older kernels to
verifying `chroot "$HUB" /bin/sh -c "exit 0"` against the host
`F`-flag registration.

Verified on kernel 6.1.106: mounting `/proc/sys/fs/binfmt_misc` does
not trigger `mount_too_revealing()` (`unshare -Urmpf --mount-proc true`
and container runs succeeded as `agentdock1`).

---

## 8. The fence: test evidence

Run from the Mac with slot 1's key (the agent's real point of view)
against a running system, after all fixes above. The production
daemon, its containers, and the proxy were not modified by any test;
one read-only `GET /version` was made to the proxy (section 8.3).

### 8.1 From the slot's Docker endpoint

| Test | Result |
|---|---|
| `docker info` | `name=rootless` in security options; slot's own data-root |
| `docker ps -a`, `images`, `volume ls`, `network ls` | only the slot's own objects; no production name appears |
| `docker -H unix:///var/run/docker.sock ps` from the slot shell | **permission denied** (slot user is not in the `docker` group) |
| `docker run --cap-add SYS_ADMIN --security-opt seccomp=unconfined` | runs; the capability is scoped to the container's user namespace |
| `docker run --privileged` | **runs** (differs from the design note, which expected refusal), but grants no host privilege — see 8.2 |

### 8.2 From inside a slot container

| Test | Result |
|---|---|
| `id`, `/proc/self/uid_map` | `uid=0(root)`; 0 maps to the slot UID on the host, rest to its subordinate range |
| Host-side identity of a container process | a `sleep` container's process shows as user `agentdock1` in host `ps` |
| Bind `/` as `/host`, then read `/host/boot/config` | **Permission denied** (700 root) |
| Read `/host/etc/shadow` | **Permission denied** |
| List `/host/var/lib/docker` (production data) | **Permission denied** |
| List another slot's home via `/host/mnt/app_data/agentdock/agentdock2` | **Permission denied** |
| Write `/host/boot/pwn` | **Permission denied** |
| Same protected reads in a `--privileged` container | **Permission denied** — privileged in rootless scope is not host privilege |
| Other slot from the slot shell: `ls` its home, `docker -H` its socket, read its `authorized_keys` | **Permission denied**, all three |
| Slot 1 key used to SSH as `agentdock2` | **Permission denied** |

### 8.3 The network residual (accepted by the owner)

A slot container's outbound traffic exits through RootlessKit's
user-mode stack as the slot user, so it can reach whatever an
unprivileged host process can, including unRAID's LAN address.
Verified: from inside a slot container, the unRAID WebGUI at
`192.168.0.5` answered, and `GET http://192.168.0.5:2375/version`
answered with the production engine's version. No other call was made
to the proxy by the tester.

The proxy's own configuration (read by the owner as root,
`docker inspect docker-socket-proxy`) is read-only for changes and
narrow in what it exposes:

- Writes closed: `POST=0`, `ALLOW_START=0`, `ALLOW_STOP=0`,
  `ALLOW_RESTARTS=0`, `EXEC=0`, `BUILD=0`, `IMAGES=0`, `VOLUMES=0`,
  `INFO=0`, `AUTH=0`.
- Reads open: `CONTAINERS=1`, `NETWORKS=1`, `EVENTS=1`, `VERSION=1`,
  `PING=1` — production containers and networks can be listed and
  inspected (inspect output can include environment variables), and
  production events watched. They cannot be changed through it.

Owner decision (2026-12-18): **accepted, left open.** Production
container visibility through the read-only proxy is not a concern;
no firewall rule was added. The stated alternative, if that ever
changes, is an iptables owner-match rule dropping `agentdockN`
traffic to unRAID's own addresses, added to the array-start script;
slot internet egress would stay open. Note also that this reach
predates the slots: any device on the LAN, including the Mac, can
reach `192.168.0.5:2375` today; closing it for slot users only would
not close the LAN path.

### 8.4 What was not tested

- **Reboot persistence** (design test 11): not run, owner decision.
  The array-start script's start path and idempotence are proven on a
  running system (it started all three daemons after a `pkill`, and
  a second run changed nothing). Users, `subuid` lines, `AllowUsers`,
  the nfsd unmount, and daemon start after a real reboot are
  **unverified**.
- Fill-the-slot and CPU/RAM production-impact tests (design tests 9,
  10): not run. The disk half is bounded by the 20 GiB qgroup
  (section 9) instead of an empirical fill test. There is no
  CPU/RAM cap (section 4), so a slot competes with production for
  CPU like any host process; that was accepted by not asking for a
  cgroup limit, and no number is claimed for it.

---

## 9. Disk limits and cleanup

### 9.1 Per-slot hard cap: btrfs quotas, 20 GiB

Owner decisions: enable quotas; cap **20 GiB per slot**.

What was done, as root, once:

1. `btrfs quota enable /mnt/app_data` (quotas were off; enabling is a
   filesystem-wide change on the pool that also holds production
   appdata. A kernel rescan runs after enabling; `qgroup show`
   warns "rescan is running, qgroup data may be incorrect" until it
   finishes).
2. Each slot home was converted from a plain directory to a **btrfs
   subvolume** (daemon stopped, directory renamed, `btrfs subvolume
   create`, contents copied with ownership preserved, runtime dir
   recreated). The rename backups (`agentdockN.dir`) were removed
   after all three slots passed a container test — verified gone.
3. `btrfs qgroup limit 20G <slot home>` per slot.

Verified afterwards:

```
Qgroupid    Referenced    Exclusive  Max referenced   Path
0/256          4.76MiB    324.00KiB        20.00GiB    agentdock/agentdock1
0/257          4.75MiB    256.00KiB        20.00GiB    agentdock/agentdock2
0/258          4.73MiB    256.00KiB        20.00GiB    agentdock/agentdock3
```

The cap covers everything under the slot home: daemon data-root,
worktrees, caches, tools. Docker itself has no per-daemon disk
quota; the qgroup is the cap. When a slot hits it, that slot's
writes fail (pulls, builds, volume writes) and other pool users are
unaffected up to their own usage.

Usage on slot 1 after all flow trials in section 11 (measured, not
a limit): `docker-data` 4.6 GiB of the 20 GiB (images 1.555 GB, one
2.904 GB build volume), `work` 467 MB, `kbuild6` 648 MB, `tools`
708 MB.

### 9.2 Cleanup

- Normal end of a task: `tools/agentdock.sh clean` for that slot
  (`docker system prune -af --volumes` through its own socket), then
  remove or re-sync that task's worktree copy. Verified on slot 1:
  prune removed only slot 1's image; the slot re-pulled and ran
  again. A slot prune can never touch production or another slot —
  separate daemons.
- Slot in a bad state: as root, `pkill -u agentdockN`, then run the
  array-start script (starts an empty-state daemon against the
  existing home). To wipe a slot fully, also remove its data under
  the home (the daemon recreates what it needs on next start).
- Retiring a slot: remove its `authorized_keys` (or the key line),
  `pkill -u agentdockN`, `btrfs subvolume delete` its home, and
  remove the user, its `subuid`/`subgid` lines, and its entry in
  the array-start script's slot list. One key revoked, one slot
  gone; other slots and production untouched.
- No nightly prune is configured. If one is ever added, it must name
  the slot socket explicitly and run as the slot user; never against
  any other context.

---

## 10. The Mac side: `tools/agentdock.sh`

New file in this repo (on branch `feat/agentdock-wrapper`). It is
the one command surface from the Mac. Shape 1 of the design: scripts
run **on unRAID** as the slot user, Docker over the slot's local
socket. (A Mac-side Docker context to the slot socket also works for
inspection — `ps`, `logs`, `build` of a sent context — but the repo's
scripts bind-mount host paths and run host tools, so they must run
where the daemon and files are. `DOCKER_HOST` from the Mac does not
make the flows work.)

### Usage

```
AGENTDOCK_SLOT=1 tools/agentdock.sh sync
AGENTDOCK_SLOT=1 tools/agentdock.sh commit
AGENTDOCK_SLOT=1 tools/agentdock.sh run -- tools/hub-emu/run.sh
AGENTDOCK_SLOT=1 tools/agentdock.sh pull build/kernel6-sprint1/out
AGENTDOCK_SLOT=1 tools/agentdock.sh df
AGENTDOCK_SLOT=1 tools/agentdock.sh clean
AGENTDOCK_SLOT=1 tools/agentdock.sh tunnel
```

Environment: `AGENTDOCK_SLOT` (default 1), `AGENTDOCK_HOST` (default
`unraid.local`; the server is 192.168.0.5), `AGENTDOCK_KEY` (default
`~/.ssh/agentdockN_ed25519`).

### Subcommands

| Command | What it does |
|---|---|
| `sync` | `rsync -a --delete` the current directory to `$HOME/work/<dirname>/` on the slot, excluding `.git` (a worktree's `.git` file names an absolute Mac path), `node_modules`, `build/zig-cache`. Also syncs flow inputs when present locally (below). |
| `commit` | Creates/updates a bare repo at `$HOME/git/<dirname>.git` on the slot and pushes the current branch HEAD there, pointing the bare HEAD at the pushed branch, so `git archive`-based flows (rebuild proof) have a commit to read. Uses the slot key for git's SSH. |
| `run -- <command>` | SSH to the slot, `cd` to the synced worktree, export the slot environment (below), run the command. Scripts run unchanged; this replaces "run it locally under Colima". |
| `pull <path>` | rsync a path from the slot worktree back to the same path locally (build outputs). |
| `df` | Pool free space on unRAID plus `docker system df` for the slot. |
| `clean` | `docker system prune -af --volumes` through the slot's socket. Slot only, by construction. |
| `tunnel` | SSH local forwards 8788/8789 (hub-emu) from the Mac. **Blocked today** by `AllowTcpForwarding no` for slot users (7.6); the QA flows do not need it. |

Remote environment exported by `run`:
`DOCKER_HOST=unix:///mnt/app_data/agentdock/agentdockN/run/docker.sock`,
`HOME` (slot home), `PATH` (`~/tools/shims:~/tools/bun-bin:~/tools/node/bin:~/tools/zig:…`),
`OFFICIAL_ZIG=~/tools/zig/zig`, and flow inputs defaulting into the
slot home: `DL=~/kbuild6`, `BACKUP=~/backup`, `HUB1_BACKUP=~/hub1-backup`,
`STOCK_ROOTFS_DIR=~/rootfs-pristine`, `HUBVM_CACHE=~/hubvm-cache`.
Each can be overridden from the Mac environment.

### Flow inputs handled by `sync`

- `re/rootfs-pristine` (git-ignored firmware): taken from inside the
  repo if present, else from `../re/rootfs-pristine` beside the
  worktree (the workspace layout engine-boot itself also checks), to
  `$HOME/rootfs-pristine/`.
- `~/kbuild6` on the Mac → `$HOME/kbuild6/` on the slot (the kernel
  flow's download cache; rsync'd with a trailing slash so the contents
  land directly).

Not handled by `sync`, staged once by hand for the trials: the flash
backups (`hub2-flash-backup-2026-12-05` → `~/backup/`,
`hub1-flash-backup-2026-12-07` → `~/hub1-backup/`, contents at the top
of each), and `build/output/busybox` (a git-ignored build artifact,
copied from another worktree's `build/output/` into this one before
syncing). A worktree that already contains these needs nothing extra.

Ownership on arrival needs no fixing: the sync runs as the slot user,
so files land owned by it. Files a container creates in a bind-mounted
worktree appear on the host as the slot user (container root) or as
subordinate-range UIDs; read results out as the slot user or with
`docker cp` if a file is not readable, per the design note.

### Wrapper defects found and fixed during the trials

Recorded so they are not reintroduced:

- `run` must not `exec` the remote command (that discarded every
  command after the first in a compound command), and the slot
  environment must be `export`ed, not used as a prefix on the first
  command only (a prefix applies to one command; docker then fell
  back to `/var/run/docker.sock` and zig/node were "not found").
- `commit` must pin git's SSH to the slot key (`GIT_SSH_COMMAND`);
  otherwise git offers every key in `~/.ssh` and the server drops it
  with "too many authentication failures". It must also point the
  bare repo's HEAD at the pushed branch, or clones check out an
  empty default branch.
- rsync of input directories needs trailing slashes on both sides;
  without them the first sync nested `kbuild6/kbuild6`,
  `backup/hub2-flash-backup-…`, and `rootfs-pristine/rootfs-pristine`,
  and the flows then could not find their inputs.

---

## 11. Repo flow trials (slot 1, 2026-12-18)

Tried in the owner's order, one at a time on slot 1, through the
wrapper, from a checkout of `origin/next` (326f60e), with `engine-boot`
re-run after adding the host `binfmt_misc` fallback in
`tools/engine-boot-test/boot.sh`. "Unchanged" means no repo script was
edited; environment-only additions on the slot are noted. All flows
except `engine-boot` ran unchanged; `engine-boot` required the host
`binfmt_misc` fallback in `tools/engine-boot-test/boot.sh` (and a
comment update in `tools/engine-boot-test/run.sh`).

| Flow | Command (via wrapper `run`) | Result |
|---|---|---|
| Kernel 6 build | `build/kernel6-sprint1/docker.sh build.sh all` | **Works unchanged.** Image `harmony-k6s1b:2` (647 MB) built in the slot (Ubuntu 24.04, gcc-13-mips, qemu-system-mips). All kernel images and module tarballs produced; the script's fit reports printed as on the Mac (for example "harmony-hub-k6s2.uImage: 1930351 bytes … DOES NOT FIT mtd1 alone: two-slot image, no fallback", loaders "FITS ONE SLOT (mtd1)"). Native x86_64, no emulation for the build itself. Inputs: payload staged by the script itself; `~/kbuild6`, flash backups, `build/output/busybox` staged per section 10. |
| Kernel QEMU gates | `build/kernel6-sprint1/docker.sh qemu/qemu_test.sh all` | **Works unchanged.** All gates passed; the captured output is a run of `RESULT … OK` lines (root/data/cache mounts, file counts with 0 read errors, md5 checks, `partitions_unchanged=YES`), including the data-migration boots (`only_data_changed=OK`, `persisted=OK`). Long-running: QEMU MIPS under TCG on the 3700X is the slow half of this flow. |
| Reproducible build proof | `tools/ci/rebuild_in_docker.sh` (from a slot-side clone made by wrapper `commit`) | **Works unchanged.** `verify_pins` and `rebuild_check` passed: "rebuild_check: every shipped binary is what its source builds", one `skipped` line for `payload/modules/usb-net/*.ko` (kernel tree not in the repo, same as elsewhere). Downloads (Zig, Bootlin, Bun) happen inside the container over the slot's user-mode network and were cached under `build/toolchains/ci-cache` on the slot. |
| hub-emu bring-up | `sh tools/hub-emu/run.sh` | **Works unchanged.** Seed written (needs Node and Bun on the host: section 5.2), MIPS binaries cross-compiled with the slot's Zig, image built, container started, "waiting for the real backend — up." The doubted flag `--security-opt apparmor=unconfined` was **accepted** by the rootless daemon (AppArmor is unsupported rootless; the daemon does not reject the option on this version). Published ports 8788/8789 bound on the server loopback through RootlessKit. |
| hub-emu QA | `node tools/hub-emu/qa.mjs` | **Works unchanged. 187 passed, 0 failed.** Runs on the server against `127.0.0.1:8788/8789`; hard-coded container name `hub-emu` is correct per-slot (own daemon). The emulator container was removed after the run (`docker rm -f hub-emu`), per the one-hub-at-a-time rule. |
| Engine boot | `sh tools/engine-boot-test/run.sh` (base, `--webui`, `--mode2`) | **Works with host `binfmt_misc` fallback in `boot.sh`.** Initially failed at line 67 (`cannot mount a private binfmt_misc (needs Linux 6.7 or newer)`, exit 90) on kernel 6.1.106. With host `qemu-mips` (`F` flag) registered and the fallback in `tools/engine-boot-test/boot.sh`: base passed (`ready=1 after 27s`, loaded `codexactivity` and `codexmqtt`); `--webui` passed (`ready=1 after 27s`, all `PASS` checks for `activity-state`, `activity-run`, `ir-send`, `state poll x20`, Bluetooth pairing, in-flight `outcome unknown`, and fallback rate-limiting); `--mode2` passed (`ready=1 after 27s`, mode 2 -> 3 with `preferences.mode2.bak` preserved, Context/Settings/CapabilityList seeded, 1 restart, second boot clean). `systempaths=unconfined`, `apparmor=unconfined`, `seccomp=unconfined`, `unshare`, `veth`, and nested `mount -t proc` all worked on the rootless slot. |
| Denon supervisor | `sh tools/denon/supervisor_test.sh` | **Works unchanged.** Test service built host-side with the pinned Zig (wrapper exports `OFFICIAL_ZIG`; the script's macOS default path falls back to `command -v zig` as designed). Final line: `supervisor E2E: OK`. |
| Roku supervisor | `sh tools/roku/supervisor_test.sh` | **Works unchanged.** `supervisor E2E: OK`. |
| HTTP plugin jail | `sh tools/http-devices-test/qemu_test.sh` | **Works (one environment addition, no script edit).** First attempt stopped in `projection_test.sh` with `cc: command not found` — a host tool gap, fixed by the `zig cc` shim (section 5.2). After that: projection test, jail worker, compat ingress, fault suites all OK (`production jail worker: OK`, `compat ingress … : OK`). The doubted options `--cap-add NET_ADMIN --cap-add SYS_ADMIN --security-opt apparmor=unconfined --security-opt seccomp=unconfined` were accepted, and the in-container network namespace + veth work functioned inside the rootless container's namespaces. |

Not tried (not in the owner's trial list): `tools/hub-vm/build-kernel.sh`
(bind-mounts the script folder at the same absolute path — the slot
worktree layout does not reproduce Mac paths, so expect it to need the
path handling the design noted), `web-gateway/scripts/test-in-docker.sh`
(plain `docker run`, expected to work), the Wii jail in the
`wt-wii-plugin` worktree, and the HA integration helper in
`ha-melodious`. No claim is made for these.

Timing note: no flow was timed against Colima. Downloads and apt
installs go through slirp user-mode networking and are visibly slower
than a bridged daemon; CPU-bound work (kernel build, Zig compiles)
uses the host's 16 threads directly. Any speed claim beyond that
would be invented, so none is made.

---

## 12. Open items (owner decisions, not agent work)

1. **Reboot proof not run.** The owner declined a reboot. A live
   idempotence run of the updated array-start script passed (logging
   `agentdock1–3 daemon already running`), while real reboot
   persistence for users, `subuid`, `AllowUsers`, the `nfsd` unmount,
   host `binfmt_misc` registration, and daemon start remains
   **unverified** until the next reboot. After any future reboot (for
   any reason), check once without touching a terminal first: slot
   daemons answer (`agentdock.sh df`), a container runs per slot,
   `cat /proc/sys/fs/binfmt_misc/qemu-mips` is enabled with `F`, and
   the fence spot-checks in section 8 still pass. If the slot users or
   daemons are missing after reboot, the array-start script is what
   failed, not the design; `grep agentdock /var/log/syslog` is the
   first look. Note: until an array-stop script exists, stopping slot
   daemons with `pkill -u agentdockN` before a reboot avoids
   `/mnt/app_data` waiting on unmount.
2. **TCP forwarding for slot users** is off (`AllowTcpForwarding no`);
   `agentdock.sh tunnel` and any `ssh -L` use need an owner decision
   to allow forwarding for the `agentdockN` users.
3. **NFS**: if NFS service is ever enabled on unRAID again, rootless
   containers break (section 7.2). The array-start script would
   unmount the nfsd mounts at array start and NFS would not work;
   that conflict needs an owner decision at that time, not a silent
   script change.

---

## 13. Runbook

Agent-side (from the Mac, slot key only):

- Am I on the right daemon? `AGENTDOCK_SLOT=N tools/agentdock.sh run -- 'docker info'`
  must show `name=rootless` and that slot's data-root. Anything else:
  stop.
- Space: `tools/agentdock.sh df`. Full slot: `tools/agentdock.sh clean`,
  then tell the owner.
- Containers from a finished task: `clean`, and remove the task's
  `~/work/<tree>` copy on the slot (`run -- 'rm -rf $HOME/work/<tree>'`).

Owner-side (root on unRAID):

- Slot daemon down, processes gone: `bash /boot/config/plugins/user.scripts/scripts/agentdock_slots/script`
  (starts any slot whose daemon is not running; logs to syslog as
  `agentdock`).
- Slot processes exist but socket missing or daemon wedged:
  `pkill -u agentdockN`, wait, then run the script above. Never
  start a second daemon for a slot (7.5).
- Why did a slot fail to start: `tail ~/dockerd.log` in that slot's
  home (for example `/mnt/app_data/agentdock/agentdock1/dockerd.log`),
  and `grep agentdock /var/log/syslog`.
- Check caps: `btrfs qgroup show -re /mnt/app_data`.
- Stop one slot: `pkill -u agentdockN`. Stop all slots: same for
  1–3. Production is never involved.
- Add a slot: pick the next free UID and a non-overlapping subuid
  range, add the user and directories as in section 6 step 5
  (mirror an existing slot's `start-dockerd.sh` and `daemon.json`
  with the new paths), add the row to the script's slot list and
  to sshd `AllowUsers`, install its `authorized_keys`, add a 20 GiB
  subvolume, start it, and run the section 8 tests for it.

Symptoms seen during the build, for fast diagnosis:

| Symptom | Cause | Section |
|---|---|---|
| `slirp4netns failed` at daemon start | slirp sandbox on this kernel | 7.1 |
| container: `error mounting "proc"` | `nfsd` mounts present, or daemon started before they were unmounted | 7.2 |
| container: `pivot_root .: invalid argument` | `DOCKER_RAMDISK` missing on a RAM-root host | 7.3 |
| daemon unreachable after an SSH logout, socket gone, processes alive | runtime dir under elogind's `/run/user/<uid>` | 7.4 |
| daemon unreachable, processes alive, socket deleted | a second daemon was started over a running one | 7.5 |
| SSH as slot user refused before password/key check | user not in sshd `AllowUsers` | 7.6 |

---

## 14. What did not change

- The production Docker daemon, its `daemon.json`, containers,
  networks, and volumes. No slot daemon joins a production network
  or publishes on a production address (published ports bind through
  RootlessKit on the server's loopback as the slot user).
- The owner's socket proxy (`docker-socket-proxy`, 2375).
- Repo changes: `tools/agentdock.sh`, `docs/AGENT_DOCKER_SLOTS.md`, and
  the host-`binfmt_misc` fallback in `tools/engine-boot-test/boot.sh`
  (plus a comment update in `tools/engine-boot-test/run.sh`). All
  other flow scripts, Dockerfiles, and QA scripts remain unchanged.
- Colima on the Mac: not touched by this setup. Whether it stays as
  a fallback is the owner's call.

---

## 15. Sources

Design and repo evidence tags are in `REVIEW_REMOTE_DOCKER_FOR_AGENTS.md`
(workspace root). External sources relied on during the build:

- Docker Docs, "Rootless mode" and rootless troubleshooting:
  UID/GID mapping, `dockerd-rootless.sh` without systemd, cgroup
  limits requiring systemd, storage drivers, AppArmor unsupported.
- Docker `dockerd` CLI reference: `DOCKER_RAMDISK` — "If set this
  disables pivot_root"; containerd `no_pivot` ("required when
  running a container in a RamDisk", issue discussion in
  moby/moby#44911, same `rootfs` root).
- Kernel `mount_too_revealing()` behaviour: opencontainers/runc#2639
  (maintainer explanation and the masked-`/proc` listing), Kinvolk,
  "Towards unprivileged container builds" (2018), and the 2026 LKML
  patch series "proc: subset=pid: Relax check of mount visibility"
  (not in kernel 6.1).
- Flatpak issue #538: "Can't mount proc on /newroot/proc: Operation
  not permitted if /proc/fs/nfsd is mounted", fixed there by
  unmounting `nfsd`.
- unRAID forum topic 152340 (rootless Podman/Docker request): same
  `error mounting "proc"` with Docker user namespaces on unRAID,
  unsolved there; its Podman report is unverified and was not relied
  on (a rootless Podman container faces the same kernel check).
- pivot_root(2) man page: `EINVAL` when the current root is on the
  rootfs (initial ramfs) filesystem.
