#!/bin/sh
# Builds and runs test_writer_memory.c: the engine writer's memory
# admission (Stage 3, 32 MB heavy paths). Every file it touches lives in
# a fresh directory; nothing reaches a hub, a radio or the network. Run
# from the repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "/tmp/cwm.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -o "$dir/test" tools/writer-memory-test/test_writer_memory.c
timeout 60 "$dir/test"
