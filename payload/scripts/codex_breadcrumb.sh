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
#   codex_breadcrumb.sh loop      flush every BREADCRUMB_INTERVAL seconds
#
# Writes are rare by construction: one line per boot, and a flush only touches
# the file when it has a line to add (or the file is over its cap). Nothing on
# the IR-send or state-poll path calls this.
#
# BusyBox 1.13 on the hub: no wc, sort, head, tail, mktemp, stat or
# grep -E, so sizes come from ls -l and ordering is done with awk.

# Melodious off: init.sh exits before it ever starts this, and a manual call
# must not write flash either.
[ -f /etc/melodious-off ] && exit 0

PATH=${BREADCRUMB_PATH:-/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin}
BREADCRUMB=${BREADCRUMB:-/data/codex/last-boot.log}
MAX_BYTES=${BREADCRUMB_MAX_BYTES:-32768}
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

# Keep the newest lines of $1 that fit in $2 bytes (line-aware, so a trim never
# leaves half a line behind).
keep_newest() {
  awk -v max="$2" '
    { lines[NR] = $0; bytes[NR] = length($0) + 1 }
    END {
      total = 0; start = NR + 1
      for (i = NR; i >= 1; i--) {
        if (total + bytes[i] > max) break
        total += bytes[i]; start = i
      }
      for (i = start; i <= NR; i++) print lines[i]
    }' "$1"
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

# Rewrite the breadcrumb in place only when it is over the cap: an idle hub
# must not write flash at all.
trim() {
  [ -f "$BREADCRUMB" ] || return 0
  _size=$(file_bytes "$BREADCRUMB") || return 0
  [ "$_size" -gt "$MAX_BYTES" ] || return 0
  keep_newest "$BREADCRUMB" "$MAX_BYTES" > "$TMP_KEEP" || return 0
  cat "$TMP_KEEP" > "$BREADCRUMB" || return 0
  rm -f "$TMP_KEEP"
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

# The lines in $TMP_NEW that the breadcrumb does not already hold. The file is
# at most 32 KB, so comparing against all of it is cheap and stops a quiet
# hub's unchanging syslog ring from being appended every flush.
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
  _new=$(unseen)
  rm -f "$TMP_NEW"
  if [ -n "$_new" ]; then
    printf '%s\n' "$_new" >> "$BREADCRUMB"
  fi
  trim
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

  keep_newest "$TMP_NEW" "$MAX_BYTES" > "$TMP_KEEP" || { rm -f "$TMP_NEW"; return 0; }
  printf '=== %s migrated %s flash log(s) from before this update ===\n' \
    "$(date '+%Y-%m-%d %H:%M:%S')" "$_count" >> "$BREADCRUMB"
  cat "$TMP_KEEP" >> "$BREADCRUMB"
  rm -f "$TMP_NEW" "$TMP_KEEP"
  for _f in $OLD_FLASH_LOGS; do
    rm -f "$_f"
  done
  trim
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

boot() {
  migrate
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
  *) echo "usage: $0 [boot|flush|loop|migrate]" >&2; exit 2 ;;
esac
