#!/bin/sh
# Build and run the 7 standalone codex_webui libFuzzer targets, or replay
# their committed seed corpora deterministically without libFuzzer.
#
# Usage:
#   sh tools/fuzz/run_fuzz.sh --corpus-only            # deterministic ASan+UBSan replay (works on Apple Clang too)
#   sh tools/fuzz/run_fuzz.sh --time 30                # libFuzzer smoke run (30s per target)
#   sh tools/fuzz/run_fuzz.sh --time 600 --jobs 2 --corpus-dir build/fuzz/corpus --merge
#   sh tools/fuzz/run_fuzz.sh --time 30 --target fuzz_http_request
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
cd "$REPO_ROOT"

TARGETS="fuzz_http_request fuzz_form_url fuzz_semantic_json fuzz_adhoc_json fuzz_paths_and_pairing fuzz_binary_and_bt fuzz_remote_diag"

MODE="fuzz"
TIME_SEC=30
JOBS=1
MAX_LEN=65536
RSS_LIMIT=1024
CORPUS_DIR=""
DO_MERGE=0
ONLY_TARGET=""
OUT_DIR=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --corpus-only) MODE="corpus"; shift ;;
        --time) TIME_SEC=$2; shift 2 ;;
        --jobs) JOBS=$2; shift 2 ;;
        --max-len) MAX_LEN=$2; shift 2 ;;
        --rss-limit) RSS_LIMIT=$2; shift 2 ;;
        --corpus-dir) CORPUS_DIR=$2; shift 2 ;;
        --merge) DO_MERGE=1; shift ;;
        --target) ONLY_TARGET=$2; shift 2 ;;
        --out-dir) OUT_DIR=$2; shift 2 ;;
        *) echo "usage: $0 [--corpus-only | --time SEC] [--jobs N] [--corpus-dir DIR] [--merge] [--target NAME]" >&2; exit 2 ;;
    esac
done

if [ -n "$ONLY_TARGET" ]; then
    TARGETS="$ONLY_TARGET"
fi

CLEAN_OUT=0
if [ -z "$OUT_DIR" ]; then
    if [ "$MODE" = "corpus" ]; then
        OUT_DIR=$(mktemp -d "${TMPDIR:-/tmp}/webui-fuzz-corpus.XXXXXX")
        CLEAN_OUT=1
    else
        OUT_DIR="$REPO_ROOT/build/fuzz"
        mkdir -p "$OUT_DIR"
    fi
else
    mkdir -p "$OUT_DIR"
fi
trap '[ "$CLEAN_OUT" -eq 1 ] && rm -rf "$OUT_DIR"' EXIT HUP INT TERM

select_compiler() {
    if [ "$MODE" = "corpus" ]; then
        echo "${CC:-cc}"
        return
    fi
    if [ -n "${FUZZ_CC:-}" ]; then
        echo "$FUZZ_CC"
        return
    fi
    if [ "$(uname -s)" = "Darwin" ]; then
        for cand in /opt/homebrew/opt/llvm/bin/clang /usr/local/opt/llvm/bin/clang; do
            if [ -x "$cand" ]; then
                echo "$cand"
                return
            fi
        done
        echo "error: libFuzzer requires Homebrew LLVM on macOS (brew install llvm), or set FUZZ_CC" >&2
        exit 1
    fi
    if command -v clang >/dev/null 2>&1; then
        echo "clang"
        return
    fi
    echo "error: clang with libFuzzer is required (install clang or set FUZZ_CC)" >&2
    exit 1
}

COMPILER=$(select_compiler)

# Keep ASan lean and deterministic; macOS Apple Clang does not enable LSan by default.
export ASAN_OPTIONS="${ASAN_OPTIONS:-abort_on_error=1:symbolize=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1}"

COMMON_FLAGS="-std=gnu99 -O1 -g -fno-omit-frame-pointer -fno-sanitize-recover=all -Wno-unused-function -I payload/source -I payload/source/webui -I tools/fuzz"

if [ "$MODE" = "corpus" ]; then
    SAN_FLAGS="-fsanitize=address,undefined"
    DRIVER="tools/fuzz/standalone_driver.c"
else
    SAN_FLAGS="-fsanitize=fuzzer,address,undefined"
    DRIVER=""
fi

target_sources() {
    case "$1" in
        fuzz_http_request)
            echo "tools/fuzz/fuzz_http_request.c payload/source/webui/http.c payload/source/webui/auth.c payload/source/webui/io.c payload/source/common/hub_io.c payload/source/common/hub_http_parse.c"
            ;;
        fuzz_form_url)
            echo "tools/fuzz/fuzz_form_url.c payload/source/webui/http.c payload/source/webui/auth.c payload/source/webui/io.c payload/source/webui/json.c payload/source/webui/sysconfig.c tools/fuzz/fuzz_stubs.c payload/source/common/hub_io.c payload/source/common/hub_http_parse.c"
            ;;
        fuzz_semantic_json)
            echo "tools/fuzz/fuzz_semantic_json.c payload/source/webui/semjson.c tools/fuzz/wrap_activities.c payload/source/webui/http.c payload/source/webui/auth.c payload/source/webui/io.c payload/source/webui/json.c tools/fuzz/fuzz_stubs.c payload/source/common/hub_io.c payload/source/common/hub_http_parse.c"
            ;;
        fuzz_adhoc_json)
            echo "tools/fuzz/fuzz_adhoc_json.c payload/source/webui/json.c payload/source/webui/semjson.c tools/fuzz/wrap_catalog.c tools/fuzz/wrap_tv_lan.c payload/source/webui/wol.c tools/fuzz/wrap_backup.c tools/fuzz/wrap_remotes.c tools/fuzz/wrap_activities.c payload/source/webui/http.c payload/source/webui/auth.c payload/source/webui/io.c tools/fuzz/fuzz_stubs.c payload/source/plugins/proto.c payload/source/plugins/wire.c payload/source/common/hub_io.c payload/source/common/hub_http_parse.c"
            ;;
        fuzz_paths_and_pairing)
            echo "tools/fuzz/fuzz_paths_and_pairing.c payload/source/webui/io.c payload/source/webui/http.c payload/source/webui/auth.c payload/source/webui/json.c tools/fuzz/wrap_remotes.c tools/fuzz/wrap_ir.c tools/fuzz/wrap_pairing.c tools/fuzz/wrap_sysconfig.c tools/fuzz/fuzz_stubs.c payload/source/common/hub_io.c payload/source/common/hub_http_parse.c"
            ;;
        fuzz_binary_and_bt)
            echo "tools/fuzz/fuzz_binary_and_bt.c payload/source/webui/io.c payload/source/webui/http.c payload/source/webui/auth.c payload/source/webui/json.c tools/fuzz/wrap_remotes.c tools/fuzz/wrap_ir.c tools/fuzz/wrap_bt.c tools/fuzz/wrap_tv_lan.c payload/source/webui/wol.c tools/fuzz/fuzz_stubs.c payload/source/plugins/proto.c payload/source/plugins/wire.c payload/source/webui/semjson.c payload/source/common/hub_io.c payload/source/common/hub_http_parse.c"
            ;;
        fuzz_remote_diag)
            echo "tools/fuzz/fuzz_remote_diag.c payload/source/webui/remote_diag.c payload/source/webui/io.c payload/source/webui/json.c payload/source/common/hub_io.c"
            ;;
        *)
            echo "unknown fuzz target: $1" >&2
            return 1
            ;;
    esac
}

build_target() {
    _t=$1
    _srcs=$(target_sources "$_t")
    _bin="$OUT_DIR/$_t"
    # No allow-list: every target is built with ASan and UBSan fully on and
    # -fno-sanitize-recover=all, so any finding fails the run.
    # shellcheck disable=SC2086
    "$COMPILER" $COMMON_FLAGS $SAN_FLAGS \
        -DIMPORT_LOCK_FILE='"/dev/null/fuzz-import.lock"' \
        -DWEBUI_AUTH_CONFIG="\"$REPO_ROOT/tools/fuzz/fixtures/webui_auth.conf\"" \
        $_srcs $DRIVER -o "$_bin"
}

CRASH_DIR="$OUT_DIR/crashes"
LOG_DIR="$OUT_DIR/logs"
mkdir -p "$CRASH_DIR" "$LOG_DIR"

for t in $TARGETS; do
    echo "== build $t ($COMPILER, $MODE) =="
    build_target "$t"
done

if [ "$MODE" = "corpus" ]; then
    for t in $TARGETS; do
        seed_dir="$REPO_ROOT/tools/fuzz/corpus/$t"
        if [ ! -d "$seed_dir" ]; then
            echo "error: missing corpus directory $seed_dir" >&2
            exit 1
        fi
        set --
        for f in "$seed_dir"/*; do
            [ -f "$f" ] || continue
            set -- "$@" "$f"
        done
        if [ "$#" -eq 0 ]; then
            echo "error: empty corpus directory $seed_dir" >&2
            exit 1
        fi
        "$OUT_DIR/$t" "$@"
        echo "ok     $t ($# seeds)"
    done
    exit 0
fi

if [ -n "$CORPUS_DIR" ]; then
    mkdir -p "$CORPUS_DIR"
    CORPUS_DIR=$(CDPATH= cd -- "$CORPUS_DIR" && pwd)
fi

for t in $TARGETS; do
    seed_dir="$REPO_ROOT/tools/fuzz/corpus/$t"
    work_dir="$OUT_DIR/work/$t"
    mkdir -p "$work_dir"
    if [ -n "$CORPUS_DIR" ]; then
        mkdir -p "$CORPUS_DIR/$t"
        # Step A: replay committed seeds + cached corpus without mutation.
        "$OUT_DIR/$t" -runs=0 "$CORPUS_DIR/$t" "$seed_dir"
        # Step B: time-boxed fuzzing into work_dir (parallel jobs if requested).
        if [ "$JOBS" -gt 1 ]; then
            (cd "$LOG_DIR" && "$OUT_DIR/$t" -max_total_time="$TIME_SEC" -rss_limit_mb="$RSS_LIMIT" \
                -max_len="$MAX_LEN" -dict="$REPO_ROOT/tools/fuzz/webui.dict" \
                -artifact_prefix="$CRASH_DIR/${t}-" \
                -jobs="$JOBS" -workers="$JOBS" \
                "$work_dir" "$CORPUS_DIR/$t" "$seed_dir")
        else
            "$OUT_DIR/$t" -max_total_time="$TIME_SEC" -rss_limit_mb="$RSS_LIMIT" \
                -max_len="$MAX_LEN" -dict="$REPO_ROOT/tools/fuzz/webui.dict" \
                -artifact_prefix="$CRASH_DIR/${t}-" \
                "$work_dir" "$CORPUS_DIR/$t" "$seed_dir"
        fi
        if [ "$DO_MERGE" -eq 1 ]; then
            merged="$OUT_DIR/merged/$t"
            rm -rf "$merged"
            mkdir -p "$merged"
            "$OUT_DIR/$t" -merge=1 "$merged" "$CORPUS_DIR/$t" "$work_dir" "$seed_dir"
            rm -rf "${CORPUS_DIR:?}/$t"
            mv "$merged" "$CORPUS_DIR/$t"
        fi
    else
        # Step A: replay committed seeds without mutation.
        "$OUT_DIR/$t" -runs=0 "$seed_dir"
        # Step B: time-boxed smoke fuzz into ephemeral work_dir.
        if [ "$JOBS" -gt 1 ]; then
            (cd "$LOG_DIR" && "$OUT_DIR/$t" -max_total_time="$TIME_SEC" -rss_limit_mb="$RSS_LIMIT" \
                -max_len="$MAX_LEN" -dict="$REPO_ROOT/tools/fuzz/webui.dict" \
                -artifact_prefix="$CRASH_DIR/${t}-" \
                -jobs="$JOBS" -workers="$JOBS" \
                "$work_dir" "$seed_dir")
        else
            "$OUT_DIR/$t" -max_total_time="$TIME_SEC" -rss_limit_mb="$RSS_LIMIT" \
                -max_len="$MAX_LEN" -dict="$REPO_ROOT/tools/fuzz/webui.dict" \
                -artifact_prefix="$CRASH_DIR/${t}-" \
                "$work_dir" "$seed_dir"
        fi
    fi
    echo "ok     $t (${TIME_SEC}s)"
done
