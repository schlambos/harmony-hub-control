#!/usr/bin/env bash
# Read-only Hub 2 noise and 60-second broadcast stall probe.
#
# Implements the offline-verified probes from REVIEW_LOG_NOISE_AND_ENGINE_STALL.md §6:
#   - noise: captures live `logread -f` over a configurable window (default 30 min = 1800 s),
#            plus before/after read-only snapshots of syslog ring top sources, /cache/crashlog-*.json,
#            `top` / `/proc/stat`, and `df -h /data /cache` + newest flash files.
#   - stall: captures live `logread -f` while the operator opens the web UI and exercises
#            activity changes and a Help flow (default 10 min = 600 s), then checks every
#            `broadcast: [ clientId: X ] -> Lost client connection[X] -> ~60 s cs.main gap`
#            window to see whether engine (`he.*`/`ae.*`) activity continued flowing through it.
#   - analyze: offline analysis of a previously captured `logread -f` file (no SSH / no hub).
#
# Strictly read-only on the hub: never writes files on the hub, never restarts services,
# and never modifies configuration. All captured files are written only to the local machine.
#
# Usage:
#   tools/perf/stall-noise-probe.sh <hub-ip> [options]
#   tools/perf/stall-noise-probe.sh --analyze <logfile>
#
# Options:
#   --mode noise|stall|both   Which probe(s) to run (default: both)
#   --duration SECONDS        Noise capture duration in seconds (default: 1800 = 30 min)
#   --stall-duration SECONDS  Stall capture duration in seconds (default: 600 = 10 min)
#   --ssh-user USER           SSH username (default: root)
#   --ssh-key PATH            SSH identity file (optional; uses ssh defaults if omitted)
#   --out-dir DIR             Local output directory (default: ./stall-noise-probe-<ip>-<ts>)
#   --analyze FILE            Analyze an existing logread capture offline (no hub contact)
#   -h, --help                Show this help text

set -euo pipefail

usage() {
  sed -n '2,29p' "$0" | sed 's/^# \{0,1\}//'
}

HUB_IP=""
MODE="both"
NOISE_DURATION=1800
STALL_DURATION=600
SSH_USER="root"
SSH_KEY="${SSH_KEY:-}"
OUT_DIR=""
ANALYZE_FILE=""

while [ "$#" -gt 0 ]; do
  case "$1" in
    --mode)
      MODE="${2:?missing value for --mode}"
      shift 2
      ;;
    --duration)
      NOISE_DURATION="${2:?missing value for --duration}"
      shift 2
      ;;
    --stall-duration)
      STALL_DURATION="${2:?missing value for --stall-duration}"
      shift 2
      ;;
    --ssh-user)
      SSH_USER="${2:?missing value for --ssh-user}"
      shift 2
      ;;
    --ssh-key)
      SSH_KEY="${2:?missing value for --ssh-key}"
      shift 2
      ;;
    --out-dir)
      OUT_DIR="${2:?missing value for --out-dir}"
      shift 2
      ;;
    --analyze)
      ANALYZE_FILE="${2:?missing value for --analyze}"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    -*)
      echo "error: unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
    *)
      if [ -z "$HUB_IP" ]; then
        HUB_IP="$1"
        shift
      else
        echo "error: unexpected positional argument: $1" >&2
        exit 2
      fi
      ;;
  esac
done

analyze_capture() {
  local logfile="$1"
  local label="${2:-capture}"
  python3 - "$logfile" "$label" <<'PY'
import collections
import datetime
import os
import re
import sys

path = sys.argv[1]
label = sys.argv[2]

TS_RE = re.compile(
    r"^([A-Z][a-z]{2})\s+(\d{1,2})\s+(\d{2}):(\d{2}):(\d{2})(?:\.(\d+))?\s+\S+\s+\S+\s+([^:\s\[]+)(?:\[\d+\])?:\s*(.*)$"
)
MONTHS = {
    "Jan": 1, "Feb": 2, "Mar": 3, "Apr": 4, "May": 5, "Jun": 6,
    "Jul": 7, "Aug": 8, "Sep": 9, "Oct": 10, "Nov": 11, "Dec": 12,
}
BCAST_RE = re.compile(r"broadcast:\s*\[\s*clientId:\s*([0-9a-fA-F]+)\s*\]")
LOST_RE = re.compile(r"Lost client connection\[([0-9a-fA-F]+)\]\s+due to:\s*(.+)")
SUBTAG_RE = re.compile(r"^([A-Za-z0-9_.-]+)\s*(?:\[(\d+)\])?:")
ENGINE_SUBTAG_RE = re.compile(r"^(he|ae)\.")

total_lines = 0
parsed_lines = 0
total_bytes = 0
first_ts = None
last_ts = None
year = 2026
prev_month = None

src_counts = collections.Counter()
subtag_counts = collections.Counter()
got_conn = 0
lost_conn = 0
statedigest_get = 0
wrap_installed = False
crashlog_lines = 0
lan_advert_errors = 0
lan_advert_notices = 0

# Events for stall detection
events = []  # (ts_sec, line_no, proc, subtag, task_id, msg)

with open(path, "rb") as f:
    for line_no, raw in enumerate(f, 1):
        total_lines += 1
        total_bytes += len(raw)
        line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
        if "codex fire-and-forget broadcastEvent installed" in line:
            wrap_installed = True
        if "CRASHLOG" in line:
            crashlog_lines += 1
        if "codex lan advertise" in line:
            if "ERROR" in line or "user.err" in line:
                lan_advert_errors += 1
            else:
                lan_advert_notices += 1
        m = TS_RE.match(line)
        if not m:
            continue
        parsed_lines += 1
        mon = MONTHS.get(m.group(1), 1)
        if prev_month is not None and mon < prev_month:
            year += 1
        prev_month = mon
        day = int(m.group(2))
        hh, mm, ss = int(m.group(3)), int(m.group(4)), int(m.group(5))
        frac = float("0." + m.group(6)) if m.group(6) else 0.0
        try:
            dt = datetime.datetime(year, mon, day, hh, mm, ss)
        except ValueError:
            continue
        ts = dt.timestamp() + frac
        if first_ts is None:
            first_ts = ts
        last_ts = ts
        proc = m.group(7)
        body = m.group(8)
        src_counts[proc] += 1

        subtag = proc
        task_id = None
        sm = SUBTAG_RE.match(body)
        if sm:
            subtag = f"{proc}/{sm.group(1)}"
            task_id = sm.group(2)
        subtag_counts[subtag] += 1

        if "Got client connection" in body:
            got_conn += 1
        if "Lost client connection" in body:
            lost_conn += 1
        if "connect.statedigest?get" in body and "processMessage(req)" in body:
            statedigest_get += 1

        events.append((ts, line_no, proc, sm.group(1) if sm else "", task_id, body))

span_s = max(0.0, (last_ts - first_ts)) if (first_ts is not None and last_ts is not None) else 0.0
span_min = span_s / 60.0 if span_s > 0 else 0.0
lines_per_min = (total_lines / span_min) if span_min > 0 else 0.0
bytes_per_min = (total_bytes / span_min) if span_min > 0 else 0.0
ring_wrap_min = (262144.0 / bytes_per_min) if bytes_per_min > 0 else float("inf")

print(f"=== {label}: {path} ===")
print(f"lines: {total_lines} ({parsed_lines} timestamped), bytes: {total_bytes}")
print(f"span: {span_s:.1f} s ({span_min:.2f} min), rate: {lines_per_min:.1f} lines/min ({bytes_per_min/1024.0:.1f} KiB/min)")
if ring_wrap_min != float("inf"):
    print(f"estimated 256 KiB syslog ring wrap: {ring_wrap_min:.1f} min")
print(f"websocket churn: Got={got_conn} ({got_conn/span_min if span_min else 0:.1f}/min), "
      f"Lost={lost_conn} ({lost_conn/span_min if span_min else 0:.1f}/min), "
      f"statedigest?get={statedigest_get} ({statedigest_get/span_min if span_min else 0:.1f}/min)")
print(f"CRASHLOG syslog lines: {crashlog_lines}; codex lan advertise: errors={lan_advert_errors}, notices={lan_advert_notices}")
if wrap_installed:
    print("broadcast wrap marker: FOUND (codex fire-and-forget broadcastEvent installed)")

print("top 10 sub-tags:")
for tag, cnt in subtag_counts.most_common(10):
    rate = cnt / span_min if span_min > 0 else 0.0
    print(f"  {cnt:6d}  ({rate:6.1f}/min)  {tag}")

# Detect cs.main ~60 s broadcast stall windows:
# Look for a `broadcast: [ clientId: X ]` emitted on cs.main's task id (task 4 on stock)
# followed by a >= 50 s gap before the next log line from that same task id.
cs_task_lines = []
for idx, ev in enumerate(events):
    ts, line_no, proc, sub, tid, body = ev
    if proc == "luaworks" and tid is not None and (sub == "cs.main" or (sub == "cs.c.websocketconnection" and "broadcast:" in body) or (sub == "cs.c.websocketconnection" and "sendResponse:" in body)):
        cs_task_lines.append((idx, ts, line_no, sub, tid, body))

# Identify cs.main task id(s) from actual cs.main lines.
cs_main_tids = {tid for _, _, _, sub, tid, _ in cs_task_lines if sub == "cs.main" and tid}
stalls = []
for tid in sorted(cs_main_tids):
    t_events = [e for e in cs_task_lines if e[4] == tid]
    for k in range(len(t_events) - 1):
        idx1, ts1, ln1, sub1, _, body1 = t_events[k]
        idx2, ts2, ln2, sub2, _, body2 = t_events[k + 1]
        gap = ts2 - ts1
        bm = BCAST_RE.search(body1)
        if bm and gap >= 50.0:
            cid = bm.group(1)
            lost_dt = None
            engine_lines_during = 0
            for j in range(idx1 + 1, idx2):
                jts, jln, jproc, jsub, jtid, jbody = events[j]
                lm = LOST_RE.search(jbody)
                if lm and lm.group(1) == cid and lost_dt is None:
                    lost_dt = (jts - ts1) * 1000.0
                # Count engine (he.* / ae.*) lines strictly inside the stall gap
                # (more than 1 s after park start and more than 0.5 s before wake).
                if jproc == "luaworks" and ENGINE_SUBTAG_RE.match(jsub) and (ts1 + 1.0) <= jts <= (ts2 - 0.5):
                    engine_lines_during += 1
            stalls.append((ln1, ln2, cid, gap, lost_dt, engine_lines_during))

print(f"cs.main >=50 s broadcast park windows detected: {len(stalls)}")
engine_frozen = 0
for ln1, ln2, cid, gap, lost_dt, eng_cnt in stalls:
    lost_str = f"{lost_dt:.1f} ms" if lost_dt is not None else "not seen"
    verdict = "ENGINE ACTIVE THROUGH PARK (PASS)" if eng_cnt > 0 else "ENGINE SILENT / FROZEN (STOCK BUG)"
    if eng_cnt == 0:
        engine_frozen += 1
    print(f"  L{ln1}->L{ln2}: clientId={cid}, cs.main gap={gap:.3f} s, Lost after={lost_str}, "
          f"he.*/ae.* lines inside gap={eng_cnt} -> {verdict}")

if stalls:
    if engine_frozen == 0:
        print("STALL PROBE VERDICT: PASS (engine kept running through every cs.main broadcast park)")
    else:
        print(f"STALL PROBE VERDICT: {engine_frozen}/{len(stalls)} park window(s) had zero he.*/ae.* activity "
              "(expected before A3 install; FAIL if seen after A3 install while pressing remote / changing activity)")
PY
}

if [ -n "$ANALYZE_FILE" ]; then
  if [ ! -f "$ANALYZE_FILE" ]; then
    echo "error: file not found: $ANALYZE_FILE" >&2
    exit 1
  fi
  analyze_capture "$ANALYZE_FILE" "offline-analyze"
  exit 0
fi

if [ -z "$HUB_IP" ]; then
  echo "error: <hub-ip> is required (or use --analyze <logfile>)" >&2
  usage >&2
  exit 2
fi

case "$MODE" in
  noise|stall|both) ;;
  *)
    echo "error: --mode must be noise, stall, or both (got: $MODE)" >&2
    exit 2
    ;;
esac

if [ -z "$OUT_DIR" ]; then
  TS=$(date +%Y%m%d-%H%M%S)
  SAFE_IP=$(printf '%s' "$HUB_IP" | tr -cs 'A-Za-z0-9._-' '_')
  OUT_DIR="./stall-noise-probe-${SAFE_IP}-${TS}"
fi
mkdir -p "$OUT_DIR"

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15)
if [ -n "$SSH_KEY" ]; then
  SSH_OPTS+=(-i "$SSH_KEY")
fi
TARGET="${SSH_USER}@${HUB_IP}"

run_ssh() {
  ssh "${SSH_OPTS[@]}" "$TARGET" "$@"
}

capture_snapshot() {
  local phase="$1"
  local out="$OUT_DIR/snapshot-${phase}.txt"
  echo "[probe] capturing read-only snapshot (${phase}) from ${HUB_IP} -> ${out}"
  run_ssh '
    echo "=== META ==="
    date -u +"%Y-%m-%dT%H:%M:%SZ"
    date +%s
    uname -a
    cat /etc/version 2>/dev/null || true
    cat /proc/uptime 2>/dev/null || true
    echo "=== WRAP_MARKER ==="
    logread | grep -E "codex fire-and-forget broadcastEvent|codex lan advertise" | tail -n 10 || true
    echo "=== RING_TOP20 ==="
    logread | awk "{print \$5}" | sed "s/\[.*//" | sort | uniq -c | sort -rn | head -20
    echo "=== CRASHLOGS ==="
    ls -l /cache/crashlog-*.json 2>/dev/null || echo "(none)"
    echo "CRASHLOG_COUNT=$(ls -1 /cache/crashlog-*.json 2>/dev/null | wc -l | tr -d " ")"
    echo "=== TOP_AND_STAT ==="
    top -b -n 2 -d 5 2>/dev/null | tail -30 || true
    cat /proc/stat
    echo "=== FLASH_DF ==="
    df -h /data /cache 2>/dev/null || true
    echo "=== NEWEST_FLASH_FILES_60M ==="
    find /data /cache -type f -mmin -60 2>/dev/null | head -40 || true
  ' > "$out"
}

stream_logread() {
  local duration="$1"
  local outfile="$2"
  local label="$3"
  echo "[probe] streaming read-only \`logread -f\` (${label}) for ${duration}s -> ${outfile}"
  # Stream remotely and stop cleanly from the local side without creating files on the hub.
  ssh "${SSH_OPTS[@]}" "$TARGET" 'logread -f' > "$outfile" &
  local ssh_pid=$!
  local elapsed=0
  while [ "$elapsed" -lt "$duration" ]; do
    if ! kill -0 "$ssh_pid" 2>/dev/null; then
      echo "[probe] warning: ssh logread stream exited early after ${elapsed}s" >&2
      break
    fi
    sleep 1
    elapsed=$((elapsed + 1))
  done
  if kill -0 "$ssh_pid" 2>/dev/null; then
    kill "$ssh_pid" 2>/dev/null || true
    wait "$ssh_pid" 2>/dev/null || true
  fi
}

echo "[probe] verifying read-only SSH reachability to ${TARGET}..."
run_ssh 'echo "connected: $(uname -r) $(cat /etc/version 2>/dev/null || true)"'

if [ "$MODE" = "noise" ] || [ "$MODE" = "both" ]; then
  capture_snapshot "noise-before"
  stream_logread "$NOISE_DURATION" "$OUT_DIR/noise-logread.log" "noise"
  capture_snapshot "noise-after"
  analyze_capture "$OUT_DIR/noise-logread.log" "noise" | tee "$OUT_DIR/noise-summary.txt"

  echo "=== CRASHLOG / FLASH DELTA (noise window) ===" | tee -a "$OUT_DIR/noise-summary.txt"
  {
    echo "-- before --"
    grep -E '^(CRASHLOG_COUNT=|/dev/|mtd)' "$OUT_DIR/snapshot-noise-before.txt" || true
    echo "-- after --"
    grep -E '^(CRASHLOG_COUNT=|/dev/|mtd)' "$OUT_DIR/snapshot-noise-after.txt" || true
  } | tee -a "$OUT_DIR/noise-summary.txt"
fi

if [ "$MODE" = "stall" ] || [ "$MODE" = "both" ]; then
  echo ""
  echo "[probe] STALL PROBE (${STALL_DURATION}s):"
  echo "  Open the web UI against ${HUB_IP} and repeat activity changes and a Help flow"
  echo "  (plus physical remote button presses) during the capture window."
  echo "  Pass criteria after A3: cs.main may still log a ~60s broadcast gap on a dying"
  echo "  websocket, but he.*/ae.* engine lines and remote presses continue flowing through it."
  echo ""
  capture_snapshot "stall-before"
  stream_logread "$STALL_DURATION" "$OUT_DIR/stall-logread.log" "stall"
  capture_snapshot "stall-after"
  analyze_capture "$OUT_DIR/stall-logread.log" "stall" | tee "$OUT_DIR/stall-summary.txt"
fi

echo ""
echo "[probe] done. Artifacts saved under: $OUT_DIR"
