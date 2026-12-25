#!/bin/sh
# Builds and runs test_backup_restore.c: the backup/restore fixes (raw JSON
# restore, bundle format v3, same-hub and other-hub restore, the account
# files, devices-only restore). Every file it touches lives in a fresh
# directory; nothing reaches a hub, a radio or the network. Run from the
# repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "/tmp/cbr.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -o "$dir/test" tools/backup-restore-test/test_backup_restore.c
timeout 180 "$dir/test"
python3 tools/backup-restore-test/test_json_round_trip.py
