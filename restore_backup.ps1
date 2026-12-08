param(
    [Alias("Host")]
    [string]$HubHost,
    [string]$KeyPath,
    [int]$Port = 22,
    [string]$SshUser = "root",
    [string]$BackupDir,
    [switch]$NoPrompt
)

$ErrorActionPreference = "Stop"

function Prompt-IfMissing([string]$Value, [string]$Label, [switch]$Required) {
    if ($Value) { return $Value }
    if ($NoPrompt) {
        if ($Required) { throw "$Label is required" }
        return ""
    }
    $v = Read-Host $Label
    if ($Required -and -not $v) { throw "$Label is required" }
    return $v
}

function Quote-ProcessArg([string]$Arg) {
    if ($null -eq $Arg) { return '""' }
    if ($Arg.Length -eq 0) { return '""' }
    if ($Arg -notmatch '[\s"]') { return $Arg }
    $out = '"'
    $slashes = 0
    foreach ($ch in $Arg.ToCharArray()) {
        if ($ch -eq '\') { $slashes += 1; continue }
        if ($ch -eq '"') {
            $out += ('\' * (($slashes * 2) + 1)) + '"'
            $slashes = 0
            continue
        }
        if ($slashes) { $out += ('\' * $slashes); $slashes = 0 }
        $out += $ch
    }
    if ($slashes) { $out += ('\' * ($slashes * 2)) }
    return $out + '"'
}

function Remote-Quote([string]$Value) {
    return "'" + ($Value -replace "'", "'`"`"'`"'") + "'"
}

function Get-SshArgs() {
    return @(
        "-p", [string]$Port,
        "-i", $KeyPath,
        "-o", "IdentitiesOnly=yes",
        "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=accept-new",
        "$SshUser@$HubHost"
    )
}

# Same guard as install_webui.ps1 (#257): on a UTF-8 console, .NET
# Framework's stdin StreamWriter prepends EF BB BF to the child's stdin.
function Set-BomlessStdinEncoding() {
    try {
        $current = [Console]::InputEncoding
        if ($current.GetPreamble().Length -eq 0) { return $null }
        [Console]::InputEncoding = [Text.UTF8Encoding]::new($false)
        return $current
    } catch { return $null }
}

function Invoke-Remote([string]$Command, [byte[]]$InputBytes, [int]$TimeoutMs) {
    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = "ssh"
    $allArgs = (Get-SshArgs) + @($Command)
    $psi.Arguments = ($allArgs | ForEach-Object { Quote-ProcessArg $_ }) -join " "
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $restoreInputEncoding = Set-BomlessStdinEncoding
    try {
        $p = [System.Diagnostics.Process]::Start($psi)
        $stdoutTask = $p.StandardOutput.ReadToEndAsync()
        $stderrTask = $p.StandardError.ReadToEndAsync()
        $p.StandardInput.BaseStream.Write($InputBytes, 0, $InputBytes.Length)
        $p.StandardInput.Close()
    } finally {
        if ($null -ne $restoreInputEncoding) {
            try { [Console]::InputEncoding = $restoreInputEncoding } catch {}
        }
    }
    if (-not $p.WaitForExit($TimeoutMs)) {
        try { $p.Kill() } catch {}
        throw "ssh timed out while running: $Command"
    }
    $stdout = $stdoutTask.GetAwaiter().GetResult()
    $stderr = $stderrTask.GetAwaiter().GetResult()
    if ($p.ExitCode -ne 0) {
        throw "ssh failed with exit $($p.ExitCode)`ncommand=$Command`nstdout=$stdout`nstderr=$stderr"
    }
    if ($stderr.Trim()) { Write-Host $stderr.Trim() -ForegroundColor DarkGray }
    return $stdout
}

function Invoke-HubScript([string]$Script, [int]$TimeoutMs) {
    # Stock ash requires LF even when the local PowerShell file uses CRLF.
    $bytes = [Text.Encoding]::UTF8.GetBytes(($Script.Replace("`r`n", "`n") + "`n"))
    Invoke-Remote "sh -s" $bytes $TimeoutMs
}

$HubHost = Prompt-IfMissing $HubHost "Harmony hub IP address" -Required
$KeyPath = Prompt-IfMissing $KeyPath "SSH private key path for root login" -Required
$KeyPath = (Resolve-Path -LiteralPath $KeyPath).Path

if (-not $BackupDir) {
    # The completed folders sort by timestamp in the installer's own naming
    # format. Use only shell builtins; BusyBox lacks ls -t and head.
    $lookup = @'
LC_ALL=C
export LC_ALL
latest=
for candidate in /data/codex-backups/webui-handoff-[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]-[0-9][0-9][0-9][0-9][0-9][0-9]; do
  if [ -d "$candidate" ]; then latest=$candidate; fi
done
if [ -n "$latest" ]; then printf '%s\n' "$latest"; fi
'@
    $BackupDir = (Invoke-HubScript $lookup 30000).Trim()
}
if (-not $BackupDir) {
    throw "No /data/codex-backups/webui-handoff-* backup was found. Pass -BackupDir if you know the path."
}

Write-Host "Restoring from $BackupDir" -ForegroundColor Cyan

# Everything below is one PowerShell expandable here-string: a `$ reaches the
# hub as $, and a bare `$name is expanded here, on this computer, before the
# script is sent. An unescaped `$B made every backup path start with "/" and
# report "missing backup" (#300). tools/restore_backup_smoke.py checks both.
# CODEX_RESTORE_ROOT is empty on a hub; the smoke test points it at a scratch
# directory.
$restore = @"
set -e
B=$(Remote-Quote $BackupDir)
R=`${CODEX_RESTORE_ROOT:-}
if [ ! -d "`$B" ]; then
  echo "Handoff directory missing: `$B" >&2
  exit 1
fi
restore_one() {
  backup="`$B/`$1"
  target="`$R`$2"
  if [ -e "`$backup" ]; then
    staged="`$target.codex-restore-`$`$"
    if ! cp -p "`$backup" "`$staged" || ! mv -f "`$staged" "`$target"; then
      rm -f "`$staged"
      echo "Could not restore `$2" >&2
      return 1
    fi
    echo "restored `$2"
  else
    echo "missing backup for `$2"
  fi
}
restore_one _etc_init.d_rcS.local /etc/init.d/rcS.local
restore_one _opt_luaworks_tasks_connectserver_netservicestarter.lua /opt/luaworks/tasks/connectserver/netservicestarter.lua
restore_one _usr_sbin_dropbear /usr/sbin/dropbear
restore_one _usr_sbin_dropbearkey /usr/sbin/dropbearkey
restore_one _data_codex_hub_id /data/codex/hub_id
restore_one _data_codexmqtt_config.json /data/codexmqtt/config.json
chmod 755 "`$R/etc/init.d/rcS.local" "`$R/usr/sbin/dropbear" "`$R/usr/sbin/dropbearkey" 2>/dev/null || :
chmod 600 "`$R/data/codexmqtt/config.json" 2>/dev/null || :
# When both restored files are Logitech's own (neither mentions codex), nothing
# on the hub will manage the old Touch sync probe line in /etc/hosts, so take
# it out. A file that is missing counts as not stock. cloud_blocker.conf is
# left alone: nothing reads it once the stock scripts are back, and the
# installer keeps an existing value, so a 0 written here would leave a later
# reinstall without the blocker.
stock=1
for f in /etc/init.d/rcS.local /opt/luaworks/tasks/connectserver/netservicestarter.lua; do
  if [ ! -f "`$R`$f" ] || grep -F codex "`$R`$f" > /dev/null 2>&1; then stock=0; fi
done
if [ "`$stock" = 1 ] && grep -F '# codex: Harmony Touch sync probe' "`$R/etc/hosts" > /dev/null 2>&1; then
  (grep -v -F '# codex: Harmony Touch sync probe' "`$R/etc/hosts" || [ `$? -eq 1 ]) > "`$R/etc/hosts.codex-new" &&
    chmod 644 "`$R/etc/hosts.codex-new" &&
    { mv -f "`$R/etc/hosts.codex-new" "`$R/etc/hosts" 2>/dev/null || cat "`$R/etc/hosts.codex-new" > "`$R/etc/hosts"; }
  rm -f "`$R/etc/hosts.codex-new"
  echo "removed the Touch sync probe line from /etc/hosts"
fi
killall codex_webui 2>/dev/null || :
killall codex_portal 2>/dev/null || :
killall codex_dhcpd 2>/dev/null || :
/bin/busybox sync 2>/dev/null || :
echo "restore done; reboot the hub for boot-script changes to fully apply"
"@

$out = Invoke-HubScript $restore 60000
Write-Host $out.Trim()
