#!/bin/sh
# Hub 2 timing: what §6 of REVIEW_PERSISTENT_HUB_CONNECTIONS.md asks for, as a
# script the owner runs when Hub 2 is plugged back in.
#
# It is READ-ONLY against the hub: it times calls, polls the UI and reads
# /proc and logread.  It never installs anything, never writes a hub file and
# never reboots.  The one exception is --taps, which fires real IR commands
# (a tap is the thing being measured), so it is off unless asked for.
#
#   sh tools/perf/hub-timing.sh <hub-ip> [--user root] [--runs 20] [--poll 300]
#                                     [--taps] [--label before]
#
# Run it once with the stock build (--label before), install the new build,
# run it again (--label after), and compare the two reports.
#
# Everything runs over ssh; add --local to run the same measurements on the
# hub itself (when the script has been copied there).
set -eu

HUB=""
USER_NAME=root
RUNS=20
POLL_SECONDS=300
LABEL=run
TAPS=0
LOCAL=0

while [ $# -gt 0 ]; do
    case "$1" in
        --user) USER_NAME=$2; shift 2 ;;
        --runs) RUNS=$2; shift 2 ;;
        --poll) POLL_SECONDS=$2; shift 2 ;;
        --label) LABEL=$2; shift 2 ;;
        --taps) TAPS=1; shift ;;
        --local) LOCAL=1; shift ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) HUB=$1; shift ;;
    esac
done

[ -n "$HUB" ] || [ "$LOCAL" -eq 1 ] || { echo "usage: $0 <hub-ip> [options]" >&2; exit 2; }

# Run one command on the hub, read-only.
hub() {
    if [ "$LOCAL" -eq 1 ]; then
        sh -c "$1"
    else
        ssh -o BatchMode=yes -o ConnectTimeout=10 "$USER_NAME@$HUB" "$1"
    fi
}

echo "== hub-timing ($LABEL) on ${HUB:-local}: $RUNS runs, ${POLL_SECONDS}s of polling =="

# --- 1. an engine call, 20 times -------------------------------------------
echo
echo "-- engine call (harmony.engine?getCurrentActivity), $RUNS runs --"
hub "HUB_ID=\$(cat /data/codex/hub_id 2>/dev/null || echo 12345678); \
     i=0; start=\$(date +%s%N); \
     while [ \$i -lt $RUNS ]; do \
        /data/codex/bin/codex_hbus \"\$HUB_ID\" 'harmony.engine?getCurrentActivity' '{}' >/dev/null 2>&1 || true; \
        i=\$((i + 1)); \
     done; \
     end=\$(date +%s%N); \
     echo \"engine_calls=$RUNS total_ms=\$(( (end - start) / 1000000 )) avg_ms=\$(( (end - start) / 1000000 / $RUNS ))\""

# --- 2. a hal ping-class call, 20 times ------------------------------------
echo
echo "-- hal call (sys.ping), $RUNS runs --"
hub "i=0; start=\$(date +%s%N); \
     while [ \$i -lt $RUNS ]; do \
        /data/codex/bin/codex_hal_ltcp 'sys.ping' '{}' 5 >/dev/null 2>&1 || true; \
        i=\$((i + 1)); \
     done; \
     end=\$(date +%s%N); \
     echo \"hal_calls=$RUNS total_ms=\$(( (end - start) / 1000000 )) avg_ms=\$(( (end - start) / 1000000 / $RUNS ))\""

# --- 3. taps, 20 times (only with --taps) ----------------------------------
if [ "$TAPS" -eq 1 ]; then
    echo
    echo "-- taps (POST /api/ir-send), $RUNS runs: REAL IR IS FIRED --"
    hub "i=0; start=\$(date +%s%N); \
         while [ \$i -lt $RUNS ]; do \
            wget -q -O /dev/null --post-data='deviceId=1&command=PowerToggle' \
                http://127.0.0.1:8080/api/ir-send 2>/dev/null || true; \
            i=\$((i + 1)); \
         done; \
         end=\$(date +%s%N); \
         echo \"taps=$RUNS total_ms=\$(( (end - start) / 1000000 )) avg_ms=\$(( (end - start) / 1000000 / $RUNS ))\""
else
    echo
    echo "-- taps skipped (pass --taps to fire real IR and time it) --"
fi

# --- 4. UI polling, with idle CPU and the stall signature -------------------
echo
echo "-- ${POLL_SECONDS}s of UI polling: webui CPU, engine-stall signature --"
hub "PID=\$(pidof codex_webui 2>/dev/null | awk '{print \$1}'); \
     [ -n \"\$PID\" ] || PID=\$(ps | awk '/[c]odex_webui/ {print \$1; exit}'); \
     if [ -z \"\$PID\" ]; then echo 'codex_webui not found'; exit 0; fi; \
     read_cpu() { awk '{print \$14 + \$15}' /proc/\$PID/stat; }; \
     before=\$(read_cpu); \
     stall_before=\$(logread 2>/dev/null | grep -c -i 'stall\|CLIENT_TIMEOUT' || true); \
     i=0; end=\$(( \$(date +%s) + $POLL_SECONDS )); \
     while [ \$(date +%s) -lt \$end ]; do \
        wget -q -O /dev/null 'http://127.0.0.1:8080/api/state?version=-1' 2>/dev/null || true; \
        i=\$((i + 1)); \
        sleep 1; \
     done; \
     after=\$(read_cpu); \
     stall_after=\$(logread 2>/dev/null | grep -c -i 'stall\|CLIENT_TIMEOUT' || true); \
     ticks=\$(( after - before )); \
     echo \"polls=\$i cpu_ticks=\$ticks cpu_seconds=\$(awk \"BEGIN { printf \\\"%.2f\\\", \$ticks / 100 }\" ) stall_signature_before=\$stall_before stall_signature_after=\$stall_after\""

echo
echo "== done ($LABEL). Compare two labels; nothing here is a hub millisecond claim"
echo "   until both runs are on the same hub with the same build pair. =="
