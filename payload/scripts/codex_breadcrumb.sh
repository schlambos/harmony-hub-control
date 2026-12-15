#!/bin/sh
# The one Melodious file that stays on flash: /data/codex/last-boot.log.
#
# Every other Melodious log lives in /var/volatile (RAM), capped, with one
# rotation: a log on flash costs mtd4 (every /cache write on 6.18) or mtd5, and
# an uncapped one eventually fills the partition the hub boots from. The
# breadcrumb is what survives a reboot, so the evidence of why a hub rebooted
# is not lost with the RAM logs.
#
#   codex_breadcrumb.sh boot      one boot line, fold in the old flash logs on
#                                 the first boot after an update, then flush
#   codex_breadcrumb.sh flush     append the error-level Melodious lines that
#                                 are not in the breadcrumb yet, trim to 32 KB
#   codex_breadcrumb.sh loop      flush every BREADCRUMB_INTERVAL seconds: the
#                                 fallback only. The five-minute flush is
#                                 normally called by recovery_ap.sh's monitor
#                                 loop, which is awake anyway, so the hub
#                                 idles with one shell fewer (init.sh)
#   codex_breadcrumb.sh enforce   cut an oversized log down to the cap and say
#                                 what was freed; the first thing init.sh and
#                                 every installer do on the hub (#575)
#
# Writes are rare by construction: one line per boot, and a flush only touches
# the file when it has a line to add (or the file is over its cap). Nothing on
# the IR-send or state-poll path calls this.
#
# BusyBox 1.13 on the hub: no wc, sort, head, tail, mktemp, stat or
# grep -E, so sizes come from ls -l and ordering is done with awk.
#
# #575: the cap must hold whatever the file's size is, and it must fail
# closed. rc1's trim could not size the file (no wc), so logs grew until /data
# filled and the hub rebooted in a loop. A hub updating from rc1 therefore
# arrives with a multi-megabyte log, and no code path here may assume the
# file is at most 32 KB: memory is bounded by the cap, never by the file; a
# size that cannot be read, or a trim that fails, refuses every append; and a
# file that cannot be trimmed at all is cut down in place rather than left
# to hold the hub hostage. No path leaves the log growing.

# Melodious off: init.sh exits before it ever starts this, and a manual call
# must not write flash either.
[ -f /etc/melodious-off ] && exit 0

PATH=${BREADCRUMB_PATH:-/var/volatile/codex-bb:/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin}
BREADCRUMB=${BREADCRUMB:-/data/codex/last-boot.log}
MAX_BYTES=${BREADCRUMB_MAX_BYTES:-32768}
# Beyond this the file is not a breadcrumb any more, it is junk a broken trim
# left behind: when it cannot be trimmed, it is dropped (its kept tail is
# written back) rather than allowed to keep the hub's flash hostage. A healthy
# flush can never reach it: one flush appends at most the RAM logs' caps
# (4 x 32 KB + 64 KB) plus the syslog ring (~16 KB) before it trims.
HARD_MAX_BYTES=${BREADCRUMB_HARD_MAX_BYTES:-$((MAX_BYTES * 8))}
VOLATILE=${BREADCRUMB_VOLATILE:-/var/volatile}
VERSION_FILE=${BREADCRUMB_VERSION_FILE:-$VOLATILE/codex-melodious-version}
INTERVAL=${BREADCRUMB_INTERVAL:-300}
# Scratch files live in RAM; the flash file is only ever appended to or
# rewritten in place.
TMP_NEW=$VOLATILE/codex-breadcrumb.new
TMP_KEEP=$VOLATILE/codex-breadcrumb.keep

# What counts as an error-level Melodious line. The RAM logs are all ours, so
# the level words alone qualify; a syslog line also has to name Melodious.
# "exited", "skipped" and "not bound" are the words the project's own
# hw-regression checks already treat as warnings, so the breadcrumb keeps the
# same lines they look for.
#
# The words are matched against a copy of the line with the engine-answer
# field names and request ids removed (see gather): every successful state
# poll carries "errorCode: 304" and "errorString: OK", and its request id is
# "codex-<epoch>-<n>-<n>". Matching the raw line filed every poll as an
# error (1769 of 1988 lines on Hub 1). An errorCode of 400 or more still
# counts as an error in its own right.
ERR_RE='error|failed|failure|fatal|refused|denied|timeout|timed out|unavailable|did not|could not|cannot|panic|exited|skipped|not bound'
MEL_RE='codex|melodious|mqtt'

# The flash logs this replaced, newest rotation last. Deleted after their
# newest 32 KB has been folded into the breadcrumb, so mtd4/mtd5 get the space
# back. A hub that has already migrated has none of them and does nothing.
# The override exists for tools/ci/test_breadcrumb.py only.
OLD_FLASH_LOGS=${BREADCRUMB_OLD_FLASH_LOGS:-"/cache/codex-init.log /cache/codex-bthid-keyboard.log.1 /cache/codex-bthid-keyboard.log /cache/codex-recovery.log /data/codex/ir-events.log.1 /data/codex/ir-events.log"}

# Keep the newest lines of $1 that fit in $2 bytes (line-aware, so a trim
# never leaves half a line behind), in two counting passes with no arrays at
# all: pass 1 totals the file, pass 2 starts printing at the first line whose
# preceding bytes reach total - max — the longest whole-line tail that fits.
# Memory is bounded by the cap, never by the file: even a sliding-window
# array grows its hash with the line count on the hub's BusyBox awk, and the
# rc2/rc3 version read the whole file into lines[NR] (on the #575 hub a
# 12.3 MB log became a 9-10 MB awk peak and an OOM-killed engine on a 32 MB
# hub). A line on its own longer than the cap is dropped, exactly as the
# old line-aware trim dropped it.
keep_newest() {
  awk -v max="$2" '
    FNR == NR { total += length($0) + 1; next }
    { bytes = length($0) + 1; cum += bytes
      if (!started && cum - bytes >= total - max) started = 1
      if (started) print
    }
  ' "$1" "$1"
}

file_bytes() {
  # The stock BusyBox has no wc. ls -l puts the size in field 5 (field 7
  # for ls -ln, which adds two zero columns); hub_update.sh sizes files
  # the same way. This must not rely on busybox-extra: it may not be on
  # the hub yet when the breadcrumb first runs.
  _n=$(ls -l "$1" 2>/dev/null | awk '{print $5}')
  case "$_n" in ''|*[!0-9]*) return 1 ;; esac
  echo "$_n"
}

# Bring the breadcrumb down to at most the cap. Succeeds only when the file
# is then at most the cap (or gone); fails otherwise, so callers can refuse
# to append. An idle hub under the cap writes nothing at all.
#
# A rewrite that fails on a full /data leaves the file untouched; a file
# over HARD_MAX_BYTES is then cut down in place: its kept tail is already in
# RAM, the oversized original is removed (freeing the flash jffs2 would not
# give the rewrite), and the tail is written back fresh. That recovers the
# hub even when /data is completely full.
trim() {
  [ -f "$BREADCRUMB" ] || return 0
  _size=$(file_bytes "$BREADCRUMB") || return 1
  [ "$_size" -le "$MAX_BYTES" ] && return 0
  keep_newest "$BREADCRUMB" "$MAX_BYTES" > "$TMP_KEEP" || { rm -f "$TMP_KEEP"; return 1; }
  if cat "$TMP_KEEP" > "$BREADCRUMB" 2>/dev/null; then
    rm -f "$TMP_KEEP"
    _size=$(file_bytes "$BREADCRUMB") || return 1
    [ "$_size" -le "$MAX_BYTES" ] && return 0
    return 1
  fi
  # The /data rewrite did not fit. Under the hard limit the file stays as it
  # is (appends are refused instead, below); over it, the log is junk that
  # a filled hub cannot afford to keep: the kept tail is already in RAM, the
  # oversized original is removed (freeing the flash jffs2 would not give
  # the rewrite), and the tail is written back fresh.
  _size=$(file_bytes "$BREADCRUMB") || _size=0
  if [ "$_size" -le "$HARD_MAX_BYTES" ]; then
    rm -f "$TMP_KEEP"
    return 1
  fi
  rm -f "$BREADCRUMB" || { rm -f "$TMP_KEEP"; return 1; }
  cat "$TMP_KEEP" > "$BREADCRUMB" 2>/dev/null || rm -f "$TMP_KEEP" "$BREADCRUMB"
  rm -f "$TMP_KEEP"
  return 0
}

# The fail-closed rule (#575): nothing is appended before the file's size is
# known to be at most the cap. An unreadable size, or a trim that fails,
# refuses the append. Returns non-zero only when the caller must not write.
under_cap() {
  [ -f "$BREADCRUMB" ] || return 0
  _size=$(file_bytes "$BREADCRUMB") || return 1
  [ "$_size" -le "$MAX_BYTES" ] && return 0
  trim
}

# Candidate error lines from the RAM logs and the hub's syslog ring, written to
# $TMP_NEW. The RAM logs are ours by construction; a syslog line has to name
# Melodious as well as carry a level word. Both are tested on a copy with
# the engine-answer field names (errorCode:/errorString:), whose "error"
# made every successful poll (errorCode: 304, "OK") look like an error, and
# the codex-<epoch>-... request ids, whose "codex" made every poll look
# Melodious, stripped out. The original line is what gets filed. A numeric
# errorCode of 400+ counts as an error even with no other level word.
# $TMP_NEW is removed, not truncated with `: >`: a failed redirection on
# that special builtin would exit the shell and kill the flush loop.
gather() {
  rm -f "$TMP_NEW"
  for _f in "$VOLATILE"/codex-init.log "$VOLATILE"/codex-recovery.log \
            "$VOLATILE"/codex-bthid-keyboard.log "$VOLATILE"/codex-ir-events.log; do
    [ -f "$_f" ] || continue
    awk -v re="$ERR_RE" -v mel="" '
      {
        stripped = $0
        gsub(/errorCode:/, "ec", stripped)
        gsub(/errorString:/, "es", stripped)
        gsub(/codex-[0-9]+-[0-9]+-[0-9]+/, "req", stripped)
        low = tolower(stripped)
        iserr = (low ~ re)
        if (!iserr && $0 ~ /errorCode: [4-9][0-9][0-9]/) iserr = 1
        if (!iserr) next
        if (mel != "" && !(low ~ mel)) next
        print
      }' "$_f" >> "$TMP_NEW"
  done
  logread 2>/dev/null |
    awk -v re="$ERR_RE" -v mel="$MEL_RE" '
      {
        stripped = $0
        gsub(/errorCode:/, "ec", stripped)
        gsub(/errorString:/, "es", stripped)
        gsub(/codex-[0-9]+-[0-9]+-[0-9]+/, "req", stripped)
        low = tolower(stripped)
        iserr = (low ~ re)
        if (!iserr && $0 ~ /errorCode: [4-9][0-9][0-9]/) iserr = 1
        if (!iserr) next
        if (mel != "" && !(low ~ mel)) next
        print
      }' >> "$TMP_NEW"
}

# The lines in $TMP_NEW that the breadcrumb does not already hold. The file
# is at most 32 KB here (under_cap ran first and refused the flush otherwise),
# so comparing against all of it is cheap and its memory is bounded by the
# cap; it also stops a quiet hub's unchanging syslog ring from being appended
# every flush.
unseen() {
  _seen=$BREADCRUMB
  [ -f "$_seen" ] || _seen=/dev/null
  awk '
    FNR == NR { seen[$0] = 1; next }
    !($0 in seen) { seen[$0] = 1; print }
  ' "$_seen" "$TMP_NEW"
}

flush() {
  gather
  # Fail closed: no append before the size is known to be under the cap.
  if ! under_cap; then
    rm -f "$TMP_NEW"
    return 1
  fi
  _new=$(unseen)
  rm -f "$TMP_NEW"
  if [ -n "$_new" ]; then
    printf '%s\n' "$_new" >> "$BREADCRUMB"
  fi
  # The append may have crossed the cap: trim it back. A failed trim leaves
  # the file over the cap but never growing (the next flush is refused at
  # under_cap until it succeeds).
  trim || return 1
}

# Fold the old flash logs into the breadcrumb and delete them. Oldest first, so
# the newest evidence is what survives the 32 KB trim. Nothing to do on a hub
# that has already migrated, which is what makes the second boot a no-op.
migrate() {
  _found=0
  for _f in $OLD_FLASH_LOGS; do
    [ -f "$_f" ] && _found=1
  done
  [ "$_found" = 1 ] || return 0

  rm -f "$TMP_NEW"
  _count=0
  # ls -t is newest first; walk it backwards so the oldest content is appended
  # first and the newest ends up at the tail the trim keeps.
  for _f in $(ls -1t $OLD_FLASH_LOGS 2>/dev/null |
              awk '{ a[NR] = $0 } END { for (i = NR; i >= 1; i--) print a[i] }'); do
    [ -f "$_f" ] || continue
    _count=$((_count + 1))
    printf '--- %s (before the logs moved to RAM) ---\n' "$_f" >> "$TMP_NEW"
    cat "$_f" >> "$TMP_NEW"
  done
  [ "$_count" -gt 0 ] || { rm -f "$TMP_NEW"; return 0; }

  keep_newest "$TMP_NEW" "$MAX_BYTES" > "$TMP_KEEP" || { rm -f "$TMP_NEW" "$TMP_KEEP"; return 0; }
  # Fail closed here too: the fold appends to the flash file.
  under_cap || { rm -f "$TMP_NEW" "$TMP_KEEP"; return 1; }
  printf '=== %s migrated %s flash log(s) from before this update ===\n' \
    "$(date '+%Y-%m-%d %H:%M:%S')" "$_count" >> "$BREADCRUMB"
  cat "$TMP_KEEP" >> "$BREADCRUMB"
  rm -f "$TMP_NEW" "$TMP_KEEP"
  for _f in $OLD_FLASH_LOGS; do
    rm -f "$_f"
  done
  trim || return 1
}

# The Melodious version is compiled into codex_webui, which publishes it into
# RAM at start; wait a few seconds for it, and say "unknown" when the binary
# never came up (which is itself the finding).
read_version() {
  _i=0
  while [ "$_i" -lt 5 ]; do
    if [ -r "$VERSION_FILE" ]; then
      _v=$(sed -n '1p' "$VERSION_FILE" 2>/dev/null)
      case "$_v" in ''|*[!A-Za-z0-9._-]*) _v= ;; esac
      if [ -n "$_v" ]; then
        echo "$_v"
        return 0
      fi
    fi
    _i=$((_i + 1))
    sleep 1
  done
  echo unknown
}

# The recovery entry point (#575): cut an oversized log to the cap, whatever
# its size, and say what was freed. init.sh runs this before anything else
# writes to flash; the installers run it as their first command on the hub.
# It fails (non-zero) when the file is still over the cap, so init.sh can say
# so in its RAM log, and reports even then (trimmed_kb/bytes are facts).
enforce() {
  _before=0
  if [ -f "$BREADCRUMB" ]; then
    _before=$(file_bytes "$BREADCRUMB") || _before=0
  fi
  [ "$_before" -gt "$MAX_BYTES" ] || return 0
  if ! trim; then
    _after=$(file_bytes "$BREADCRUMB" 2>/dev/null) || _after=$_before
    echo "trim_failed bytes_before=$_before bytes_after=$_after"
    return 1
  fi
  _after=0
  [ -f "$BREADCRUMB" ] && { _after=$(file_bytes "$BREADCRUMB") || _after=0; }
  [ "$_before" -gt "$_after" ] &&
    echo "freed $(( (_before - _after + 1023) / 1024 )) KB from an oversized last-boot.log"
  return 0
}

boot() {
  # The cap first (#575): an rc1-grown log is cut down before any line is
  # appended, and a boot that cannot guarantee the cap writes nothing.
  trim || return 1
  migrate || return 1
  printf '=== %s boot melodious=%s kernel=%s ===\n' \
    "$(date '+%Y-%m-%d %H:%M:%S')" "$(read_version)" "$(uname -r 2>/dev/null || echo unknown)" >> "$BREADCRUMB"
  flush
}

loop() {
  while true; do
    sleep "$INTERVAL"
    flush
  done
}

case "$1" in
  boot) boot ;;
  flush) flush ;;
  loop) loop ;;
  migrate) migrate ;;
  enforce) enforce ;;
  *) echo "usage: $0 [boot|flush|loop|migrate|enforce]" >&2; exit 2 ;;
esac
