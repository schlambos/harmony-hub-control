<#
.SYNOPSIS
  Install or upgrade Harmony Hub Control on a rooted Harmony Hub over SSH.
.DESCRIPTION
  Default mode is upgrade and preserves existing configuration.
  -CleanInstall is an explicit clean install that regenerates configuration.
  -PreflightOnly performs volatile staging only under private
  /var/volatile/codex-install-*: it verifies nonsensitive MD5 hashes,
  compares them with the hub's current files, checks RAM for rollback
  copies, and prints inventory plus a terminal verdict (ALLOWED or
  BLOCKED_*). It performs no persistent writes, pruning, handoff, installs,
  restarts, or other service actions.

  Normal install stages every candidate in that private 0700 volatile tree
  and verifies BusyBox md5sum before any persistent mutation. The hub's
  BusyBox has no mktemp, stat, df, or sync. Free flash is measured by
  payload/helpers/codex_flash_free, run from the RAM staging tree and never
  installed; the preflight blocks (BLOCKED_CAPACITY) before writing anything
  when the changed files won't fit on the hub's compressing jffs2.
  Changed files normally install as a two-phase commit: each is first written
  and verified beside its destination as <dest>.codex-new (if flash fills up
  anyway, every copy is removed and nothing live changed), then renamed into
  place, codex_webui last. When that peak does not fit the free flash, the
  install switches to a sequential low-flash plan (#411): one file at a time
  (write, verify, rename), the handoff backup in RAM during the install,
  older backup generations pruned to the newest when still short, and a
  file whose new copy alone does not fit freed first (its verified RAM
  rollback copy already exists). Unchanged files are left alone. Originals are
  copied into RAM first so any later failure restores them with their
  observed modes. The dropbearmulti harmony-hub-root leaves (either build of
  our Dropbear) is hard-linked instead of copied.
.PARAMETER PreflightOnly
  Volatile preflight only: stage/verify/compare/report under
  /var/volatile/codex-install-*. No persistent writes, pruning, handoff,
  installs, restarts, or other service actions.
.PARAMETER CleanInstall
  Explicit clean install: regenerate configuration candidates. Omit for the
  default upgrade, which preserves existing configuration unless a candidate
  explicitly replaces it.
.PARAMETER RemoveRootToolLeftovers
  Accepted for compatibility; no longer needed. Dead legacy data is removed
  automatically before the capacity check.
.PARAMETER SkipFlashCheck
  Install even when the measured free flash looks too small; the install
  still stops with no live changes if flash fills up.
.PARAMETER MqttPassword
  MQTT password (never printed in preflight or logs).
.PARAMETER TurnOff
  EXPERIMENTAL (not yet validated on live hardware): turn Melodious off via
  /etc/melodious-off and restart the hub so Logitech's cloud and the Harmony
  app can manage it again. Keeps Melodious's files, configs, and root SSH
  intact; supports -PreflightOnly.
.PARAMETER TurnOn
  EXPERIMENTAL (not yet validated on live hardware): turn Melodious back on by
  removing /etc/melodious-off and restarting the hub, restoring the cloud
  blocker and saved settings; supports -PreflightOnly.
.PARAMETER IUnderstandExperimental
  With -TurnOff/-TurnOn, acknowledge the EXPERIMENTAL warning that turning
  Melodious off/on has not been validated on live hardware; required for
  -NoPrompt (scripted) runs.
.PARAMETER Force
  With -TurnOff, bypass preflight refusals for duplicate remotes, missing Wi-Fi
  config, or a local-account hub.
.PARAMETER SkipCloudSuppression
  Do not replace netservicestarter.lua (with -CleanInstall, also write the
  cloud blocker as off). This does not undo an existing install; use -TurnOff
  for that.
.PARAMETER SshKeyOnly
  'on' starts the hub's SSH server for key logins only (Dropbear -s -g, root
  included), kept in /data/codex/ssh_key_only.conf across reboots and updates;
  'off' allows password logins again. Omitted: unchanged (password logins
  allowed on a new install). With 'on', a lost key leaves only the root tool to
  get back in. See docs/SECURITY.md.
.PARAMETER MultiRemote
  Let the hub keep several remotes without a screen of the same model (they
  share one button setup); 'off' restores the stock one-remote-per-model rule;
  'force-off' does that without asking the radio first (for a radio that stopped
  answering). Omitted: unchanged. See docs/MULTI_REMOTE.md.
.PARAMETER TwoScreen
  Let the hub keep and serve two remotes with a screen at once (experimental).
  'once' runs it for the next boot only; 'serial' / 'serial-once' use the
  fallback mode that serves one remote's message at a time; 'off' (or
  'force-off', which is the same here: nothing is asked of the radio) restores
  the stock hal. Omitted: unchanged. See docs/TWO_SCREEN_REMOTES.md.
.PARAMETER NtpServer
  Custom NTP servers the hub sets its clock from, instead of the default public
  ones: up to 3 host names or IPv4 addresses, comma separated (e.g.
  ntp.example.com). When set, only these are asked. "" goes back to the
  defaults. Omitted: unchanged.
#>
param(
    [Alias("Host")]
    [string]$HubHost,
    [string]$KeyPath,
    [int]$Port = 22,
    [string]$SshUser = "root",
    [string]$HubId,
    # -DropbearMulti <path>: local dropbearmulti file (the offline fallback);
    # omitted fetches the pinned build from this release, in memory only.
    [string]$DropbearMulti = "",
    # -DropbearRelease <tag>: release to fetch Dropbear from, e.g. v2.6.0;
    # omitted uses this hub zip's version, then the newest release.
    [string]$DropbearRelease = "",
    [string]$MqttBroker = "",
    [int]$MqttPort = 1883,
    [string]$MqttUser = "",
    [string]$MqttPassword = "",
    [string]$MqttBaseTopic = "harmony/hub",
    [string]$MqttDiscoveryPrefix = "homeassistant",
    [string]$MqttClientId = "harmony-local-mqtt",
    [switch]$MqttDisabled,
    [switch]$SkipCloudSuppression,
    [switch]$NoApplyCloudRestart,
    [switch]$NoPrompt,
    # -PreflightOnly: volatile stage/verify/compare/report only under /var/volatile/codex-install-*; no persistent mutation or service actions
    [switch]$PreflightOnly,
    # -CleanInstall: explicit clean install regenerating configuration; default without this switch is upgrade preserving existing configuration
    [switch]$CleanInstall,
    # -RemoveRootToolLeftovers: accepted for compatibility; dead legacy data is removed automatically
    [switch]$RemoveRootToolLeftovers,
    # -SkipFlashCheck: install even when the measured free flash looks too small; phase 1 still stops safely if flash fills up
    [switch]$SkipFlashCheck,
    # -SshKeyOnly on|off: key logins only for SSH (Dropbear -s -g), kept in /data/codex/ssh_key_only.conf; off allows password logins again; omitted leaves it unchanged (docs/SECURITY.md)
    [ValidateSet("on", "off")]
    [string]$SshKeyOnly,
    # -MultiRemote on|off|force-off: let the hub keep several remotes without a screen of the same model (they share one button setup); off restores the stock rule; force-off does that without asking the radio first (for a radio that stopped answering); omitted leaves it unchanged (docs/MULTI_REMOTE.md)
    [ValidateSet("on", "off", "force-off")]
    [string]$MultiRemote,
    # -TwoScreen on|once|serial|serial-once|off|force-off: let the hub keep and serve two remotes with a screen at once (experimental); once runs it for the next boot only; serial / serial-once use the fallback mode; off / force-off restores the stock hal; omitted leaves it unchanged (docs/TWO_SCREEN_REMOTES.md)
    [ValidateSet("on", "once", "serial", "serial-once", "off", "force-off")]
    [string]$TwoScreen,
    # -NtpServer <host[,host]>: custom NTP servers the hub sets its clock from instead of the default public ones (up to 3); when set only these are asked; "" goes back to the defaults; omitted leaves it unchanged
    [string]$NtpServer,
    # -TurnOff: turn Melodious off via /etc/melodious-off and give the hub back to Logitech's cloud
    [switch]$TurnOff,
    # -TurnOn: remove /etc/melodious-off and turn Melodious back on
    [switch]$TurnOn,
    # -Force: with -TurnOff, bypass preflight refusals for duplicate remotes, missing Wi-Fi config, or a local-account hub
    [switch]$Force,
    # -IUnderstandExperimental: acknowledge the EXPERIMENTAL -TurnOff/-TurnOn warning; required for -NoPrompt (scripted) runs
    [switch]$IUnderstandExperimental
)

$ErrorActionPreference = "Stop"

$StagePrefix = "/var/volatile/codex-install-"
# #453: a 32 MB hub cannot hold the staged candidates and the rollback copies
# in RAM, and it stalls when /var/volatile fills. /cache is the stock mtd5
# jffs2 partition (the hub's own crash logs live there and Melodious already
# writes /cache/bin); it is not the install's /data flash budget.
$CachePath = "/cache"
$CacheStagePrefix = "/cache/codex-install-"
# #460: stock's software update writes into /cache too. A firmware download
# starts with clearCache (it deletes everything in /cache) and then writes
# /cache/tempOta, /cache/tempOta<version>.zip and, at install time,
# /cache/ota-update.zip. Staging over one of those would delete a download in
# progress, and a download starting would delete the staging tree. An OTA
# artifact already there means /cache is not ours to use. Stock clears /cache
# before it downloads, so the free space to leave is not a firmware image;
# keep $CacheMinFreeBytes spare for its crash logs and normal writes.
# /cache/factoryreset stays on the list: stock hal creates it on
# sys.factoryreset "1"/"all", and the initramfs erases mtd:data and mtd:cache
# at the next boot while it is there. The trailing ':' pins the exit to 0 when
# nothing is found; the leading test keeps a missing /cache a genuine non-zero.
# Same probe string as install_webui.py.
$CacheOtaProbe = '[ -d /cache ] && [ -x /cache ] || exit 1; for p in /cache/tempOta /cache/tempOta*.zip /cache/ota-update.zip /cache/ota-update-complete.zip /cache/factoryreset; do [ -e "$p" ] && echo "ota=$p"; done; :'
# Linux 6.18 / Layout R (mtd5 named "store", no "cache" MTD) has no dedicated /cache flash
# partition. Same probe string as install_webui.py.
$CacheMtdProbe = 'if [ -r /proc/mtd ] && grep -q ''"store"'' /proc/mtd 2>/dev/null && ! grep -q ''"cache"'' /proc/mtd 2>/dev/null; then echo layout_r; fi'
$CacheMinFreeBytes = 1024 * 1024
# A /cache stage costs no RAM, but the install itself still needs this much
# usable RAM (shells, cp, mv, md5sum, the engine resident): same floor as
# install_webui.py and the desktop updater (rc4 hub-VM gate).
$CacheStageRamFloorBytes = 1024 * 1024
$HandoffRoot = "/data/codex-backups"
$HandoffBudgetBytes = 256 * 1024
$HandoffKeep = 3
$WebuiDest = "/data/codex/bin/codex_webui"
$NewSuffix = ".codex-new"
$RestoreSuffix = ".codex-rb"
# RAM that must stay free after staging and rollback copies (tmpfs is RAM).
$RamMarginBytes = 4 * 1048576

# Free-space probe, run from the RAM staging tree only.
$FlashHelperName = "codex_flash_free"
$FlashPath = "/data"
# jffs2 stores a file as zlib-compressed nodes of at most one 4 KiB page, each
# with a 68-byte header; its directory entry adds 40 bytes plus the name.
$Jffs2Page = 4096
$Jffs2NodeHeader = 68
$Jffs2DirentHeader = 40
# Flash kept spare on top of the estimate (#452), as install_webui.py. The
# free figure the hub reports counts space jffs2 will not give to a write:
# once fewer than its reserved erase blocks are free, a write is refused as
# soon as the dirty space left to reclaim drops under one erase block plus
# 1% of the partition (117,964 bytes on the hub's 5 MiB /data with 64 KiB
# blocks). Measured on a real hub: with 106,496 bytes still reported free
# not even a 2-byte file could be written, and codexactivity.lua (139,568
# estimated, about 145,000 real) needed 262,144 reported free to be written
# beside itself. So keep 128 KiB the hub reports but cannot write, plus 10%
# for the estimate itself (codex_webui took 954,368 bytes against 884,364
# estimated).
$FlashMarginBytes = 128 * 1024
$FlashMarginPercent = 10
# Free flash reads low for a few seconds after files are removed (erase
# blocks waiting to be erased are not counted yet). Before a step gives up
# on writing the new copy beside the old one, it re-reads up to this many
# times, this far apart, while the figure is still rising.
$FlashSettleReads = 3
$FlashSettleSeconds = 2
$NoSpaceText = "No space left on device"
# A rollback restore that runs out of flash removes the new copy first and
# tries again this many times (a pause for the erase blocks in between).
$RestoreAttempts = 3

# What harmony-hub-root leaves behind. Its dropbearmulti is our Dropbear
# ($DropbearBuilds), and its staging folders hold about 0.5 MB of base64
# chunks each.
$DropbearDest = "/data/codex/bin/dropbearmulti"
$RootToolDropbear = "/data/rootssh/bin/dropbearmulti"
$RootToolStagePattern = '^/data/codexssh_[A-Za-z0-9_]+_stage$'
# Known builds of Dropbear, by MD5: their version. Same as DROPBEAR_BUILDS in
# install_webui.py: builds of one version load the same image, so either
# counts as the installed Dropbear and the root tool's copy is reused
# whichever it is (2025.89 .pdr-stripped, as built and as tools/hub-root
# ships it, and with only a plain strip, as older releases and
# harmony-hub-root ship it). A new Dropbear release gets its own version, so
# it still replaces the old one.
$DropbearBuilds = @{
    "3733327fd04bca282dbf06f33da0bf6c" = "2025.89"  # plain strip (older), 577296 bytes
    "ceabc15471be6f67f1e13fccd20a9508" = "2025.89"  # .pdr stripped (current), 535652 bytes
}
# Same pin as dropbear_source.py and build/pins/dropbearmulti. Dropbear is no
# longer inside the hub zip (antivirus products quarantine it there): it is
# fetched from the release when the hub needs it, kept in memory, and checked
# against this SHA-256. Nothing is written to this computer's disk.
$DropbearSha256 = "3403183654a48993dcf66d7180954c88664b7044747276b617640aebe7a43ff2"
$DropbearSize = 535652
# Bytes it takes on the hub as dropbearmulti.codex-new (same pin as Python).
$DropbearFlashBytes = 317624
$DropbearPinMd5 = "ceabc15471be6f67f1e13fccd20a9508"
$DropbearRepoId = 1313194597
$DropbearRepoNames = @("schlambos/harmony-hub-control", "schlambos/Melodious")
$DropbearDownloadFailed = "Couldn't download the Dropbear SSH server from the Melodious release. Check this computer's internet connection, then try again. You can also choose a local dropbearmulti file."
$DropbearChecksumMismatch = "The Dropbear SSH server that was downloaded is not the build Melodious ships (SHA-256 mismatch). Nothing was used. Download Melodious again, or choose a local dropbearmulti file."
$DropbearMissingAsset = "The Melodious release has no Dropbear SSH server to download. Download Melodious again, or choose a local dropbearmulti file."
$script:CandidateDropbearBytes = $null

function Test-DropbearUrl([string]$Url) {
    try { $u = [Uri]$Url } catch { throw $DropbearDownloadFailed }
    if ($u.Scheme -cne "https" -or $u.Port -ne 443 -or $u.UserInfo) { throw $DropbearDownloadFailed }
    $hostName = $u.Host.ToLowerInvariant()
    $path = $u.AbsolutePath.ToLowerInvariant()
    if ($hostName -eq "github.com") {
        $ok = $false
        foreach ($name in $DropbearRepoNames) { if ($path.StartsWith("/$($name.ToLowerInvariant())/")) { $ok = $true } }
        if (-not $ok) { throw $DropbearDownloadFailed }
    } elseif ($hostName -eq "api.github.com") {
        $ok = $path.StartsWith("/repositories/$DropbearRepoId/")
        foreach ($name in $DropbearRepoNames) { if ($path.StartsWith("/repos/$($name.ToLowerInvariant())/")) { $ok = $true } }
        if (-not $ok) { throw $DropbearDownloadFailed }
    } elseif (@("objects.githubusercontent.com", "raw.githubusercontent.com") -notcontains $hostName) {
        throw $DropbearDownloadFailed
    }
    return $Url
}

function Find-DropbearAssetUrl([string]$Tag) {
    # GitHub requires TLS 1.2; Windows PowerShell 5.1 defaults lower.
    try { [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12 } catch {}
    $base = "https://api.github.com/repositories/$DropbearRepoId/releases"
    $url = if ($Tag) { "$base/tags/$([Uri]::EscapeDataString($Tag))" } else { "$base?per_page=20" }
    try {
        $answer = Invoke-RestMethod -Uri $url -Headers @{ "User-Agent" = "Melodious"; "Accept" = "application/vnd.github+json" } -TimeoutSec 30
    } catch {
        throw "$DropbearDownloadFailed ($($_.Exception.Message))"
    }
    $releases = if ($answer -is [System.Array]) { $answer } else { @($answer) }
    foreach ($release in $releases) {
        foreach ($asset in @($release.assets)) {
            if ($asset -and $asset.name -ceq "dropbearmulti") {
                return (Test-DropbearUrl ([string]$asset.browser_download_url))
            }
        }
    }
    throw $DropbearMissingAsset
}

function Test-DropbearBytes([byte[]]$Data, [string]$Label) {
    if (-not $Data -or $Data.Length -eq 0) { throw $DropbearChecksumMismatch }
    $sha = [System.Security.Cryptography.SHA256]::Create().ComputeHash($Data)
    $digest = [BitConverter]::ToString($sha).Replace("-", "").ToLowerInvariant()
    if ($digest -cne $DropbearSha256) { throw $DropbearChecksumMismatch }
    # The comma keeps PowerShell from unrolling the byte array into objects.
    return ,$Data
}

function Resolve-DropbearBytes() {
    if ($null -ne $script:CandidateDropbearBytes) { return ,$script:CandidateDropbearBytes }
    if ($DropbearMulti) {
        if (-not (Test-Path -LiteralPath $DropbearMulti)) {
            throw "Couldn't read that dropbearmulti file. Choose the file again, or let Melodious download the one it ships."
        }
        $script:CandidateDropbearBytes = Test-DropbearBytes ([IO.File]::ReadAllBytes($DropbearMulti)) $DropbearMulti
        return ,$script:CandidateDropbearBytes
    }
    $version = ""
    $folder = Split-Path -Leaf (Split-Path -Parent $PSCommandPath)
    if ($folder -match '^melodious-hub-(\d+\.\d+\.\d+(?:-rc[1-9]\d*(?:\.\d+)?)?)$') { $version = $Matches[1] }
    $tag = if ($DropbearRelease) { $DropbearRelease } elseif ($version) { "v$version" } else { "" }
    $url = Find-DropbearAssetUrl $tag
    try {
        $client = [System.Net.WebClient]::new()
        $client.Headers.Add("User-Agent", "Melodious")
        $data = $client.DownloadData($url)
    } catch {
        throw "$DropbearDownloadFailed ($($_.Exception.Message))"
    }
    $script:CandidateDropbearBytes = Test-DropbearBytes $data $url
    return ,$script:CandidateDropbearBytes
}

function Test-HubCopyCurrent([string]$Dest, [string]$Have, [string]$Want) {
    # True when a file with MD5 $Have on the hub can stand for ours ($Want) at
    # $Dest: the same bytes, or at the Dropbear destination another build of
    # the same Dropbear version. -ccontains: a hashtable's ContainsKey
    # ignores case; MD5s here are exact.
    if ($Have -ceq $Want) { return $true }
    if ($Dest -cne $DropbearDest) { return $false }
    if (-not (($DropbearBuilds.Keys -ccontains $Have) -and ($DropbearBuilds.Keys -ccontains $Want))) { return $false }
    return $DropbearBuilds[$Have] -ceq $DropbearBuilds[$Want]
}
# Files a process has open right now: the program a process runs
# (/proc/<pid>/exe) and the script a shell is reading (/proc/<pid>/fd).
# Replacing such a file does not give its old copy's flash back until that
# process stops (rc4 hub-VM gate). Read-only; ':'. Same command as
# HELD_OPEN_SCAN in install_webui.py.
$HeldOpenScan = @'
for e in /proc/[0-9]*/exe /proc/[0-9]*/fd/*; do ls -l "$e" 2>/dev/null; done | awk '{ n = index($0, " -> "); if (n) print "held_open path=" substr($0, n + 4) }'; :
'@
# The hub's ls has no -R; a root-tool stage holds files and a chunks/ folder.
# Same command as ROOT_TOOL_SCAN in install_webui.py.
$RootToolScan = @'
for d in /data/codexssh_*_stage; do [ -d "$d" ] || continue; set -- $(ls -l "$d" "$d/chunks" 2>/dev/null | awk '/^-/ {s += $5; n++} END {print s + 0, n + 0}'); echo "root_tool_stage bytes=$1 files=$2 path=$d"; done; for f in /data/rootssh/bin/dropbearmulti /data/codex/bin/dropbearmulti; do [ -f "$f" ] && [ ! -L "$f" ] || continue; set -- $(ls -il "$f"); echo "dropbear_copy inode=$1 links=$3 path=$f"; done; :
'@
# Logitech's runtime for the Harmony Hub Extender (Zigbee/Z-Wave), installed
# once an Extender has been connected: about 5 MB. Only measured and reported:
# removing it breaks the Extender, so the installer never does.
$ExtenderPackage = "/pkg/moosehead"
# No du, find or ls -R on the hub: walk the folders, never through a symlink.
# Same command as EXTENDER_SCAN in install_webui.py.
$ExtenderScan = @'
d=/pkg/moosehead; if [ -d "$d" ] && [ ! -L "$d" ]; then set -- "$d"; while [ $# -gt 0 ]; do d=$1; shift; ls -la "$d" 2>/dev/null; for e in "$d"/* "$d"/.[!.]*; do [ -d "$e" ] && [ ! -L "$e" ] && set -- "$@" "$e"; done; done | awk '/^-/ {s += $5; n++} END {print "extender_package bytes=" (s + 0) " files=" (n + 0) " path=/pkg/moosehead"}'; fi
'@
# Removes the root tool's Dropbear only while SSH runs ours.
$RootToolDropbearRemove = @'
if [ -x /data/codex/bin/dropbear ] && grep /data/codex/bin/dropbear /usr/sbin/dropbear >/dev/null; then rm -f /data/rootssh/bin/dropbearmulti /data/rootssh/bin/dropbear /data/rootssh/bin/dropbearkey && echo removed; fi
'@
# #575: trim an oversized /data/codex/last-boot.log as this installer's first
# hub command, before flash is measured. rc1's breadcrumb never trimmed, so
# hubs updating from it arrive with a multi-MB log that filled /data; the hub
# measures "almost no flash" while most of it is this junk. Self-contained
# (an rc1 hub's own script still has the wc bug), stock applets only, memory
# bounded by the cap (two counting passes, no arrays: the whole file is never
# held in memory), and it works on a completely full /data: when the rewrite
# is refused, the kept tail is already in RAM, the oversized original is
# removed and only the tail is written back.
# Same command as TRIM_BREADCRUMB_COMMAND in install_webui.py and
# trim_breadcrumb_log in desktop/src/hub-update/hub_update.sh.
$TrimBreadcrumbCommand = @'
f=/data/codex/last-boot.log
[ -f "$f" ] || exit 0
n=$(ls -l "$f" 2>/dev/null | awk '{print $5}')
case "$n" in ''|*[!0-9]*) exit 0 ;; esac
[ "$n" -le 32768 ] && exit 0
t=/var/volatile/codex-breadcrumb.keep
awk -v max=32768 'FNR == NR { total += length($0) + 1; next }
  { bytes = length($0) + 1; cum += bytes
    if (!started && cum - bytes >= total - max) started = 1
    if (started) print }' "$f" "$f" > "$t" 2>/dev/null || exit 0
if ! cat "$t" > "$f" 2>/dev/null; then
  [ "$n" -gt 262144 ] || exit 0
  rm -f "$f" || exit 0
  cat "$t" > "$f" 2>/dev/null || rm -f "$f"
fi
rm -f "$t"
m=$(ls -l "$f" 2>/dev/null | awk '{print $5}')
case "$m" in ''|*[!0-9]*) m=0 ;; esac
[ "$n" -gt "$m" ] && echo "freed $(( (n - m + 1023) / 1024 )) KB from an oversized log ($f)"
exit 0
'@

# What Harmony-NG can leave on a hub (#303, #299): same lists and scan as
# HARMONY_NG_* in install_webui.py, which explains where each comes from.
# Only a link at /usr/sbin/dropbearkey blocks this install; it is backed up,
# then removed. The rest is reported, or stops the install with what to do.
$HarmonyNgRemovableLinks = @("/usr/sbin/dropbearkey")
$HarmonyNgChmodFix = "chmod +x /opt/luaworks/luaworks /usr/bin/hal /usr/bin/dbus-daemon /usr/sbin/bluetoothd /usr/bin/watchdog"
$HarmonyNgBackupPrefix = "/data/codex-backups/harmony-ng-"
$HarmonyNgScan = @'
for p in /usr/sbin/dropbear /usr/sbin/dropbearkey /usr/sbin/scp /usr/sbin/dropbearmulti; do if [ -L "$p" ]; then t=$(ls -l "$p" | sed 's/.* -> //'); echo "ng_link path=$p target=$t"; fi; done; for p in /data/dropbearmulti /etc/nowatchdog /etc/profile.d/00-harmony.sh /etc/dropbear/authorized_keys; do [ -f "$p" ] && [ ! -L "$p" ] && echo "ng_file path=$p"; done; for p in /data/harmony /data/harmony-backups /data/stock_backup /data/preserved_config; do [ -d "$p" ] && [ ! -L "$p" ] && echo "ng_dir path=$p"; done; for p in /opt/luaworks/luaworks /usr/bin/hal /usr/bin/dbus-daemon /usr/sbin/bluetoothd /usr/bin/watchdog; do [ -f "$p" ] && [ ! -x "$p" ] && echo "ng_noexec path=$p"; done; [ -f /usr/sbin/dropbear ] && [ ! -L /usr/sbin/dropbear ] && (grep '/data/dropbearmulti' /usr/sbin/dropbear >/dev/null 2>&1 || grep '/data/harmony/' /usr/sbin/dropbear >/dev/null 2>&1) && echo 'ng_wrapper path=/usr/sbin/dropbear'; [ -x /data/harmony/init.sh ] && grep /data/harmony/ /etc/init.d/rcS.local >/dev/null 2>&1 && echo 'ng_running path=/etc/init.d/rcS.local'; grep '^root::' /etc/passwd >/dev/null 2>&1 && echo 'ng_blank_password path=/etc/passwd'; :
'@
$script:HarmonyNgRemove = [ordered]@{}

# Dead legacy data cleanup, same constants and hub commands as install_webui.py.
$BackupKeep = 3
# Low-flash installs (#411) prune backups to the newest generation only,
# and only when the sequential plan still does not fit without it.
$LowFlashKeep = 1
$ResourceBackupRoot = "/data/codex/resource-backups"
$RepairRemoteMapsFlag = "/data/codex/repair_remote_maps"
$BinDir = "/data/codex/bin"
# codex_webos is no longer shipped (the LG webOS plugin replaced it) but is never swept as dead data:
# bundled_plugins.sh removes it once the plugin has taken over, and not before.
$ManagedBinFiles = @("dropbear", "dropbearkey", "dropbearmulti", "hal_multiremote", "hal_remotes", "MANIFEST.txt", "codex_webos", "codex_androidtv")
$BinDirScan = @'
ls -l /data/codex/bin 2>/dev/null | awk '/^-/ {print "bin_file bytes="$5" name="$NF}'; awk '$1 ~ /^[0-9a-f][0-9a-f][0-9a-f][0-9a-f]/ && length($1) == 32 {print "old_manifest md5="$1" name="$2}' /data/codex/bin/MANIFEST.txt 2>/dev/null; for f in /data/codex/bin/*; do [ -f "$f" ] && [ ! -L "$f" ] && md5sum "$f"; done; :
'@
$BackupScan = @'
for r in /data/codex/resource-backups /data/codex-backups /data/codex/update-backups; do [ -d "$r" ] && [ ! -L "$r" ] || continue; set -- "$r"; while [ $# -gt 0 ]; do d=$1; shift; for e in "$d"/* "$d"/.[!.]*; do if [ -d "$e" ] && [ ! -L "$e" ]; then set -- "$@" "$e"; elif [ -f "$e" ]; then sz=$(ls -l "$e" | awk '{print $5}'); echo "backup_file bytes=$sz path=$e"; fi; done; done; done; :
'@
$NeverRemovePrefixes = @("/data/resources", "/pkg/moosehead", "/usr", "/opt", "/etc", "/pkg", "/cache", "/home")

function Assert-Removable([string]$Path, [string]$Kind) {
    # The exact <dest>.codex-new/.codex-rb names this run probed and found to be
    # regular files may go from under a protected prefix; the suffix alone
    # proves nothing. -ccontains: names on the hub are case-sensitive.
    if ($Kind -ceq "install_temp" -and $TempProbePaths -ccontains $Path -and $Probe[$Path]["kind"] -ceq "regular") { return }
    foreach ($prefix in $NeverRemovePrefixes) {
        if ($Path -eq $prefix -or $Path.StartsWith("$prefix/")) { throw "refusing to remove protected path '$Path'" }
    }
    $name = $Path.Split('/')[-1]
    $ok = $false
    if ($Kind -eq "root_tool_stage") { $ok = $Path -cmatch $RootToolStagePattern }
    elseif ($Kind -eq "root_tool_dropbear") { $ok = $Path -in @("/data/rootssh/bin/dropbearmulti", "/data/rootssh/bin/dropbear", "/data/rootssh/bin/dropbearkey") }
    elseif ($Kind -eq "stale_binary") { $ok = $Path.StartsWith("$BinDir/") }
    elseif ($Kind -eq "old_backup") { $ok = ($Path -cmatch ('^' + [regex]::Escape($HandoffRoot) + '/webui-handoff-\d{8}-\d{6}$')) -or ($Path.StartsWith("$ResourceBackupRoot/") -and ($name -cmatch '^\d{8}_\d{6}$' -or $name -cmatch '^settings_\d{8}_\d{6}$')) }
    elseif ($Kind -eq "install_temp") { $ok = $Path -cmatch ('^' + [regex]::Escape($HandoffRoot) + '/\.incomplete-webui-handoff-\d{8}-\d{6}$') }
    if (-not $ok) { throw "refusing to remove unclassified path '$Path' as $Kind" }
}

# Get-ClearTempCommand's exit status when the name is taken by something else.
$TempNameTaken = 3

function Get-ClearTempCommand([string]$Path) {
    # Same text as clear_temp_command in install_webui.py, which says why: only
    # a regular file is removed, and a name that is not clear stops what follows.
    $q = Remote-Quote $Path
    return "if [ -L $q ] || { [ -e $q ] && [ ! -f $q ]; }; then " +
        "echo $q is not a regular file, left as it is >&2; exit $TempNameTaken; fi; rm -f $q"
}

# Phase 1 could not write a new copy; every copy was removed, nothing live changed.
class CapacityAbort : System.Exception { CapacityAbort([string]$m) : base($m) {} }
# Failure after persistent changes began; requires rollback.
class InstallFailure : System.Exception { InstallFailure([string]$m) : base($m) {} }

# Multiple remotes of one model (docs/MULTI_REMOTE.md). Stock hal keeps one
# remote per model: it unpairs an older one after every pair, and its key
# threads keep per-model state, so two remotes of one model hang its radio
# dispatcher. -MultiRemote on makes a copy of the hub's own /usr/bin/hal with
# those made per slot and the same-model unpair kept only for remotes with a
# screen and the keyboard; rcS.local bind-mounts it over /usr/bin/hal at boot. The copy is built
# here from the hub's file with the edits in
# payload/helpers/hal_multiremote_patch.json; hal itself is never shipped.
$HalPath = "/usr/bin/hal"
$HalMultiDest = "/data/codex/bin/hal_multiremote"
$MultiRemoteConf = "/data/codex/multi_remote.conf"
# Same as SSH_KEY_ONLY_CONF in install_webui.py: 1 starts Dropbear with -s -g.
$SshKeyOnlyConf = "/data/codex/ssh_key_only.conf"
$HalPatchFile = "helpers/hal_multiremote_patch.json"
# Turning it off reboots into the stock hal, which hangs its radio on two
# remotes of one model. So -MultiRemote off first checks the slot table on the
# hub, while the multi-remote hal runs: it writes the pending-restart guard
# (codex_webui's /api/remote-pair refuses while it's there; it lives in RAM and
# lapses after 10 minutes), refuses during an open pairing window, then reads
# rf.info. The copy itself is left to rcS.local, which deletes it at the next
# boot when the setting isn't 1.
$MultiRemotePending = "/var/run/codex-multi-remote-pending"
# force-off is off without the radio check (Test-MultiRemoteOff).
$MultiRemoteForce = $MultiRemote -eq "force-off"
if ($MultiRemoteForce) { $MultiRemote = "off" }
if ($TwoScreen -eq "force-off") { $TwoScreen = "off" }
# Whether the multi-remote hal runs now; $null until checked (-MultiRemote only).
$script:HalBound = $null
$NoScreenEquads = @("16414", "16422", "16423")

# Two remotes with a screen (docs/TWO_SCREEN_REMOTES.md). Stock hal has one HOT
# context (the link to remotes with a screen), so it unpairs an older screen
# remote after every pair, and two of them paired anyway share one set of
# sequence numbers. -TwoScreen on makes a second copy of the hub's own
# /usr/bin/hal that keeps HOT per radio slot; it carries the multi-remote
# changes too, and rcS.local binds it instead of the multi-remote copy while
# two_screen.conf asks for it. The copy is built here with the edits in
# payload/helpers/hal_remotes_patch.json.
$HalRemotesDest = "/data/codex/bin/hal_remotes"
$TwoScreenConf = "/data/codex/two_screen.conf"
$HalRemotesTries = "/data/codex/hal_remotes.tries"
$HalGates = "/var/run/codex_hal_gates"
# USB Ethernet needs the copy too (issue #705). Same values as install_webui.py.
$UsbEthConf = "/data/codex/usb_eth.conf"
$HalRemotesOldMd5 = "904560dfaa3dc84a175524c2a80ec240"
$HalRemotesOldMd5s = @($HalRemotesOldMd5, "b23827aa94da1240f1442bd4821be144", "a9105d66f3e7c683ce670541629b831c")
$HalRemotesFlashNeed = 363640 + 128 * 1024
$script:UsbEth = $false
$HalRemotesPatchFile = "helpers/hal_remotes_patch.json"
# Custom NTP servers the hub's clock sync asks instead of the default public
# ones, one per line (netservicestarter.lua; System -> Custom NTP server in the
# web app). An empty file means the defaults again. Same rules as codex_webui.
$NtpServersConf = "/data/codex/ntp_servers.conf"
$NtpServersMax = 3
# $null when -NtpServer is omitted, else the list (empty = public servers).
$script:NtpServers = $null
$TwoScreenSettings = [ordered]@{
    "on" = "1"
    "once" = "once"
    "serial" = "serial"
    "serial-once" = "serial-once"
}
$script:RunningHal = $null
$script:RunningHalFacts = @{}

$HandoffRequiredPaths = @(
    "/etc/init.d/rcS.local",
    "/opt/luaworks/tasks/connectserver/netservicestarter.lua",
    "/usr/sbin/dropbear",
    "/usr/sbin/dropbearkey",
    "/data/codex/hub_id",
    "/data/codex/cloud_blocker.conf",
    "/data/codex/offline_egress_guard.sh",
    "/data/codexmqtt/config.json",
    "/pkg/codexactivity/codexactivity.lua",
    "/pkg/codexactivity/manifest.json"
)

# Artifacts an upgrade must never replace unless explicitly supplied.
$UpgradeProtectedPaths = @(
    "/data/codex/hub_id",
    "/data/codex/cloud_blocker.conf",
    "/data/codex/multi_remote.conf",
    "/data/codex/two_screen.conf",
    "/data/codex/ssh_key_only.conf",
    "/data/codexmqtt/config.json",
    "/data/codex/resource-backups",
    "/data/codex-backups",
    "/data/codex/update-backups"
)

$VerdictAllowed = "ALLOWED"
$VerdictCapacity = "BLOCKED_CAPACITY"
$VerdictRollbackCapacity = "BLOCKED_ROLLBACK_CAPACITY"

# Appended when ssh answers "Permission denied" (see install_webui.py).
$SshKeyHint = "hint: the hub refused this SSH key. If the hub was rooted with a different tool (harmony-hub-root, harmony-ng), its authorized_keys holds that tool's key, not this one - pass it with --key-path (PowerShell: -KeyPath)."
$VerdictConfigUncertain = "BLOCKED_CONFIGURATION_UNCERTAINTY"
$VerdictValidation = "BLOCKED_VALIDATION_FAILURE"

# Plain-English explanations for known failures: what happened, and one
# concrete next step. The same wording is in desktop/src/plain-errors.js,
# desktop/src/wizard/flow.js and install_webui.py; the desktop plain
# errors test proves the copies agree. The technical verdict lines still
# follow for the log and for tooling that reads them.
$PlainErrors = @(
    @{ Key = "tde_gate"; Pattern = "TDE gate|tdeenable|code=203|Firmware download in progress|stuck waiting on Logitech|harmony\.log\?put writer is not ready"; What = "Your hub is stuck waiting on Logitech's servers and local setup did not finish in time."; Next = "Nothing on the hub was changed. Wait a few minutes, then run setup again later. Keep the hub on its wall adapter while setup runs." }
    @{ Key = "ram_short_staging"; Pattern = "Not enough free RAM for the staged files|staged on /cache flash instead"; What = "The hub does not have enough free memory to hold the whole update at once."; Next = "The installer puts the files on the hub's /cache flash instead, which uses no hub memory, and removes them when it finishes. Keep the hub on its wall adapter." }
    @{ Key = "batch_install"; Pattern = "so the install runs in [0-9]+ batches|Sending batch [0-9]+ of [0-9]+|installed in smaller batches"; What = "The hub cannot hold the whole update at once, so the installer sends it in smaller batches."; Next = "Keep the hub on its wall adapter and this computer connected until every batch finishes." }
    @{ Key = "cache_firmware_guard"; Pattern = "Logitech firmware update is staged there|the /cache update check didn't answer|firmware-download guard"; What = "Melodious did not use the hub's /cache space because a Logitech firmware update may be using it."; Next = "Wait for any firmware update to finish, then restart the hub and run the installer again." }
    @{ Key = "cache_space"; Pattern = "only [0-9]+ bytes are free there|at least [0-9]+ (are left|stay) for the hub's own logs"; What = "The hub's /cache space is too full for a safe update."; Next = "Free space on /cache, then run the installer again. The hub keeps some /cache space for its own logs and firmware updates." }
    @{ Key = "rollback_capacity"; Pattern = "BLOCKED_ROLLBACK_CAPACITY|not enough free RAM|enough free memory for a safe update|rollback copies of the files|free RAM [^\r\n]*rollback copies \+ margin|this update needs [^\r\n]*bytes of RAM|can't hold this update|cannot hold the files|even one file at a time|alone needs [^\r\n]*bytes of RAM"; What = "The hub does not have enough free memory or /cache space to hold even one of the update's files safely."; Next = "Restart the hub to free memory, free space on /cache, then run the installer again. Nothing was changed." }
    @{ Key = "capacity_flash"; Pattern = "BLOCKED_CAPACITY|not enough free flash|insufficient free flash|even with older backup generations removed|short by [^\r\n]*bytes"; What = "The hub does not have enough free space on flash for Melodious."; Next = "Free flash space on the hub, then run the installer again. If you no longer use a Harmony Hub Extender, back up and remove its package too. Nothing was changed." }
    @{ Key = "config_uncertain"; Pattern = "BLOCKED_CONFIGURATION_UNCERTAINTY"; What = "The hub has no clear Melodious setup to update, so the installer cannot tell what to keep."; Next = "Pass the numeric Hub ID, or use a clean install, then run the installer again. Nothing was changed." }
    @{ Key = "validation"; Pattern = "BLOCKED_VALIDATION_FAILURE|Installer preflight blocked"; What = "A safety check failed before anything was installed."; Next = "Nothing was changed. Read the technical details in the log, fix the cause, then run the installer again." }
    @{ Key = "webui_unreachable"; Pattern = "did not become reachable|Web UI did not|unreachable on port 8080|did not answer[^\n]*8080|8080[^\n]*did not answer"; What = "Melodious was installed, but the hub web app did not answer on port 8080 in time."; Next = "Wait a minute for the hub to finish restarting on Wi-Fi, then open the web app, or run the installer again. Keep the hub on its wall adapter." }
    @{ Key = "ssh_upload_dropped"; Pattern = "link to the hub keeps dropping"; What = "The connection to the hub kept dropping while files were being sent to it."; Next = "Move the hub closer to the router or use a wired computer, then try again. Nothing changed on the hub." }
    @{ Key = "ssh_ended"; Pattern = "ssh exited with (null|\d+)|EPIPE|Broken pipe"; What = "The connection to the hub over SSH ended before the update finished."; Next = "Keep this computer and the hub on the same network and keep the hub plugged in, then try again. If it keeps happening, check the log and try the installer again." }
    @{ Key = "host_key_changed"; Pattern = "REMOTE HOST IDENTIFICATION|SSH host key changed|Host key verification failed"; What = "The hub security key changed since the last connection."; Next = "If you reset this hub yourself, trust the new key and try again. Otherwise, stop and check that you are connected to your own hub." }
    @{ Key = "ssh_key_missing"; Pattern = "SSH private key|no SSH key|SSH key (was )?not found"; What = "This computer has no SSH key for signing in to your hub."; Next = "Run the root step again so it creates the key in the .ssh folder on this computer, then try again." }
    @{ Key = "ssh_key_refused"; Pattern = "Permission denied"; What = "The hub refused the SSH key."; Next = "Use the SSH key that the installer created for this hub, then try again. The key is in the .ssh folder on this computer." }
    @{ Key = "ssh_unreachable"; Pattern = "couldn't reach the hub over SSH|could not resolve|No route to host|Connection refused"; What = "The hub could not be reached over SSH on port 22."; Next = "Make sure the hub is powered on and on the same network as this computer, then try again." }
    @{ Key = "no_ssh_client"; Pattern = "no ssh program|OpenSSH client|ENOENT|ssh\.exe"; What = "This computer has no SSH program."; Next = "Add the OpenSSH client, then try again. On Windows, add it in Settings under Optional features." }
    @{ Key = "no_usb_hid"; Pattern = "No Harmony Hub USB HID|No Harmony Hub[^\n]*USB"; What = "This computer cannot see a Harmony Hub over USB."; Next = "Use a USB cable that carries data, not a charge-only cable. Plug the hub straight into this computer, not through a monitor or a USB hub. Try another USB port. On Windows, try running the app as administrator." }
    @{ Key = "invalid_ssid"; Pattern = "Invalid Wi-Fi SSID|invalid_ssid"; What = "The Wi-Fi network name is not valid."; Next = "Enter the Wi-Fi network name exactly as it appears on the router, then try again." }
    @{ Key = "hub_id"; Pattern = "Invalid Hub ID|Hub ID is required|Hub ID[^\n]*(missing|not found|required)|no Hub ID|hub_id[^\n]*(missing|required|not found)"; What = "The hub has no valid Hub ID, so Melodious cannot address it."; Next = "Run the root tool again so it writes the Hub ID, or pass the numeric Hub ID that the root tool printed. Do not guess the Hub ID." }
    @{ Key = "dropbear_download"; Pattern = "Couldn't download the Dropbear|no Dropbear SSH server to download"; What = "Melodious could not download the small SSH server the hub needs."; Next = "Check this computer's internet connection, then try again. If it stays offline, choose a local dropbearmulti file instead." }
    @{ Key = "dropbear_checksum"; Pattern = "Dropbear SSH server[^\n]*SHA-256 mismatch|not the build Melodious ships"; What = "The SSH server file Melodious received is not the build it expects, so it was not used."; Next = "Download Melodious again from GitHub, or choose a local dropbearmulti file instead." }
    @{ Key = "timeout"; Pattern = "timed out|timeout|didn't finish the update in|did not finish in time"; What = "The update took too long and was stopped."; Next = "Keep the hub plugged in and this computer on the same network, then try again. The full log for this run is saved on this computer." }
)
$VerdictPlainKey = @{
    $VerdictCapacity = "capacity_flash"
    $VerdictRollbackCapacity = "rollback_capacity"
    $VerdictConfigUncertain = "config_uncertain"
    $VerdictValidation = "validation"
}

function Get-PlainError([string]$Text) {
    if ([string]::IsNullOrWhiteSpace($Text)) { return $null }
    foreach ($entry in $PlainErrors) {
        if ($Text -match $entry.Pattern) { return $entry }
    }
    return $null
}

function Get-PlainText([string]$Key) {
    foreach ($entry in $PlainErrors) {
        if ($entry.Key -eq $Key) { return "$($entry.What) $($entry.Next)" }
    }
    return ""
}

$TurnOffScriptPath = "/var/volatile/codex-turn-off.sh"
$MelodiousOffMarker = "/etc/melodious-off"
$LegacyMelodiousOffMarker = "/data/codex/melodious-off"
$MelodiousOffRefusal = "Melodious is turned off on this hub. Run with -TurnOn to turn it back on first."

# EXPERIMENTAL turn-off/on disclaimer, printed as a banner before any action.
# Byte-identical to EXPERIMENTAL_TURN_OFF_WARNING in install_webui.py
# (tools/installer_contract_smoke.py checks byte-for-byte parity).
$ExperimentalTurnOffWarning = @'
EXPERIMENTAL: turning Melodious off/on has NOT been validated on live hardware.
Whether the Harmony app fully reclaims the hub is unproven.
Back up first (Web UI -> Download full backup). Proceed at your own risk.
'@
$MelodiousOffCheckCmd = @'
if [ -f /etc/melodious-off ] || [ -f /data/codex/melodious-off ]; then echo off; fi
'@

$GateScriptSpecs = @(
    @("/etc/init.d/rcS.local", "755", "runtime", "scripts/rcS.local"),
    @("/opt/luaworks/tasks/connectserver/netservicestarter.lua", "644", "runtime", "scripts/netservicestarter.lua"),
    @("/data/codex/init.sh", "755", "runtime", "scripts/init.sh"),
    @("/data/codex/offline_egress_guard.sh", "755", "runtime", "scripts/offline_egress_guard.sh"),
    @("/data/codex/usb_eth_service.sh", "755", "runtime", "scripts/usb_eth_service.sh"),
    @("/data/codex/usb_port_service.sh", "755", "runtime", "scripts/usb_port_service.sh"),
    @("/data/codex/ble_service.sh", "755", "runtime", "scripts/ble_service.sh"),
    @("/data/codex/hubd_service.sh", "755", "runtime", "scripts/hubd_service.sh"),
    @("/data/codex/bundled_plugins.sh", "755", "runtime", "scripts/bundled_plugins.sh"),
    @("/data/codex/recovery_ap.sh", "755", "runtime", "scripts/recovery_ap.sh"),
    @("/data/codex/codex_breadcrumb.sh", "755", "runtime", "scripts/codex_breadcrumb.sh"),
    @("/pkg/codexactivity/codexactivity.lua", "644", "plugin", "activity/codexactivity.lua"),
    @("/pkg/codexmqtt/codexmqtt.lua", "644", "plugin", "mqtt/codexmqtt.lua"),
    @("/pkg/haautomation/haautomation.lua", "644", "plugin", "haautomation/haautomation.lua")
)

# Runs on the hub. Identical to TURN_OFF_SCRIPT in install_webui.py
# (tools/installer_contract_smoke.py checks byte-for-byte parity).
$TurnOffScript = @'
#!/bin/sh
# Single-state Melodious off/on helper, run ON THE HUB by install_webui.py
# (--turn-off / --turn-on) and install_webui.ps1 (-TurnOff / -TurnOn).
#
# One marker file, /etc/melodious-off, gates rcS.local, netservicestarter.lua,
# init.sh, the *_service.sh wrappers, and the /pkg Lua plugins. No Melodious
# configs, plugins, or patched hal copies are moved or edited.
#
#   sh turn_off.sh check [--force]         preflight + current state for --turn-off
#   sh turn_off.sh apply [--force]         write /etc/melodious-off, restore WAN
#                                          route, reconnect Wi-Fi if suspended
#   sh turn_off.sh verify-off              post-reboot verification for --turn-off
#   sh turn_off.sh check-on                preflight + hal load-check for --turn-on
#   sh turn_off.sh apply-on                unlink /etc/melodious-off (+ legacy)
#   sh turn_off.sh verify-on <hal-kind>    post-reboot verification for --turn-on
#
# BusyBox 1.13 on the hub: no stat, mktemp, rmdir, head, tail, sort, df or grep -E.

set -u
R=${CODEX_OFF_ROOT:-}
PATH=${CODEX_OFF_PATH:-/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin}
export PATH

MARKER=/etc/melodious-off
LEGACY_MARKER=/data/codex/melodious-off
HOSTS=/etc/hosts
PROBE_MARK="# codex: Harmony Touch sync probe"
WPA_CONF=/etc/wpa_supplicant.conf
PREFS=/data/luaworks/provision/preferences
WIFI_OFF_STATE=/var/run/codex-usb-eth-wifi-off
MULTI_PENDING=/var/run/codex-multi-remote-pending
HAL_PATH=/usr/bin/hal
HAL_REMOTES=/data/codex/bin/hal_remotes
HAL_MULTI=/data/codex/bin/hal_multiremote
HAL_GATES=/var/run/codex_hal_gates
TWO_SCREEN_CONF=/data/codex/two_screen.conf
MULTI_REMOTE_CONF=/data/codex/multi_remote.conf
USB_ETH_CONF=/data/codex/usb_eth.conf
WIFI_WAIT=${CODEX_WIFI_WAIT:-15}

BOOTSTRAP_ALWAYS="/etc/init.d/rcS.local /opt/luaworks/tasks/connectserver/netservicestarter.lua"
BOOTSTRAP_IF_PRESENT="/data/codex/init.sh /data/codex/offline_egress_guard.sh /data/codex/usb_eth_service.sh /data/codex/usb_port_service.sh /data/codex/ble_service.sh /data/codex/hubd_service.sh /data/codex/bundled_plugins.sh /data/codex/recovery_ap.sh /data/codex/codex_breadcrumb.sh /pkg/codexactivity/codexactivity.lua /pkg/codexmqtt/codexmqtt.lua /pkg/haautomation/haautomation.lua"

die() { echo "error=$*"; exit 1; }

ps_out() {
  if [ -n "${CODEX_OFF_PS_FILE:-}" ]; then
    cat "$CODEX_OFF_PS_FILE" 2>/dev/null || true
  elif [ -n "$R" ]; then
    cat "$R/proc/codex_ps" 2>/dev/null || true
  else
    ps 2>/dev/null || true
  fi
}

pid_alive() {
  [ -f "$1" ] || return 1
  _p=$(sed -n '1p' "$1" 2>/dev/null)
  case "$_p" in *[!0-9]*|"") return 1 ;; esac
  if [ -n "$R" ]; then
    ps_out | awk -v p="$_p" '$1 == p { f = 1 } END { exit !f }'
  else
    kill -0 "$_p" 2>/dev/null
  fi
}

route_out() {
  if [ -n "$R" ] && [ -f "$R/proc/codex_route" ]; then
    cat "$R/proc/codex_route" 2>/dev/null || true
  else
    route -n 2>/dev/null || true
  fi
}

emit_boot_stamp() {
  _bid=$(sed -n '1p' "$R/proc/sys/kernel/random/boot_id" 2>/dev/null || true)
  _bt=$(awk '$1 == "btime" { print $2; exit }' "$R/proc/stat" 2>/dev/null || true)
  _up=$(awk '{ print int($1); exit }' "$R/proc/uptime" 2>/dev/null || true)
  echo "boot_id=$_bid"
  echo "btime=$_bt"
  echo "uptime_s=$_up"
}

wifi_ipv4() {
  ifconfig ath0 2>/dev/null | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p' | sed -n '1p'
}

wired_ipv4s() {
  {
    if [ -x "$R/data/codex/bin/codex_usbeth" ]; then
      "$R/data/codex/bin/codex_usbeth" status 2>/dev/null | sed -n 's/^ipv4=\([0-9.]*\)$/\1/p'
    fi
    ifconfig 2>/dev/null | awk '
      /^[A-Za-z0-9]/ { iface = $1 }
      iface != "" && iface != "lo" && iface != "ath0" && iface != "ath1" && /inet addr:/ {
        s = $0; sub(/^.*inet addr:/, "", s); sub(/[^0-9.].*$/, "", s)
        if (s != "") print s
      }'
  } | awk '!seen[$0]++'
}

wifi_off_active() {
  [ -f "$R$WIFI_OFF_STATE" ] && return 0
  if grep '^WIFI_OFF=1$' "$R$USB_ETH_CONF" >/dev/null 2>&1; then
    if wpa_cli -i ath0 status 2>/dev/null | grep '^wpa_state=DISCONNECTED$' >/dev/null 2>&1; then
      return 0
    fi
  fi
  return 1
}

emit_network_state() {
  if route_out | awk '$1 == "0.0.0.0" && $4 ~ /G/ { f = 1 } END { exit !f }'; then
    echo "internet_route=yes"
  else
    echo "internet_route=no"
  fi
  if wifi_off_active; then
    echo "wifi_off_active=yes"
  else
    echo "wifi_off_active=no"
  fi
  echo "wifi_ip=$(wifi_ipv4)"
  for _wip in $(wired_ipv4s); do
    echo "wired_ip=$_wip"
  done
}

check_bootstrap_targets() {
  _need=no
  for _p in $BOOTSTRAP_ALWAYS; do
    if [ ! -f "$R$_p" ] || ! grep -F "$MARKER" "$R$_p" >/dev/null 2>&1; then
      _need=yes
      echo "bootstrap_target=$_p"
    fi
  done
  for _p in $BOOTSTRAP_IF_PRESENT; do
    if [ -f "$R$_p" ] && ! grep -F "$MARKER" "$R$_p" >/dev/null 2>&1; then
      _need=yes
      echo "bootstrap_target=$_p"
    fi
  done
  echo "bootstrap_needed=$_need"
}

report_off() {
  emit_boot_stamp
  _reasons=""
  add_reason() { _reasons="${_reasons:+$_reasons, }$1"; }

  if [ -f "$R$MARKER" ]; then
    echo "marker=present"
  else
    echo "marker=absent"
    add_reason "marker=absent"
  fi
  if [ -f "$R$LEGACY_MARKER" ]; then
    echo "legacy_marker=present"
    add_reason "legacy_marker=present"
  else
    echo "legacy_marker=absent"
  fi

  _boot_out=$(check_bootstrap_targets)
  echo "$_boot_out"
  if echo "$_boot_out" | grep '^bootstrap_needed=yes$' >/dev/null 2>&1; then
    add_reason "bootstrap_needed=yes"
  fi

  _ps=$(ps_out)
  if echo "$_ps" | grep '[c]odex_webui' >/dev/null 2>&1; then
    echo "webui=running"
    add_reason "webui=running"
  else
    echo "webui=stopped"
  fi
  if echo "$_ps" | grep '[o]ffline_egress_guard.sh' >/dev/null 2>&1 ||
     pid_alive "$R/var/run/codex-offline-egress.pid"; then
    echo "egress_guard=running"
    add_reason "egress_guard=running"
  else
    echo "egress_guard=stopped"
  fi
  if echo "$_ps" | grep '[u]sb_eth_service.sh' >/dev/null 2>&1 ||
     pid_alive "$R/var/run/codex-usb-eth-worker.pid"; then
    echo "usb_eth_worker=running"
    add_reason "usb_eth_worker=running"
  else
    echo "usb_eth_worker=stopped"
  fi
  if echo "$_ps" | grep '[c]odex_androidtv' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[a]ndroidtv_service.sh' >/dev/null 2>&1; then
    echo "androidtv=running"
    add_reason "androidtv=running"
  else
    echo "androidtv=stopped"
  fi
  if echo "$_ps" | grep '[c]odex_bt_pair_agent' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_bthid_keyboard' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_webos' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[w]ebos_service.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_hubd' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[h]ubd_service.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_ble' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[b]le_service.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[u]sb_port_service.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[r]ecovery_ap.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_portal' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_dhcpd' >/dev/null 2>&1; then
    echo "other_codex_daemons=running"
    add_reason "other_codex_daemons=running"
  else
    echo "other_codex_daemons=stopped"
  fi

  if grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1; then
    echo "hal_mount=bound"
    add_reason "hal_mount=bound"
  else
    echo "hal_mount=stock"
  fi
  if grep -F "$PROBE_MARK" "$R$HOSTS" >/dev/null 2>&1; then
    echo "touch_probe=present"
    add_reason "touch_probe=present"
  else
    echo "touch_probe=absent"
  fi

  emit_network_state
  if [ -z "$_reasons" ]; then
    echo "active_off=yes"
  else
    echo "active_off=no"
    echo "still_active=$_reasons"
  fi
}

inspect_ssh() {
  [ -f "$R/etc/init.d/rcS" ] &&
    grep -F tdeenable "$R/etc/init.d/rcS" >/dev/null 2>&1 &&
    grep -F /usr/sbin/dropbear "$R/etc/init.d/rcS" >/dev/null 2>&1 ||
    die "The hub's boot script (/etc/init.d/rcS) doesn't start Dropbear, so SSH wouldn't come back after the reboot."
  [ -r "$R/etc/tdeenable" ] ||
    die "/etc/tdeenable is missing or unreadable, so SSH wouldn't start after the reboot."
  [ -x "$R/usr/sbin/dropbear" ] ||
    die "/usr/sbin/dropbear is missing or not executable, so SSH wouldn't start after the reboot."
  if [ "$(sed -n 1p "$R/usr/sbin/dropbear" 2>/dev/null)" = "#!/bin/sh" ]; then
    target=$(sed -n 's/^exec \([^ ]*\).*/\1/p' "$R/usr/sbin/dropbear")
    if [ -z "$target" ] || [ ! -x "$R$target" ]; then
      die "/usr/sbin/dropbear runs ${target:-nothing}, which is missing or not executable, so SSH wouldn't start after the reboot."
    fi
  fi
  if [ ! -r "$R/home/root/.ssh/authorized_keys" ] ||
     ! grep '[^ 	]' "$R/home/root/.ssh/authorized_keys" >/dev/null 2>&1; then
    die "/home/root/.ssh/authorized_keys is missing or empty, so SSH key login wouldn't work after the reboot."
  fi
  if [ -r "$R/etc/dropbear/dropbear_rsa_host_key" ] && [ -s "$R/etc/dropbear/dropbear_rsa_host_key" ]; then
    :
  elif [ ! -e "$R/etc/dropbear/dropbear_rsa_host_key" ] && [ -x "$R/usr/sbin/dropbearkey" ]; then
    if [ "$(sed -n 1p "$R/usr/sbin/dropbearkey" 2>/dev/null)" = "#!/bin/sh" ]; then
      key_target=$(sed -n 's/^exec \([^ ]*\).*/\1/p' "$R/usr/sbin/dropbearkey")
      if [ -z "$key_target" ] || [ ! -x "$R$key_target" ]; then
        die "/etc/dropbear/dropbear_rsa_host_key is missing and /usr/sbin/dropbearkey runs ${key_target:-nothing}, which is missing, so SSH wouldn't start after the reboot."
      fi
    fi
  else
    die "/etc/dropbear/dropbear_rsa_host_key is missing or empty and /usr/sbin/dropbearkey isn't executable, so SSH wouldn't start after the reboot."
  fi
}

inspect_remotes() {
  _force=$1
  if ps_out | grep '[r]f.pairing' >/dev/null 2>&1; then
    if [ "$_force" = "1" ]; then
      echo "warning=A remote pairing window is open on the hub (--force)."
      echo "rf_check=forced"
      return 0
    fi
    die "A remote pairing window is open on the hub; close it and try again (or pass --force)."
  fi
  if [ ! -x "$R/data/codex/bin/codex_hal_ltcp" ]; then
    if grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1; then
      if [ "$_force" = "1" ]; then
        echo "warning=Patched hal is mounted and codex_hal_ltcp is missing (--force)."
        echo "rf_check=forced"
        return 0
      fi
      die "A patched hal is running and /data/codex/bin/codex_hal_ltcp is missing, so paired remotes couldn't be checked."
    fi
    echo "rf_check=skipped"
    return 0
  fi
  _rf=$("$R/data/codex/bin/codex_hal_ltcp" rf.info '{}' 8 2>&1) || true
  _parsed=$(echo "$_rf" | awk '
    { line = line " " $0 }
    END {
      if (line !~ /"code"[ \t]*:[ \t]*200/) { print "INVALID"; exit }
      n = split(line, parts, "{")
      for (i = 1; i <= n; i++) {
        obj = parts[i]
        sub(/\}.*$/, "", obj)
        if (obj ~ /"DeviceIndex"/) {
          eq = ""; idx = "?"
          if (match(obj, /"EquadID"[ \t]*:[ \t]*"?[0-9]+"?/)) {
            s = substr(obj, RSTART, RLENGTH)
            sub(/^.*:[ \t]*"?/, "", s); sub(/"?$/, "", s); eq = s
          }
          if (match(obj, /"DeviceIndex"[ \t]*:[ \t]*"?[0-9]+"?/)) {
            s = substr(obj, RSTART, RLENGTH)
            sub(/^.*:[ \t]*"?/, "", s); sub(/"?$/, "", s); idx = s
          }
          if (eq != "") {
            cnt[eq]++
            slots[eq] = (cnt[eq] > 1 ? slots[eq] ", " idx : idx)
          }
        }
      }
      dups = ""
      split("16414 16422 16423", noscr, " ")
      for (k = 1; k <= 3; k++) {
        m = noscr[k]
        if (cnt[m] > 1) dups = (dups != "" ? dups "; " : "") m " (slots " slots[m] ")"
      }
      print "DUPS=" dups
      if (cnt["16417"] > 1) print "SCREEN=" slots["16417"]
    }')
  if [ "$_parsed" = "INVALID" ]; then
    if [ "$_force" = "1" ]; then
      echo "warning=The hub radio didn't list its paired remotes (--force); if duplicate remotes without a screen are paired, the stock hal will hang."
      echo "rf_check=forced"
      return 0
    fi
    die "The hub's radio didn't list its paired remotes (rf.info failed); pass --force to turn off without checking."
  fi
  _dups=$(echo "$_parsed" | sed -n 's/^DUPS=//p')
  _scr=$(echo "$_parsed" | sed -n 's/^SCREEN=//p')
  if [ -n "$_scr" ]; then
    echo "warning=Two remotes with a screen (EquadID 16417, slots $_scr) are paired; the stock hal serves one of them at a time."
  fi
  if [ -n "$_dups" ]; then
    if [ "$_force" = "1" ]; then
      echo "warning=Duplicate remotes without a screen are paired (EquadID $_dups); the stock hal hangs on them (--force)."
      echo "rf_check=forced"
      return 0
    fi
    die "More than one remote without a screen of the same model is paired (EquadID $_dups). The stock hal hangs on duplicate remotes; unpair the extra ones in Settings -> Remotes first (or pass --force)."
  fi
  echo "rf_check=ok"
}

inspect_wifi() {
  _force=$1
  if [ ! -r "$R$WPA_CONF" ] || ! grep '^[ 	]*network[ 	]*=[ 	]*{' "$R$WPA_CONF" >/dev/null 2>&1; then
    if [ "$_force" = "1" ]; then
      echo "warning=/etc/wpa_supplicant.conf has no network={ block (--force); USB Ethernet won't start when Melodious is off, so the hub may be unreachable."
      echo "wifi_check=forced"
      return 0
    fi
    die "/etc/wpa_supplicant.conf has no network={ block. USB Ethernet doesn't run when Melodious is off, so the hub wouldn't join Wi-Fi after the reboot (configure Wi-Fi first, or pass --force)."
  fi
  echo "wifi_check=ok"
}

inspect_provision() {
  _force=$1
  _state=unprovisioned
  if [ -r "$R$PREFS" ] && [ -s "$R$PREFS" ]; then
    _state=$(awk '
      { line = line " " $0 }
      END {
        if (line !~ /"mode"[ \t]*:[ \t]*[23]/ || line !~ /"accountId"[ \t]*:[ \t]*"[^"]+"/ || line !~ /"authToken"[ \t]*:[ \t]*"[^"]+"/) {
          print "unprovisioned"
        } else if (line ~ /"authToken"[ \t]*:[ \t]*"local"/) {
          print "local_account"
        } else {
          print "cloud"
        }
      }' "$R$PREFS")
  fi
  echo "provision_state=$_state"
  if [ "$_state" = "local_account" ] || [ "$_state" = "unprovisioned" ]; then
    _msg="This hub is $_state (/data/luaworks/provision/preferences); re-provisioning it in the Harmony app runs cleanDataFolder(\"/data\") and wipes root SSH and /data/codex."
    if [ "$_force" = "1" ]; then
      echo "warning=$_msg (--force)"
      return 0
    fi
    die "$_msg Pass --force only if you intend to wipe /data/codex and root SSH."
  fi
}

check_off() {
  _force=$1
  [ -d "$R/data/codex" ] || die "Melodious isn't installed on this hub: /data/codex is missing."
  inspect_ssh
  _rep=$(report_off)
  if echo "$_rep" | grep '^active_off=yes$' >/dev/null 2>&1; then
    echo "$_rep"
    return 0
  fi
  inspect_remotes "$_force"
  inspect_wifi "$_force"
  inspect_provision "$_force"
  echo "$_rep"
}

apply_off() {
  _force=$1
  [ -d "$R/data/codex" ] || die "Melodious isn't installed on this hub: /data/codex is missing."
  inspect_ssh
  inspect_remotes "$_force"
  inspect_wifi "$_force"
  inspect_provision "$_force"
  for _p in $BOOTSTRAP_ALWAYS; do
    if [ ! -f "$R$_p" ] || ! grep -F "$MARKER" "$R$_p" >/dev/null 2>&1; then
      die "$_p does not yet support $MARKER; bootstrap gate scripts first."
    fi
  done

  trap '' HUP PIPE
  stamp=$(date -u +%Y%m%d-%H%M%S)
  mkdir -p "$R/etc" || die "Couldn't access /etc."
  if ! { echo "off $stamp" > "$R$MARKER.codex-new" &&
         chmod 644 "$R$MARKER.codex-new" &&
         mv -f "$R$MARKER.codex-new" "$R$MARKER"; }; then
    rm -f "$R$MARKER.codex-new"
    die "Couldn't write $MARKER; nothing changed."
  fi
  rm -f "$R$LEGACY_MARKER"

  if grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1; then
    mkdir -p "$R/var/run" 2>/dev/null || true
    touch "$R$MULTI_PENDING" 2>/dev/null || true
  fi

  if [ -x "$R/data/codex/offline_egress_guard.sh" ]; then
    "$R/data/codex/offline_egress_guard.sh" >/dev/null 2>&1 || true
  fi

  if wifi_off_active; then
    wpa_cli -i ath0 reconnect >/dev/null 2>&1 || true
    rm -f "$R$WIFI_OFF_STATE" "$R$WIFI_OFF_STATE.failed"
    echo "wifi_reconnected=yes"
    _w=0
    while [ "$_w" -lt "$WIFI_WAIT" ] && [ -z "$(wifi_ipv4)" ]; do
      sleep 1
      _w=$((_w + 1))
    done
  fi

  emit_boot_stamp
  emit_network_state
  echo "result=off"
}

expected_hal_kind() {
  _two=$(cat "$R$TWO_SCREEN_CONF" 2>/dev/null || true)
  case "$_two" in
    1|once|serial|serial-once)
      if [ -f "$R$HAL_REMOTES" ]; then
        echo "two-screen"
        return 0
      fi
      ;;
  esac
  # rcS.local binds the same copy for USB Ethernet, and for multi-remote when it
  # is all that carries it.
  if [ -f "$R$HAL_REMOTES" ]; then
    if grep '^ENABLED=1$' "$R$USB_ETH_CONF" >/dev/null 2>&1 ||
       { [ "$(cat "$R$MULTI_REMOTE_CONF" 2>/dev/null || true)" = "1" ] && [ ! -f "$R$HAL_MULTI" ]; }; then
      echo "shared-copy"
      return 0
    fi
  fi
  if [ "$(cat "$R$MULTI_REMOTE_CONF" 2>/dev/null || true)" = "1" ] && [ -f "$R$HAL_MULTI" ]; then
    echo "multi-remote"
    return 0
  fi
  echo "stock"
}

hal_matches_expected() {
  _want=$1
  _want_md5=${2:-}
  _bound=no
  grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1 && _bound=yes
  _md5=$(md5sum "$R$HAL_PATH" 2>/dev/null | awk '{ print $1 }')
  # the restart may have built the copy for USB Ethernet since _want was read
  case "$_want:$(expected_hal_kind)" in stock:two-screen|stock:shared-copy|multi-remote:two-screen|multi-remote:shared-copy) _want=shared-copy _want_md5= ;; esac
  case "$_want" in
    two-screen|shared-copy)
      _exp=${_want_md5:-$(md5sum "$R$HAL_REMOTES" 2>/dev/null | awk '{ print $1 }')}
      # or an earlier copy that rcS.local still binds
      [ "$_bound" = "yes" ] && [ -n "$_exp" ] &&
        { [ "$_md5" = "$_exp" ] || [ "$_md5" = "904560dfaa3dc84a175524c2a80ec240" ] || [ "$_md5" = "b23827aa94da1240f1442bd4821be144" ] || [ "$_md5" = "a9105d66f3e7c683ce670541629b831c" ]; }
      ;;
    multi-remote)
      _exp=${_want_md5:-$(md5sum "$R$HAL_MULTI" 2>/dev/null | awk '{ print $1 }')}
      [ "$_bound" = "yes" ] && [ -n "$_exp" ] && [ "$_md5" = "$_exp" ]
      ;;
    *) [ "$_bound" = "no" ] ;;
  esac
}

check_two_screen_load() {
  _out=$("$R$HAL_REMOTES" -h 2>&1; rc=$?; echo; echo "rc=$rc")
  if echo "$_out" | grep 'Usage:' >/dev/null 2>&1 &&
     echo "$_out" | grep '^rc=1$' >/dev/null 2>&1; then
    echo "two_screen_load_check=ok"
    return 0
  fi
  echo "two_screen_load_check=failed"
  die "The hub could not start $HAL_REMOTES; Melodious was left off and the hub was not restarted."
}

check_on() {
  [ -d "$R/data/codex" ] || die "Melodious isn't installed on this hub: /data/codex is missing."
  emit_boot_stamp
  _want=$(expected_hal_kind)
  echo "expected_hal=$_want"
  if [ "$_want" = "two-screen" ] || [ "$_want" = "shared-copy" ]; then
    check_two_screen_load
  fi
  _marker=absent
  [ -f "$R$MARKER" ] && _marker=present
  _legacy=absent
  [ -f "$R$LEGACY_MARKER" ] && _legacy=present
  echo "marker=$_marker"
  echo "legacy_marker=$_legacy"
  _webui=stopped
  ps_out | grep '[c]odex_webui' >/dev/null 2>&1 && _webui=running
  echo "webui=$_webui"
  if [ "$_marker" = "absent" ] && [ "$_legacy" = "absent" ] &&
     [ "$_webui" = "running" ] && hal_matches_expected "$_want"; then
    echo "already_on=yes"
  else
    echo "already_on=no"
  fi
}

apply_on() {
  [ -d "$R/data/codex" ] || die "Melodious isn't installed on this hub: /data/codex is missing."
  _want=$(expected_hal_kind)
  if [ "$_want" = "two-screen" ] || [ "$_want" = "shared-copy" ]; then
    check_two_screen_load
  fi
  trap '' HUP PIPE
  emit_boot_stamp
  rm -f "$R$MARKER" "$R$LEGACY_MARKER" || die "Couldn't remove $MARKER."
  if [ -e "$R$MARKER" ] || [ -e "$R$LEGACY_MARKER" ]; then
    die "Couldn't remove $MARKER."
  fi
  echo "expected_hal=$_want"
  echo "result=on"
}

verify_on() {
  _want=${1:-stock}
  emit_boot_stamp
  _missing=""
  add_missing() { _missing="${_missing:+$_missing, }$1"; }
  if [ -f "$R$MARKER" ]; then
    echo "marker=present"
    add_missing "marker=present"
  else
    echo "marker=absent"
  fi
  if [ -f "$R$LEGACY_MARKER" ]; then
    echo "legacy_marker=present"
    add_missing "legacy_marker=present"
  else
    echo "legacy_marker=absent"
  fi
  if ps_out | grep '[c]odex_webui' >/dev/null 2>&1; then
    echo "webui=running"
  else
    echo "webui=stopped"
    add_missing "webui=stopped"
  fi
  if grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1; then
    echo "hal_mount=bound"
  else
    echo "hal_mount=stock"
  fi
  _md5=$(md5sum "$R$HAL_PATH" 2>/dev/null | awk '{ print $1 }')
  echo "hal_md5=$_md5"
  echo "hal_gates=$(cat "$R$HAL_GATES" 2>/dev/null || true)"
  if ! hal_matches_expected "$_want" "${2:-}"; then
    add_missing "hal!=$_want"
  fi
  if [ -z "$_missing" ]; then
    echo "active_on=yes"
  else
    echo "active_on=no"
    echo "missing_on=$_missing"
  fi
}

MODE=${1:-}
FORCE=0
[ "${2:-}" = "--force" ] && FORCE=1

case "$MODE" in
  check) check_off "$FORCE" ;;
  apply) apply_off "$FORCE" ;;
  verify-off) report_off ;;
  check-on) check_on ;;
  apply-on) apply_on ;;
  verify-on) verify_on "${2:-stock}" "${3:-}" ;;
  *) echo "usage: $0 {check|apply} [--force] | verify-off | check-on | apply-on | verify-on <hal>" >&2; exit 2 ;;
esac
'@

function Step($Text) {
    Write-Host ""
    Write-Host "== $Text ==" -ForegroundColor Cyan
}

function Info($Text) {
    Write-Host "  $Text"
}

function KV($Text) {
    Write-Host $Text
}

function Warn-ExperimentalTurnOffOn {
    $line = "!" * 78
    Write-Host ""
    Write-Host $line
    foreach ($textLine in ($ExperimentalTurnOffWarning -split "`n")) {
        Write-Host "!! $textLine"
    }
    Write-Host $line
}

function Prompt-IfMissing([string]$Value, [string]$Label, [switch]$Required) {
    if ($Value) { return $Value }
    if ($NoPrompt) {
        if ($Required) { throw "$Label is required" }
        return ""
    }
    $v = Read-Host $Label
    $v = $v.Trim()
    if ($Required -and -not $v) { throw "$Label is required" }
    return $v
}

function Get-UserHome() {
    # USERPROFILE on Windows; HOME where pwsh runs on macOS and Linux.
    if ($env:USERPROFILE) { return $env:USERPROFILE }
    return $env:HOME
}

function Resolve-DefaultKeyPath() {
    $userHome = Get-UserHome
    if (-not $userHome) { return $null }
    $sshDir = Join-Path $userHome ".ssh"
    if (-not (Test-Path -LiteralPath $sshDir)) { return $null }
    $keys = Get-ChildItem -LiteralPath $sshDir -Filter "harmony_owner_*" -File |
        Where-Object { $_.Name -notlike "*.pub" } |
        Sort-Object LastWriteTime -Descending
    if (-not $keys) { return $null }
    return $keys[0].FullName
}

function Test-HubId([string]$Value) {
    return [bool]($Value -match '^[0-9]{4,}$')
}

function Get-KnownHubsByHost {
    # Host -> Hub ID for every hub the root tool has handed off on this machine.
    $found = @{}
    $knownPath = Join-Path (Join-Path ([string](Get-UserHome)) ".harmony-hub") "known_hubs.json"
    try {
        $known = Get-Content -LiteralPath $knownPath -Raw | ConvertFrom-Json
        foreach ($prop in $known.PSObject.Properties) {
            $id = [string]$prop.Value.hub_id
            if ((Test-HubId $id) -and -not $found.ContainsKey([string]$prop.Name)) {
                $found[[string]$prop.Name] = $id
            }
        }
    } catch {}
    $lastPath = Join-Path (Join-Path ([string](Get-UserHome)) ".harmony-hub") "last_root.json"
    try {
        $last = Get-Content -LiteralPath $lastPath -Raw | ConvertFrom-Json
        $id = [string]$last.hub_id
        $host_ = [string]$last.host
        if ((Test-HubId $id) -and $host_ -and -not $found.ContainsKey($host_)) { $found[$host_] = $id }
    } catch {}
    return $found
}

function Resolve-SavedHubId([string]$HubHost) {
    # Only host-scoped records are read. ~/.harmony-hub\hub_id.txt and
    # harmony_hub_id.txt hold whichever hub was rooted last, with no host and no
    # hub identity, so a second hub set up from the same machine inherited the
    # first hub's ID (#428). They are never read here.
    $userRoot = [string](Get-UserHome)
    $candidatePaths = @(
        (Join-Path (Join-Path $userRoot ".harmony-hub") "known_hubs.json"),
        (Join-Path (Join-Path $userRoot ".harmony-hub") "last_root.json")
    )
    foreach ($path in $candidatePaths) {
        if (-not (Test-Path -LiteralPath $path)) { continue }
        $name = Split-Path -Leaf $path
        if ($name -eq "known_hubs.json") {
            try {
                $known = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
            } catch { continue }
            $entry = $known.PSObject.Properties[$HubHost]
            if ($entry) {
                $hubId = [string]$entry.Value.hub_id
                if (Test-HubId $hubId) { return @{ HubId = $hubId; Source = $path } }
            }
            continue
        }
        if ($name -eq "last_root.json") {
            try {
                $last = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
            } catch { continue }
            if ([string]$last.host -eq $HubHost) {
                $hubId = [string]$last.hub_id
                if (Test-HubId $hubId) { return @{ HubId = $hubId; Source = $path } }
            }
            continue
        }
    }
    return $null
}

function Get-HubReportedHubIdCommand {
    # Remote shell snippet that prints what this hub reports as its own ID.
    return "cat /data/luaworks/provision/preferences 2>/dev/null || true"
}

function Get-ReportedHubIds([string]$Text) {
    # Hub IDs the hub itself reports in its provisioning preferences. cloudAuth
    # is domain;accountId;globalRemoteId;token: only the third field is a Hub
    # ID, the second is the Logitech account and is left out so an account
    # number can never be mistaken for this hub's ID.
    $ids = New-Object System.Collections.Generic.List[string]
    $add = {
        param([string]$Value)
        $v = $Value.Trim()
        if ((Test-HubId $v) -and -not $ids.Contains($v)) { $ids.Add($v) }
    }
    foreach ($m in [regex]::Matches($Text, '(?i)"?cloudAuth"?\s*[,=:]\s*"?([^"\n\r]+)')) {
        $parts = $m.Groups[1].Value.Split(';')
        if ($parts.Count -ge 3) { & $add $parts[2].Trim().Trim('"') }
    }
    $keys = "activeRemoteId|active_remote_id|remoteId|remote_id|hubId|hub_id|GlobalRemoteId|globalRemoteId|global_remote_id"
    foreach ($pattern in @('(?i)"(?:' + $keys + ')"\s*:\s*"?(\d{4,})"?', '(?i)\b(?:' + $keys + ')\s*[,=:]\s*"?(\d{4,})"?')) {
        foreach ($m in [regex]::Matches($Text, $pattern)) { & $add $m.Groups[1].Value }
    }
    return $ids.ToArray()
}

function Test-HubIdForTarget {
    # Why this Hub ID must not be written to this hub, or $null when it may be.
    # The hub's own report wins: when this hub reports the ID, it is this hub's
    # ID even if the known hubs still list it at another address (DHCP moved
    # the hub). It is refused as another hub's only when this hub does not
    # report it: it reports a different one, or none and a known hub at
    # another address has it.
    param(
        [string]$HubId,
        [string]$HubHost,
        [string]$Source,
        [string[]]$ReportedIds,
        [hashtable]$KnownHubs
    )
    if ($ReportedIds -contains $HubId) { return $null }
    if ($ReportedIds) {
        return "Hub ID $HubId is not this hub's ID: the hub at $HubHost reports $($ReportedIds -join ', '). This run stopped before writing anything. Re-run with -HubId $($ReportedIds[0])."
    }
    $otherHosts = @()
    foreach ($key in $KnownHubs.Keys) {
        if (($KnownHubs[$key] -eq $HubId) -and ($key -ne $HubHost)) { $otherHosts += $key }
    }
    if ($otherHosts.Count -gt 0) {
        $first = @($otherHosts | Sort-Object)[0]
        return "Hub ID $HubId already belongs to the hub at $first. Every hub needs its own Hub ID, so this run stopped before writing anything. Set up the hub at $HubHost with the ID that hub reports, or pass -HubId with it."
    }
    if ($Source -eq "saved") {
        return "Hub ID $HubId came from a saved file on this computer, and the hub at $HubHost does not report it, so it cannot be this hub's ID. This run stopped before writing anything. Pass -HubId with the ID this hub reports."
    }
    return $null
}

function Update-KnownHubsForReportedHubId {
    # Point the host-scoped records at the host that reports this Hub ID. A
    # hub that DHCP moved still reports its own ID, but known_hubs.json has
    # that ID at its old address; the hub itself is the authority, so the
    # stale entries are replaced with one for $HubHost (other hubs' entries
    # are kept), and a last_root.json naming a stale host gets the new one.
    # Best effort: a local file problem must not stop an install the hub
    # itself verified.
    param(
        [string]$HubId,
        [string]$HubHost,
        [hashtable]$KnownHubs
    )
    $staleHosts = @($KnownHubs.Keys | Where-Object { ($KnownHubs[$_] -eq $HubId) -and ($_ -ne $HubHost) } | Sort-Object)
    if ($staleHosts.Count -eq 0) { return }
    $configDir = Join-Path ([string](Get-UserHome)) ".harmony-hub"
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    try {
        $knownPath = Join-Path $configDir "known_hubs.json"
        $known = $null
        if (Test-Path -LiteralPath $knownPath) {
            try { $known = Get-Content -LiteralPath $knownPath -Raw | ConvertFrom-Json } catch { $known = $null }
        }
        if ($null -eq $known -or $known -isnot [System.Management.Automation.PSCustomObject]) {
            $known = [PSCustomObject]@{}
        }
        $moved = $null
        foreach ($staleHost in $staleHosts) {
            $prop = $known.PSObject.Properties[$staleHost]
            if ($prop) {
                if ($null -eq $moved) { $moved = $prop.Value }
                $known.PSObject.Properties.Remove($staleHost)
            }
        }
        if ($null -eq $moved -or $moved -isnot [System.Management.Automation.PSCustomObject]) {
            $moved = [PSCustomObject]@{ host = $HubHost; hub_id = $HubId }
        } else {
            if ($moved.PSObject.Properties["host"]) {
                $moved.PSObject.Properties["host"].Value = $HubHost
            } else {
                $moved | Add-Member -NotePropertyName "host" -NotePropertyValue $HubHost
            }
            if ($moved.PSObject.Properties["hub_id"]) {
                $moved.PSObject.Properties["hub_id"].Value = $HubId
            } else {
                $moved | Add-Member -NotePropertyName "hub_id" -NotePropertyValue $HubId
            }
        }
        $existing = $known.PSObject.Properties[$HubHost]
        if ($existing) {
            $existing.Value = $moved
        } else {
            $known | Add-Member -NotePropertyName $HubHost -NotePropertyValue $moved
        }
        if (-not (Test-Path -LiteralPath $configDir)) { New-Item -ItemType Directory -Path $configDir | Out-Null }
        [System.IO.File]::WriteAllText($knownPath, (($known | ConvertTo-Json -Depth 10) + "`n"), $utf8NoBom)

        $lastPath = Join-Path $configDir "last_root.json"
        if (Test-Path -LiteralPath $lastPath) {
            try {
                $last = Get-Content -LiteralPath $lastPath -Raw | ConvertFrom-Json
                if (($last -is [System.Management.Automation.PSCustomObject]) -and ([string]$last.hub_id -eq $HubId) -and ($staleHosts -contains [string]$last.host)) {
                    $last.PSObject.Properties["host"].Value = $HubHost
                    [System.IO.File]::WriteAllText($lastPath, (($last | ConvertTo-Json -Depth 10) + "`n"), $utf8NoBom)
                }
            } catch {}
        }
    } catch {
        Info "could not update the saved hub records for $HubHost ($($_.Exception.Message)); continuing"
        return
    }
    Info "the hub at $HubHost reports hub id $HubId, so the saved hub records now point $HubId at $HubHost (was $($staleHosts -join ', '))"
}

function Quote-ProcessArg([string]$Arg) {
    if ($null -eq $Arg) { return '""' }
    if ($Arg -match '^[A-Za-z0-9_./:@=,%+-]+$') { return $Arg }
    # Windows CRT / .NET ParseArgumentsIntoList rule: backslashes are literal
    # UNLESS they immediately precede a double quote, where each is doubled.
    # Accumulate backslash runs and emit them doubled only before a quote or
    # the closing quote; otherwise pass them through unchanged.
    $out = '"'
    $pending = 0
    foreach ($ch in $Arg.ToCharArray()) {
        if ($ch -eq '\') { $pending++; continue }
        if ($ch -eq '"') {
            $out += ('\' * ($pending * 2)) + '\"'
        } else {
            $out += ('\' * $pending) + $ch
        }
        $pending = 0
    }
    return $out + ('\' * ($pending * 2)) + '"'
}

function Remote-Quote([string]$Value) {
    # POSIX single quotes, as Python's shlex.quote: a ' inside becomes '\''.
    # (It used to become '""'"', which no shell reads as a quote: the
    # Harmony-NG restore script, the one value with a quote in it, broke.)
    return "'" + $Value.Replace("'", "'\''") + "'"
}

function Get-SshArgs() {
    $args = @(
        "-p", [string]$Port,
        "-i", $KeyPath,
        "-o", "IdentitiesOnly=yes",
        "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=accept-new",
        "-o", "ServerAliveInterval=10",
        "-o", "ServerAliveCountMax=3",
        "$SshUser@$HubHost"
    )
    return $args
}

# .NET Framework wraps a child's redirected stdin in a StreamWriter over
# [Console]::InputEncoding and flushes it as the child starts, which emits
# the encoding's preamble ahead of our bytes. On a UTF-8 console (chcp
# 65001, the Windows Terminal default) that prepends EF BB BF to every file
# streamed to the hub, so each staged candidate fails its MD5 check (#257).
# Switch to the BOM-less form before starting ssh; the caller restores the
# returned encoding (assigning InputEncoding also sets the console code
# page, which outlives this window if left changed). Returns $null when the
# current encoding has no preamble or the console cannot be queried.
function Set-BomlessStdinEncoding() {
    try {
        $current = [Console]::InputEncoding
        if ($current.GetPreamble().Length -eq 0) { return $null }
        [Console]::InputEncoding = [Text.UTF8Encoding]::new($false)
        return $current
    } catch { return $null }
}

function Invoke-RemoteRc([string]$Command, [byte[]]$InputBytes = $null, [int]$TimeoutMs = 90000) {
    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = "ssh"
    $allArgs = @((Get-SshArgs)) + @($Command)
    $psi.Arguments = (($allArgs | ForEach-Object { Quote-ProcessArg ([string]$_) }) -join " ")
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $proc = [System.Diagnostics.Process]::new()
    $proc.StartInfo = $psi
    $restoreInputEncoding = Set-BomlessStdinEncoding
    try {
        $proc.Start() | Out-Null
        if ($null -ne $InputBytes) {
            $stdin = $proc.StandardInput.BaseStream
            $stdin.Write($InputBytes, 0, $InputBytes.Length)
        }
        $proc.StandardInput.Close()
    } finally {
        if ($null -ne $restoreInputEncoding) {
            try { [Console]::InputEncoding = $restoreInputEncoding } catch {}
        }
    }
    $stdoutTask = $proc.StandardOutput.ReadToEndAsync()
    $stderrTask = $proc.StandardError.ReadToEndAsync()
    if (-not $proc.WaitForExit($TimeoutMs)) {
        try { $proc.Kill() } catch {}
        throw "ssh timed out after $TimeoutMs ms running: $Command"
    }
    $stdout = $stdoutTask.GetAwaiter().GetResult()
    $stderr = $stderrTask.GetAwaiter().GetResult()
    return @{ Code = $proc.ExitCode; Out = $stdout; Err = $stderr }
}

function Invoke-Remote([string]$Command, [byte[]]$InputBytes = $null, [int]$TimeoutMs = 90000) {
    $r = Invoke-RemoteRc $Command $InputBytes $TimeoutMs
    if ($r.Code -ne 0) {
        $message = "ssh failed with exit $($r.Code)`ncommand=$Command`nstdout=$($r.Out)`nstderr=$($r.Err)"
        if ($r.Err -like "*Permission denied*") { $message += "`n$SshKeyHint" }
        throw $message
    }
    return $r.Out
}

# Like Invoke-RemoteRc, with stdout kept as bytes (for reading a binary).
function Get-RemoteBytes([string]$Path, [int]$TimeoutMs = 120000) {
    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = "ssh"
    $allArgs = @((Get-SshArgs)) + @("cat $(Remote-Quote $Path)")
    $psi.Arguments = (($allArgs | ForEach-Object { Quote-ProcessArg ([string]$_) }) -join " ")
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $proc = [System.Diagnostics.Process]::new()
    $proc.StartInfo = $psi
    $restoreInputEncoding = Set-BomlessStdinEncoding
    try {
        $proc.Start() | Out-Null
        $proc.StandardInput.Close()
    } finally {
        if ($null -ne $restoreInputEncoding) {
            try { [Console]::InputEncoding = $restoreInputEncoding } catch {}
        }
    }
    $buffer = [IO.MemoryStream]::new()
    $copyTask = $proc.StandardOutput.BaseStream.CopyToAsync($buffer)
    $stderrTask = $proc.StandardError.ReadToEndAsync()
    if (-not $proc.WaitForExit($TimeoutMs)) {
        try { $proc.Kill() } catch {}
        throw "ssh timed out after $TimeoutMs ms reading $Path"
    }
    $copyTask.GetAwaiter().GetResult()
    $stderr = $stderrTask.GetAwaiter().GetResult()
    if ($proc.ExitCode -ne 0) { throw "could not read $Path from the hub (exit $($proc.ExitCode)): $($stderr.Trim())" }
    return ,$buffer.ToArray()
}

function Get-BytesMd5([byte[]]$Data) {
    $md5 = [Security.Cryptography.MD5]::Create()
    return ([BitConverter]::ToString($md5.ComputeHash($Data)) -replace "-", "").ToLowerInvariant()
}

# Hex to bytes by hand: Windows PowerShell 5.1 (.NET Framework) has no built-in for it.
function ConvertFrom-Hex([string]$Hex) {
    $bytes = New-Object byte[] ($Hex.Length / 2)
    for ($i = 0; $i -lt $bytes.Length; $i++) { $bytes[$i] = [Convert]::ToByte($Hex.Substring(2 * $i, 2), 16) }
    return ,$bytes
}

# The multi-remote hal from the hub's own /usr/bin/hal; fails closed.
function Get-PatchedHal([byte[]]$Data) {
    $patch = Get-Content -Raw -Encoding UTF8 (Join-Path $Payload $HalPatchFile) | ConvertFrom-Json
    $digest = Get-BytesMd5 $Data
    if ($digest -eq $patch.patched_md5) { return ,$Data }  # already the patched build (read while bind-mounted)
    if ($digest -ne $patch.stock_md5) {
        throw "$HalPath on this hub is not the hal build multi-remote supports (md5 $digest, expected $($patch.stock_md5) from firmware 4.15.600)"
    }
    $out = [byte[]]$Data.Clone()
    foreach ($edit in $patch.edits) {
        $offset = [Convert]::ToInt32($edit.offset.Substring(2), 16)
        $old = ConvertFrom-Hex $edit.stock
        $new = ConvertFrom-Hex $edit.patched
        for ($i = 0; $i -lt $old.Length; $i++) {
            if ($out[$offset + $i] -ne $old[$i]) { throw ("{0}: unexpected bytes at 0x{1:x}" -f $HalPath, $offset) }
        }
        [Array]::Copy($new, 0, $out, $offset, $new.Length)
    }
    if ((Get-BytesMd5 $out) -ne $patch.patched_md5) { throw "the patched hal does not match its expected md5" }
    return ,$out
}

function Get-HalRemotesPatchDoc() {
    $multiPatch = Get-Content -Raw -Encoding UTF8 (Join-Path $Payload $HalPatchFile) | ConvertFrom-Json
    $remotesPatch = Get-Content -Raw -Encoding UTF8 (Join-Path $Payload $HalRemotesPatchFile) | ConvertFrom-Json
    if ([string]$remotesPatch.stock_md5 -cne [string]$multiPatch.stock_md5) {
        throw "$(Split-Path -Leaf $HalRemotesPatchFile) is for another hal build"
    }
    return $remotesPatch
}

# The two-screen hal from the hub's own /usr/bin/hal; fails closed.
function Get-RemotesHal([byte[]]$Data) {
    $multiPatch = Get-Content -Raw -Encoding UTF8 (Join-Path $Payload $HalPatchFile) | ConvertFrom-Json
    $patch = Get-HalRemotesPatchDoc
    $digest = Get-BytesMd5 $Data
    if ($digest -eq $patch.patched_md5) { return ,$Data }  # already this build (read while bind-mounted)
    if ($digest -eq $multiPatch.patched_md5) {
        # The multi-remote copy is bound: take its edits back out to get the stock file.
        $undone = [byte[]]$Data.Clone()
        foreach ($edit in $multiPatch.edits) {
            $offset = [Convert]::ToInt32($edit.offset.Substring(2), 16)
            $old = ConvertFrom-Hex $edit.stock
            $new = ConvertFrom-Hex $edit.patched
            for ($i = 0; $i -lt $new.Length; $i++) {
                if ($undone[$offset + $i] -ne $new[$i]) { throw ("{0}: unexpected bytes at 0x{1:x}" -f $HalPath, $offset) }
            }
            [Array]::Copy($old, 0, $undone, $offset, $old.Length)
        }
        $Data = $undone
        $digest = Get-BytesMd5 $Data
    }
    $older = ($HalRemotesOldMd5s -contains $digest)  # every byte it changed, this build writes too
    if ($digest -ne $patch.stock_md5 -and -not $older) {
        throw "$HalPath on this hub is not the hal build two-screen supports (md5 $digest, expected $($patch.stock_md5) from firmware 4.15.600). If another copy of hal is bound over it, restart the hub into the stock hal first."
    }
    $out = [byte[]]$Data.Clone()
    foreach ($edit in $patch.edits) {
        $offset = [Convert]::ToInt32($edit.offset.Substring(2), 16)
        $new = ConvertFrom-Hex $edit.patched
        if ($null -ne $edit.PSObject.Properties["stock"] -and -not $older) {
            $old = ConvertFrom-Hex $edit.stock
            for ($i = 0; $i -lt $old.Length; $i++) {
                if ($out[$offset + $i] -ne $old[$i]) { throw ("{0}: unexpected bytes at 0x{1:x}" -f $HalPath, $offset) }
            }
        }
        [Array]::Copy($new, 0, $out, $offset, $new.Length)
    }
    if ($out.Length -ne $Data.Length -or (Get-BytesMd5 $out) -ne $patch.patched_md5) {
        throw "the two-screen hal does not match its expected md5"
    }
    return ,$out
}

function Test-TcpPort([string]$TargetHost, [int]$TargetPort, [int]$TimeoutMs = 1200) {
    $client = [System.Net.Sockets.TcpClient]::new()
    try {
        $task = $client.ConnectAsync($TargetHost, $TargetPort)
        return $task.Wait($TimeoutMs) -and $client.Connected
    } catch {
        return $false
    } finally {
        $client.Dispose()
    }
}

function Wait-TcpPort([string]$TargetHost, [int]$TargetPort, [int]$Seconds, [string]$Label) {
    $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-TcpPort $TargetHost $TargetPort) {
            Info "$Label is reachable on port $TargetPort"
            return
        }
        Start-Sleep -Seconds 2
    }
    throw "$Label did not become reachable on port $TargetPort within $Seconds seconds"
}

function Get-LocalMd5([string]$Path) {
    return (Get-FileHash -Algorithm MD5 -LiteralPath $Path).Hash.ToLowerInvariant()
}

function Get-BinManifestNames() {
    # Canonical install list: payload/bin/MANIFEST.txt (same source as tools/payload_bin_inventory.mjs).
    $manifestPath = Join-Path $Payload "bin/MANIFEST.txt"
    $names = @()
    Get-Content -LiteralPath $manifestPath | ForEach-Object {
        if ($_ -match '^([0-9a-fA-F]{32})\s+(\S+)\s*$') { $names += $Matches[2] }
    }
    if ($names.Count -eq 0) { throw "no binaries listed in $manifestPath" }
    foreach ($name in $names) {
        $local = Join-Path $Payload "bin/$name"
        if (-not (Test-Path -LiteralPath $local)) { throw "MANIFEST lists $name but $local is missing" }
    }
    return $names
}

function Build-MqttConfig() {
    $enabled = (-not $MqttDisabled) -and [bool]$MqttBroker
    $cfg = [ordered]@{
        enabled = $enabled
        name = "Harmony Hub"
        clientId = $MqttClientId
        baseTopic = $MqttBaseTopic.Trim('/')
        discoveryPrefix = $MqttDiscoveryPrefix.Trim('/')
        haDiscovery = $true
        pollSeconds = 10
        keepAlive = 60
        broker = [ordered]@{
            host = [string]$MqttBroker
            port = [int]$MqttPort
            username = [string]$MqttUser
            password = [string]$MqttPassword
        }
    }
    return ($cfg | ConvertTo-Json -Compress -Depth 8) + "`n"
}

$ScriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$Payload = Join-Path $ScriptRoot "payload"

# ------------------------------------------------------------- shared state
$Stage = ""
$Candidates = [System.Collections.ArrayList]::new()
$Probe = @{}
$HandoffEstimate = 0
$ForwardTotal = 0
$RollbackTotal = 0
$StagedTotal = 0
$RamFreeBytes = 0
$RamRequiredBytes = 0
# #453: where the candidates and the rollback copies are staged ("ram" under
# /var/volatile, or "cache" on the mtd5 flash) and the numbers behind it.
$WorkRoot = ""
$StagePlacement = "ram"
$IsKernel6 = $false
$CacheAvail = $null
$CacheTotal = 0
$CacheNote = ""
$CacheOtaNote = ""
$CacheSpaceNote = ""
$PlacementShortfall = 0
# #453 batches: @{ Cands; Where } each; the one installing now, and its index.
$Batches = @()
$CurrentBatch = $null
$BatchIndex = 0
$PlacementReason = ""
$Verdict = $VerdictValidation
$VerdictReasons = [System.Collections.ArrayList]::new()
$Generations = @{ handoff = 0; resource = 0; settings = 0; update = 0 }
$HandoffDirs = [System.Collections.ArrayList]::new()
$Changed = [System.Collections.ArrayList]::new()
$NewCopies = [System.Collections.ArrayList]::new()
$ResolvedHubId = ""
$FirstInstall = $false
$PreserveStage = $false
# Flash, from codex_flash_free; $FlashAvail stays $null when it couldn't be measured.
$FlashHelperRemote = ""
$FlashAvail = $null
$FlashTotal = 0
$FlashWritten = 0
$FlashRequired = 0
$FlashReleased = 0
$FlashNote = ""
# Files a running process has open ($HeldOpenScan): replacing one keeps its
# old copy's flash until that process stops.
$HeldOpenPaths = [System.Collections.ArrayList]::new()
# Capacity plan chosen by Build-Plans (Set-InstallPlan): the normal
# two-phase commit, or the sequential low-flash install (#411).
$InstallMode = "two-phase"
$HandoffOnFlash = $true
$HandoffRamDir = ""
$Tier2Dests = @()
# Destinations whose old copy this run really freed before writing the new
# one: planned tier 2, or tier 1 that ran out of flash.
$Tier2Used = [System.Collections.ArrayList]::new()
$PlanFits = $true
$PlanPruneCredit = [long]0
$PlanNeedsPrune = $false
$PrunedToOne = $false
$FlashShortfallBytes = [long]0
$CopiesFlash = [long]0
# Backup generations by kind from the last scan: kind -> oldest-first
# (@{Path; Bytes; Files}); update-backups are never listed here.
$BackupGensByKind = @{}
# "preflight" when the measured check blocked, "phase1" when a copy failed.
$CapacityStage = ""
$RootToolStages = [System.Collections.ArrayList]::new()
# Size of /pkg/moosehead, or $null when the hub has no Extender package.
$MooseheadBytes = $null
$MooseheadFiles = [long]0
# Inode of each Dropbear copy, by path.
$DropbearCopies = @{}
# Hard-link count of each, by path.
$DropbearLinks = @{}
# Dead legacy data items (@{Class; Path; Bytes; Files}) and temp probe paths.
$LegacyItems = [System.Collections.ArrayList]::new()
$TempProbePaths = @()
# USB Ethernet driver modules (usb_eth_service.sh loads them from here), and
# the module names in the hub's /proc/modules, read once when needed.
$UsbNetModulesDir = "/data/codex/modules/usb-net/"
$script:LoadedModules = $null
$MqttExplicitSupplied = ($PSBoundParameters.ContainsKey("MqttBroker") -or
    $PSBoundParameters.ContainsKey("MqttPort") -or
    $PSBoundParameters.ContainsKey("MqttUser") -or
    $PSBoundParameters.ContainsKey("MqttPassword") -or
    $PSBoundParameters.ContainsKey("MqttBaseTopic") -or
    $PSBoundParameters.ContainsKey("MqttDiscoveryPrefix") -or
    $PSBoundParameters.ContainsKey("MqttClientId") -or
    $PSBoundParameters.ContainsKey("MqttDisabled"))

# ------------------------------------------------------------- candidates

function New-Candidate([string]$Dest, [string]$Mode, [string]$Kind,
    [string]$Local = $null, [string]$Text = $null,
    [switch]$Sensitive, [string]$Condition = "always", [byte[]]$Blob = $null,
    [scriptblock]$Fetcher = $null, [int]$KnownBytes = 0, [string]$KnownMd5 = "", [int]$KnownFlash = 0) {
    return [PSCustomObject]@{
        Dest = $Dest
        Mode = $Mode
        Kind = $Kind
        Local = $Local
        Text = $Text
        # bytes built at install time (the multi-remote hal)
        Blob = $Blob
        # Fetched at upload time, in memory (Dropbear); Known* plan without it.
        Fetcher = $Fetcher
        KnownBytes = $KnownBytes
        KnownMd5 = $KnownMd5
        KnownFlash = $KnownFlash
        Sensitive = [bool]$Sensitive
        Condition = $Condition
        Bytes = 0
        Md5 = ""
        FlashBytes = 0
        Action = "replace"
        StagedName = ""
        # An identical (or, for Dropbear, equivalent) file already on the hub
        # that phase 1 hard-links, and the MD5 and size it has.
        LinkSource = ""
        LinkMd5 = ""
        LinkBytes = 0
        # phase 1 linked it rather than copying the payload
        Linked = $false
        Staged = $false
    }
}

function Get-CandidateData($Cand) {
    if ($null -ne $Cand.Blob) { return ,$Cand.Blob }
    if ($Cand.Fetcher) {
        $Cand.Blob = & $Cand.Fetcher
        return ,$Cand.Blob
    }
    if ($Cand.Local) { return [IO.File]::ReadAllBytes($Cand.Local) }
    return [Text.Encoding]::UTF8.GetBytes([string]$Cand.Text)
}

function Get-FlashEstimateSize([long]$Size, [string]$Name) {
    # Safe upper bound before the bytes are fetched: every page stored raw.
    $total = [long](($Jffs2DirentHeader + [Text.Encoding]::UTF8.GetByteCount($Name) + 3) -band -bnot 3)
    for ($done = 0; $done -lt $Size; $done += $Jffs2Page) {
        $page = [Math]::Min($Jffs2Page, $Size - $done)
        $total += ($Jffs2NodeHeader + $page + 3) -band -bnot 3
    }
    return $total
}

function Get-FlashEstimate([byte[]]$Data, [string]$Name) {
    # Bytes a new file takes on the hub's jffs2: one zlib node per 4 KiB page,
    # stored raw when that is smaller, plus the directory entry; nodes are
    # 4-byte aligned (flash_estimate in install_webui.py). jffs2 uses zlib
    # level 3. .NET's Optimal (level 6) lands within about 3% of it; Fastest
    # is zlib-ng's quick mode on PowerShell 7 and overshoots by about 25%.
    $total = [long](($Jffs2DirentHeader + [Text.Encoding]::UTF8.GetByteCount($Name) + 3) -band -bnot 3)
    for ($start = 0; $start -lt $Data.Length; $start += $Jffs2Page) {
        $len = [Math]::Min($Jffs2Page, $Data.Length - $start)
        $ms = [IO.MemoryStream]::new()
        $ds = [IO.Compression.DeflateStream]::new($ms, [IO.Compression.CompressionLevel]::Optimal, $true)
        $ds.Write($Data, $start, $len)
        $ds.Dispose()
        # zlib wraps raw deflate in a 2-byte header and a 4-byte checksum.
        $stored = [Math]::Min([long]$ms.Length + 6, [long]$len)
        $total += ($Jffs2NodeHeader + $stored + 3) -band -bnot 3
    }
    return $total
}

function Get-FlashMargin([long]$Estimate) {
    return [long]($FlashMarginBytes + [Math]::Floor($Estimate * $FlashMarginPercent / 100))
}

function Format-KB([long]$Value) {
    return "$([long][Math]::Floor(($Value + 1023) / 1024)) KB"
}

function Add-Candidate($Cand) {
    if ($Cand.KnownBytes -gt 0 -and $Cand.KnownMd5) {
        $Cand.Bytes = [long]$Cand.KnownBytes
        $Cand.Md5 = [string]$Cand.KnownMd5
        if ($Cand.KnownFlash -gt 0) {
            $Cand.FlashBytes = [long]$Cand.KnownFlash
        } else {
            $Cand.FlashBytes = Get-FlashEstimateSize $Cand.Bytes (($Cand.Dest.Split('/')[-1]) + $NewSuffix)
        }
    } else {
        $data = Get-CandidateData $Cand
        $Cand.Bytes = $data.Length
        $md5 = [System.Security.Cryptography.MD5]::Create()
        $Cand.Md5 = [BitConverter]::ToString($md5.ComputeHash($data)).Replace("-", "").ToLowerInvariant()
        $Cand.FlashBytes = Get-FlashEstimate $data (($Cand.Dest.Split('/')[-1]) + $NewSuffix)
    }
    $Candidates.Add($Cand) | Out-Null
}

function Test-MqttExplicit() {
    return $script:MqttExplicitSupplied
}

# A guard that can't be written stops the check (guard-failed): without it,
# nothing blocks a pair between the check and the reboot.
function Get-MultiRemoteOffCheckCommand([bool]$Guard) {
    $touch = if ($Guard) { "elif ! touch $MultiRemotePending; then echo guard-failed; " } else { "" }
    return "if ! grep ' $HalPath ' /proc/mounts >/dev/null 2>&1 || grep '^.0' $HalGates >/dev/null 2>&1; " +
        "then echo inactive; " +
        "${touch}elif ps | grep '[r]f.pairing' >/dev/null 2>&1; then echo pairing; " +
        "else /data/codex/bin/codex_hal_ltcp rf.info '{}' 8 2>&1; fi"
}

# Models without a screen paired more than once in hal's rf.info answer, as
# "16414 (slots 1, 2)"; "" when none; $null when it isn't a valid answer.
function Get-RfDuplicateModels([string]$Reply) {
    $start = $Reply.IndexOf("{")
    if ($start -lt 0) { return $null }
    try { $doc = $Reply.Substring($start) | ConvertFrom-Json } catch { return $null }
    if ($null -eq $doc -or $doc.code -ne 200 -or $null -eq $doc.data) { return $null }
    $slots = [ordered]@{}
    foreach ($dev in @($doc.data.Devices)) {
        if ($null -eq $dev) { continue }
        $id = [string]$dev.EquadID
        if ($NoScreenEquads -contains $id) {
            if (-not $slots.Contains($id)) { $slots[$id] = New-Object System.Collections.ArrayList }
            [void]$slots[$id].Add([string]$dev.DeviceIndex)
        }
    }
    $dups = @($slots.Keys | Where-Object { $slots[$_].Count -gt 1 } | ForEach-Object { "$_ (slots $($slots[$_] -join ', '))" })
    return ($dups -join "; ")
}

function Get-HalBoundCommand() {
    # The two-screen copy mounts there too: its gates say whether it carries multi-remote.
    return "if grep ' $HalPath ' /proc/mounts >/dev/null 2>&1 && ! grep '^.0' /var/run/codex_hal_gates >/dev/null 2>&1; then echo bound; else echo stock; fi"
}

function Test-HalBound() {
    $out = (Invoke-Remote (Get-HalBoundCommand) $null 30000).Trim()
    if ($out -ne "bound" -and $out -ne "stock") { throw "couldn't tell whether the multi-remote hal runs: $out" }
    return ($out -eq "bound")
}

function Get-TwoScreenWanted() {
    if ($TwoScreen -and $TwoScreenSettings.Contains($TwoScreen)) { return "on" }
    return $TwoScreen
}

function Get-RunningHalCommand() {
    return "md5sum $HalPath 2>/dev/null; echo gates=`$(cat $HalGates 2>/dev/null); " +
        "echo multi=`$(cat $MultiRemoteConf 2>/dev/null); " +
        "if [ -f $HalMultiDest ]; then echo multi_copy=yes; else echo multi_copy=no; fi"
}

function Get-HalLoadCheckCommand() {
    # hal's usage text ends without a newline: put the exit status on its own line.
    return "$HalRemotesDest -h 2>&1; rc=`$?; echo; echo rc=`$rc"
}

function Get-RunningHal() {
    $out = Invoke-Remote (Get-RunningHalCommand) $null 60000
    $lines = @($out -split "`r?`n")
    $firstTokens = if ($lines.Count -gt 0 -and $lines[0].Trim()) { @($lines[0].Trim() -split "\s+") } else { @() }
    $digest = if ($firstTokens.Count -gt 0) { $firstTokens[0] } else { "" }
    $facts = @{}
    foreach ($line in $lines) {
        $eq = $line.IndexOf("=")
        if ($eq -gt 0) {
            $k = $line.Substring(0, $eq)
            if (-not $k.Contains(" ")) {
                $facts[$k] = $line.Substring($eq + 1)
            }
        }
    }
    if ($digest.Length -ne 32 -or -not $facts.ContainsKey("gates")) {
        throw "couldn't tell which hal runs: $out"
    }
    return @{ Digest = $digest; Facts = $facts }
}

# USB Ethernet is switched on, read as rcS.local reads it.
function Get-UsbEthOn() {
    $r = Invoke-RemoteRc "cat $UsbEthConf 2>/dev/null" $null 30000
    return ($r.Code -eq 0 -and (@($r.Out -split "`r?`n") -ccontains "ENABLED=1"))
}

# The copy is being written for USB Ethernet, not for -TwoScreen on.
function Test-UsbEthHalStaged() {
    if ((Get-TwoScreenWanted) -eq "on") { return $false }
    return [bool](Get-ActiveCandidates | Where-Object { $_.Dest -ceq $HalRemotesDest })
}

# Leave the USB Ethernet copy out rather than block the whole update.
function Remove-UsbEthHalWithoutRoom() {
    if (-not (Test-UsbEthHalStaged) -or $null -eq $script:FlashAvail -or $script:FlashAvail -ge $HalRemotesFlashNeed) { return }
    foreach ($cand in @($Candidates | Where-Object { $_.Dest -ceq $HalRemotesDest })) { $Candidates.Remove($cand) }
    Info "USB Ethernet: remote sync with Wi-Fi off was not set up. It needs $([int]($HalRemotesFlashNeed / 1024)) KB of free flash and the hub has $([int]($script:FlashAvail / 1024)) KB."
}

# -TwoScreen, or -MultiRemote on a hub that runs the two-screen hal: record
# which hal runs ($script:RunningHal decides the reboot as much as the files
# do), and refuse the two cases that would leave multi-remote switched on with
# no hal copy to carry it.
function Test-TwoScreen() {
    if (-not ($TwoScreen -or $MultiRemote)) { return }
    $probe = Get-RunningHal
    $script:RunningHal = $probe.Digest
    $script:RunningHalFacts = $probe.Facts
    $active = ([string]$script:RunningHalFacts["gates"]).StartsWith("1")
    if ($TwoScreen) {
        KV ("two_screen_active=" + $(if ($active) { "yes" } else { "no" }))
        $gates = if ($script:RunningHalFacts["gates"]) { $script:RunningHalFacts["gates"] } else { "none" }
        KV "two_screen_gates=$gates"
    }
    $multiAfter = if ($MultiRemote) { $MultiRemote -eq "on" } else { $script:RunningHalFacts["multi"] -eq "1" }
    $noMultiCopy = ($script:RunningHalFacts["multi_copy"] -ne "yes")
    if ($active -and $MultiRemote -eq "on" -and $noMultiCopy -and $TwoScreen -eq "off") {
        throw "-MultiRemote on with -TwoScreen off refused: the multi-remote copy can only be built from the stock hal, and the two-screen hal is running. Turn two-screen off first, then run -MultiRemote on."
    }
    if ($TwoScreen -eq "off" -and $multiAfter -and $noMultiCopy) {
        throw "-TwoScreen off refused: multi-remote is on and only the two-screen hal carries it ($HalMultiDest is missing), so the hub would restart into the stock hal with two remotes of one model allowed to be paired. Turn multi-remote off as well (-MultiRemote off -TwoScreen off), then turn it back on by itself."
    }
    if ($TwoScreen -eq "off") {
        Info "Remotes with a screen that are paired stay paired. The stock hal serves one of them at a time, so unpair all but one in Settings -> Remotes."
    }
}

# -MultiRemote off while the multi-remote hal runs: refuse unless the slot
# table holds no two remotes of one model. Also records whether the copy runs
# now ($script:HalBound), which decides the reboot as much as the files do.
function Test-MultiRemoteOff() {
    if ($MultiRemote -eq "on") {
        $script:HalBound = Test-HalBound
        KV ("multi_remote_active=" + $(if ($script:HalBound) { "yes" } else { "no" }))
    }
    if ($MultiRemote -ne "off") { return }
    if ($MultiRemoteForce) {
        # force-off: for a radio that stopped answering, check nothing that
        # needs hal. The guard is best effort; the reboot follows at once.
        $script:HalBound = Test-HalBound
        KV ("multi_remote_active=" + $(if ($script:HalBound) { "yes" } else { "no" }))
        if ($script:HalBound -and $NoApplyCloudRestart) {
            throw "-MultiRemote force-off refused: the multi-remote hal is running, and -NoApplyCloudRestart would keep it running; leave out -NoApplyCloudRestart"
        }
        if ($script:HalBound -and -not $PreflightOnly) {
            Invoke-Remote "touch $MultiRemotePending 2>/dev/null; true" $null 30000 | Out-Null
        }
        KV "multi_remote_off_check=forced"
        Info "WARNING: force-off skips the radio check: if two remotes of one model are still paired, the stock hal hangs on them too. Turn it back on (-MultiRemote on), unpair the extra remote, then turn it off."
        return
    }
    # Without the reboot the multi-remote hal keeps running on setting 0, and
    # once the guard lapses a pair could add a duplicate that the stock hal
    # hangs on at the next boot: refuse that before writing anything.
    $guard = (-not $PreflightOnly) -and (-not $NoApplyCloudRestart)
    $out = (Invoke-Remote (Get-MultiRemoteOffCheckCommand $guard) $null 60000).Trim()
    $script:HalBound = ($out -ne "inactive")
    if ($out -eq "inactive") { KV "multi_remote_off_check=inactive"; return }
    $problem = ""
    if ($NoApplyCloudRestart) {
        $problem = "the multi-remote hal is running, and -NoApplyCloudRestart would keep it running after the setting is saved, with nothing to stop a second remote of one model being paired before the stock hal starts; leave out -NoApplyCloudRestart so the hub restarts"
    } elseif ($out -eq "guard-failed") {
        $problem = "the hub couldn't write $MultiRemotePending, which blocks new pairings until it restarts"
    } elseif ($out -eq "pairing") {
        $problem = "a pairing window is open on the hub; try again when it closes"
    } else {
        $dups = Get-RfDuplicateModels $out
        if ($null -eq $dups) {
            $problem = "the hub's radio didn't list its paired remotes"
        } elseif ($dups) {
            $problem = "more than one remote of the same model is paired (EquadID $dups); the stock hal can't run two of one model, so unpair the extra ones first (Settings -> Remotes)"
        }
    }
    if ($problem) {
        if ($guard) { Invoke-Remote "rm -f $MultiRemotePending" $null 30000 | Out-Null }
        throw "-MultiRemote off refused: $problem"
    }
    KV "multi_remote_off_check=ok"
}

function Build-Inventory() {
    $binNames = Get-BinManifestNames
    foreach ($name in $binNames) {
        if ($name -eq "codex_webui") { continue }  # installed last
        Add-Candidate (New-Candidate "/data/codex/bin/$name" "755" "binary" -Local (Join-Path $Payload "bin/$name"))
    }
    Add-Candidate (New-Candidate "/usr/sbin/dropbear" "755" "binary" -Local (Join-Path $Payload "scripts/dropbear"))
    Add-Candidate (New-Candidate "/usr/sbin/dropbearkey" "755" "binary" -Local (Join-Path $Payload "scripts/dropbearkey"))
    # Dropbear itself is fetched from the release, in memory, only when the
    # hub does not already run one of our builds or the root tool's copy can't
    # be linked. The hub zip no longer carries it (antivirus false positives).
    Add-Candidate (New-Candidate $DropbearDest "755" "binary" -Fetcher { Resolve-DropbearBytes } -KnownBytes $DropbearSize -KnownMd5 $DropbearPinMd5 -KnownFlash $DropbearFlashBytes)

    Add-Candidate (New-Candidate "/data/codex/init.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/init.sh"))
    Add-Candidate (New-Candidate "/data/codex/offline_egress_guard.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/offline_egress_guard.sh"))
    Add-Candidate (New-Candidate "/data/codex/recovery_ap.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/recovery_ap.sh"))
    Add-Candidate (New-Candidate "/data/codex/codex_breadcrumb.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/codex_breadcrumb.sh"))
    Add-Candidate (New-Candidate "/data/codex/bundled_plugins.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/bundled_plugins.sh"))
    Add-Candidate (New-Candidate "/data/codex/ble_service.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/ble_service.sh"))
    Add-Candidate (New-Candidate "/data/codex/hubd_service.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/hubd_service.sh"))
    Add-Candidate (New-Candidate "/data/codex/androidtv-input-presets.json" "644" "runtime" -Local (Join-Path $Payload "androidtv/input-presets.json"))
    Add-Candidate (New-Candidate "/data/codex/usb_eth_service.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/usb_eth_service.sh"))
    Add-Candidate (New-Candidate "/data/codex/usb_port_service.sh" "755" "runtime" -Local (Join-Path $Payload "scripts/usb_port_service.sh"))
    # The 2.6.31 USB Ethernet modules are dead on a Linux 6.18 hub (the dongle
    # set on mtd5 supplies them): a 6.18 hub does not get them.
    if (-not $IsKernel6) {
        Add-Candidate (New-Candidate "/data/codex/modules/usb-net/r8152.ko" "644" "runtime" -Local (Join-Path $Payload "modules/usb-net/r8152.ko"))
        Add-Candidate (New-Candidate "/data/codex/modules/usb-net/usbnet.ko" "644" "runtime" -Local (Join-Path $Payload "modules/usb-net/usbnet.ko"))
        Add-Candidate (New-Candidate "/data/codex/modules/usb-net/asix.ko" "644" "runtime" -Local (Join-Path $Payload "modules/usb-net/asix.ko"))
        Add-Candidate (New-Candidate "/data/codex/modules/usb-net/cdc_ether.ko" "644" "runtime" -Local (Join-Path $Payload "modules/usb-net/cdc_ether.ko"))
        Add-Candidate (New-Candidate "/data/codex/modules/usb-net/cdc_ncm.ko" "644" "runtime" -Local (Join-Path $Payload "modules/usb-net/cdc_ncm.ko"))
        Add-Candidate (New-Candidate "/data/codex/modules/usb-net/ax88179_178a.ko" "644" "runtime" -Local (Join-Path $Payload "modules/usb-net/ax88179_178a.ko"))
        Add-Candidate (New-Candidate "/data/codex/modules/usb-net/README.md" "644" "runtime" -Local (Join-Path $Payload "modules/usb-net/README.md"))
    }
    Add-Candidate (New-Candidate "/etc/init.d/rcS.local" "755" "runtime" -Local (Join-Path $Payload "scripts/rcS.local"))
    if (-not $SkipCloudSuppression) {
        Add-Candidate (New-Candidate "/opt/luaworks/tasks/connectserver/netservicestarter.lua" "644" "runtime" -Local (Join-Path $Payload "scripts/netservicestarter.lua"))
    }
    Add-Candidate (New-Candidate "/pkg/codexactivity/codexactivity.lua" "644" "plugin" -Local (Join-Path $Payload "activity/codexactivity.lua"))
    Add-Candidate (New-Candidate "/pkg/codexmqtt/codexmqtt.lua" "644" "plugin" -Local (Join-Path $Payload "mqtt/codexmqtt.lua"))
    Add-Candidate (New-Candidate "/pkg/haautomation/haautomation.lua" "644" "plugin" -Local (Join-Path $Payload "haautomation/haautomation.lua"))

    # Configuration: generated only in clean mode or when explicitly supplied.
    if ($CleanInstall -or $HubId) {
        Add-Candidate (New-Candidate "/data/codex/hub_id" "644" "config" -Text "$ResolvedHubId`n")
    }
    if ($CleanInstall) {
        $blocker = "1`n"
        if ($SkipCloudSuppression) { $blocker = "0`n" }
        Add-Candidate (New-Candidate "/data/codex/cloud_blocker.conf" "644" "config" -Text $blocker)
    } elseif (-not $SkipCloudSuppression) {
        # Without the file, codex_webui and netservicestarter.lua treat the
        # cloud as blocked but the egress guard and the activity writer
        # don't: create it, and keep whatever value is already there.
        Add-Candidate (New-Candidate "/data/codex/cloud_blocker.conf" "644" "config" -Text "1`n" -Condition "if-missing")
    }
    Add-Candidate (New-Candidate "/etc/tdeenable" "644" "config" -Text "1`n" -Condition "if-missing")
    Add-Candidate (New-Candidate "/pkg/codexactivity/manifest.json" "644" "config" -Text ('{"plugin":"codexactivity"}' + "`n") -Condition "if-missing")
    Add-Candidate (New-Candidate "/pkg/codexmqtt/manifest.json" "644" "config" -Text ('{"plugin":"codexmqtt"}' + "`n") -Condition "if-missing")
    Add-Candidate (New-Candidate "/pkg/haautomation/manifest.json" "644" "config" -Text ('{"plugin":"haautomation"}' + "`n") -Condition "if-missing")
    # Multiple remotes of one model: only when asked, either way.
    $halRead = if ($MultiRemote -eq "on" -or (Get-TwoScreenWanted) -eq "on") { Get-RemoteBytes $HalPath } elseif ($script:UsbEth) { Get-RemoteBytes $HalPath } else { [byte[]]@() }
    if ($MultiRemote -eq "on") {
        $remotesPatch = Get-HalRemotesPatchDoc
        if ((Get-BytesMd5 $halRead) -cne [string]$remotesPatch.patched_md5) {
            # Gates mean the two-screen copy is bound, and it carries multi-remote.
            if (-not $script:RunningHalFacts["gates"]) {
                $hal = Get-PatchedHal $halRead
                Add-Candidate (New-Candidate $HalMultiDest "755" "binary" -Blob $hal)
            }
        }
        # else the two-screen hal runs and carries multi-remote; its own copy
        # can only be built from the stock hal (Test-TwoScreen).
        Add-Candidate (New-Candidate $MultiRemoteConf "644" "config" -Text "1`n")
    } elseif ($MultiRemote -eq "off") {
        # The copy itself goes after a successful install (rcS.local at the next boot).
        Add-Candidate (New-Candidate $MultiRemoteConf "644" "config" -Text "0`n")
    }
    # Key-only SSH: only when asked, either way.
    if ($SshKeyOnly -eq "on") {
        Add-Candidate (New-Candidate $SshKeyOnlyConf "644" "config" -Text "1`n")
    } elseif ($SshKeyOnly -eq "off") {
        Add-Candidate (New-Candidate $SshKeyOnlyConf "644" "config" -Text "0`n")
    }
    # Two remotes with a screen: only when asked, either way.
    if ($TwoScreen -and $TwoScreenSettings.Contains($TwoScreen)) {
        $remotesHal = Get-RemotesHal $halRead
        Add-Candidate (New-Candidate $HalRemotesDest "755" "binary" -Blob $remotesHal)
        Add-Candidate (New-Candidate $TwoScreenConf "644" "config" -Text "$($TwoScreenSettings[$TwoScreen])`n")
        Add-Candidate (New-Candidate $HalRemotesTries "644" "config" -Text "0`n")
    } elseif ($TwoScreen -eq "off") {
        # rcS.local deletes the copy at the next boot.
        Add-Candidate (New-Candidate $TwoScreenConf "644" "config" -Text "0`n")
    }
    # USB Ethernet (#705); -TwoScreen on has built the copy already.
    if ($script:UsbEth -and -not ($TwoScreen -and $TwoScreenSettings.Contains($TwoScreen))) {
        try {
            $ethHal = Get-RemotesHal $halRead
        } catch {
            $ethHal = $null
            Info "USB Ethernet is on, but remote sync with Wi-Fi off was not set up: $($_.Exception.Message)"
        }
        if ($null -ne $ethHal) {
            Add-Candidate (New-Candidate $HalRemotesDest "755" "binary" -Blob $ethHal)
            Add-Candidate (New-Candidate $HalRemotesTries "644" "config" -Text "0`n")
        }
    }
    # Custom NTP servers: only when asked; an empty file means the defaults.
    if ($null -ne $script:NtpServers) {
        $ntpText = ($script:NtpServers | ForEach-Object { "$_`n" }) -join ""
        Add-Candidate (New-Candidate $NtpServersConf "644" "config" -Text $ntpText)
    }
    if ($CleanInstall -or (Test-MqttExplicit)) {
        Add-Candidate (New-Candidate "/data/codexmqtt/config.json" "600" "config" -Text (Build-MqttConfig) -Sensitive)
    }

    # codex_webui is always the final replacement.
    Add-Candidate (New-Candidate $WebuiDest "755" "binary" -Local (Join-Path $Payload "bin/codex_webui"))
}

# --------------------------------------------------------------- staging

function New-StageSuffix() {
    # Random staging-dir suffix (the hub has no mktemp).
    $bytes = New-Object byte[] 6
    [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
    return ([BitConverter]::ToString($bytes)).Replace("-", "").ToLowerInvariant()
}

function New-StagingTree() {
    Step "Creating private staging tree"
    $stage = $StagePrefix + (New-StageSuffix)
    if ($stage -cnotmatch '^/var/volatile/codex-install-[0-9a-z]+$') { throw "unsafe staging path: $stage" }
    # mkdir fails if the path already exists, so the tree is ours alone.
    $q = Remote-Quote $stage
    $out = (Invoke-Remote "mkdir $q && chmod 700 $q && echo $q" $null 30000).Trim()
    if ($out -cne $stage) { throw "staging tree creation echoed '$out', expected '$stage'" }
    $script:Stage = $stage
    $script:WorkRoot = $stage
    KV "staging_dir=$stage"
    Info "mode=0700 owner-only volatile staging; deleted before exit unless rollback needs it"
}

function Clear-StaleCacheStages() {
    # Remove /cache staging trees an earlier, crashed install left behind
    # (install_webui.py sweep_cache_stages; same command). Only this
    # installer's own /cache/codex-install-<hex> folders, by exact name
    # shape; nothing else on /cache is ever touched.
    $cmd = 'for d in /cache/codex-install-*; do [ -d "$d" ] || continue; case "$d" in /cache/codex-install-*) ;; *) continue ;; esac; case "${d#/cache/codex-install-}" in ""|*[!a-z0-9]*) continue ;; esac; rm -rf "$d" && echo "swept=$d"; done; :'
    $r = Invoke-RemoteRc $cmd $null 60000
    if ($r.Code -ne 0) { return }
    foreach ($line in ($r.Out -split "`n")) {
        $line = $line.Trim()
        if ($line.StartsWith("swept=")) { KV "cache_stage_swept=$($line.Substring(6))" }
    }
}

function New-CacheStagingTree() {
    # The same private 0700 tree on /cache flash, for a RAM-short hub (#453).
    Step "Creating private staging tree on flash (/cache)"
    $root = $CacheStagePrefix + (New-StageSuffix)
    if ($root -cnotmatch '^/cache/codex-install-[0-9a-z]+$') { throw "unsafe staging path: $root" }
    $q = Remote-Quote $root
    $out = (Invoke-Remote "mkdir $q && chmod 700 $q && echo $q" $null 30000).Trim()
    if ($out -cne $root) { throw "staging tree creation echoed '$out', expected '$root'" }
    $script:WorkRoot = $root
    $script:StagePlacement = "cache"
    KV "staging_dir_flash=$root"
    Info "mode=0700 owner-only staging on /cache flash; removed when the install ends"
}

function Measure-Cache() {
    # Free flash on /cache (mtd5), where a RAM-short hub stages instead.
    $script:CacheAvail = $null
    $script:CacheTotal = 0
    if ($IsKernel6) { $script:CacheNote = "Linux 6.18 has no dedicated /cache flash partition"; return }
    $mtd = Invoke-RemoteRc $CacheMtdProbe $null 30000
    if ($mtd.Code -eq 0 -and $mtd.Out.Trim() -ceq "layout_r") {
        $script:CacheNote = "Layout R has no /cache flash partition"
        return
    }
    if (-not $FlashHelperRemote) { $script:CacheNote = "no flash probe was staged"; return }
    $r = Invoke-RemoteRc "$(Remote-Quote $FlashHelperRemote) $CachePath" $null 30000
    $re = '(?m)^flash type=(0x[0-9a-f]+) total_bytes=(\d+) free_bytes=(\d+) avail_bytes=(\d+) path=(\S+)\s*$'
    if ($r.Code -ne 0 -or $r.Out -cnotmatch $re -or $Matches[5] -cne $CachePath) {
        $why = ($r.Err + $r.Out).Trim()
        if ($why.Length -gt 120) { $why = $why.Substring(0, 120) }
        if (-not $why) { $why = "exit $($r.Code)" }
        $script:CacheNote = "the flash probe didn't answer for $CachePath ($why)"
        return
    }
    if ($Matches[1] -cne "0x72b6") {
        $script:CacheNote = "$CachePath is filesystem $($Matches[1]), not JFFS2 flash"
        return
    }
    $total = [long]$Matches[2]
    $avail = [long]$Matches[4]
    if ($total -lt 1048576 -or $total -gt 64 * 1048576 -or $avail -gt $total) {
        $script:CacheNote = "the flash probe reported an unlikely /cache size (total $total, available $avail)"
        return
    }
    $script:CacheTotal = $total
    $script:CacheAvail = $avail
    $script:CacheNote = ""
    # #460: stock's software update uses /cache too: it clears /cache before
    # a firmware download, writes /cache/tempOta(.zip) and
    # /cache/ota-update.zip, and its crash logs need room afterwards. A
    # staged artifact means /cache is not ours to stage in.
    $script:CacheOtaNote = ""
    $script:CacheSpaceNote = ""
    $probe = Invoke-RemoteRc $CacheOtaProbe $null 30000
    $found = @()
    if ($probe.Code -eq 0) {
        foreach ($line in ($probe.Out -split "`n")) {
            if ($line -cmatch '^ota=(.+)$') { $found += $Matches[1] }
        }
    }
    if ($probe.Code -ne 0) {
        $why = ($probe.Err + $probe.Out).Trim()
        if ($why.Length -gt 120) { $why = $why.Substring(0, 120) }
        if (-not $why) { $why = "exit $($probe.Code)" }
        $script:CacheOtaNote = "the /cache update check didn't answer ($why)"
        $script:CacheAvail = $null
        return
    }
    if ($found.Count -gt 0) {
        $script:CacheOtaNote = "a Logitech firmware update is staged there (" + ($found -join ", ") + ")"
        $script:CacheAvail = $null
        return
    }
    if ($avail -lt $CacheMinFreeBytes) {
        $script:CacheSpaceNote = "only $avail bytes are free there; at least $CacheMinFreeBytes are left for the hub's own logs and firmware updates"
        $script:CacheAvail = $null
    }
}

function Get-PlacementCosts($Cands) {
    # (staged bytes, rollback bytes, flash bytes on /cache) for a set of files.
    $staged = [long]0; $rollback = [long]0; $cache = [long]0
    foreach ($cand in $Cands) {
        $staged += [long]$cand.Bytes
        $old = [long]0
        if ($Probe.Contains($cand.Dest)) { $old = [long]$Probe[$cand.Dest]["size"] }
        if ($cand.Action -eq "replace") {
            $rollback += $old
            $cache += [long][Math]::Floor($cand.FlashBytes * $old / [Math]::Max($cand.Bytes, 1))
        }
        if (-not $cand.LinkSource) { $cache += [long]$cand.FlashBytes }
    }
    return @($staged, $rollback, $cache)
}

function Get-CapacityPlacement($Costs, [long]$RamFree, $CacheAvail) {
    # The capacity planner, line for line install_webui.py capacity_placement
    # (and desktop/src/hub-update.js capacityPlacement): $Costs is one
    # @(staged, rollback, bytes on /cache) per changed file in install order.
    # Returns @{ Batches = @(@{ Idx = @(...); Where = "ram"|"cache" }...);
    # Refused = index of a file that fits nowhere, or -1 }.
    $fits = {
        param($Idx)
        $staged = [long]0; $rollback = [long]0; $onCache = [long]$HandoffBudgetBytes
        foreach ($i in $Idx) { $staged += [long]$Costs[$i][0]; $rollback += [long]$Costs[$i][1]; $onCache += [long]$Costs[$i][2] }
        if ($RamFree -ge ($staged + $rollback + $HandoffBudgetBytes + $RamMarginBytes)) { return "ram" }
        if (($null -ne $CacheAvail) -and ($RamFree -ge $CacheStageRamFloorBytes) -and
            ([long]$CacheAvail -ge ($onCache + (Get-FlashMargin $onCache) + $CacheMinFreeBytes))) { return "cache" }
        return ""
    }
    $batches = [System.Collections.ArrayList]::new()
    if ($Costs.Count -eq 0) { return @{ Batches = @(); Refused = -1 } }
    $batch = @(); $where = ""
    for ($i = 0; $i -lt $Costs.Count; $i++) {
        $w = & $fits (@($batch) + $i)
        if ($w) { $batch = @($batch) + $i; $where = $w; continue }
        if ($batch.Count -gt 0) { $batches.Add(@{ Idx = @($batch); Where = $where }) | Out-Null }
        $w = & $fits @($i)
        if (-not $w) { return @{ Batches = @(); Refused = $i } }
        $batch = @($i); $where = $w
    }
    $batches.Add(@{ Idx = @($batch); Where = $where }) | Out-Null
    return @{ Batches = @($batches); Refused = -1 }
}

function Set-Placement() {
    # Where the candidates and the rollback copies are staged (#453):
    # Get-CapacityPlacement decides, the same planner as the other two
    # installers: RAM, else /cache flash, else batches that each fit one of
    # those. A file that fits nowhere is refused here, before anything is
    # written.
    $script:PlacementShortfall = 0
    $script:PlacementReason = ""
    $script:Batches = @()
    $script:StagePlacement = "ram"
    $active = @(Get-ActiveCandidates)
    if ($active.Count -eq 0) { return }
    $costs = @()
    foreach ($cand in $active) { $costs += ,@(Get-PlacementCosts @($cand)) }
    $plan = Get-CapacityPlacement $costs $RamFreeBytes $CacheAvail
    if ($plan.Refused -ge 0) {
        $cand = $active[$plan.Refused]
        $staged = $costs[$plan.Refused][0]; $rollback = $costs[$plan.Refused][1]; $cache = $costs[$plan.Refused][2]
        $ramNeed = $staged + $rollback + $HandoffBudgetBytes + $RamMarginBytes
        $cacheNeed = $cache + $HandoffBudgetBytes + (Get-FlashMargin ($cache + $HandoffBudgetBytes))
        $script:PlacementShortfall = [Math]::Max(1, $ramNeed - $RamFreeBytes)
        $cacheFree = "unknown"
        if ($null -ne $CacheAvail) { $cacheFree = "$CacheAvail" }
        $floor = ""
        if (($null -ne $CacheAvail) -and ($RamFreeBytes -lt $CacheStageRamFloorBytes)) { $floor = "; even a /cache stage needs $CacheStageRamFloorBytes bytes of RAM left for the install" }
        $script:PlacementReason = "$($cand.Dest) alone needs $ramNeed bytes of RAM ($staged staged + $rollback rollback + $HandoffBudgetBytes handoff + $RamMarginBytes margin; $RamFreeBytes usable) or $cacheNeed bytes of /cache flash ($cacheFree free)$floor"
        return
    }
    $list = @()
    foreach ($b in $plan.Batches) { $list += ,@{ Cands = @($b.Idx | ForEach-Object { $active[$_] }); Where = $b.Where } }
    $script:Batches = $list
    $script:StagePlacement = $list[0].Where
}

function Send-CandidatesToStage() {
    Step "Uploading candidates to staging"
    # Only the files that change are uploaded (#453): an unchanged candidate
    # never takes a byte of the hub's RAM.
    $active = @(Get-ActiveCandidates)
    for ($i = 0; $i -lt $active.Count; $i++) {
        $cand = $active[$i]
        if ($cand.LinkSource -and -not $cand.Staged) {
            Info "not uploading $($cand.Dest): reusing $($cand.LinkSource)"
            continue
        }
        $name = "{0:D2}-{1}" -f $i, ($cand.Dest.Split('/')[-1])
        $cand.StagedName = $name
        $remote = "$WorkRoot/$name"
        $command = "cat > $(Remote-Quote $remote) && chmod 600 $(Remote-Quote $remote)"
        $timeout = [Math]::Max(90000, 45000 + [int]($cand.Bytes / 12) )
        $data = Get-CandidateData $cand
        $shown = $cand.Md5
        if ($cand.Sensitive) { $shown = "<hidden>" }
        # #456: on a weak or flaky link an upload can stall partway and time
        # out. Resend just this file (partial removed first, md5 checked
        # after each try) instead of aborting the whole install; only a link
        # that keeps dropping stops it, saying so plainly.
        $lastError = $null
        for ($attempt = 1; $attempt -le 3; $attempt++) {
            $watch = [System.Diagnostics.Stopwatch]::StartNew()
            try {
                Invoke-Remote $command $data $timeout | Out-Null
                $got = Get-RemoteMd5 $remote
                if ($got -cne $cand.Md5) {
                    if ($cand.Sensitive) { throw "staged sensitive candidate failed md5 verification" }
                    throw "staged md5 mismatch for $remote after upload"
                }
            } catch {
                $lastError = $_.Exception.Message
                if ($attempt -lt 3) {
                    Info "upload of $name attempt $attempt failed; removing the partial file and retrying"
                    try { Invoke-RemoteRc "rm -f $(Remote-Quote $remote)" $null 30000 | Out-Null } catch {}
                    Start-Sleep -Seconds 2
                }
                continue
            }
            $lastError = $null
            $cand.Staged = $true
            $watch.Stop()
            KV "staged index=$i dest=$($cand.Dest) bytes=$($cand.Bytes) md5=$shown secs=$([Math]::Round($watch.Elapsed.TotalSeconds, 2))"
            break
        }
        if ($null -ne $lastError) {
            throw "upload of $($cand.Dest) to staging failed after 3 attempts: $lastError. The link to the hub keeps dropping, so move the hub closer to the router or use a wired computer, then try again. Nothing changed on the hub."
        }
    }
}

function Send-FlashHelper() {
    $local = Join-Path $Payload "helpers/$FlashHelperName"
    if (-not (Test-Path -LiteralPath $local)) {
        $script:FlashNote = "payload/helpers/$FlashHelperName is missing"
        return
    }
    $remote = "$Stage/$FlashHelperName"
    Invoke-Remote "cat > $(Remote-Quote $remote) && chmod 700 $(Remote-Quote $remote)" ([IO.File]::ReadAllBytes($local)) 90000 | Out-Null
    $script:FlashHelperRemote = $remote
    Info "staged flash probe $remote (RAM only, never installed)"
}

function Convert-LegacyPlugins() {
    # Fetch only needed, uninstalled legacy TV plugins; failure leaves the old daemon active.
    Step "Converting legacy TV plugins"
    $r = Invoke-RemoteRc "sh /data/codex/bundled_plugins.sh convert" $null 180000
    foreach ($line in (($r.Out + $r.Err) -split "`n")) { if ($line.Trim()) { Info $line.Trim() } }
    if ($r.Code -ne 0) {
        Info "legacy TV conversion is incomplete; the legacy daemon remains active"
    }
}

function Remove-LegacyDaemons() {
    # Last of all, once the new software has started and answered: retire only installed replacements.
    $out = Invoke-Remote "sh /data/codex/bundled_plugins.sh retire" $null 60000
    foreach ($line in ($out -split "`n")) { if ($line.Trim()) { Info $line.Trim() } }
}

function Measure-Flash() {
    # Free flash from codex_flash_free; leaves $FlashAvail $null on any doubt.
    $script:FlashAvail = $null
    if (-not $FlashHelperRemote) { return }
    $r = Invoke-RemoteRc "$(Remote-Quote $FlashHelperRemote) $FlashPath" $null 30000
    $re = '(?m)^flash type=(0x[0-9a-f]+) total_bytes=(\d+) free_bytes=(\d+) avail_bytes=(\d+) path=(\S+)\s*$'
    if ($r.Code -ne 0 -or $r.Out -cnotmatch $re -or $Matches[5] -cne $FlashPath) {
        $why = ($r.Err + $r.Out).Trim()
        if ($why.Length -gt 120) { $why = $why.Substring(0, 120) }
        if (-not $why) { $why = "exit $($r.Code)" }
        $script:FlashNote = "the flash probe didn't answer ($why)"
        return
    }
    $total = [long]$Matches[2]
    $avail = [long]$Matches[4]
    if ($total -lt 1048576 -or $total -gt 64 * 1048576 -or $avail -gt $total) {
        $script:FlashNote = "the flash probe reported an unlikely size (total $total, available $avail)"
        return
    }
    $script:FlashTotal = $total
    $script:FlashAvail = $avail
    $script:FlashNote = ""
}

function Test-StagedMd5() {
    Step "Verifying staged candidate MD5 (strict BusyBox format)"
    $md5Re = '^[0-9a-f]{32}  .+$'
    $entries = @{}
    $paths = @()
    foreach ($cand in (Get-ActiveCandidates)) {
        if ($cand.Sensitive) { continue }
        if ($cand.LinkSource -and -not $cand.Staged) { continue }
        $entries["$WorkRoot/$($cand.StagedName)"] = $cand.Md5
        $paths += Remote-Quote "$WorkRoot/$($cand.StagedName)"
    }
    $out = if ($paths.Count -gt 0) { Invoke-Remote ("md5sum " + ($paths -join " ")) $null 120000 } else { "" }
    $seen = @{}
    foreach ($line in ($out -split "`n")) {
        $line = $line.Trim()
        if (-not $line) { continue }
        if ($line -cnotmatch $md5Re) { throw "unexpected md5sum output line: $line" }
        $parts = $line -split "  ", 2
        $digest = $parts[0]
        $path = $parts[1]
        if (-not $entries.Contains($path)) { throw "md5sum reported unexpected path: $path" }
        if ($digest -cne $entries[$path]) { throw "staged md5 mismatch for ${path}: expected $($entries[$path]) got $digest" }
        $seen[$path] = $true
    }
    foreach ($path in $entries.Keys) {
        if (-not $seen.Contains($path)) { throw "md5sum output missing entry: $path" }
    }
    # Sensitive candidates: verify but never print the digest. Require
    # exactly one matched line per expected path; a short response fails.
    foreach ($cand in (Get-ActiveCandidates)) {
        if (-not $cand.Sensitive) { continue }
        if ($cand.LinkSource -and -not $cand.Staged) { continue }
        $remote = "$WorkRoot/$($cand.StagedName)"
        $r = Invoke-RemoteRc ("md5sum " + (Remote-Quote $remote)) $null 60000
        if ($r.Code -ne 0) { throw "staged sensitive candidate failed md5 verification: $($cand.Dest)" }
        $matched = 0
        foreach ($line in ($r.Out -split "`n")) {
            $line = $line.Trim()
            if (-not $line) { continue }
            if ($line -cnotmatch $md5Re) { throw "unexpected md5sum output for $($cand.Dest)" }
            $parts = $line -split "  ", 2
            if ($parts[1] -cne $remote -or $parts[0] -cne $cand.Md5) {
                throw "staged sensitive candidate failed md5 verification: $($cand.Dest)"
            }
            $matched++
        }
        if ($matched -ne 1) { throw "staged sensitive candidate failed md5 verification: $($cand.Dest)" }
    }
    Info "all staged candidates verified"
}

function Get-RemoteMd5([string]$Path) {
    $r = Invoke-RemoteRc ("md5sum " + (Remote-Quote $Path)) $null 90000
    $first = ($r.Out.Trim() -split "`n")[0].Trim()
    if ($r.Code -ne 0 -or $first -cnotmatch '^[0-9a-f]{32}  .+$') { return "" }
    $parts = $first -split "  ", 2
    if ($parts[1] -cne $Path) { return "" }
    return $parts[0]
}

# ------------------------------------------------------------- discovery

function ConvertTo-OctalMode([string]$Perm) {
    # Octal mode from an `ls -l` permission string, e.g. -rwxr-xr-x -> 755.
    if ($Perm -cnotmatch '^-[r-][w-][xsS-][r-][w-][xsS-][r-][w-][xtT-]$') { throw "bad permissions $Perm" }
    $special = 0
    $digits = ""
    $flags = @(4, 2, 1)
    for ($g = 0; $g -lt 3; $g++) {
        $r = $Perm[1 + 3 * $g]; $w = $Perm[2 + 3 * $g]; $x = $Perm[3 + 3 * $g]
        $value = 0
        if ($r -ceq 'r') { $value += 4 }
        if ($w -ceq 'w') { $value += 2 }
        if ('xst'.Contains([string]$x)) { $value += 1 }
        if ('sStT'.Contains([string]$x)) { $special = $special -bor $flags[$g] }
        $digits += [string]$value
    }
    if ($special) { return "$special$digits" }
    return $digits
}

function Get-FileStatus([string[]]$Paths) {
    # One BusyBox-only probe for many paths: just test, ls -l, and md5sum.
    $quoted = ($Paths | ForEach-Object { Remote-Quote $_ }) -join " "
    $cmd = "for p in $quoted; do " +
        'if [ -L "$p" ]; then echo "file_status type=symlink path=$p"; ' +
        'elif [ -f "$p" ]; then set -- $(ls -l "$p"); m=$(md5sum "$p"); ' +
        'echo "file_status type=regular perm=$1 bytes=$5 md5=${m%% *} path=$p"; ' +
        'elif [ -e "$p" ]; then echo "file_status type=other path=$p"; ' +
        'else echo "file_status type=absent path=$p"; fi; done'
    $r = Invoke-RemoteRc $cmd $null 180000
    if ($r.Code -ne 0) { Stop-WithValidation "file-status probe failed (exit $($r.Code)): $($r.Err.Trim())" }
    # Strict: every requested path exactly once with a known type; regular
    # files need valid permissions, a decimal size, and a 32-hex md5.
    $lineRe = '^file_status type=(\S+)(?: perm=(\S*) bytes=(\S*) md5=(\S*))? path=(.+)$'
    $states = @{}
    foreach ($line in ($r.Out -split "`n")) {
        $line = $line.Trim()
        if (-not $line) { continue }
        if ($line -cnotmatch $lineRe) { Stop-WithValidation "file-status: unexpected probe line: $line" }
        $kind = $Matches[1]; $perm = $Matches[2]; $size = $Matches[3]; $md5 = $Matches[4]; $path = $Matches[5]
        if ($Paths -cnotcontains $path) { Stop-WithValidation "file-status: probe reported unexpected path: $path" }
        if ($states.Contains($path)) { Stop-WithValidation "file-status: probe reported $path twice" }
        if ($kind -cnotin @("absent", "regular", "symlink", "other")) { Stop-WithValidation "file-status for $path reported invalid type $kind" }
        if ($kind -cne "regular") {
            if ($null -ne $perm) { Stop-WithValidation "file-status for ${path}: $kind with file fields: $line" }
            $states[$path] = @{ kind = $kind; size = "0"; mode = ""; md5 = "" }
            continue
        }
        $mode = ""
        try { $mode = ConvertTo-OctalMode $perm } catch { Stop-WithValidation "file-status for $path reported invalid permissions $perm" }
        if ($size -cnotmatch '^\d+$') { Stop-WithValidation "file-status for $path reported invalid size $size" }
        if ($md5 -cnotmatch '^[0-9a-f]{32}$') { Stop-WithValidation "file-status for ${path}: regular file without a computed md5" }
        $states[$path] = @{ kind = "regular"; size = $size; mode = $mode; md5 = $md5 }
    }
    foreach ($path in $Paths) {
        if (-not $states.Contains($path)) { Stop-WithValidation "file-status: probe output missing $path" }
    }
    return $states
}

function Get-HarmonyNgLeftovers() {
    # Read-only. Stops, changing nothing, when Harmony-NG still runs, has the
    # hub's own programs switched off, or /usr/sbin/dropbear is a link.
    $out = Invoke-Remote $HarmonyNgScan $null 60000
    $script:HarmonyNgRemove = [ordered]@{}
    $found = @()
    foreach ($line in ($out -split "`n")) {
        $m = [regex]::Match($line.Trim(), '^(ng_[a-z_]+) path=(\S+)(?: target=(.*))?$')
        if ($m.Success) { $found += ,@($m.Groups[1].Value, $m.Groups[2].Value, $m.Groups[3].Value.Trim()) }
    }
    if ($found.Count -eq 0) { return }
    Step "Checking for Harmony-NG leftovers"
    Info "This hub has files Harmony-NG leaves behind:"
    $notes = @{
        "ng_file" = "a Harmony-NG file; harmless, left as it is"
        "ng_dir" = "a Harmony-NG folder; harmless, left as it is"
        "ng_wrapper" = "Harmony-NG's SSH start script; this install replaces it with Melodious's (backed up first)"
        "ng_blank_password" = "root has an empty password (Harmony-NG's root tool clears it). Dropbear refuses empty passwords; see docs/SECURITY.md"
    }
    $stop = @()
    foreach ($item in $found) {
        $kind = $item[0]; $path = $item[1]; $target = $item[2]
        $text = "harmony_ng kind=$($kind.Substring(3)) path=$path"
        if ($target) { $text += " target=$target" }
        KV $text
        if ($kind -eq "ng_link" -and ($HarmonyNgRemovableLinks -ccontains $path)) {
            if ($target -cnotmatch '^[A-Za-z0-9._/+-]+$') {
                $stop += "$path is a link this installer can't read. Remove it yourself (rm $path), then run this again."
                continue
            }
            $script:HarmonyNgRemove[$path] = $target
            Info "  ${path}: a link to $target. It blocks this install, so it is backed up, then removed."
        } elseif ($kind -eq "ng_link" -and $path -ceq "/usr/sbin/dropbear") {
            $to = if ($target) { $target } else { "another file" }
            $stop += "/usr/sbin/dropbear is a link to $to, not a file. The hub starts SSH through it at boot, so this installer won't remove it. Run the Melodious root tool again (it writes that path as a file), then run this again."
        } elseif ($kind -eq "ng_link") {
            Info "  ${path}: a link to $target; harmless, left as it is"
        } elseif ($kind -eq "ng_noexec") {
            $stop += "$path can't run: Harmony-NG switches the hub's own programs off, and Melodious needs them. Use Harmony-NG's revert to stock, or run this on the hub: $HarmonyNgChmodFix"
        } elseif ($kind -eq "ng_running") {
            $stop += "Harmony-NG is still installed: /etc/init.d/rcS.local starts /data/harmony/init.sh. Use Harmony-NG's revert to stock first, then run this again."
        } else {
            $note = if ($notes.ContainsKey($kind)) { $notes[$kind] } else { "harmless, left as it is" }
            Info "  ${path}: $note"
        }
    }
    if ($stop.Count -gt 0) {
        foreach ($reason in $stop) { Info "  STOP: $reason" }
        Stop-WithValidation ("Harmony-NG leftovers need a manual step first (nothing was changed): " + ($stop -join " "))
    }
    if ($script:HarmonyNgRemove.Count -gt 0 -and $PreflightOnly) {
        Info "Preflight only: nothing is removed now; a real run backs the link up and removes it first."
    }
}

# Same command as harmony_ng_remove_command() in install_webui.py: back up
# (ls -l record and a restore script), then remove; kept= names any left.
function Get-HarmonyNgRemoveCommand($Links) {
    $sorted = @($Links.Keys | Sort-Object)
    $paths = (@($sorted | ForEach-Object { Remote-Quote $_ })) -join " "
    $restore = @("#!/bin/sh", "# Puts back the Harmony-NG links install_webui.py removed.")
    # Temp name + rename, never ln -sf: -sf unlinks the destination first,
    # so a full flash would destroy the working link (one is /usr/sbin/dropbear).
    foreach ($p in $sorted) {
        $restore += ("rm -f " + (Remote-Quote "$p.codex-new-link") + "; ln -s " + (Remote-Quote $Links[$p]) + " " + (Remote-Quote "$p.codex-new-link") + " && mv -f " + (Remote-Quote "$p.codex-new-link") + " " + (Remote-Quote $p))
    }
    $restoreArgs = (@($restore | ForEach-Object { Remote-Quote $_ })) -join " "
    return 'B=' + $HarmonyNgBackupPrefix + '$(date +%Y%m%d-%H%M%S); ' +
        'mkdir -p "$B" && ls -l ' + $paths + ' > "$B/links.txt" && ' +
        "printf '%s\n' " + $restoreArgs + ' > "$B/restore.sh" && chmod 755 "$B/restore.sh" && ' +
        'for p in ' + $paths + '; do [ -L "$p" ] && rm -f "$p"; done; ' +
        '[ -s "$B/links.txt" ] && echo "backup=$B"; ' +
        'for p in ' + $paths + '; do if [ -L "$p" ] || [ -e "$p" ]; then echo "kept=$p"; fi; done; :'
}

function Remove-HarmonyNgLinks() {
    if ($script:HarmonyNgRemove.Count -eq 0) { return }
    Step "Backing up and removing Harmony-NG leftovers that block the install"
    $r = Invoke-RemoteRc (Get-HarmonyNgRemoveCommand $script:HarmonyNgRemove) $null 60000
    $lines = @(($r.Out -split "`n") | ForEach-Object { $_.Trim() })
    $backup = @($lines | Where-Object { $_.StartsWith("backup=") } | ForEach-Object { $_.Substring(7) }) | Select-Object -First 1
    $kept = @($lines | Where-Object { $_.StartsWith("kept=") } | ForEach-Object { $_.Substring(5) })
    $names = (@($script:HarmonyNgRemove.Keys | Sort-Object)) -join " "
    if ($r.Code -ne 0 -or -not $backup -or -not $backup.StartsWith($HarmonyNgBackupPrefix) -or $kept.Count -gt 0) {
        $why = $r.Err.Trim()
        if (-not $why) { if ($kept.Count -gt 0) { $why = "still there: " + ($kept -join ", ") } else { $why = "no backup was written" } }
        Stop-WithValidation "couldn't back up and remove the Harmony-NG link(s) $names ($why). Remove them yourself (rm $names), then run this again."
    }
    foreach ($path in @($script:HarmonyNgRemove.Keys | Sort-Object)) {
        $target = $script:HarmonyNgRemove[$path]
        KV "harmony_ng_removed path=$path target=$target backup=$backup"
        Info "removed $path (a link to $target); backup and restore.sh in $backup"
    }
}

function Invoke-DestinationProbe() {
    Step "Probing destination state (BusyBox ls -l / md5sum)"
    $dests = @($Candidates | ForEach-Object { $_.Dest })
    foreach ($p in ($HandoffRequiredPaths + @($RootToolDropbear, $HalMultiDest))) { if ($dests -notcontains $p) { $dests += $p } }
    $script:TempProbePaths = @($dests | ForEach-Object { "$_$NewSuffix"; "$_$RestoreSuffix" })
    $script:Probe = Get-FileStatus ($dests + $TempProbePaths)
    if ($PreflightOnly) {
        # A real run removes these first: plan them as the absent paths they will be.
        foreach ($path in @($script:HarmonyNgRemove.Keys)) {
            if ($Probe.Contains($path) -and $Probe[$path]["kind"] -eq "symlink") {
                $script:Probe[$path] = @{ kind = "absent"; size = "0"; mode = ""; md5 = "" }
            }
        }
    }
    foreach ($cand in $Candidates) {
        $kind = $Probe[$cand.Dest]["kind"]
        if ($kind -in @("symlink", "other")) {
            Stop-WithValidation "destination $($cand.Dest) is a $kind, not a regular file"
        }
    }
    foreach ($path in $TempProbePaths) {
        $kind = $Probe[$path]["kind"]
        if ($kind -in @("symlink", "other")) {
            if ($kind -eq "other") { $kind = "folder or special file" }
            Stop-WithValidation "temporary path $path is a $kind, not a regular file; it was left as it is and nothing was installed. Check what it is and remove it yourself, then run this again."
        }
    }
    foreach ($dest in $dests) {
        $copy = "$dest$RestoreSuffix"
        if ($Probe[$copy]["kind"] -eq "regular" -and $Probe[$dest]["kind"] -ne "regular") {
            # An interrupted rollback can leave the original only here, so it
            # is not cleanup's to remove or count.
            $script:TempProbePaths = @($TempProbePaths | Where-Object { $_ -cne $copy })
            Info "kept ${copy}: there is no regular file at $dest, so this may be the only copy of the original"
        }
    }
}

function Stop-WithValidation([string]$Reason) {
    $script:Verdict = $VerdictValidation
    $VerdictReasons.Add($Reason) | Out-Null
    throw $Reason
}

function Resolve-HubIdentity() {
    $hubId = $HubId
    $source = if ($hubId) { "explicit" } else { "" }
    $existing = (Invoke-Remote "cat /data/codex/hub_id 2>/dev/null || true" $null 30000).Trim()
    if (-not $existing -and -not $CleanInstall) {
        # A hub without /data/codex/hub_id has no configuration of ours to
        # preserve, so the first install writes it, as -CleanInstall does.
        $script:CleanInstall = $true
        $script:FirstInstall = $true
        Info "first install: the hub has no /data/codex/hub_id yet, so this run writes the configuration (as -CleanInstall)"
    }
    if (-not $hubId) {
        if ($existing) {
            $hubId = $existing
            $source = "hub"
            Info "hub id from existing /data/codex/hub_id: $hubId"
        } else {
            $saved = Resolve-SavedHubId $HubHost
            if ($saved) {
                $hubId = $saved.HubId
                $source = "saved"
                Info "hub id from root-tool handoff: $hubId ($($saved.Source))"
            }
        }
    }
    if (-not (Test-HubId $hubId)) {
        if ($hubId) {
            throw "Invalid Hub ID '$hubId'. Re-run the root tool or pass the numeric Hub ID with -HubId."
        }
        throw "Hub ID is required. Re-run the root tool so it writes the handoff file, or pass -HubId with the numeric value printed as hub_id=..."
    }
    # Never write another hub's ID to this hub (#428): the ID has to be this
    # hub's own, and it cannot already belong to a hub we know about. The
    # hub's own report wins over a stale known_hubs address (DHCP moved it).
    $reportedText = Invoke-Remote (Get-HubReportedHubIdCommand) $null 30000
    $reported = @(Get-ReportedHubIds $reportedText)
    if ($reported.Count -gt 0) { Info "hub reports its own id: $($reported -join ', ')" }
    $knownHubs = Get-KnownHubsByHost
    $reason = Test-HubIdForTarget -HubId $hubId -HubHost $HubHost -Source $source -ReportedIds $reported -KnownHubs $knownHubs
    if ($reason) { Stop-WithValidation $reason }
    if (($reported -contains $hubId) -and -not $PreflightOnly) {
        Update-KnownHubsForReportedHubId -HubId $hubId -HubHost $HubHost -KnownHubs $knownHubs
    }
    $script:ResolvedHubId = $hubId
    Info "using hub id $hubId"
}

function Set-UpgradeGates() {
    foreach ($cand in $Candidates) {
        $state = $null
        if ($Probe.Contains($cand.Dest)) { $state = $Probe[$cand.Dest] }
        $exists = ($null -ne $state) -and ($state["kind"] -eq "regular")
        if ($cand.Condition -eq "if-missing" -and $exists -and -not $CleanInstall) {
            $cand.Action = "preserve"
        } elseif ($exists -and ($state["mode"] -ceq $cand.Mode) -and (Test-HubCopyCurrent $cand.Dest ([string]$state["md5"]) $cand.Md5)) {
            $cand.Action = "unchanged"
        } elseif ($exists) {
            $cand.Action = "replace"
        } else {
            $cand.Action = "create"
        }
    }
    # Upgrade mode: hub_id must exist or be explicitly supplied.
    $hubState = $null
    if ($Probe.Contains("/data/codex/hub_id")) { $hubState = $Probe["/data/codex/hub_id"] }
    $hasHubCandidate = [bool]($Candidates | Where-Object { $_.Dest -eq "/data/codex/hub_id" })
    if (-not $CleanInstall -and (($null -eq $hubState) -or ($hubState["kind"] -ne "regular")) -and -not $hasHubCandidate) {
        $script:Verdict = $VerdictConfigUncertain
        $VerdictReasons.Add("upgrade mode: /data/codex/hub_id missing and no explicit -HubId supplied") | Out-Null
    }
}

function Set-DropbearLink() {
    # Reuse harmony-hub-root's dropbearmulti when it is the same build as
    # ours, or another build of the same Dropbear ($DropbearBuilds).
    $source = $null
    if ($Probe.Contains($RootToolDropbear)) { $source = $Probe[$RootToolDropbear] }
    if ($null -eq $source -or $source["kind"] -ne "regular") { return }
    $md5 = [string]$source["md5"]
    foreach ($cand in $Candidates) {
        if ($cand.Dest -eq $DropbearDest -and $cand.Action -in @("replace", "create") -and
            (Test-HubCopyCurrent $cand.Dest $md5 $cand.Md5)) {
            $cand.LinkSource = $RootToolDropbear
            $cand.LinkMd5 = $md5
            $cand.LinkBytes = [long]$source["size"]
        }
    }
}

function Get-RootToolLeftovers() {
    $out = Invoke-Remote $RootToolScan $null 60000
    $RootToolStages.Clear()
    $DropbearCopies.Clear()
    $DropbearLinks.Clear()
    foreach ($line in ($out -split "`n")) {
        $line = $line.Trim()
        if ($line -cmatch '^root_tool_stage bytes=(\d+) files=(\d+) path=(\S+)$') {
            # Copy the groups first: the next -cmatch replaces $Matches.
            $stage = @{ Path = $Matches[3]; Bytes = [long]$Matches[1]; Files = [long]$Matches[2] }
            if ($stage.Path -cmatch $RootToolStagePattern) { $RootToolStages.Add($stage) | Out-Null }
            continue
        }
        if ($line -cmatch '^dropbear_copy inode=(\d+) links=(\d+) path=(\S+)$') {
            $inode = $Matches[1]
            $links = [int]$Matches[2]
            $path = $Matches[3]
            if ($path -in @($RootToolDropbear, $DropbearDest)) {
                $DropbearCopies[$path] = $inode
                $DropbearLinks[$path] = $links
            }
        }
    }
}

function Get-LegacyCleanup() {
    # Positively identify every dead-data class. Read-only.
    $LegacyItems.Clear()
    foreach ($s in $RootToolStages) {
        $LegacyItems.Add(@{ Class = "root_tool_stage"; Path = [string]$s.Path; Bytes = [long]$s.Bytes; Files = [long]$s.Files }) | Out-Null
    }
    if (Test-RootToolDropbearRemovable) {
        $LegacyItems.Add(@{ Class = "root_tool_dropbear"; Path = $RootToolDropbear; Bytes = [long]$Probe[$RootToolDropbear]["size"]; Files = [long]1 }) | Out-Null
    }
    $out = Invoke-Remote $BinDirScan $null 60000
    $binFiles = @{}
    $oldManifest = @{}
    $binMd5 = @{}
    foreach ($line in ($out -split "`n")) {
        $line = $line.Trim()
        if ($line -cmatch '^bin_file bytes=(\d+) name=(\S+)$') { $binFiles[$Matches[2]] = [long]$Matches[1]; continue }
        if ($line -cmatch '^old_manifest md5=([0-9a-f]{32}) name=(\S+)$') { $oldManifest[$Matches[2]] = $Matches[1]; continue }
        if ($line -cmatch '^([0-9a-f]{32})  (/data/codex/bin/\S+)$') { $binMd5[$Matches[2].Substring($BinDir.Length + 1)] = $Matches[1] }
    }
    $current = @(Get-BinManifestNames)
    $dests = @($Candidates | ForEach-Object { $_.Dest })
    foreach ($name in ($binFiles.Keys | Sort-Object)) {
        $path = "$BinDir/$name"
        if ($oldManifest.Contains($name) -and $current -notcontains $name -and $ManagedBinFiles -notcontains $name -and $dests -notcontains $path -and $binMd5[$name] -eq $oldManifest[$name]) {
            $LegacyItems.Add(@{ Class = "stale_binary"; Path = $path; Bytes = [long]$binFiles[$name]; Files = [long]1 }) | Out-Null
        }
    }
    $out = Invoke-Remote $BackupScan $null 60000
    $gens = @{}
    foreach ($line in ($out -split "`n")) {
        if ($line.Trim() -cnotmatch '^backup_file bytes=(\d+) path=(\S+)$') { continue }
        $size = [long]$Matches[1]
        $path = $Matches[2]
        $root = @("/data/codex/resource-backups", "/data/codex-backups", "/data/codex/update-backups") | Where-Object { $path.StartsWith("$_/") } | Select-Object -First 1
        if (-not $root) { continue }
        $gen = "$root/" + $path.Substring($root.Length + 1).Split('/')[0]
        if (-not $gens.Contains($gen)) { $gens[$gen] = @{ Bytes = [long]0; Files = [long]0 } }
        $gens[$gen].Bytes += $size
        $gens[$gen].Files += 1
    }
    $byKind = @{}
    foreach ($gen in ($gens.Keys | Sort-Object)) {
        $name = $gen.Split('/')[-1]
        if ($gen -cmatch ('^' + [regex]::Escape($HandoffRoot) + '/\.incomplete-webui-handoff-\d{8}-\d{6}$')) {
            $LegacyItems.Add(@{ Class = "install_temp"; Path = $gen; Bytes = [long]$gens[$gen].Bytes; Files = [long]$gens[$gen].Files }) | Out-Null
        } elseif ($gen -cmatch ('^' + [regex]::Escape($HandoffRoot) + '/webui-handoff-\d{8}-\d{6}$')) {
            if (-not $byKind.Contains("handoff")) { $byKind["handoff"] = @() }
            $byKind["handoff"] += $gen
        } elseif ($gen.StartsWith("$ResourceBackupRoot/") -and $name -cmatch '^\d{8}_\d{6}$') {
            if (-not $byKind.Contains("resource")) { $byKind["resource"] = @() }
            $byKind["resource"] += $gen
        } elseif ($gen.StartsWith("$ResourceBackupRoot/") -and $name -cmatch '^settings_\d{8}_\d{6}$') {
            if (-not $byKind.Contains("settings")) { $byKind["settings"] = @() }
            $byKind["settings"] += $gen
        }
        # update-backups generations are counted only, never removed.
    }
    $script:BackupGensByKind = @{}
    foreach ($kind in $byKind.Keys) {
        $group = @($byKind[$kind] | Sort-Object)
        $BackupGensByKind[$kind] = @($group | ForEach-Object { @{ Path = $_; Bytes = [long]$gens[$_].Bytes; Files = [long]$gens[$_].Files } })
        for ($i = 0; $i -lt [Math]::Max(0, $group.Count - $BackupKeep); $i++) {
            $gen = $group[$i]
            $LegacyItems.Add(@{ Class = "old_backup"; Path = $gen; Bytes = [long]$gens[$gen].Bytes; Files = [long]$gens[$gen].Files }) | Out-Null
        }
    }
    foreach ($path in $TempProbePaths) {
        if ($Probe.Contains($path) -and $Probe[$path]["kind"] -eq "regular") {
            $LegacyItems.Add(@{ Class = "install_temp"; Path = $path; Bytes = [long]$Probe[$path]["size"]; Files = [long]1 }) | Out-Null
        }
    }
}

function Get-LegacyCredit() {
    $credit = [long]0
    foreach ($item in @($LegacyItems)) {
        if ($item.Class -eq "root_tool_dropbear") {
            $stages = [long]0
            foreach ($s in $RootToolStages) { $stages += [long][Math]::Floor($s.Bytes * 3 / 5) }
            $credit += (Get-LeftoverCredit) - $stages
        } elseif ($item.Class -eq "old_backup") {
            # Measured Hub 1 jffs2 recovery for JSON backups is ~14.5-17.5%.
            $credit += [long][Math]::Floor([long]$item.Bytes / 8)
        } else {
            $credit += [long][Math]::Floor([long]$item.Bytes * 3 / 5)
        }
    }
    return $credit
}

function Get-PruneToOneItems() {
    # Backup generations beyond the newest one per kind (low-flash only).
    $items = @()
    foreach ($kind in $BackupGensByKind.Keys) {
        $gens = @($BackupGensByKind[$kind])
        for ($i = 0; $i -lt [Math]::Max(0, $gens.Count - $LowFlashKeep); $i++) {
            $items += @{ Class = "old_backup"; Path = [string]$gens[$i].Path; Bytes = [long]$gens[$i].Bytes; Files = [long]$gens[$i].Files }
        }
    }
    return $items
}

function Get-PruneToOneCredit() {
    # Estimated flash pruning backups to the newest generation frees; same
    # conservative one-eighth-of-raw estimate as Get-LegacyCredit for
    # old_backup, excluding paths already counted by Get-LegacyCredit. A real
    # run re-measures flash after removing them.
    $legacyPaths = @{}
    foreach ($item in @($LegacyItems)) { $legacyPaths[[string]$item.Path] = $true }
    $credit = [long]0
    foreach ($item in @(Get-PruneToOneItems)) {
        if (-not $legacyPaths.ContainsKey([string]$item.Path)) {
            $credit += [long][Math]::Floor([long]$item.Bytes / 8)
        }
    }
    return $credit
}

function Remove-PruneToOne() {
    # Remove every backup generation but the newest of each kind. Low-flash
    # only (#411): the planner asks for this when the sequential install
    # fits only with the space it frees. Goes through Remove-LegacyData,
    # so every path is positively identified (Assert-Removable) and logged.
    $items = @(Get-PruneToOneItems)
    if ($items.Count -eq 0) { return [long]0 }
    Info "Free flash is short for this install: keeping only the newest backup generation of each kind (older generations are removed below; download a backup from the web UI first if you need one)."
    $script:PrunedToOne = $true
    $script:LegacyItems = [System.Collections.ArrayList]::new()
    foreach ($item in $items) { $LegacyItems.Add($item) | Out-Null }
    # Remove-LegacyData rescans at the end, leaving $LegacyItems current.
    Remove-LegacyData "Removing older backup generations (keeping the newest of each kind)"
    $script:HandoffDirs.Clear()
    foreach ($g in @($BackupGensByKind["handoff"])) { $HandoffDirs.Add([string]$g.Path) | Out-Null }
}

function Remove-LegacyData([string]$Title = "Removing dead legacy data (automatic cleanup)") {
    # Remove every positively identified dead-data item; log each one.
    Step $Title
    $removedBytes = [long]0
    foreach ($item in @($LegacyItems)) {
        $path = [string]$item.Path
        $kind = [string]$item.Class
        Assert-Removable $path $kind
        if ($kind -eq "root_tool_dropbear") {
            $r = Invoke-RemoteRc $RootToolDropbearRemove $null 30000
            if ($r.Code -eq 0 -and $r.Out.Trim() -eq "removed") {
                KV "removed_legacy class=root_tool_dropbear bytes=$($item.Bytes) files=1 path=$path"
                KV "removed_leftover=$path"
                $removedBytes += [long]$item.Bytes
            } else {
                Info "kept ${path}: SSH doesn't run the installed Dropbear yet"
            }
            continue
        }
        $cmd = "rm -f " + (Remote-Quote $path)
        if ($kind -in @("root_tool_stage", "old_backup") -or $path -cmatch '\.incomplete-webui-handoff-') { $cmd = "rm -rf " + (Remote-Quote $path) }
        $temp = $TempProbePaths -ccontains $path
        if ($temp) { $cmd = Get-ClearTempCommand $path }
        $r = Invoke-RemoteRc $cmd $null 120000
        if ($r.Code -ne 0 -and $temp) { throw "could not remove $path ($($r.Err.Trim())); nothing was installed" }
        if ($r.Code -ne 0) { Info "warning: could not remove ${path}: $($r.Err.Trim())"; continue }
        KV "removed_legacy class=$kind bytes=$($item.Bytes) files=$($item.Files) path=$path"
        if ($kind -eq "root_tool_stage") { KV "removed_leftover=$path" }
        Info "removed $path ($kind, $(Format-KB ([long]$item.Bytes)))"
        $removedBytes += [long]$item.Bytes
    }
    if ($removedBytes -gt 0) {
        KV "legacy_cleanup_removed_bytes=$removedBytes"
        Info "Dead legacy data removed: $(Format-KB $removedBytes) in $($LegacyItems.Count) item(s)."
    } else {
        Info "No dead legacy data to remove."
    }
    Get-RootToolLeftovers
    Get-LegacyCleanup
    Measure-Flash
    if ($null -ne $FlashAvail) {
        KV "flash_free_after_cleanup_bytes=$FlashAvail"
        Info "Flash free after cleanup: $(Format-KB $FlashAvail)."
    }
}

# Measures /pkg/moosehead. Read-only: nothing here or later removes it.
function Get-ExtenderPackage() {
    $script:MooseheadBytes = $null
    $script:MooseheadFiles = [long]0
    $r = Invoke-RemoteRc $ExtenderScan $null 60000
    if ($r.Code -ne 0) { return }
    foreach ($line in ($r.Out -split "`n")) {
        if ($line.Trim() -cmatch '^extender_package bytes=(\d+) files=(\d+) path=(\S+)$' -and $Matches[3] -ceq $ExtenderPackage) {
            $script:MooseheadBytes = [long]$Matches[1]
            $script:MooseheadFiles = [long]$Matches[2]
        }
    }
}

function Get-HeldOpenFiles() {
    # Which destinations a running process has open ($HeldOpenScan). Read-only.
    # A scan that cannot answer leaves the list empty, which is the old
    # behaviour; the install still measures free flash before every file and
    # its rollback no longer depends on it (see Restore-ChangedItem).
    $HeldOpenPaths.Clear()
    $r = Invoke-RemoteRc $HeldOpenScan $null 60000
    if ($r.Code -ne 0) { return }
    $dests = @($Candidates | ForEach-Object { $_.Dest })
    foreach ($line in ($r.Out -split "`n")) {
        if ($line.Trim() -cmatch '^held_open path=(/\S*)$' -and ($dests -ccontains $Matches[1])) {
            $HeldOpenPaths.Add($Matches[1]) | Out-Null
        }
    }
    foreach ($dest in @($HeldOpenPaths | Sort-Object)) { KV "held_open dest=$dest" }
}

function Test-RootToolDropbearRemovable() {
    # True when the root tool's Dropbear is a separate copy that SSH no longer
    # uses and phase 1 won't link.
    # Separate means its only name: with a second link (ours, or anything
    # else), removing it frees nothing. Inode numbers can't tell: the hub's
    # unionfs numbers each path afresh after a reboot.
    if (-not ($DropbearCopies.Contains($DropbearDest) -and $DropbearLinks.Contains($RootToolDropbear))) { return $false }
    if ($DropbearLinks[$RootToolDropbear] -ne 1) { return $false }
    # And only while ours is a working Dropbear: never trade the root tool's
    # copy for a damaged one.
    if (-not ($Probe.Contains($DropbearDest) -and ($DropbearBuilds.Keys -ccontains [string]$Probe[$DropbearDest]["md5"]))) { return $false }
    $wrapper = $Candidates | Where-Object { $_.Dest -eq "/usr/sbin/dropbear" } | Select-Object -First 1
    if ($null -eq $wrapper -or -not $Probe.Contains("/usr/sbin/dropbear")) { return $false }
    if ($Probe["/usr/sbin/dropbear"]["md5"] -cne $wrapper.Md5) { return $false }
    return -not [bool]($Candidates | Where-Object { $_.LinkSource -eq $RootToolDropbear })
}

function Get-LeftoverCredit() {
    # Flash the removable root-tool leftovers are estimated to free. Base64
    # chunks compress to about two thirds; count three fifths.
    $credit = [long]0
    foreach ($s in $RootToolStages) { $credit += [long][Math]::Floor($s.Bytes * 3 / 5) }
    if (Test-RootToolDropbearRemovable) {
        $dropbear = $Candidates | Where-Object { $_.Dest -eq $DropbearDest } | Select-Object -First 1
        if ($null -ne $dropbear -and $dropbear.Bytes -gt 0) {
            # Ours scaled down to a smaller root-tool copy, never up: the
            # other build of 2025.89 is ours plus a .pdr section that
            # compresses to a fraction of its size, so scaling by size
            # would over-credit it. Errs low: safe.
            $size = [long]$dropbear.Bytes
            if ($Probe.Contains($RootToolDropbear) -and $Probe[$RootToolDropbear]["size"]) { $size = [long]$Probe[$RootToolDropbear]["size"] }
            if ($size -gt $dropbear.Bytes) { $size = [long]$dropbear.Bytes }
            $credit += [long][Math]::Floor($dropbear.FlashBytes * $size / $dropbear.Bytes)
        }
    }
    return $credit
}

function Get-ActiveCandidates() {
    # While a batch installs (#453: a hub that can't hold the whole update
    # at once), only that batch's files: staging, rollback copies, the
    # install and its verification all work on it, as install_webui.py does.
    if ($null -ne $script:CurrentBatch) { return @($script:CurrentBatch) }
    return @($Candidates | Where-Object { $_.Action -in @("replace", "create") })
}

function Get-RamStatus() {
    # Usable RAM from /proc/meminfo; staging and rollback copies live in tmpfs.
    # The hub kernel has no MemAvailable, so credit what the kernel reclaims for
    # tmpfs on demand: inactive file cache and reclaimable slab (see install_webui.py).
    $out = Invoke-Remote "cat /proc/meminfo" $null 30000
    if ($out -cnotmatch '(?m)^MemFree:\s+(\d+) kB\s*$') { Stop-WithValidation "could not read MemFree from /proc/meminfo" }
    $kb = [long]$Matches[1]
    foreach ($field in 'Inactive\(file\)', 'SReclaimable') {
        if ($out -cmatch "(?m)^${field}:\s+(\d+) kB\s*$") { $kb += [long]$Matches[1] }
    }
    $script:RamFreeBytes = $kb * 1024
}

function Build-Plans() {
    Step "Planning changed destinations"
    $script:ForwardTotal = 0
    $script:RollbackTotal = 0
    $script:StagedTotal = 0
    $script:FlashReleased = 0
    $copies = [long]0
    foreach ($cand in $Candidates) {
        $script:StagedTotal += $cand.Bytes
        $state = $Probe[$cand.Dest]
        if ($cand.Action -in @("replace", "create")) {
            $script:ForwardTotal += $cand.Bytes
            if (-not $cand.LinkSource) { $copies += $cand.FlashBytes }
        }
        if ($cand.Action -eq "replace") {
            $old = [long]$state["size"]
            $script:RollbackTotal += $old
            # The replaced original's flash comes back after the rename;
            # assume it compressed like its replacement.
            $script:FlashReleased += [long][Math]::Floor($cand.FlashBytes * $old / [Math]::Max($cand.Bytes, 1))
        }
        $existsFlag = 0
        if ($state["kind"] -eq "regular") { $existsFlag = 1 }
        $link = ""
        if ($cand.LinkSource) { $link = " link=$($cand.LinkSource)" }
        KV "destination dest=$($cand.Dest) exists=$existsFlag action=$($cand.Action) bytes=$($cand.Bytes) mode=$($cand.Mode)$link"
    }
    # Staged candidates already occupy RAM; rollback copies are added next.
    $script:RamRequiredBytes = $RollbackTotal + $RamMarginBytes
    # Phase 1 writes every new copy before any original goes, after the
    # handoff backup: text the installer hasn't read, assumed to halve.
    $handoff = [long]0
    if ((Get-ActiveCandidates).Count -gt 0) { $handoff = [long][Math]::Floor($HandoffEstimate / 2) + 1024 }
    $script:FlashWritten = $copies + $handoff
    $margin = [long]0
    if ($copies -gt 0) { $margin = Get-FlashMargin $copies }
    $script:FlashRequired = $FlashWritten + $margin
    $script:CopiesFlash = [long]$copies
    Set-InstallPlan $copies $handoff
}

function Test-HeldBinary([string]$Dest) {
    # A held-open file whose old copy may be freed first (tier 2) by stopping
    # its program: a binary in /data/codex/bin (install_webui.py held_binary).
    return $Dest.StartsWith("$BinDir/")
}

function Get-SequentialFlashPlan($Steps, [long]$Avail) {
    # The one-file-at-a-time flash forecast, line for line install_webui.py
    # sequential_flash_plan (and hub_update.sh's flash_short awk). $Steps is
    # one @(new flash, old flash, held, replace, stoppable) per changed file.
    # Returns @{ Fits; Tier2 = step indexes; Required }.
    $cursor = [long]$Avail
    $netBefore = [long]0
    $required = [long]0
    $fits = $true
    $tier2 = @()
    for ($i = 0; $i -lt $Steps.Count; $i++) {
        $newCost = [long]$Steps[$i][0]; $oldFlash = [long]$Steps[$i][1]
        $held = [bool]$Steps[$i][2]; $replace = [bool]$Steps[$i][3]; $stoppable = [bool]$Steps[$i][4]
        if ($newCost -eq 0) { $cursor += $oldFlash; $netBefore += $oldFlash; continue }
        $need1 = $newCost + (Get-FlashMargin $newCost)
        $need2 = $need1
        if ($replace) { $need2 = [Math]::Max(0, $newCost - $oldFlash) + (Get-FlashMargin $newCost) }
        $credit = $oldFlash
        if ($held -and $stoppable -and $replace -and $cursor -ge $need2) {
            $tier2 += $i
            $need = $need2
        } elseif ($cursor -ge $need1) {
            $need = $need1
            if ($held) { $credit = 0 }
        } elseif ($replace -and $cursor -ge $need2) {
            $tier2 += $i
            $need = $need2
        } else {
            $fits = $false
            $need = $need2
            if ($replace) { $tier2 += $i }
        }
        $required = [Math]::Max($required, $need - $netBefore)
        $netBefore += $credit - $newCost
        $cursor += $credit - $newCost
    }
    return @{ Fits = $fits; Tier2 = @($tier2); Required = [long]$required }
}

function Set-SequentialPlan([long]$AvailAtStart) {
    # Tier assignment for the one-file-at-a-time install (Get-SequentialFlashPlan
    # decides, as install_webui.py). Sets $SeqFits, $SeqTier2, $SeqRequired.
    $active = @(Get-ActiveCandidates)
    $steps = @()
    foreach ($cand in $active) {
        $newCost = [long]0
        if (-not $cand.LinkSource) { $newCost = [long]$cand.FlashBytes }
        $oldFlash = [long]0
        if ($cand.Action -eq "replace") {
            $old = [long]$Probe[$cand.Dest]["size"]
            $oldFlash = [long][Math]::Floor($cand.FlashBytes * $old / [Math]::Max($cand.Bytes, 1))
        }
        $held = ($cand.Action -eq "replace") -and ($HeldOpenPaths -ccontains $cand.Dest)
        $steps += ,@($newCost, $oldFlash, $held, ($cand.Action -eq "replace"), (Test-HeldBinary $cand.Dest))
    }
    $plan = Get-SequentialFlashPlan $steps $AvailAtStart
    $script:SeqFits = $plan.Fits
    $script:SeqTier2 = @($plan.Tier2 | ForEach-Object { $active[$_].Dest })
    $script:SeqRequired = $plan.Required
}

function Set-InstallPlan([long]$Copies, [long]$HandoffFlash) {
    # Choose the install execution for the measured free flash, like
    # install_webui.py: two-phase as before; then sequential with the
    # handoff on flash; then sequential with the handoff in RAM; then the
    # same with older backups pruned to the newest generation (estimated
    # here, actually removed and re-measured by a real run). No measured
    # flash keeps the two-phase commit, exactly as before.
    $script:InstallMode = "two-phase"
    $script:HandoffOnFlash = $true
    $script:Tier2Dests = @()
    $script:PlanFits = $true
    $script:PlanPruneCredit = [long]0
    $script:PlanNeedsPrune = $false
    $script:FlashShortfallBytes = [long]0
    if ($null -eq $FlashAvail) { return }
    if ((Get-ActiveCandidates).Count -eq 0) { return }
    $credit = Get-LegacyCredit
    $avail = [long]$FlashAvail
    if (($avail + $credit) -ge $FlashRequired) { return }
    Set-SequentialPlan ($avail + $credit - $HandoffFlash)
    if ($SeqFits) {
        $script:InstallMode = "sequential"
        $script:Tier2Dests = @($SeqTier2)
        $script:FlashRequired = $SeqRequired + $HandoffFlash
        $script:FlashWritten = $Copies + $HandoffFlash
        return
    }
    Set-SequentialPlan ($avail + $credit)
    if ($SeqFits) {
        $script:InstallMode = "sequential"
        $script:HandoffOnFlash = $false
        $script:Tier2Dests = @($SeqTier2)
        $script:FlashRequired = $SeqRequired
        $script:FlashWritten = $Copies
        return
    }
    $pruneCredit = Get-PruneToOneCredit
    Set-SequentialPlan ($avail + $credit + $pruneCredit)
    $script:InstallMode = "sequential"
    $script:HandoffOnFlash = $false
    $script:Tier2Dests = @($SeqTier2)
    $script:FlashRequired = $SeqRequired
    $script:FlashWritten = $Copies
    $script:PlanPruneCredit = $pruneCredit
    if ($SeqFits) {
        $script:PlanNeedsPrune = ($pruneCredit -gt 0)
    } else {
        $script:PlanFits = $false
        $script:FlashShortfallBytes = [Math]::Max(0, $SeqRequired - ($avail + $credit + $pruneCredit))
    }
}

function Get-FlashAfter() {
    # Estimated free flash once the install (and any opted-in cleanup) is done.
    $credit = Get-LegacyCredit
    $avail = [long]0
    if ($null -ne $FlashAvail) { $avail = $FlashAvail }
    return [long][Math]::Max(0, $avail + $credit - $FlashWritten + $FlashReleased)
}

function Get-FlashShortfall([long]$Credit = 0) {
    # Bytes of flash missing for the chosen plan; 0 when it fits or free
    # flash could not be measured. The planner already counted credits.
    if ($null -eq $FlashAvail) { return [long]0 }
    if ($PlanFits) { return [long]0 }
    return [long][Math]::Max(1, $FlashShortfallBytes)
}

function Get-UpdateFlashNeed() {
    # Flash a later codex_webui update needs: updates install one file at
    # a time, freeing the old copy first when the new one alone does not
    # fit, so only the growth over the copy on the hub now plus the
    # margin is needed.
    $webui = $Candidates | Where-Object { $_.Dest -eq $WebuiDest } | Select-Object -First 1
    $old = [long]0
    if ($Probe.Contains($WebuiDest)) { $old = [long]$Probe[$WebuiDest]["size"] }
    $oldFlash = [long][Math]::Floor($webui.FlashBytes * $old / [Math]::Max($webui.Bytes, 1))
    return [long]([Math]::Max(0, $webui.FlashBytes - $oldFlash) + (Get-FlashMargin $webui.FlashBytes))
}

function Count-BackupGenerations() {
    # Trailing ':' pins the exit to 0 (see install_webui.py): an empty last root would otherwise exit 1.
    $cmd = 'for d in /data/codex-backups /data/codex/resource-backups /data/codex/update-backups; do [ -d "$d" ] || continue; for n in "$d"/*; do [ -e "$n" ] && echo "$n"; done; done; :'
    $out = Invoke-Remote $cmd $null 30000
    foreach ($line in ($out -split "`n")) {
        $path = $line.Trim()
        $name = $path.Split('/')[-1]
        if (-not $name) { continue }
        if ($name -match '^webui-handoff-\d{8}-\d{6}$') {
            $Generations["handoff"]++
            if ($path -ceq "$HandoffRoot/$name") { $HandoffDirs.Add($path) | Out-Null }
        }
        elseif ($name -match '^settings_\d{8}_\d{6}$') { $Generations["settings"]++ }
        elseif ($name -match '^\d{8}_\d{6}$') { $Generations["resource"]++ }
        elseif ($name -match '^\d+$') { $Generations["update"]++ }
    }
}

function Get-HandoffEstimate() {
    $total = 0
    foreach ($path in $HandoffRequiredPaths) {
        if ($Probe.Contains($path) -and $Probe[$path]["kind"] -eq "regular") {
            $total += [long]$Probe[$path]["size"]
        }
    }
    $script:HandoffEstimate = $total
}

function Set-Verdict() {
    if ($Verdict -eq $VerdictConfigUncertain) { return }
    $credit = Get-LegacyCredit
    if ($PlacementShortfall -gt 0) {
        $script:Verdict = $VerdictRollbackCapacity
        $VerdictReasons.Add($PlacementReason) | Out-Null
    } elseif (($null -eq $FlashAvail) -and ((Get-ActiveCandidates).Count -gt 0) -and -not $SkipFlashCheck) {
        # A probe that can't answer is not a measurement (see install_webui.py).
        $script:Verdict = $VerdictCapacity
        $script:CapacityStage = "unmeasured"
        $note = $FlashNote
        if (-not $note) { $note = "no answer" }
        $VerdictReasons.Add("free flash on $FlashPath could not be measured ($note)") | Out-Null
    } elseif ((Get-FlashShortfall $credit) -gt 0 -and -not $SkipFlashCheck) {
        $script:Verdict = $VerdictCapacity
        $script:CapacityStage = "preflight"
        $reason = "free flash $FlashAvail < estimated need $FlashRequired"
        $freed = $credit + $PlanPruneCredit
        if ($freed -gt 0) { $reason += " (after about $freed freed by automatic cleanup)" }
        $reason += "; short by $FlashShortfallBytes bytes"
        $VerdictReasons.Add($reason) | Out-Null
    } else {
        $script:Verdict = $VerdictAllowed
    }
}

# ---------------------------------------------------------------- report

function Show-PreflightReport() {
    # NOTE(InstallerCliUX): human-facing Step/Info strings in this function are
    # owned by InstallerCliUX; the KV key=value lines are the stable contract.
    Step "Preflight report"
    Info "Status so far uses private volatile staging under /var/volatile/codex-install-* only."
    if ($PreflightOnly) {
        Info "No persistent hub paths have been written, pruned, handed off, installed, or restarted yet."
    } else {
        Info "So far only dead legacy data (see removed_legacy lines) may have been removed; nothing has been handed off, installed, or restarted yet."
    }
    if ($PreflightOnly) {
        Info "Mode: -PreflightOnly - stages, verifies, compares, and prints a terminal verdict; performs no persistent writes and no service actions."
    }
    if ($FirstInstall) {
        Info "Install mode: first install - the hub has no configuration of ours yet, so configuration candidates are written."
    } elseif ($CleanInstall) {
        Info "Install mode: explicit clean install - configuration candidates are regenerated."
    } else {
        Info "Install mode: default upgrade - existing configuration is preserved unless a candidate explicitly replaces it."
    }
    $mode = "upgrade"
    if ($CleanInstall) { $mode = "clean" }
    KV "preflight_mode=$mode"
    if ($MultiRemoteForce) { KV "multi_remote=force-off" } elseif ($MultiRemote) { KV "multi_remote=$MultiRemote" } else { KV "multi_remote=unchanged" }
    if ($MultiRemote -eq "on") {
        Info "Multiple remotes of one model: $HalMultiDest is the hub's own hal with per-slot remote threads and the one-remote-per-model rule lifted for remotes without a screen; rcS.local runs it from the next boot."
    }
    if ($TwoScreen) { KV "two_screen=$TwoScreen" } else { KV "two_screen=unchanged" }
    if ($TwoScreen -and $TwoScreenSettings.Contains($TwoScreen)) {
        $remotesPatch = Get-HalRemotesPatchDoc
        $suffix = if ($TwoScreen.EndsWith("once")) { ", for that boot only." } else { "." }
        Info "Two remotes with a screen: $HalRemotesDest is the hub's own hal (md5 $($remotesPatch.stock_md5)) with the link to screen remotes kept per radio slot (md5 $($remotesPatch.patched_md5)); rcS.local runs it from the next boot$suffix"
    }
    if ($null -eq $script:NtpServers) { KV "ntp_servers=unchanged" }
    elseif ($script:NtpServers.Count -eq 0) { KV "ntp_servers=public" }
    else { KV ("ntp_servers=" + ($script:NtpServers -join ",")) }
    KV "candidate_count=$($Candidates.Count)"
    KV "changed_count=$((Get-ActiveCandidates).Count)"
    Info "Candidate destinations and nonsensitive expected MD5 hashes (sensitive values redacted):"
    for ($i = 0; $i -lt $Candidates.Count; $i++) {
        $cand = $Candidates[$i]
        $shown = $cand.Md5
        if ($cand.Sensitive) { $shown = "<hidden>" }
        KV "candidate index=$i dest=$($cand.Dest) bytes=$($cand.Bytes) md5=$shown mode=$($cand.Mode) kind=$($cand.Kind) action=$($cand.Action) flash=$($cand.FlashBytes)"
        Info "candidate[$i] path=$($cand.Dest) expected_md5=$shown bytes=$($cand.Bytes) mode=$($cand.Mode) action=$($cand.Action)"
    }
    if (-not $CleanInstall) {
        KV "protected_upgrade_paths=$($UpgradeProtectedPaths -join ',')"
        Info "Upgrade protects existing configuration at: $($UpgradeProtectedPaths -join ', ')"
    }
    KV "backup_generations handoff=$($Generations['handoff']) resource=$($Generations['resource']) settings=$($Generations['settings']) update=$($Generations['update'])"
    KV "handoff_estimate_bytes=$HandoffEstimate"
    if ($null -eq $FlashAvail) { KV "flash_capacity_check=two-phase-commit" } else { KV "flash_capacity_check=measured" }
    KV "forward_total_bytes=$ForwardTotal"
    KV "rollback_total_bytes=$RollbackTotal"
    KV "staged_total_bytes=$StagedTotal"
    KV "ram_free_bytes=$RamFreeBytes"
    $cacheFree = "unknown"
    if ($null -ne $CacheAvail) { $cacheFree = "$CacheAvail" }
    KV "cache_free_bytes=$cacheFree"
    KV "stage_placement=$StagePlacement"
    KV "batch_count=$($Batches.Count)"
    if ($PlacementShortfall -gt 0) { KV "placement_shortfall_bytes=$PlacementShortfall" }
    KV "ram_required_bytes=$RamRequiredBytes"
    KV "flash_required_bytes=$FlashRequired"
    KV "legacy_credit_bytes=$(Get-LegacyCredit)"
    KV "install_mode=$InstallMode"
    $placement = "flash"
    if (-not $HandoffOnFlash) { $placement = "ram" }
    KV "handoff_placement=$placement"
    if ($Tier2Dests.Count -gt 0) { KV "tier2_dests=$($Tier2Dests -join ',')" }
    if ($PrunedToOne -or $PlanNeedsPrune) {
        $p1 = "planned"
        if ($PrunedToOne) { $p1 = "1" }
        KV "low_flash_prune_to_one=$p1"
        KV "low_flash_prune_credit_bytes=$PlanPruneCredit"
    }
    if ($FlashShortfallBytes -gt 0) { KV "flash_shortfall_bytes=$FlashShortfallBytes" }
    if ($null -ne $FlashAvail) {
        KV "flash_total_bytes=$FlashTotal"
        KV "flash_free_bytes=$FlashAvail"
        KV "flash_after_bytes=$(Get-FlashAfter)"
    }
    Show-FlashReport
    Info "RAM: free=$RamFreeBytes required=$RamRequiredBytes (rollback copies $RollbackTotal + margin $RamMarginBytes)"
    if ($StagePlacement -eq "cache") {
        $costs = Get-PlacementCosts @(Get-ActiveCandidates)
        Info "$(Get-PlainText 'ram_short_staging') ($($costs[0] + $costs[1] + $HandoffBudgetBytes + $RamMarginBytes) bytes needed, $RamFreeBytes usable; $(Format-KB $CacheAvail) free of $(Format-KB $CacheTotal))."
    } elseif ($Batches.Count -gt 1) {
        $cacheShown = "unknown"
        if ($null -ne $CacheAvail) { $cacheShown = Format-KB $CacheAvail }
        Info "$(Get-PlainText 'batch_install') Neither RAM ($RamFreeBytes usable) nor /cache flash ($cacheShown free) can hold all $((Get-ActiveCandidates).Count) changed files at once, so the install runs in $($Batches.Count) batches. Each batch is staged, installed and verified on its own, with its own verified rollback copies; a batch that fails rolls back only that batch."
    }
    if ($null -eq $CacheAvail -and $CacheNote) {
        Info "/cache could not be measured ($CacheNote); staging stays in RAM."
    }
    if ($null -eq $CacheAvail -and $CacheOtaNote) {
        Info "$(Get-PlainText 'cache_firmware_guard') ($CacheOtaNote) Staging stays in RAM."
    }
    if ($null -eq $CacheAvail -and $CacheSpaceNote) {
        Info "$(Get-PlainText 'cache_space') ($CacheSpaceNote) Staging stays in RAM."
    }
    foreach ($reason in $VerdictReasons) {
        KV "verdict_reason=$reason"
        Info "verdict_reason: $reason"
    }
    Show-Verdict
}

function Show-FlashReport() {
    # NOTE(InstallerCliUX): human-facing prose; the KV key=value lines are the
    # stable contract.
    if ($null -eq $FlashAvail) {
        Info "Free flash couldn't be measured ($FlashNote): changed files (about $(Format-KB $FlashWritten) on flash) are written as $NewSuffix copies first, and the install stops with no live changes if flash fills up."
    } elseif ($InstallMode -eq "sequential") {
        Info "Flash: $(Format-KB $FlashAvail) free of $(Format-KB $FlashTotal). The changed files are replaced one at a time, so the install needs about $(Format-KB $FlashRequired) at its largest step (not every new copy at once)."
        if (-not $HandoffOnFlash) {
            Info "The handoff backup is kept in RAM during this install (no flash) and saved to the hub afterwards only if space then allows."
        }
        foreach ($dest in $Tier2Dests) {
            Info "${dest}: its new copy alone is larger than the flash free at its step, so its old copy (already verified in RAM) is freed first, then the verified new copy is renamed in. The file is absent only inside that step, never partial; a power loss there leaves the hub running over SSH without it until this installer is run again."
        }
        if ($PrunedToOne) {
            Info "Older backup generations were pruned to the newest one of each kind to free flash for this install (see removed_legacy lines)."
        } elseif ($PlanNeedsPrune) {
            Info "When this install runs it will prune older backup generations to the newest one of each kind, freeing about $(Format-KB $PlanPruneCredit)."
        }
        if ((Get-FlashShortfall) -gt 0 -and $SkipFlashCheck) {
            Info "-SkipFlashCheck: installing anyway; the install stops and rolls back if flash fills up."
        }
        $after = Get-FlashAfter
        Info "About $(Format-KB $after) will be free afterwards."
        $updateNeed = Get-UpdateFlashNeed
        if ($after -lt $updateNeed) {
            Info "That is less than the $(Format-KB $updateNeed) a later web UI update needs. Free some space before updating (see the README)."
        }
    } else {
        Info "Flash: $(Format-KB $FlashAvail) free of $(Format-KB $FlashTotal). The changed files need about $(Format-KB $FlashRequired) while old and new copies both exist (an estimate with a safety margin)."
        if ((Get-FlashShortfall) -gt 0 -and $SkipFlashCheck) {
            Info "-SkipFlashCheck: installing anyway; the install stops with no live changes if flash fills up."
        }
        $after = Get-FlashAfter
        Info "About $(Format-KB $after) will be free afterwards."
        $updateNeed = Get-UpdateFlashNeed
        if ($after -lt $updateNeed) {
            Info "That is less than the $(Format-KB $updateNeed) a later web UI update needs. Free some space before updating (see the README)."
        }
    }
    foreach ($cand in (Get-ActiveCandidates)) {
        if ($cand.LinkSource) {
            KV "flash_link dest=$($cand.Dest) source=$($cand.LinkSource)"
            Info "$($cand.Dest): harmony-hub-root's copy of the same Dropbear at $($cand.LinkSource) is reused as a hard link, so it takes no extra flash."
        }
    }
    foreach ($item in @($LegacyItems)) {
        KV "legacy_cleanup class=$($item.Class) bytes=$($item.Bytes) files=$($item.Files) path=$($item.Path)"
        if ($item.Class -in @("root_tool_stage", "root_tool_dropbear")) {
            KV "root_tool_leftover bytes=$($item.Bytes) files=$($item.Files) path=$($item.Path)"
        }
        Info "Dead legacy data: $($item.Path) ($($item.Class), $(Format-KB ([long]$item.Bytes)) in $($item.Files) file(s))."
    }
    if ($LegacyItems.Count -gt 0) {
        if ($PreflightOnly) {
            Info "Dead legacy data is removed automatically when the install runs; preflight-only removes nothing."
        } else {
            Info "Dead legacy data was removed automatically before the capacity check (see removed_legacy lines)."
        }
    }
    if ($null -ne $MooseheadBytes) {
        KV "extender_package bytes=$MooseheadBytes files=$MooseheadFiles path=$ExtenderPackage"
        Info "Harmony Hub Extender package found at $ExtenderPackage ($(Format-KB $MooseheadBytes) in $MooseheadFiles file(s)). It uses a large share of the hub's flash. The installer never removes it; back it up and remove it yourself only if you no longer use a Harmony Hub Extender (see docs/INSTALL.md)."
    }
}

function Show-Verdict() {
    # NOTE(InstallerCliUX): human-facing verdict prose is owned by
    # InstallerCliUX; the verdict= KV line is the stable contract.
    KV "verdict=$Verdict"
    Info "Terminal verdict: $Verdict"
    $plainKey = $VerdictPlainKey[$Verdict]
    if ($plainKey) {
        foreach ($entry in $PlainErrors) {
            if ($entry.Key -eq $plainKey) { Info "$($entry.What) $($entry.Next)"; break }
        }
    }
    if ($Verdict -eq $VerdictAllowed) {
        Info "ALLOWED - validation and RAM headroom are sufficient for the selected mode."
        if ($PreflightOnly) {
            Info "Preflight-only complete: volatile staging will be removed; no persistent changes or service actions were performed."
        } elseif ($InstallMode -eq "sequential") {
            Info "Persistent install may proceed after this report: files are replaced one at a time ($NewSuffix copy, verify, rename; codex_webui last), with verified rollback copies in RAM throughout."
        } else {
            Info "Persistent install may proceed after this report ($NewSuffix copies, then same-directory renames)."
        }
    } elseif ($Verdict -eq $VerdictCapacity -and $CapacityStage -eq "unmeasured") {
        $note = $FlashNote
        if (-not $note) { $note = "no answer" }
        Info "BLOCKED_CAPACITY - the installer couldn't measure the hub's free flash ($note), so it can't tell whether the update fits. Nothing was installed."
        Info "Restart the hub and run the installer again. If it still can't measure, pass -SkipFlashCheck to install anyway: the install then stops and goes back to the previous software if flash fills up."
    } elseif ($Verdict -eq $VerdictCapacity -and $CapacityStage -eq "preflight") {
        $free = [long]0
        if ($null -ne $FlashAvail) { $free = $FlashAvail }
        Info "BLOCKED_CAPACITY - not enough free flash: about $(Format-KB $FlashRequired) needed, $(Format-KB $free) free (short by $(Format-KB $FlashShortfallBytes)). Nothing was installed."
        if ($LegacyItems.Count -gt 0) {
            Info "Automatic cleanup removed $(Format-KB (Get-LegacyCredit)) of dead legacy data and it still does not fit."
        }
        Info "Free at least $(Format-KB $FlashShortfallBytes) more flash, then run the installer again:"
        $older = @(Get-PruneToOneItems)
        $stepNo = 1
        if ($older.Count -gt 0) {
            $examples = ($older | Select-Object -First 3 | ForEach-Object { "rm -rf $($_.Path)" }) -join "; "
            $more = ""
            if ($older.Count -gt 3) { $more = "; ..." }
            Info " $stepNo. Delete older Melodious backup generations over SSH, keeping the newest generation of each kind. Over SSH that is, for example: $examples$more. The installer does this itself when an install fits after pruning; while blocked it leaves your backups alone."
        } else {
            Info " $stepNo. Delete older Melodious backup generations over SSH, keeping the newest generation of each kind (under /data/codex/resource-backups and /data/codex-backups), after downloading a backup from the web UI if you want to keep one."
        }
        $stepNo++
        if ($null -ne $MooseheadBytes) {
            Info " $stepNo. The Harmony Hub Extender package at $ExtenderPackage ($(Format-KB $MooseheadBytes)) is a likely cause of the shortfall. Back it up and remove it yourself only if you no longer use a Harmony Hub Extender (don't delete it if you still use an Extender); see ""If the hub's flash is full"" in docs/INSTALL.md."
            $stepNo++
        }
        Info " $stepNo. Then run the installer again. Or pass -SkipFlashCheck to try anyway: the install still stops and rolls back to the previous software if flash fills up."
    } elseif ($Verdict -eq $VerdictCapacity) {
        Info "BLOCKED_CAPACITY - flash filled up while writing the new copies; they were removed and no live file changed."
    } elseif ($Verdict -eq $VerdictRollbackCapacity) {
        Info "$(Get-PlainText 'rollback_capacity') The hub cannot hold the files this update needs to stage, in RAM or on /cache flash, even one file at a time. Nothing was written."
        if ($PlacementReason) { Info $PlacementReason }
        Info "Free memory on the hub (reboot it, or stop what else is running), and free space on /cache (old crashlog-*.json files and Melodious logs live there). Then run the installer again."
    } elseif ($Verdict -eq $VerdictConfigUncertain) {
        Info "BLOCKED_CONFIGURATION_UNCERTAINTY - required configuration state is missing or ambiguous for default upgrade; pass -HubId or use -CleanInstall. No persistent changes."
    } else {
        Info "BLOCKED_VALIDATION_FAILURE - staging, path, hash, or probe validation failed; see verdict_reason lines above. No persistent changes."
    }
}

# ---------------------------------------------------------------- mutate

function Add-RollbackCopies() {
    Step "Preparing volatile rollback copies"
    $md5Re = '^[0-9a-f]{32}  .+$'
    # Build rollback records in candidate install order (replaces and creates
    # interleaved) so reverse-order rollback is true reverse install order.
    $active = @(Get-ActiveCandidates)
    for ($i = 0; $i -lt $active.Count; $i++) {
        $cand = $active[$i]
        if ($cand.Action -eq "replace") {
            $state = $Probe[$cand.Dest]
            $rb = "$WorkRoot/rb-{0:D2}-{1}" -f $i, ($cand.Dest.Split('/')[-1])
            $cmd = "cp -p $(Remote-Quote $cand.Dest) $(Remote-Quote $rb) && chmod 600 $(Remote-Quote $rb) && md5sum $(Remote-Quote $rb)"
            $out = Invoke-Remote $cmd $null 90000
            $last = ($out.Trim() -split "`n")[-1].Trim()
            if ($last -cnotmatch $md5Re) { throw "rollback copy verification failed for $($cand.Dest)" }
            $digest = ($last -split "  ", 2)[0]
            if ($digest -cne $state["md5"]) { throw "rollback copy verification failed for $($cand.Dest)" }
            $oldFlash = [long][Math]::Floor($cand.FlashBytes * [long]$state["size"] / [Math]::Max($cand.Bytes, 1))
            $newCost = [long]$cand.FlashBytes
            if ($cand.LinkSource) { $newCost = [long]0 }
            $Changed.Add(@{
                Dest = $cand.Dest
                Mode = $state["mode"]
                Md5 = $state["md5"]
                Rb = $rb
                WasAbsent = $false
                Done = $false
                # Flash a rollback gives back minus what it needs: restores
                # run biggest gain first (Invoke-Rollback).
                FlashDelta = [long]($newCost - $oldFlash)
            }) | Out-Null
            $shown = $state['md5']
            if ($cand.Sensitive) { $shown = "<hidden>" }
            Info "rollback copy ready dest=$($cand.Dest) mode=$($state['mode']) md5=$shown"
        } elseif ($cand.Action -eq "create") {
            $Changed.Add(@{
                Dest = $cand.Dest
                Mode = $cand.Mode
                Md5 = ""
                Rb = ""
                WasAbsent = $true
                Done = $false
                FlashDelta = [long]($(if ($cand.LinkSource) { 0 } else { $cand.FlashBytes }))
            }) | Out-Null
        }
    }
}

function Invoke-HandoffPrune([int]$Keep = $HandoffKeep) {
    # Keep only the newest $Keep installer handoff generations. Only
    # installer-owned webui-handoff-<stamp> directories directly under
    # $HandoffRoot are ever removed; other backups are never touched.
    Step "Pruning installer handoff backups (keeping newest $Keep)"
    $sorted = @($HandoffDirs | Sort-Object)
    $count = [Math]::Max(0, $sorted.Count - $Keep)
    $pattern = '^' + [regex]::Escape($HandoffRoot) + '/webui-handoff-\d{8}-\d{6}$'
    for ($i = 0; $i -lt $count; $i++) {
        $path = $sorted[$i]
        if ($path -cnotmatch $pattern) { throw "refusing to prune unexpected path '$path'" }
        $r = Invoke-RemoteRc ("rm -rf " + (Remote-Quote $path)) $null 60000
        if ($r.Code -ne 0) { Info "warning: could not prune ${path}: $($r.Err.Trim())" } else { KV "pruned=$path" }
    }
    if ($count -eq 0) { Info "nothing to prune" }
}

function New-HandoffBackup([string]$Root = $HandoffRoot) {
    # Bounded handoff backup under $Root (default flash). With a root under
    # the RAM staging tree this is the low-flash variant (#411): same
    # contents, format, and budget, no flash used; Save-RamHandoff saves it
    # to flash after a successful install when space allows. Returns the
    # created directory path.
    if ($Root -eq $HandoffRoot) {
        Step "Creating bounded handoff backup"
    } else {
        Step "Creating bounded handoff backup (RAM, low-flash install)"
    }
    # Sizes come from the BusyBox probe; the budget guard runs on the hub.
    $cmd = "S=`$(date -u +%Y%m%d-%H%M%S); B=$Root; " +
        'I="$B/.incomplete-webui-handoff-$S"; ' +
        'mkdir -p "$B" || exit 1; mkdir "$I" || exit 1; tot=0; '
    foreach ($path in $HandoffRequiredPaths) {
        if (-not ($Probe.Contains($path) -and $Probe[$path]["kind"] -eq "regular")) { continue }
        $size = [long]$Probe[$path]["size"]
        $cmd += "sz=$size; " +
            "if [ `$((tot + sz)) -le $HandoffBudgetBytes ]; then " +
            "n=`$(echo $(Remote-Quote $path) | sed 's#/#_#g'); " +
            "cp -p $(Remote-Quote $path) `"`$I/`$n`" || { rm -rf `"`$I`"; exit 1; }; " +
            'tot=$((tot + sz)); ' +
            "else echo `"handoff_skipped=$path`"; fi; "
    }
    $cmd += 'mv "$I" "$B/webui-handoff-$S" || { rm -rf "$I"; exit 1; }; ' +
        'echo "handoff=$B/webui-handoff-$S"'
    $out = Invoke-Remote $cmd $null 120000
    $created = $null
    foreach ($line in ($out.Trim() -split "`n")) {
        Info $line
        if ($line.StartsWith("handoff=")) { $created = $line.Substring(8).Trim() }
    }
    if (-not $created) { throw "handoff directory rename did not complete" }
    if ($Root -eq $HandoffRoot) { $HandoffDirs.Add($created) | Out-Null }
    return $created
}

function New-HandoffRam() {
    # Handoff backup in the RAM staging tree (low-flash installs).
    $script:HandoffRamDir = New-HandoffBackup "$Stage/handoff-backups"
    KV "handoff_ram=$HandoffRamDir"
}

function Save-RamHandoff() {
    # Save the RAM handoff backup to flash after a verified install. Best
    # effort: the install has already succeeded, so failing to keep the
    # backup only loses the extra manual-recovery copy.
    if (-not $HandoffRamDir) { return }
    try {
        Measure-Flash
        $est = [long]0
        if ((Get-ActiveCandidates).Count -gt 0) { $est = [long][Math]::Floor($HandoffEstimate / 2) + 1024 }
        if ($est -gt 0 -and $null -ne $FlashAvail -and $FlashAvail -lt ($est + (Get-FlashMargin $est))) {
            KV "handoff_persisted=0"
            Info "The handoff backup stayed in RAM only: about $(Format-KB ($est + (Get-FlashMargin $est))) of flash would be needed to keep it on the hub and $(Format-KB $FlashAvail) is free. The verified RAM rollback copies protected the install itself; they are gone now, as staging always is."
            return
        }
        $cmd = "S=`$(date -u +%Y%m%d-%H%M%S); B=$HandoffRoot; " +
            'I="$B/.incomplete-webui-handoff-$S"; ' +
            'mkdir -p "$B" || exit 1; mkdir "$I" || exit 1; ' +
            "cp -r $(Remote-Quote $HandoffRamDir)/* `"`$I/`" || { rm -rf `"`$I`"; exit 1; }; " +
            'mv "$I" "$B/webui-handoff-$S" || { rm -rf "$I"; exit 1; }; ' +
            'echo "handoff=$B/webui-handoff-$S"'
        $out = Invoke-Remote $cmd $null 120000
        $created = $null
        foreach ($line in ($out.Trim() -split "`n")) {
            if ($line.StartsWith("handoff=")) { $created = $line.Substring(8).Trim() }
        }
        if (-not $created) { throw "handoff directory rename did not complete" }
        $HandoffDirs.Add($created) | Out-Null
        KV "handoff_persisted=$created"
        Info "RAM handoff backup saved to the hub at $created"
        $keep = $HandoffKeep
        if ($PrunedToOne) { $keep = $LowFlashKeep }
        Invoke-HandoffPrune $keep
    } catch {
        KV "handoff_persisted=0"
        Info "warning: the RAM handoff backup could not be kept on the hub ($($_.Exception.Message)); the install itself already succeeded and was verified."
    }
}

function Remove-RootToolLeftovers() {
    # Compatibility alias: cleanup is automatic (Remove-LegacyData).
    Remove-LegacyData
}

function Show-FlashAfterInstall() {
    Measure-Flash
    if ($null -eq $FlashAvail) { return }
    KV "flash_free_after_bytes=$FlashAvail"
    Info "Flash free after the install: $(Format-KB $FlashAvail)."
    $updateNeed = Get-UpdateFlashNeed
    if ($FlashAvail -lt $updateNeed) {
        Info "A later web UI update needs about $(Format-KB $updateNeed). Free some space before updating (see the README)."
    }
}

function Remove-NewCopies() {
    # Remove every <dest>.codex-new this run wrote; return those that failed.
    $failed = @()
    foreach ($path in @($NewCopies)) {
        $r = Invoke-RemoteRc (Get-ClearTempCommand $path) $null 30000
        if ($r.Code -ne 0) { $failed += $path }
    }
    $NewCopies.Clear()
    return $failed
}

function Invoke-TempWrite([string]$New, [string]$Command, [int]$TimeoutMs) {
    # Run $Command, which writes <dest>.codex-new, once that name is clear.
    $r = Invoke-RemoteRc "$(Get-ClearTempCommand $New) && $Command" $null $TimeoutMs
    if ($r.Code -eq $TempNameTaken) {
        $NewCopies.Remove($New)  # not this run's, so the rollback leaves it alone too
        throw (New-Object InstallFailure "could not write ${New}: $($r.Err.Trim())")
    }
    return $r
}

function Add-NewCopyLink($Cand, [string]$New) {
    # Hard-link an identical (or equivalent) file already on the hub as <dest>.codex-new.
    $cmd = "ln $(Remote-Quote $Cand.LinkSource) $(Remote-Quote $New) && " +
        "chmod $(Remote-Quote $Cand.Mode) $(Remote-Quote $New) && md5sum $(Remote-Quote $New)"
    $r = Invoke-TempWrite $New $cmd 60000
    $last = ($r.Out.Trim() -split "`n")[-1].Trim()
    if (($r.Code -eq 0) -and ($last -cmatch '^[0-9a-f]{32}  .+$') -and (($last -split "  ", 2)[0] -ceq $Cand.LinkMd5)) {
        Info "linked dest=$New to $($Cand.LinkSource) (no extra flash)"
        $Cand.Linked = $true
        return $true
    }
    Invoke-RemoteRc ("rm -f " + (Remote-Quote $New)) $null 30000 | Out-Null
    $why = $r.Err.Trim()
    if (-not $why) { $why = "verification failed" }
    Info "could not link $($Cand.LinkSource) ($why); copying instead"
    # Its bytes were not staged (the link was expected): fetch and stage this
    # one file now so the copy below has something to copy.
    $Cand.LinkSource = ""
    $Cand.LinkMd5 = ""
    $Cand.LinkBytes = 0
    $name = "00-" + ($Cand.Dest.Split('/')[-1])
    $Cand.StagedName = $name
    $remote = "$WorkRoot/$name"
    $data = Get-CandidateData $Cand
    Invoke-Remote "cat > $(Remote-Quote $remote) && chmod 600 $(Remote-Quote $remote)" $data 180000 | Out-Null
    if ((Get-RemoteMd5 $remote) -cne $Cand.Md5) { throw "staged md5 mismatch for $remote after upload" }
    $Cand.Staged = $true
    return $false
}

function Write-NewCopies() {
    # Phase 1: write and verify <dest>.codex-new next to every changed dest.
    Step "Phase 1: writing verified $NewSuffix copies (no live file changes)"
    foreach ($cand in (Get-ActiveCandidates)) {
        $new = $cand.Dest + $NewSuffix
        $NewCopies.Add($new) | Out-Null
        if ($cand.LinkSource -and (Add-NewCopyLink $cand $new)) { continue }
        $cmd = "cp $(Remote-Quote "$WorkRoot/$($cand.StagedName)") $(Remote-Quote $new) && " +
            "chmod $(Remote-Quote $cand.Mode) $(Remote-Quote $new) && md5sum $(Remote-Quote $new)"
        $r = Invoke-TempWrite $new $cmd 180000
        $last = ($r.Out.Trim() -split "`n")[-1].Trim()
        $ok = ($r.Code -eq 0) -and ($last -cmatch '^[0-9a-f]{32}  .+$') -and (($last -split "  ", 2)[0] -ceq $cand.Md5)
        if (-not $ok) {
            $left = @(Remove-NewCopies)
            $reason = $r.Err.Trim()
            if (-not $reason) { $reason = "copy verification failed" }
            if ($left.Count -gt 0) {
                throw (New-Object InstallFailure "could not write $new ($reason) and could not remove $($left -join ', ')")
            }
            throw (New-Object CapacityAbort "could not write ${new}: $reason")
        }
        Info "staged dest=$new bytes=$($cand.Bytes)"
    }
}

function Install-Sequence() {
    # Phase 2: rename each verified copy over its destination, codex_webui last.
    Step "Phase 2: renaming new copies into place (codex_webui last)"
    foreach ($cand in (Get-ActiveCandidates)) {
        $new = $cand.Dest + $NewSuffix
        $r = Invoke-RemoteRc ("mv -f " + (Remote-Quote $new) + " " + (Remote-Quote $cand.Dest)) $null 60000
        if ($r.Code -ne 0) { throw "rename failed for $($cand.Dest): $($r.Err.Trim())" }
        $NewCopies.Remove($new)
        foreach ($item in $Changed) { if ($item.Dest -eq $cand.Dest) { $item.Done = $true } }
        $shown = $cand.Bytes
        if ($cand.Linked) { $shown = $cand.LinkBytes }
        Info "installed dest=$($cand.Dest) mode=$($cand.Mode) bytes=$shown"
    }
}

function Measure-StepFlash([long]$Need) {
    # Free flash right now, for one sequential step that wants $Need. A
    # reading under $Need is taken again ($FlashSettleReads times at most,
    # while it keeps rising): space freed by the previous step is reported
    # only once its erase blocks have been erased. $null when the probe
    # gives no answer; the step then follows the preflight plan.
    Measure-Flash
    $avail = $FlashAvail
    $reads = 0
    while (($null -ne $avail) -and ($avail -lt $Need) -and ($reads -lt $FlashSettleReads)) {
        Start-Sleep -Seconds $FlashSettleSeconds
        Measure-Flash
        $reads++
        if (($null -eq $FlashAvail) -or ($FlashAvail -le $avail)) { break }
        $avail = $FlashAvail
    }
    return $avail
}

function Write-NewCopy($Cand, [string]$New) {
    # Write and verify <dest>.codex-new; returns "" or the failure reason.
    if ($Cand.LinkSource) {
        if (Add-NewCopyLink $Cand $New) { return "" }
    }
    $cmd = "cp $(Remote-Quote "$WorkRoot/$($Cand.StagedName)") $(Remote-Quote $New) && " +
        "chmod $(Remote-Quote $Cand.Mode) $(Remote-Quote $New) && md5sum $(Remote-Quote $New)"
    $r = Invoke-TempWrite $New $cmd 180000
    $last = ($r.Out.Trim() -split "`n")[-1].Trim()
    $ok = ($r.Code -eq 0) -and ($last -cmatch '^[0-9a-f]{32}  .+$') -and (($last -split "  ", 2)[0] -ceq $Cand.Md5)
    if (-not $ok) {
        $reason = $r.Err.Trim()
        if (-not $reason) { $reason = "copy verification failed" }
        return $reason
    }
    Info "staged dest=$New bytes=$($Cand.Bytes)"
    return ""
}

function Invoke-PruneForStep([string]$Dest) {
    # A write ran out of flash: prune backups to the newest generation of
    # each kind, once per run. $true when there was something to prune.
    if ($PrunedToOne) { return $false }
    if (@(Get-PruneToOneItems).Count -eq 0) { return $false }
    KV "low_flash_prune_for=$Dest"
    Remove-PruneToOne | Out-Null
    return $true
}

function Clear-OldCopy($Cand) {
    # Tier 2: stop any running copy and free the old file, whose verified
    # rollback copy is in RAM, like install_webui.py. The file is emptied
    # before it is removed: emptying gives the flash back even while
    # something still has the file open, which removing alone does not (on
    # Hub 1 a removed codex_webui kept its 892 KB until the update ended).
    # While the old copy is still executing the hub refuses to empty it
    # ("Text file busy"), so the command waits for it to go, at most 15 s,
    # killing it outright after 5. If it never goes, the file is untouched.
    # Once emptied it is marked done, so any failure restores it.
    $base = Remote-Quote ($Cand.Dest.Split('/')[-1])
    $Tier2Used.Add($Cand.Dest) | Out-Null
    $cmd = "killall $base 2>/dev/null; n=0; " +
        "until cp /dev/null $(Remote-Quote $Cand.Dest) 2>/dev/null; do n=`$((n+1)); " +
        "[ `$n -ge 15 ] && exit 1; [ `$n -ge 5 ] && killall -9 $base 2>/dev/null; sleep 1; done; " +
        "echo emptied"
    $r = Invoke-RemoteRc $cmd $null 60000
    if (($r.Code -ne 0) -or (-not $r.Out.Contains("emptied"))) {
        $why = $r.Err.Trim()
        if (-not $why) { $why = "no answer" }
        throw (New-Object InstallFailure "could not free $($Cand.Dest) for its replacement: $($Cand.Dest.Split('/')[-1]) is still running ($why)")
    }
    foreach ($item in $Changed) { if ($item.Dest -eq $Cand.Dest) { $item.Done = $true } }
    $r = Invoke-RemoteRc ("rm -f " + (Remote-Quote $Cand.Dest)) $null 30000
    if ($r.Code -ne 0) { throw (New-Object InstallFailure "could not free $($Cand.Dest) for its replacement: $($r.Err.Trim())") }
    KV "tier2_freed=$($Cand.Dest)"
    Info "freed $($Cand.Dest) before writing its replacement (previous copy verified in RAM)"
}

function Install-FilesSequentially() {
    # Low-flash install (#411, #452): replace one file at a time,
    # codex_webui last, like install_webui.py. Per file: measure free flash
    # again, then write and verify <dest>.codex-new beside the destination
    # and rename it over (tier 1). When the measured free flash does not
    # cover the new copy plus the margin, or the write runs out of flash
    # anyway, a file being replaced goes tier 2 instead of failing the
    # install: any running copy is stopped and the old file freed first
    # (its verified rollback copy is in RAM; marked done immediately, so
    # any failure restores it), then the new copy is written and renamed
    # in. A write that still runs out of flash prunes backups to the
    # newest generation and tries once more. Only then does the step
    # throw, and every touched file is rolled back from RAM.
    Step "Installing files one at a time (low-flash sequential install)"
    foreach ($cand in (Get-ActiveCandidates)) {
        $new = $cand.Dest + $NewSuffix
        $NewCopies.Add($new) | Out-Null
        $replace = ($cand.Action -eq "replace")
        $newCost = [long]$cand.FlashBytes
        if ($cand.LinkSource) { $newCost = [long]0 }
        $need1 = [long]0
        if ($newCost -gt 0) { $need1 = $newCost + (Get-FlashMargin $newCost) }
        $avail = Measure-StepFlash $need1
        # A running binary the plan frees first goes tier 2 whatever the
        # measurement says, as forecast (install_webui.py).
        $plannedStop = $replace -and ($Tier2Dests -ccontains $cand.Dest) -and ($HeldOpenPaths -ccontains $cand.Dest) -and (Test-HeldBinary $cand.Dest)
        if ($null -eq $avail) {
            $tier2 = ($Tier2Dests -ccontains $cand.Dest)
        } else {
            $tier2 = ($replace -and (($avail -lt $need1) -or $plannedStop))
            $tierShown = 1
            if ($tier2) { $tierShown = 2 }
            KV "step_flash dest=$($cand.Dest) free=$avail need=$need1 tier=$tierShown"
        }
        $reason = ""
        if (-not $tier2) {
            $reason = Write-NewCopy $cand $new
            if ($reason -and $reason.Contains($NoSpaceText)) {
                # Out of flash with the old copy still in place. Nothing
                # live has changed in this step: drop the partial copy and
                # go on to tier 2 (a new file has no old copy to free, so
                # it gets the backup prune and one more try).
                Invoke-RemoteRc ("rm -f " + (Remote-Quote $new)) $null 30000 | Out-Null
                KV "step_no_space dest=$($cand.Dest) tier=1"
                Info "$($cand.Dest): not enough flash to write the new copy beside the old one ($reason)"
                if ($replace) {
                    $tier2 = $true
                } elseif (Invoke-PruneForStep $cand.Dest) {
                    $reason = Write-NewCopy $cand $new
                }
            } elseif ($reason) {
                throw (New-Object InstallFailure "could not write ${new}: $reason")
            }
        }
        if ($tier2) {
            Clear-OldCopy $cand
            $reason = Write-NewCopy $cand $new
            if ($reason -and $reason.Contains($NoSpaceText)) {
                Invoke-RemoteRc ("rm -f " + (Remote-Quote $new)) $null 30000 | Out-Null
                KV "step_no_space dest=$($cand.Dest) tier=2"
                if (Invoke-PruneForStep $cand.Dest) {
                    $reason = Write-NewCopy $cand $new
                }
            }
        }
        if ($reason) { throw (New-Object InstallFailure "could not write ${new}: $reason") }
        $r = Invoke-RemoteRc ("mv -f " + (Remote-Quote $new) + " " + (Remote-Quote $cand.Dest)) $null 60000
        if ($r.Code -ne 0) { throw (New-Object InstallFailure "rename failed for $($cand.Dest): $($r.Err.Trim())") }
        $NewCopies.Remove($new)
        foreach ($item in $Changed) { if ($item.Dest -eq $cand.Dest) { $item.Done = $true } }
        $shown = $cand.Bytes
        if ($cand.Linked) { $shown = $cand.LinkBytes }
        Info "installed dest=$($cand.Dest) mode=$($cand.Mode) bytes=$shown"
    }
}

function Restart-AfterRollback() {
    # Restart services after a rollback freed a running file (tier 2): the
    # old file is restored but nothing starts it again (init runs at boot
    # only), so do it here, best effort. Like install_webui.py.
    if ($Tier2Used.Count -eq 0) { return }
    try {
        Start-Services
    } catch {
        Info "warning: could not restart services after rollback ($($_.Exception.Message)); reboot the hub or run the installer again"
    }
}

function Test-Installed() {
    Step "Verifying installed bytes, hashes, and modes"
    $active = Get-ActiveCandidates
    $states = Get-FileStatus @($active | ForEach-Object { $_.Dest })
    foreach ($cand in $active) {
        $state = $states[$cand.Dest]
        # A linked Dropbear is the root tool's copy, which may be the other build.
        $wantBytes = $cand.Bytes; $wantMd5 = $cand.Md5
        if ($cand.Linked) { $wantBytes = $cand.LinkBytes; $wantMd5 = $cand.LinkMd5 }
        if ($state["kind"] -cne "regular") {
            throw "post-install verification failed for $($cand.Dest): kind=$($state['kind'])"
        }
        if ([long]$state["size"] -ne [long]$wantBytes) {
            throw "post-install byte mismatch for $($cand.Dest): expected $wantBytes got $($state['size'])"
        }
        if ($state["md5"] -cne $wantMd5) {
            throw "post-install checksum mismatch for $($cand.Dest)"
        }
        if ($state["mode"] -cne $cand.Mode) {
            throw "post-install mode mismatch for $($cand.Dest): expected $($cand.Mode) got $($state['mode'])"
        }
    }
    Info "installed candidates verified"
}

function Restore-ChangedItem($Item) {
    # Put one file back from its verified rollback copy; "" or the reason.
    # A rollback runs when flash has just run out, so it must not need free
    # flash: when the original will not fit beside the new copy, the new
    # copy is removed first (its flash pays for the original), but only
    # once the rollback copy is checked against the original's MD5. The
    # file is absent for a moment, never partial. Like install_webui.py.
    $dest = [string]$Item.Dest
    $rb = [string]$Item.Rb
    $mode = [string]$Item.Mode
    $md5 = [string]$Item.Md5
    $tmp = $dest + $RestoreSuffix
    $clear = Get-ClearTempCommand $tmp
    $write = "cp $(Remote-Quote $rb) $(Remote-Quote $tmp) && " +
        "chmod $(Remote-Quote $mode) $(Remote-Quote $tmp) && " +
        "mv -f $(Remote-Quote $tmp) $(Remote-Quote $dest)"
    $r = Invoke-RemoteRc "$clear && $write" $null 180000
    if ($r.Code -eq 0) { return "" }
    $reason = ($r.Err + $r.Out).Trim()
    if (-not $reason) { $reason = "restore failed" }
    Invoke-RemoteRc $clear $null 30000 | Out-Null
    if (-not $reason.Contains($NoSpaceText)) { return $reason }
    Info "${dest}: no room to write the original beside the new copy; removing the new copy first"
    $freeFirst = "$clear && set -- `$(md5sum $(Remote-Quote $rb)); [ ""`$1"" = $(Remote-Quote $md5) ] && rm -f $(Remote-Quote $tmp) $(Remote-Quote $dest) && $write"
    for ($attempt = 0; $attempt -lt $RestoreAttempts; $attempt++) {
        $r = Invoke-RemoteRc $freeFirst $null 180000
        if ($r.Code -eq 0) { return "" }
        $reason = ($r.Err + $r.Out).Trim()
        if (-not $reason) { $reason = "the rollback copy did not match its recorded MD5" }
        Invoke-RemoteRc $clear $null 30000 | Out-Null
        if ((-not $reason.Contains($NoSpaceText)) -or ($attempt -eq $RestoreAttempts - 1)) { break }
        Start-Sleep -Seconds $FlashSettleSeconds
    }
    return $reason
}

function Invoke-Rollback([string]$Trigger) {
    Step "Rolling back changed paths"
    Info "trigger: $Trigger"
    if ($Batches.Count -gt 1) {
        Info "Only batch $($BatchIndex + 1) of $($Batches.Count) is rolled back; the batches before it were installed and verified and stay as they are."
    }
    $incomplete = $false
    foreach ($path in @(Remove-NewCopies)) {
        $incomplete = $true
        Info "ROLLBACK FAILED could not remove leftover $path"
    }
    $doneItems = @($Changed | Where-Object { $_.Done })
    # Reverse install order, then biggest flash gain first (the removed new
    # copy's flash minus the original's): freed space is there before a file
    # whose original is bigger than its replacement needs it. The index
    # keeps reverse install order among equals.
    $pending = @($doneItems)
    [Array]::Reverse($pending)
    $indexed = for ($i = 0; $i -lt $pending.Count; $i++) { @{ Item = $pending[$i]; Index = $i } }
    $ordered = @($indexed | Sort-Object @{ Expression = { -[long]$_.Item.FlashDelta } }, Index | ForEach-Object { $_.Item })
    foreach ($item in $ordered) {
        $dest = $item.Dest
        if ($item.WasAbsent) {
            $r = Invoke-RemoteRc ("rm -f " + (Remote-Quote $dest)) $null 30000
            if ($r.Code -ne 0) {
                $incomplete = $true
                Info "ROLLBACK FAILED remove new path ${dest}: $($r.Out.Trim())"
                continue
            }
            Info "removed new path $dest (original absence recorded)"
            continue
        }
        $reason = Restore-ChangedItem $item
        if ($reason) {
            $incomplete = $true
            Info "ROLLBACK FAILED restore ${dest}: $reason"
            continue
        }
        Info "restored $dest mode=$($item.Mode)"
    }
    # verify rollback
    foreach ($item in $doneItems) {
        $dest = $item.Dest
        if ($item.WasAbsent) {
            $r = Invoke-RemoteRc ("test ! -e " + (Remote-Quote $dest)) $null 30000
            if ($r.Code -ne 0) {
                $incomplete = $true
                Info "ROLLBACK VERIFY FAILED path still present: $dest"
            }
            continue
        }
        if ((Get-RemoteMd5 $dest) -cne $item.Md5) {
            $incomplete = $true
            Info "ROLLBACK VERIFY FAILED md5 for $dest"
        }
    }
    if ($incomplete) {
        $script:PreserveStage = $true
        throw "rollback incomplete; staged tree preserved for manual recovery at $Stage. Do NOT reboot (it is in RAM); inspect the staged rollback copies and restore manually."
    }
    Info "rollback verified: all changed paths restored"
    Remove-StagingTree
}

function Remove-BatchStaging() {
    # Free a verified batch's staged files and rollback copies (#453).
    if ($WorkRoot -and $WorkRoot -cne $Stage) {
        $r = Invoke-RemoteRc ("rm -rf " + (Remote-Quote $WorkRoot)) $null 60000
        if ($r.Code -ne 0) { Info "warning: could not remove the /cache staging tree ${WorkRoot}: $($r.Out.Trim())" } else { KV "staging_removed=$WorkRoot" }
        $script:WorkRoot = $Stage
        return
    }
    $paths = @()
    foreach ($cand in @(Get-ActiveCandidates)) { if ($cand.StagedName) { $paths += (Remote-Quote "$WorkRoot/$($cand.StagedName)") } }
    foreach ($item in $Changed) { if ($item.Rb) { $paths += (Remote-Quote $item.Rb) } }
    if ($paths.Count -gt 0) { Invoke-RemoteRc ("rm -f " + ($paths -join " ")) $null 60000 | Out-Null }
}

function Remove-StagingTree() {
    if (-not $Stage -or $script:PreserveStage) { return }
    Step "Cleaning owned staging tree"
    foreach ($path in @($Stage, $WorkRoot) | Select-Object -Unique) {
        if (-not $path) { continue }
        $r = Invoke-RemoteRc ("rm -rf " + (Remote-Quote $path)) $null 60000
        if ($r.Code -ne 0) {
            Info "warning: could not remove staging tree ${path}: $($r.Out.Trim())"
        } else {
            KV "staging_removed=$path"
        }
    }
    $script:Stage = ""
    $script:WorkRoot = ""
}

# ---------------------------------------------------------------- finish

function Invoke-PostWiring() {
    Step "Post-install wiring"
    $binNames = Get-BinManifestNames
    $binChmod = ($binNames | ForEach-Object { "/data/codex/bin/$_" }) -join " "
    # The Dropbear links and the repair flag (read, then deleted, by
    # codexactivity.lua) are finished by renaming a temp name into place,
    # never ln -sf (unlinks the working link first) or a bare : > on a
    # special builtin: on a full flash either could destroy the links SSH
    # needs after reboot. A link already pointing at dropbearmulti and a
    # flag already present are left alone. The stock BusyBox has no sync
    # applet, so there is no sync to call. Same wiring as install_webui.py.
    $post = "mkdir -p /data/codex/bin /data/codex/modules/usb-net /etc/dropbear /home/root/.ssh /data/codexmqtt /pkg/codexactivity /pkg/codexmqtt /pkg/haautomation; " +
        "ok=1; " +
        "for d in dropbear dropbearkey; do " +
        "t=`$(ls -l /data/codex/bin/`$d 2>/dev/null | sed 's/.* -> //'); " +
        "if [ `"`$t`" != `"dropbearmulti`" ]; then " +
        "rm -f /data/codex/bin/`$d.codex-new-link; " +
        "ln -s dropbearmulti /data/codex/bin/`$d.codex-new-link 2>/dev/null && mv -f /data/codex/bin/`$d.codex-new-link /data/codex/bin/`$d 2>/dev/null || { ok=0; rm -f /data/codex/bin/`$d.codex-new-link; }; " +
        "fi; done; " +
        "chmod 755 $binChmod /data/codex/init.sh /data/codex/offline_egress_guard.sh " +
        "/data/codex/recovery_ap.sh /data/codex/codex_breadcrumb.sh /data/codex/ble_service.sh /data/codex/hubd_service.sh /data/codex/bundled_plugins.sh /data/codex/usb_eth_service.sh /data/codex/usb_port_service.sh /usr/sbin/dropbear " +
        "/usr/sbin/dropbearkey /etc/init.d/rcS.local; " +
        "chmod 644 /data/codex/modules/usb-net/r8152.ko /data/codex/modules/usb-net/usbnet.ko /data/codex/modules/usb-net/asix.ko /data/codex/modules/usb-net/cdc_ether.ko /data/codex/modules/usb-net/cdc_ncm.ko /data/codex/modules/usb-net/ax88179_178a.ko /data/codex/modules/usb-net/README.md 2>/dev/null || true; " +
        "chmod 600 /data/codexmqtt/config.json 2>/dev/null || true; " +
        "[ -f $RepairRemoteMapsFlag ] || { cp /dev/null $RepairRemoteMapsFlag.codex-new 2>/dev/null && mv -f $RepairRemoteMapsFlag.codex-new $RepairRemoteMapsFlag 2>/dev/null || ok=0; }; " +
        "[ `"`$ok`" = `"1`" ] && echo wiring_ok || echo wiring_failed"
    $out = Invoke-Remote $post $null 60000
    if ($out -notmatch "wiring_ok") {
        throw "post-install wiring failed on the hub (the Dropbear SSH links or the repair_remote_maps flag), so SSH might not start after the reboot. Free space on the hub, then run the installer again."
    }
}

# codex_webui supervision stand-aside (payload/scripts/recovery_ap.sh):
# the same RAM hold install_webui.py writes. While it is there the
# recovery monitor does nothing and counts no restart, so the old copy
# can never come back mid-update; its expiry (uptime + 900 seconds)
# covers an installer that died mid-update. Written before the first
# file an update can stop, again at the start of Start-Services, and
# removed once Start-Services has the new copy running.
$WebuiHoldSet = "awk '{ print int(`$1) + 900 }' /proc/uptime > /var/run/codex-webui-hold 2>/dev/null || : > /var/run/codex-webui-hold; "
$WebuiHoldClear = "rm -f /var/run/codex-webui-hold; "
function Set-WebuiSupervisionHold() {
    try { Invoke-RemoteRc "awk '{ print int(`$1) + 900 }' /proc/uptime > /var/run/codex-webui-hold 2>/dev/null || : > /var/run/codex-webui-hold" $null 30000 | Out-Null } catch {}
}
function Clear-WebuiSupervisionHold() {
    try { Invoke-RemoteRc "rm -f /var/run/codex-webui-hold" $null 30000 | Out-Null } catch {}
}
function Start-Services() {
    # A running egress guard keeps its old code until the hub restarts: stop it,
    # and the next line (or init.sh's respawn loop) starts the new one. USB
    # Ethernet's worker, if switched on, is replaced without touching the wired
    # path (usb_eth_service.sh restart). Same as install_webui.py.
    # What the setup doesn't use doesn't run (docs/ARCHITECTURE.md, "What runs
    # while the hub is idle"): the Bluetooth text runtime is restarted only on a
    # hub with a keyboard target, and the two network TV service scripts exit at
    # once on a hub with no such TV.
    $start = $WebuiHoldSet + "killall codex_webui 2>/dev/null || true; killall codex_bthid_keyboard 2>/dev/null || true; " +
        "gpid=`$(cat /var/run/codex-offline-egress.pid 2>/dev/null); " +
        "case ""`$gpid"" in ''|*[!0-9]*) ;; *) kill ""`$gpid"" 2>/dev/null; sleep 1; " +
        "kill -0 ""`$gpid"" 2>/dev/null && kill -9 ""`$gpid"" 2>/dev/null; " +
        "[ ""`$(cat /var/run/codex-offline-egress.pid 2>/dev/null)"" = ""`$gpid"" ] && rm -f /var/run/codex-offline-egress.pid ;; esac; " +
        "if ! ps | grep '[o]ffline_egress_guard.sh monitor' >/dev/null 2>&1; then " +
        "/data/codex/offline_egress_guard.sh monitor >> /var/volatile/codex-init.log 2>&1 & fi; " +
        "if [ -x /data/codex/usb_eth_service.sh ] && grep '^ENABLED=1`$' /data/codex/usb_eth.conf >/dev/null 2>&1; then " +
        "/data/codex/usb_eth_service.sh restart >/dev/null 2>&1 & fi; " +
        "if ! ps | grep '[d]ropbear' >/dev/null 2>&1; then /usr/sbin/dropbear -R -p 22; fi; " +
        "mkdir -p /cache/bin; rm -f /cache/bin/bthid_keyboard.codex-new-link; " +
        "ln -s /data/codex/bin/codex_bthid_keyboard /cache/bin/bthid_keyboard.codex-new-link 2>/dev/null && " +
        "mv -f /cache/bin/bthid_keyboard.codex-new-link /cache/bin/bthid_keyboard 2>/dev/null || " +
        "rm -f /cache/bin/bthid_keyboard.codex-new-link; " +
        "/data/codex/bin/codex_webui 8080 >> /var/volatile/codex-init.log 2>&1 & " + $WebuiHoldClear +
        "if [ -s /data/codex/bthid_target ] || [ -s /data/codex/bthid_profile ] || " +
        "tr ',' '\n' 2>/dev/null < /data/codex/bt-devices.json | grep bdaddr >/dev/null 2>&1; then " +
        "/data/codex/bin/codex_bthid_keyboard >> /var/volatile/codex-init.log 2>&1 & fi; " +
        "killall codex_hubd 2>/dev/null || true; " +
        "if [ -x /data/codex/hubd_service.sh ]; then /data/codex/hubd_service.sh >/dev/null 2>&1 & fi; " +
        "sleep 1; " +
        "/data/codex/bin/codex_hbus $(Remote-Quote $ResolvedHubId) harmony.automation?discover '{""gatewayType"":""codexactivity""}' >> /var/volatile/codex-init.log 2>&1 || true; " +
        "/data/codex/bin/codex_hbus $(Remote-Quote $ResolvedHubId) harmony.automation?discover '{""gatewayType"":""codexmqtt""}' >> /var/volatile/codex-init.log 2>&1 || true; " +
        "ps | grep '[c]odex_webui' || true; ps | grep '[c]odex_bthid_keyboard' || true; ps | grep '[d]ropbear' || true; " +
        "ps | grep '[a]tv_service.sh' || true"
    Write-Host (Invoke-Remote $start $null 90000).Trim()
}

function Ensure-ParentDirs() {
    $dirs = @(Get-ActiveCandidates | ForEach-Object {
        $i = $_.Dest.LastIndexOf("/")
        if ($i -le 0) { "/" } else { $_.Dest.Substring(0, $i) }
    } | Sort-Object -Unique)
    $cmd = "mkdir -p " + (($dirs | ForEach-Object { Remote-Quote $_ }) -join " ")
    Invoke-Remote $cmd $null 30000 | Out-Null
}

function Test-CloudBlockerChanged() {
    $cloud = @("/opt/luaworks/tasks/connectserver/netservicestarter.lua", "/data/codex/cloud_blocker.conf")
    return [bool](Get-ActiveCandidates | Where-Object { $cloud -contains $_.Dest })
}

# hal starts once at boot (rcS), so only a reboot swaps it.
# hal starts once at boot (rcS), so only a reboot swaps it: needed when the
# files change, or when the running hal isn't the one asked for.
function Test-SshKeyOnlyChanged() {
    # Dropbear reads its flags when it starts: the hub's boot applies them.
    return [bool](Get-ActiveCandidates | Where-Object { $_.Dest -ceq $SshKeyOnlyConf })
}

function Test-MultiRemoteChanged() {
    $files = [bool](Get-ActiveCandidates | Where-Object { @($HalMultiDest, $MultiRemoteConf) -contains $_.Dest })
    if (($MultiRemote -ne "on" -and $MultiRemote -ne "off") -or $null -eq $script:HalBound) { return $files }
    return ($files -or ($script:HalBound -ne ($MultiRemote -eq "on")))
}

function Test-TwoScreenChanged() {
    $files = [bool](Get-ActiveCandidates | Where-Object { @($HalRemotesDest, $TwoScreenConf) -contains $_.Dest })
    if (-not $TwoScreen -or $null -eq $script:RunningHal) { return $files }
    $active = ([string]$script:RunningHalFacts["gates"]).StartsWith("1")
    return ($files -or ($active -ne ((Get-TwoScreenWanted) -eq "on")))
}

function Test-HalSettingChanged() {
    return ((Test-MultiRemoteChanged) -or (Test-TwoScreenChanged))
}

function Get-WantedHal() {
    if ((Get-TwoScreenWanted) -eq "on") { return "two-screen" }
    if (Test-UsbEthHalStaged) { return "USB Ethernet" }
    if ($TwoScreen -eq "off" -and $script:RunningHalFacts["multi"] -eq "1" -and -not $MultiRemote) { return "multi-remote" }
    if ($MultiRemote -eq "on") { return "multi-remote" } else { return "stock" }
}

# Before a reboot into the two-screen hal: the copy must start on this hub.
# If it doesn't, the setting goes back to 0 and the hub stays up.
function Test-TwoScreenLoads() {
    $twoScreenOn = ((Get-TwoScreenWanted) -eq "on")
    if (-not $twoScreenOn -and -not (Test-UsbEthHalStaged)) { return }
    $out = Invoke-Remote (Get-HalLoadCheckCommand) $null 60000
    $tokens = @($out -split "\s+" | Where-Object { $_ })
    if ($out.Contains("Usage:") -and ($tokens -ccontains "rc=1")) {
        if ($twoScreenOn) { KV "two_screen_load_check=ok" } else { KV "usb_eth_hal_load_check=ok" }
        return
    }
    if ($twoScreenOn) {
        KV "two_screen_load_check=failed"
        Invoke-Remote "echo 0 > $TwoScreenConf" $null 30000 | Out-Null
        $undone = "$TwoScreenConf was put back to 0"
    } else {
        KV "usb_eth_hal_load_check=failed"
        Invoke-Remote "rm -f $HalRemotesDest" $null 30000 | Out-Null
        $undone = "it was removed"
    }
    $snippet = ($tokens -join " ")
    if ($snippet.Length -gt 200) { $snippet = $snippet.Substring(0, 200) }
    throw "the hub could not start $HalRemotesDest ('$snippet'); $undone and the hub was not restarted"
}

function Test-TwoScreenAfterReboot() {
    $want = ((Get-TwoScreenWanted) -eq "on")
    $probe = Get-RunningHal
    $gates = if ($probe.Facts["gates"]) { [string]$probe.Facts["gates"] } else { "" }
    $active = $gates.StartsWith("1")
    $gatesLabel = if ($gates) { $gates } else { "none" }
    KV ("two_screen_active=" + $(if ($active) { "yes" } else { "no" }))
    KV "two_screen_gates=$gatesLabel"
    $serial = if ($TwoScreen.StartsWith("serial")) { "1" } else { "0" }
    $g2 = if ($gates.Length -ge 3) { $gates.Substring(2, 1) } else { "" }
    if (($active -ne $want) -or ($want -and $g2 -ne $serial)) {
        $detail = if ($active) { "runs the two-screen hal with gates $gatesLabel" } else { "does not run the two-screen hal" }
        Info "WARNING: the hub restarted but $detail; see /var/volatile/codex-init.log on the hub"
    }
}

function Restart-HubAndWait() {
    Test-TwoScreenLoads
    Invoke-Remote "(/bin/sleep 2; /sbin/reboot || reboot) >/dev/null 2>&1 & echo rebooting" $null 30000 | Out-Null
    Start-Sleep -Seconds 8
    Wait-TcpPort $HubHost $Port 180 "SSH"
    Wait-TcpPort $HubHost 8080 180 "Web UI"
    if ($TwoScreen) {
        Test-TwoScreenAfterReboot
    } elseif ($MultiRemote -eq "on" -or $MultiRemote -eq "off") {
        $bound = Test-HalBound
        KV ("multi_remote_active=" + $(if ($bound) { "yes" } else { "no" }))
        if ($bound -ne ($MultiRemote -eq "on")) {
            $other = if ($MultiRemote -eq "on") { "stock" } else { "multi-remote" }
            Info "WARNING: the hub restarted but still runs the $other hal; see /var/volatile/codex-init.log on the hub"
        }
    }
}

# The engine loads /pkg plugins once at start; only a reboot restarts it.
function Test-PluginsChanged() {
    return [bool](Get-ActiveCandidates | Where-Object { $_.Kind -eq "plugin" })
}

# Module names of the USB Ethernet modules this install writes.
function Get-UsbNetModuleNames([string[]]$Actions = @("replace", "create")) {
    return @(Get-ActiveCandidates | Where-Object { $_.Action -in $Actions -and $_.Dest.StartsWith($UsbNetModulesDir) -and $_.Dest.EndsWith(".ko") } |
        ForEach-Object { $_.Dest.Substring($UsbNetModulesDir.Length, $_.Dest.Length - $UsbNetModulesDir.Length - 3).Replace("-", "_") })
}

# Note which modules are loaded, before anything is replaced (only when a USB
# Ethernet module is about to be). If the list can't be read, assume they are
# loaded: a needless reboot beats a driver that silently stays old.
function Read-LoadedModules() {
    $names = Get-UsbNetModuleNames
    if ($names.Count -eq 0 -or $null -ne $script:LoadedModules) { return }
    try {
        $r = Invoke-RemoteRc "cat /proc/modules" $null 30000
    } catch {
        $r = [PSCustomObject]@{ Code = 1; Out = "" }
    }
    if ($r.Code -eq 0) {
        $script:LoadedModules = @($r.Out -split "`n" | Where-Object { $_.Trim() } | ForEach-Object { ($_.Trim() -split "\s+")[0] })
    } else {
        $script:LoadedModules = $names
    }
}

# A replaced USB Ethernet module that was loaded takes effect only at the next
# boot: usb_eth_service.sh never reloads a module it finds loaded, and
# unloading one under a working cable would drop it. Uses the list read before
# the install (Read-LoadedModules); without one, assume loaded.
function Test-UsbNetModulesChanged() {
    $names = Get-UsbNetModuleNames
    if ($names.Count -eq 0) { return $false }
    if ($null -eq $script:LoadedModules) { return $true }
    return [bool]($names | Where-Object { $script:LoadedModules -ccontains $_ })
}

# ---------------------------------------------------------- turn off / on

function Test-NotTurnedOff() {
    $out = (Invoke-Remote $MelodiousOffCheckCmd $null 30000).Trim()
    if ($out -eq "off") { throw $MelodiousOffRefusal }
}

function Get-FirstValue($Values, [string]$Key, [string]$Default = "") {
    if ($Values.ContainsKey($Key) -and $Values[$Key].Count -gt 0) { return [string]$Values[$Key][0] }
    return $Default
}

function Test-BootChanged($Before, $After) {
    $bId = (Get-FirstValue $Before "boot_id").Trim()
    $aId = (Get-FirstValue $After "boot_id").Trim()
    if ($bId -and $aId) { return ($aId -cne $bId) }
    $bBt = (Get-FirstValue $Before "btime").Trim()
    $aBt = (Get-FirstValue $After "btime").Trim()
    if ($bBt -match '^\d+$' -and $aBt -match '^\d+$' -and $aBt -ne $bBt) { return $true }
    $bUp = (Get-FirstValue $Before "uptime_s").Trim()
    $aUp = (Get-FirstValue $After "uptime_s").Trim()
    if ($bUp -match '^\d+$' -and $aUp -match '^\d+$' -and ([long]$aUp -lt [long]$bUp)) { return $true }
    return $false
}

function Invoke-TurnOffScript([string]$Mode, [string[]]$Extra = @()) {
    $body = [System.Text.Encoding]::UTF8.GetBytes(($TurnOffScript -replace "`r", "") + "`n")
    Invoke-Remote "cat > $TurnOffScriptPath" $body 30000 | Out-Null
    $argParts = @((Remote-Quote $Mode)) + @($Extra | ForEach-Object { Remote-Quote $_ })
    $argStr = $argParts -join " "
    try {
        $r = Invoke-RemoteRc "sh $TurnOffScriptPath $argStr" $null 120000
    } finally {
        Invoke-RemoteRc "rm -f $TurnOffScriptPath" $null 30000 | Out-Null
    }
    $values = @{}
    foreach ($line in ($r.Out -split "`n")) {
        $stripped = $line.Trim()
        $eq = $stripped.IndexOf("=")
        if ($eq -lt 1) { continue }
        $key = $stripped.Substring(0, $eq)
        $val = $stripped.Substring($eq + 1)
        if (-not $values.ContainsKey($key)) { $values[$key] = [System.Collections.ArrayList]::new() }
        $values[$key].Add($val) | Out-Null
        KV $stripped
        if ($key -eq "warning") { Info "WARNING: $val" }
    }
    if ($values.ContainsKey("error")) { throw $values["error"][0] }
    if ($r.Code -ne 0) { throw "the turn-off helper exited with $($r.Code): $($r.Err.Trim())" }
    return $values
}

function Invoke-TurnOffBootstrap([string[]]$Targets) {
    Step "Bootstrapping gate-aware scripts for /etc/melodious-off"
    $Candidates.Clear()
    foreach ($spec in $GateScriptSpecs) {
        if ($Targets -ccontains $spec[0]) {
            Add-Candidate (New-Candidate $spec[0] $spec[1] $spec[2] -Local (Join-Path $Payload $spec[3]))
        }
    }
    New-StagingTree
    Send-CandidatesToStage
    Test-StagedMd5
    Invoke-DestinationProbe
    foreach ($cand in $Candidates) {
        $state = $Probe[$cand.Dest]
        $exists = ($null -ne $state) -and ($state["kind"] -eq "regular")
        if ($exists -and ($state["mode"] -ceq $cand.Mode) -and ($state["md5"] -ceq $cand.Md5)) {
            $cand.Action = "unchanged"
        } elseif ($exists) {
            $cand.Action = "replace"
        } else {
            $cand.Action = "create"
        }
    }
    Get-RamStatus
    $rbBytes = [long]0
    foreach ($cand in $Candidates) {
        if ($cand.Action -eq "replace") { $rbBytes += [long]$Probe[$cand.Dest]["size"] }
    }
    if ($RamFreeBytes -lt ($rbBytes + $RamMarginBytes)) {
        Remove-StagingTree
        throw "free RAM $RamFreeBytes < rollback copies + margin $($rbBytes + $RamMarginBytes)"
    }
    Count-BackupGenerations
    if ((Get-ActiveCandidates).Count -eq 0) {
        Remove-StagingTree
        return
    }
    try {
        Add-RollbackCopies
        New-HandoffBackup
        Invoke-HandoffPrune
        Ensure-ParentDirs
        Write-NewCopies
        Install-Sequence
        Test-Installed
    } catch [CapacityAbort] {
        Remove-StagingTree
        throw "not enough free flash to bootstrap gate scripts: $($_.Exception.Message)"
    } catch {
        $err = $_.Exception.Message
        $anyDone = [bool]($Changed | Where-Object { $_.Done })
        if ($anyDone -or $NewCopies.Count -gt 0) {
            Invoke-Rollback $err
            throw "gate-script bootstrap failed and was rolled back: $err"
        }
        Remove-StagingTree
        throw
    }
    Remove-StagingTree
}

function Wait-PostRebootVerify($Before, [string]$VerifyMode, [string[]]$VerifyArgs = @(), [switch]$WaitWebui) {
    Start-Sleep -Seconds 8
    Wait-TcpPort $script:HubHost $Port 180 "SSH"
    $after = @{}
    $confirmed = $false
    for ($attempt = 0; $attempt -lt 15; $attempt++) {
        try {
            $after = Invoke-TurnOffScript $VerifyMode $VerifyArgs
        } catch {
            if ($attempt -eq 14) { throw }
            Start-Sleep -Seconds 2
            continue
        }
        if (Test-BootChanged $Before $after) {
            $confirmed = $true
            break
        }
        Start-Sleep -Seconds 2
    }
    KV ("reboot_confirmed=" + $(if ($confirmed) { "yes" } else { "no" }))
    if (-not $confirmed) {
        throw "the hub did not restart (boot_id, btime, and uptime did not reset); refusing to report success"
    }
    if ($WaitWebui) {
        Wait-TcpPort $script:HubHost 8080 180 "Web UI"
        if ((Get-FirstValue $after "active_on") -ne "yes") {
            $after = Invoke-TurnOffScript $VerifyMode $VerifyArgs
        }
    }
    return $after
}

function Invoke-TurnOff() {
    Step "Checking preflight gates for turning Melodious off"
    $extra = if ($Force) { @("--force") } else { @() }
    $before = Invoke-TurnOffScript "check" $extra
    if ((Get-FirstValue $before "active_off") -eq "yes") {
        Step "Done"
        Info "Melodious is already off on this hub."
        return 0
    }
    if ($PreflightOnly) {
        Step "Done"
        Info "Preflight only: nothing was changed."
        return 0
    }
    if (-not $NoPrompt) {
        Info "The hub goes back to Logitech's cloud and the Harmony app. Melodious stops running."
        $answer = ([string](Read-Host "EXPERIMENTAL, not validated on live hardware. Turn Melodious off and restart the hub? [y/N]")).Trim().ToLowerInvariant()
        if ($answer -ne "y" -and $answer -ne "yes") {
            Info "Nothing was changed."
            return 1
        }
    }

    if ((Get-FirstValue $before "bootstrap_needed") -eq "yes") {
        $targets = @()
        if ($before.ContainsKey("bootstrap_target")) { $targets = @($before["bootstrap_target"]) }
        Invoke-TurnOffBootstrap $targets
    }

    Step "Turning Melodious off"
    $applied = Invoke-TurnOffScript "apply" $extra
    if ((Get-FirstValue $applied "result") -ne "off") {
        throw "the turn-off helper did not confirm /etc/melodious-off"
    }

    $wifiIp = (Get-FirstValue $applied "wifi_ip").Trim()
    $wiredIps = @()
    if ($applied.ContainsKey("wired_ip")) {
        $wiredIps = @($applied["wired_ip"] | ForEach-Object { ([string]$_).Trim() } | Where-Object { $_ })
    }
    $switchedToWifi = $false
    Step "Restarting the hub"
    Invoke-Remote "(/bin/sleep 2; /sbin/reboot || reboot) >/dev/null 2>&1 & echo rebooting" $null 30000 | Out-Null
    if (($wiredIps -contains $script:HubHost) -and $wifiIp -and ($wifiIp -ne $script:HubHost)) {
        KV "post_reboot_host=$wifiIp"
        Info "Connected over USB Ethernet ($($script:HubHost)); USB Ethernet stays off after the restart, so waiting for SSH on Wi-Fi IP $wifiIp."
        $script:HubHost = $wifiIp
        $switchedToWifi = $true
    }

    Step "Checking the hub after the restart"
    $after = Wait-PostRebootVerify $applied "verify-off"
    if ((Get-FirstValue $after "active_off") -ne "yes") {
        $reasons = Get-FirstValue $after "still_active" "unknown"
        throw "after the restart some of Melodious is still active ($reasons)"
    }

    Step "Done"
    Info "Melodious is off (/etc/melodious-off): stock hal and Logitech's cloud tasks run; Melodious services, plugins, and restrictions are off."
    if ($switchedToWifi) { Info "Hub Wi-Fi IP: $wifiIp" }
    Info "Next, open the Harmony app on the same Wi-Fi network and Sync the hub to 100%."
    Info "The Harmony app's cloud setup replaces local-only devices and activities."
    if ((Get-FirstValue $after "internet_route") -eq "no") {
        Info "The hub has no internet route yet; it gets one as soon as Wi-Fi DHCP finishes."
    }
    Info "To turn Melodious back on later, run this installer with -TurnOn."
    return 0
}

function Invoke-TurnOn() {
    Step "Checking preflight gates for turning Melodious on"
    $before = Invoke-TurnOffScript "check-on"
    $expectedHal = Get-FirstValue $before "expected_hal" "stock"
    if ((Get-FirstValue $before "already_on") -eq "yes") {
        Step "Done"
        Info "Melodious is already on."
        return 0
    }
    if ($PreflightOnly) {
        Step "Done"
        Info "Preflight only: nothing was changed."
        return 0
    }
    if (-not $NoPrompt) {
        Info "Melodious will start again at boot, with the cloud blocker and your saved settings restored."
        $answer = ([string](Read-Host "EXPERIMENTAL, not validated on live hardware. Turn Melodious back on and restart the hub? [y/N]")).Trim().ToLowerInvariant()
        if ($answer -ne "y" -and $answer -ne "yes") {
            Info "Nothing was changed."
            return 1
        }
    }

    Step "Turning Melodious on"
    $applied = Invoke-TurnOffScript "apply-on"
    if ((Get-FirstValue $applied "result") -ne "on") {
        throw "the turn-on helper did not confirm removing /etc/melodious-off"
    }
    $expectedHal = Get-FirstValue $applied "expected_hal" $expectedHal

    Step "Restarting the hub"
    Invoke-Remote "(/bin/sleep 2; /sbin/reboot || reboot) >/dev/null 2>&1 & echo rebooting" $null 30000 | Out-Null

    Step "Checking the hub after the restart"
    $verifyArgs = @($expectedHal)
    if ($expectedHal -eq "two-screen") {
        $remotesPatch = Get-Content -Raw -Encoding UTF8 (Join-Path $Payload "helpers/hal_remotes_patch.json") | ConvertFrom-Json
        $verifyArgs += [string]$remotesPatch.patched_md5
    } elseif ($expectedHal -eq "multi-remote") {
        $multiPatch = Get-Content -Raw -Encoding UTF8 (Join-Path $Payload $HalPatchFile) | ConvertFrom-Json
        $verifyArgs += [string]$multiPatch.patched_md5
    }
    $after = Wait-PostRebootVerify $applied "verify-on" $verifyArgs -WaitWebui
    if ((Get-FirstValue $after "active_on") -ne "yes") {
        $reasons = Get-FirstValue $after "missing_on" "unknown"
        throw "after the restart Melodious did not come back cleanly ($reasons)"
    }

    Step "Done"
    Info "Melodious is back on (hal: $expectedHal)."
    Info "Web UI: http://$($script:HubHost)`:8080/"
    return 0
}

# ------------------------------------------------------------------ main

if ($TurnOff -and $TurnOn) { throw "-TurnOff and -TurnOn cannot be used together" }
if ($Force -and -not $TurnOff) { throw "-Force can only be used with -TurnOff" }
if ($IUnderstandExperimental -and -not ($TurnOff -or $TurnOn)) { throw "-IUnderstandExperimental can only be used with -TurnOff or -TurnOn" }
if ($PSBoundParameters.ContainsKey("NtpServer")) {
    $ntpHosts = @(([string]$NtpServer).Trim() -split '[\s,]+' | Where-Object { $_ })
    if ($ntpHosts.Count -gt $NtpServersMax) { throw "-NtpServer takes at most $NtpServersMax NTP servers" }
    foreach ($ntpHost in $ntpHosts) {
        if ($ntpHost -notmatch '^[A-Za-z0-9][A-Za-z0-9.-]{0,252}$') { throw "-NtpServer: '$ntpHost' is not a host name or IPv4 address" }
    }
    $script:NtpServers = $ntpHosts
}
if ($TurnOff -or $TurnOn) {
    $modeFlag = if ($TurnOff) { "-TurnOff" } else { "-TurnOn" }
    if ($CleanInstall) { throw "$modeFlag cannot be combined with -CleanInstall" }
    if ($NoApplyCloudRestart) { throw "$modeFlag cannot be combined with -NoApplyCloudRestart" }
    # EXPERIMENTAL banner before any action; scripted runs must acknowledge it.
    Warn-ExperimentalTurnOffOn
    if ($NoPrompt -and -not $PreflightOnly -and -not $IUnderstandExperimental) {
        throw "$modeFlag is experimental and has not been validated on live hardware; non-interactive runs must pass -IUnderstandExperimental to acknowledge the warning"
    }
}

$HubHost = Prompt-IfMissing $HubHost "Harmony Hub IP address" -Required
$defaultKeyPath = Resolve-DefaultKeyPath
if (-not $KeyPath -and $defaultKeyPath -and (Test-Path -LiteralPath $defaultKeyPath)) {
    $KeyPath = $defaultKeyPath
    Info "using SSH key $KeyPath"
}
$KeyPath = Prompt-IfMissing $KeyPath "SSH private key path for root login" -Required
$KeyPath = (Resolve-Path -LiteralPath $KeyPath).Path
if (-not (Test-Path -LiteralPath $KeyPath)) { throw "SSH key not found: $KeyPath" }

if (-not ($TurnOff -or $TurnOn)) {
    if (-not $NoPrompt -and -not $MqttExplicitSupplied -and -not $MqttDisabled) {
        if ($CleanInstall) {
            $MqttBroker = Read-Host "MQTT broker host/IP (blank to disable MQTT for now)"
            if (-not $MqttBroker) { $MqttDisabled = $true }
            # Only a nonblank broker counts as an explicit MQTT choice; a blank
            # answer must never mark MQTT as explicitly supplied.
            $script:MqttExplicitSupplied = [bool]$MqttBroker
        } else {
            # Default upgrade: never prompt into the MQTT configuration and never
            # regenerate it; the existing /data/codexmqtt/config.json is
            # preserved unless explicit MQTT arguments are supplied.
            $MqttDisabled = $true
        }
    }
    if (-not $NoPrompt -and $MqttBroker) {
        if (-not $MqttUser) { $MqttUser = Read-Host "MQTT username (blank if none)" }
        if (-not $MqttPassword) { $MqttPassword = Read-Host "MQTT password (blank if none)" }
    }
}

# #575: the very first hub command trims an oversized last-boot.log (an rc1
# hub's untrimmed breadcrumb), before flash is measured and before anything is
# staged: a hub that has been rebooting every few minutes is repaired inside
# the one uptime window this run has. Never fatal: a hub whose trim fails is
# measured as it is, and the installed breadcrumb itself then refuses every
# append until its cap holds (fail closed).
function Invoke-TrimBreadcrumbLog {
    try {
        $r = Invoke-RemoteRc $TrimBreadcrumbCommand $null 240000
    } catch {
        Info "could not trim an oversized last-boot.log ($_); continuing"
        return
    }
    if ($r.Code -ne 0) {
        Info "could not trim an oversized last-boot.log (exit $($r.Code)); continuing"
        return
    }
    $freed = "$($r.Out)".Trim()
    if ($freed) { Info $freed }
}

Invoke-TrimBreadcrumbLog
Step "Checking SSH"
$identity = Invoke-Remote "id; uname -a" $null 30000
Write-Host $identity.Trim()
$script:IsKernel6 = ($identity -cmatch '\bLinux\s+\S+\s+(\d+)\.' -and [int]$Matches[1] -ge 6)

if ($TurnOff) { exit (Invoke-TurnOff) }
if ($TurnOn) { exit (Invoke-TurnOn) }
if ((Invoke-Remote "if [ -f /var/k6-data-unavailable ]; then echo recovery; fi" $null 30000).Trim() -eq "recovery") {
    throw "The hub is in data recovery mode. Fix persistent storage before installing Melodious."
}
Test-NotTurnedOff

Step "Resolving hub id"
Resolve-HubIdentity
Test-TwoScreen
Test-MultiRemoteOff
$script:UsbEth = Get-UsbEthOn

Step "Building candidate inventory"
Build-Inventory
Info "candidates=$($Candidates.Count) (codex_webui installed last)"

# Guaranteed cleanup: any unhandled terminating error removes the owned
# volatile staging tree unless an incomplete rollback preserved it.
trap {
    Remove-StagingTree
    $plain = Get-PlainError([string]$_)
    if ($plain) { Info "$($plain.What) $($plain.Next)" }
    throw $_
}

Get-HarmonyNgLeftovers
Clear-StaleCacheStages
New-StagingTree
Send-FlashHelper

if (-not $PreflightOnly) { Remove-HarmonyNgLinks }
Invoke-DestinationProbe
Set-UpgradeGates
Set-DropbearLink
# #453: RAM is measured, and where the candidates and the rollback copies are
# staged is chosen, before a single candidate byte is uploaded. The old order
# uploaded every candidate into /var/volatile first and only then checked RAM,
# which is how a 32 MB hub stalled mid-upload.
Get-RamStatus
Measure-Flash
Remove-UsbEthHalWithoutRoom
Measure-Cache
Get-RootToolLeftovers
Get-ExtenderPackage
Get-HeldOpenFiles

Count-BackupGenerations
Get-HandoffEstimate
Get-LegacyCleanup
if ($Verdict -eq $VerdictConfigUncertain) {
    Show-PreflightReport
    Remove-StagingTree
    exit 2
}

Build-Plans
if (-not $PreflightOnly -and $LegacyItems.Count -gt 0) {
    # Dead legacy data goes first, automatically; capacity is judged only
    # on what is free afterwards.
    Remove-LegacyData
    Build-Plans
}
if (-not $PreflightOnly -and $PlanNeedsPrune) {
    # Low-flash only (#411): prune backups to the newest generation, then
    # re-measure and re-plan on the measured flash before deciding.
    Remove-PruneToOne
    Build-Plans
}
Set-Placement
Set-Verdict
Show-PreflightReport

if ($PreflightOnly) {
    Remove-StagingTree
    if ($Verdict -eq $VerdictAllowed) { exit 0 } else { exit 2 }
}

if ($Verdict -ne $VerdictAllowed) {
    Remove-StagingTree
    Info "normal mode aborted before installing (dead legacy data, if any, was already removed)"
    exit 2
}

if ((Get-ActiveCandidates).Count -eq 0) {
    Remove-StagingTree
    if ((Test-HalSettingChanged) -and -not $NoApplyCloudRestart) {
        # The files match, but the running hal isn't the one asked for.
        Step "Restarting the hub"
        Info "The files already match; rebooting the hub so it starts the $(Get-WantedHal) hal."
        Restart-HubAndWait
        Step "Done"
        $settingKind = if ($TwoScreen) { "two-screen" } else { "multi-remote" }
        Info "The hub already matched this payload; it was restarted to apply the $settingKind setting."
        exit 0
    }
    Step "Done"
    Info "The hub already matches this payload; nothing was installed or restarted."
    exit 0
}

if (-not $NoApplyCloudRestart) { Read-LoadedModules }
Set-WebuiSupervisionHold
try {
    Ensure-ParentDirs
    # #453: the candidates and the rollback copies go to the placement the
    # preflight chose: RAM, or /cache flash on a hub that has no room for
    # them, or batches that each fit one of those, each staged, installed
    # and verified on its own (as install_webui.py).
    for ($bi = 0; $bi -lt $Batches.Count; $bi++) {
        $script:BatchIndex = $bi
        $script:CurrentBatch = @($Batches[$bi].Cands)
        $Changed.Clear()
        $NewCopies.Clear()
        if ($Batches[$bi].Where -eq "cache") { New-CacheStagingTree } else { $script:WorkRoot = $Stage; $script:StagePlacement = "ram" }
        if ($Batches.Count -gt 1) { Step "Batch $($bi + 1) of $($Batches.Count) ($($CurrentBatch.Count) file(s), staged on $($Batches[$bi].Where))" }
        Send-CandidatesToStage
        Test-StagedMd5
        Add-RollbackCopies
        if ($bi -eq 0) {
            # The handoff backup is taken once, after the first batch has
            # been verified on the hub and before anything is installed.
            if ($InstallMode -eq "sequential" -and -not $HandoffOnFlash) {
                New-HandoffRam
            } else {
                New-HandoffBackup
                Invoke-HandoffPrune
            }
        }
        if ($InstallMode -eq "sequential") {
            Install-FilesSequentially
        } else {
            Write-NewCopies
            Install-Sequence
        }
        Test-Installed
        if ($bi -lt $Batches.Count - 1) { Remove-BatchStaging }
    }
    # The last batch keeps its rollback copies until wiring and the smoke
    # test pass; everything after this works on the whole install again.
    $script:CurrentBatch = $null
    if ($InstallMode -eq "sequential" -and -not $HandoffOnFlash) { Save-RamHandoff }
} catch [CapacityAbort] {
    $script:Verdict = $VerdictCapacity
    $script:CapacityStage = "phase1"
    $VerdictReasons.Add($_.Exception.Message) | Out-Null
    KV "verdict_reason=$($_.Exception.Message)"
    Show-Verdict
    Clear-WebuiSupervisionHold
    Remove-StagingTree
    exit 2
} catch {
    $err = $_.Exception.Message
    $anyDone = [bool]($Changed | Where-Object { $_.Done })
    if ($anyDone -or $NewCopies.Count -gt 0) {
        # Services a tier-2 step stopped start again even when the rollback
        # could not finish (like install_webui.py).
        $rbErr = ""
        try {
            Invoke-Rollback $err
        } catch {
            $rbErr = $_.Exception.Message
        }
        Restart-AfterRollback
        Clear-WebuiSupervisionHold
        if ($rbErr) { throw $rbErr }
        throw "install failed and was rolled back: $err"
    }
    Clear-WebuiSupervisionHold
    Remove-StagingTree
    throw
}

try {
    Invoke-PostWiring
    Convert-LegacyPlugins
    Step "Restarting services"
    Start-Services
} catch {
    # Wiring/start failures after destinations were replaced must
    # reverse-roll back; the rollback material stays intact.
    $err = $_.Exception.Message
    try {
        Invoke-Rollback "post-install wiring/start failed: $err"
        Start-Services
    } catch {
        throw $_.Exception.Message
    }
    throw "post-install wiring/start failed and changes were rolled back: $err"
}
try {
    Wait-TcpPort $HubHost 8080 60 "Web UI"
} catch {
    $err = $_.Exception.Message
    try {
        Invoke-Rollback "smoke test failed: $err"
        Start-Services
    } catch {
        throw $_.Exception.Message
    }
    throw "smoke test failed and changes were rolled back: $err"
}

Remove-LegacyDaemons

Show-FlashAfterInstall
Remove-StagingTree

$cloudChanged = Test-CloudBlockerChanged
$pluginsChanged = Test-PluginsChanged
$multiRemoteChanged = Test-MultiRemoteChanged
$twoScreenChanged = Test-TwoScreenChanged
$usbNetChanged = (-not $NoApplyCloudRestart) -and (Test-UsbNetModulesChanged)
$sshKeyOnlyChanged = Test-SshKeyOnlyChanged
if (($sshKeyOnlyChanged -or $cloudChanged -or $pluginsChanged -or $twoScreenChanged -or $multiRemoteChanged -or $usbNetChanged) -and -not $NoApplyCloudRestart) {
    Step "Restarting the hub"
    if ($cloudChanged) {
        Info "Rebooting the hub so Logitech cloud services restart in blocked mode."
    } elseif ($pluginsChanged) {
        Info "Rebooting the hub so its engine loads the updated plugins."
    } elseif ($usbNetChanged) {
        Info "Rebooting the hub so it loads the updated USB Ethernet driver."
    } elseif ($sshKeyOnlyChanged -and -not ($twoScreenChanged -or $multiRemoteChanged)) {
        Info "Rebooting the hub so SSH starts with the new key-only setting."
    } else {
        Info "Rebooting the hub so it starts the $(Get-WantedHal) hal."
    }
    Restart-HubAndWait
}

Step "Done"
if ($FirstInstall) {
    Info "Install finished as a first install (configuration written)."
} elseif ($CleanInstall) {
    Info "Install finished in explicit clean-install mode (configuration regenerated)."
} else {
    Info "Install finished in default upgrade mode (existing configuration preserved where applicable)."
}
if ($NoApplyCloudRestart -and (Get-UsbNetModuleNames @("replace")).Count -gt 0) {
    Info "A USB Ethernet driver was updated: if USB Ethernet is in use, reboot the hub to load it."
}
Info "Persistent paths were mutated only after preflight ALLOWED; staging was volatile until then."
Info "Web UI: http://$HubHost`:8080/"
Info "Web UI authentication: disabled"
if (-not $SkipCloudSuppression) {
    if ($cloudChanged) { Info "Cloud blocker: enabled and applied" } else { Info "Cloud blocker: enabled (unchanged)" }
}
if ($SshKeyOnly) {
    $sshState = if ($SshKeyOnly -eq "on") { "on (password logins refused, root included)" } else { "off (password logins allowed)" }
    if (-not $sshKeyOnlyChanged) { Info "Key-only SSH: $sshState (unchanged)" }
    elseif ($NoApplyCloudRestart) { Info "Key-only SSH: $sshState; it applies when the hub restarts" }
    else { Info "Key-only SSH: $sshState and applied" }
    if ($SshKeyOnly -eq "on") { Info "Keep your SSH key safe: with key-only SSH, a lost key leaves only the root tool to get back in (docs/SECURITY.md)." }
}
if ($MultiRemote) {
    $state = if ($MultiRemote -eq "on") { "on (remotes without a screen)" } else { "off" }
    if ($multiRemoteChanged) { Info "Multiple remotes of one model: $state and applied" } else { Info "Multiple remotes of one model: $state (unchanged)" }
}
if ($TwoScreen) {
    $twoLabels = @{
        "on" = "on"
        "once" = "on for one boot"
        "serial" = "on, serial mode"
        "serial-once" = "on for one boot, serial mode"
        "off" = "off"
    }
    $twoState = $twoLabels[$TwoScreen]
    if ($twoScreenChanged) { Info "Two remotes with a screen: $twoState and applied" } else { Info "Two remotes with a screen: $twoState (unchanged)" }
}
Info "If IR commands do not work, update /data/codex/hub_id with the correct hub id and restart codex_webui."
