#!/bin/sh
# Count process creations per tap, per state poll and per page render in the
# hub emulator, before and after Phase A, and byte-compare the direct reads
# against the shell commands they replaced.
#
#   sh tools/hub-emu/measure.sh [--base origin/main] [--runs 5]
#
# What it does:
#   1. builds the real MIPS codex_webui (+ codex_hbus) twice: once from the
#      base ref, once from the working tree;
#   2. runs each in the hub-emu container with an exec counter on /bin/sh and
#      on every applet the web UI shells out to, then drives taps, /api/state
#      polls and page renders and counts the execs;
#   3. in the "after" container, compares sysread.c's direct reads with the
#      shell commands they replaced.
#
# Emulator numbers are RELATIVE: they say how many process creations a request
# costs on each build, never how many milliseconds a hub takes.
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO=$(CDPATH= cd -- "$HERE/../.." && pwd)
BASE=origin/main
RUNS=5
# Host ports for the measurement containers; deliberately not the emulator's
# usual 8788/8789, so a running hub-emu is left alone.
API_PORT=8898
CTRL_PORT=8899
WORK=${TMPDIR:-/tmp}/hub-emu-measure.$$

while [ $# -gt 0 ]; do
    case "$1" in
        --base) BASE=$2; shift 2 ;;
        --runs) RUNS=$2; shift 2 ;;
        *) echo "usage: $0 [--base <ref>] [--runs <n>]" >&2; exit 2 ;;
    esac
done

trap 'rm -rf "$WORK"' EXIT HUP INT TERM
mkdir -p "$WORK/before" "$WORK/after" "$WORK/exec-count/bin"

build_variant() {
    _dir=$1
    _src=$2
    (cd "$_src" && zig cc -target mips-linux-musleabi -Os -static -s \
        -Wl,-T,build/discard-mips-pdr.ld \
        -I payload/source/common -I payload/source -I payload/source/webui \
        -o "$_dir/codex_webui.mips" $(cat payload/source/webui/SOURCES))
    # The base ref predates the shared client: build codex_hbus alone there.
    if [ -f "$_src/payload/source/webui/hub_hbus.c" ]; then
        (cd "$_src" && zig cc -target mips-linux-musleabi -mcpu=mips32 -Os -static -s \
            -Wl,-T,build/discard-mips-pdr.ld -I payload/source/common -I payload/source -I payload/source/webui \
            -o "$_dir/codex_hbus.mips" payload/source/codex_hbus.c payload/source/webui/hub_hbus.c)
    else
        (cd "$_src" && zig cc -target mips-linux-musleabi -mcpu=mips32 -Os -static -s \
            -Wl,-T,build/discard-mips-pdr.ld \
            -o "$_dir/codex_hbus.mips" payload/source/codex_hbus.c)
    fi
}

echo "== building the base ($BASE) and the working tree =="
git -C "$REPO" archive "$BASE" | tar -x -C "$WORK/before"
build_variant "$WORK/before" "$WORK/before"
build_variant "$WORK/after" "$REPO"

# The exec counter: every shell and every applet the web UI starts appends one
# line to /var/volatile/exec.log before exec'ing the real binary.
cat > "$WORK/exec-count/sh" <<'EOF'
#!/bin/dash
echo sh >> /var/volatile/exec.log
exec /bin/sh.real "$@"
EOF
chmod +x "$WORK/exec-count/sh"
for _applet in uname cat mount ps awk logread md5sum date cp mkdir grep sed sleep \
               ifconfig hcitool hciconfig dbus-send rm ls ln wc head tail printf; do
    cat > "$WORK/exec-count/bin/$_applet" <<EOF
#!/bin/dash
echo $_applet >> /var/volatile/exec.log
exec /usr/bin/$_applet "\$@"
EOF
    chmod +x "$WORK/exec-count/bin/$_applet"
done

# The direct-read probe, static, so it runs in the container.
cat > "$WORK/sysread_probe.c" <<'EOF'
#include "sysread.h"
#include <stdio.h>
#include <string.h>
static void show(const char *name, int (*fn)(char *, size_t), size_t len) {
    static char buf[65536];
    buf[0] = 0;
    fn(buf, len);
    printf("=== %s ===\n%s", name, buf);
}
static int uname_fn(char *o, size_t n) { return sys_uname_text(o, n); }
static int mem_fn(char *o, size_t n) { return sys_meminfo_text(o, n); }
static int mounts_fn(char *o, size_t n) { return sys_mounts_text(o, n); }
static int ps_fn(char *o, size_t n) { return sys_processes_text(o, n); }
static int ifconfig_fn(char *o, size_t n) { return sys_ifconfig_text("ath0", o, n); }
int main(void) {
    show("uname", uname_fn, 65536);
    show("meminfo", mem_fn, 65536);
    show("mounts", mounts_fn, 65536);
    show("ps", ps_fn, 65536);
    show("ifconfig", ifconfig_fn, 65536);
    return 0;
}
EOF
(cd "$REPO" && zig cc -target x86_64-linux-musl -Os -static \
    -I payload/source/common -I payload/source -I payload/source/webui \
    -o "$WORK/sysread_probe" "$WORK/sysread_probe.c" \
    payload/source/webui/sysread.c payload/source/webui/io.c \
    payload/source/webui/proc.c payload/source/webui/hub_ltcp.c \
    payload/source/webui/hub_hbus.c payload/source/common/hub_io.c \
    payload/source/common/hub_ltcp_wire.c)

start_container() {
    _label=$1
    _dir=$2
    cp "$_dir/codex_webui.mips" "$HERE/build/codex_webui.mips"
    cp "$_dir/codex_hbus.mips" "$HERE/build/codex_hbus.mips"
    docker build -t "hub-emu-$_label" -f "$HERE/docker/Dockerfile" "$HERE" >/dev/null
    docker rm -f "hub-emu-$_label" >/dev/null 2>&1 || true
    docker rm -f hub-emu-before hub-emu-after >/dev/null 2>&1 || true
    docker run -d --name "hub-emu-$_label" \
        --cap-add SYS_ADMIN --security-opt apparmor=unconfined \
        --tmpfs /mnt/data:rw,exec,size=16m,mode=0755 \
        -p "127.0.0.1:$API_PORT:8080" -p "127.0.0.1:$CTRL_PORT:8089" \
        -v "$WORK/exec-count:/opt/exec-count:ro" \
        --entrypoint /bin/dash "hub-emu-$_label" -c \
        'cp /bin/dash /bin/sh.real; ln -sf /opt/exec-count/sh /bin/sh; \
         export PATH=/opt/exec-count/bin:$PATH; exec /bin/dash /opt/hub/entrypoint.sh' >/dev/null
    _i=0
    while [ "$_i" -lt 90 ]; do
        if curl -sf -o /dev/null http://127.0.0.1:$API_PORT/api/activity-state; then return 0; fi
        _i=$((_i + 1))
        sleep 1
    done
    echo "container hub-emu-$_label did not come up" >&2
    docker logs "hub-emu-$_label" >&2 || true
    return 1
}

count_for() {
    _label=$1
    _what=$2
    _cmd=$3
    docker exec "hub-emu-$_label" /bin/dash -c ': > /var/volatile/exec.log'
    _i=0
    while [ "$_i" -lt "$RUNS" ]; do
        eval "$_cmd"
        _i=$((_i + 1))
    done
    _total=$(docker exec "hub-emu-$_label" /bin/dash -c 'wc -l < /var/volatile/exec.log' | tr -d ' ')
    echo "$_label $_what execs_per_request=$((_total / RUNS))"
}

measure() {
    _label=$1
    start_container "$_label" "$WORK/$_label"
    # One warm-up request each, so first-use costs are not counted.
    curl -sf -o /dev/null 'http://127.0.0.1:$API_PORT/api/state?version=-1' || true
    count_for "$_label" "tap   " \
        "curl -sf -o /dev/null -X POST -d 'deviceId=1&command=PowerToggle' http://127.0.0.1:$API_PORT/api/ir-send || true"
    count_for "$_label" "poll  " \
        "curl -sf -o /dev/null 'http://127.0.0.1:$API_PORT/api/state?version=-1' || true"
    # The page render that used to be the BusyBox-heavy one.
    count_for "$_label" "page  " \
        "curl -sf -o /dev/null http://127.0.0.1:$API_PORT/api/system-status || true"
}

echo
echo "== process creations per request (emulator, relative) =="
measure before
measure after

echo
echo "== byte comparison: direct reads against the shell commands (after) =="
docker cp "$WORK/sysread_probe" hub-emu-after:/tmp/sysread_probe >/dev/null
docker exec hub-emu-after /tmp/sysread_probe > "$WORK/direct.txt" 2>&1 || true
docker exec hub-emu-after /bin/dash -c \
    "echo '=== uname ==='; uname -a; echo '=== meminfo ==='; cat /proc/meminfo; \
     echo '=== mounts ==='; mount; echo '=== ps ==='; ps; \
     echo '=== ifconfig ==='; ifconfig ath0 2>/dev/null" > "$WORK/shell.txt" 2>&1 || true
for _section in uname meminfo mounts ps ifconfig; do
    _direct=$(sed -n "/=== $_section ===/,/^=== /p" "$WORK/direct.txt" | sed '$d')
    _shell=$(sed -n "/=== $_section ===/,/^=== /p" "$WORK/shell.txt" | sed '$d')
    if [ "$_direct" = "$_shell" ]; then
        echo "identical: $_section"
    else
        echo "DIFFERS:   $_section"
        printf '%s\n' "$_direct" > "$WORK/d.$_section"
        printf '%s\n' "$_shell" > "$WORK/s.$_section"
        diff "$WORK/s.$_section" "$WORK/d.$_section" | head -12 || true
    fi
done

docker rm -f hub-emu-before hub-emu-after >/dev/null 2>&1 || true
echo
echo "== done. Emulator numbers are relative; never quote them as hub milliseconds. =="
