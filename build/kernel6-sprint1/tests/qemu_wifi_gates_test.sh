#!/bin/sh
# Host test of the three QEMU gate fixes after #680:
#   * wifi3: the gate in qemu_test.sh checks the RESULT names the guest
#     (wifi3_check.sh) actually emits (wifi3_wpa2, wifi3_recovery, ...),
#     not bare case names;
#   * wifi5g: the fixture applet list carries every applet the fixture
#     scripts call that was missing (touch, ls, tail in wifi5g_check.sh;
#     which, for assoc_ok's `which wpa_cli`, in usb_port_service.sh), and
#     the fixture exports PATH (the guest /init starts with PATH set but
#     not exported, so the external `which` applet would see no PATH);
#   * validate.py check 5: the stock-root rw boot still proves stock
#     rcS.local ran (ath_hal line in rw-boot1.log), while the 6.18 slim
#     root boot (lr-proof1-normal.log) must have no stock 2.6 module
#     lines at all, and the check fails closed without that log.
#
#   sh build/kernel6-sprint1/tests/qemu_wifi_gates_test.sh
#
# It fails on next before the fixes and passes after. No QEMU, no hub.
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
K6="$HERE/.."
QEMU_TEST="$K6/qemu/qemu_test.sh"
WIFI3_CHECK="$K6/qemu/wifi3_check.sh"
WIFI5G_CHECK="$K6/qemu/wifi5g_check.sh"
USB_PORT="$K6/../../payload/scripts/usb_port_service.sh"
VALIDATE="$K6/validate.py"
T=$(mktemp -d "${TMPDIR:-/tmp}/qemu-wifi-gates.XXXXXX")
trap 'rm -rf "$T"' EXIT HUP INT TERM
fail=0
ok() { echo "ok   - $1"; }
bad() { echo "FAIL - $1"; fail=1; }
check() { if [ "$1" = 0 ]; then ok "$2"; else bad "$2"; fi; }

for f in "$QEMU_TEST" "$WIFI3_CHECK" "$WIFI5G_CHECK" "$USB_PORT" "$VALIDATE"; do
	[ -f "$f" ] || { echo "FAIL - missing $f"; exit 1; }
done
bash -n "$QEMU_TEST" 2>/dev/null
check $? "qemu_test.sh parses"
python3 -m py_compile "$VALIDATE" 2>/dev/null
check $? "validate.py parses"

# 1. wifi3: every name the gate's guest_result calls can check must be a
#    RESULT name wifi3_check.sh emits. The guest log is rebuilt from the
#    sta_case calls and the literal RESULT lines in wifi3_check.sh.
python3 - "$QEMU_TEST" "$WIFI3_CHECK" <<'PY'
import re, sys
gate = open(sys.argv[1]).read()
guest = open(sys.argv[2]).read()
fn = gate.split("test_wifi3() {", 1)[1].split("test_wifi5g() {", 1)[0]
loop = re.search(r"for result in ([^;]+); do", fn)
words = loop.group(1).split() if loop else []
checked = []
for m in re.finditer(r'guest_result\s+("[^"]+"|\S+)', fn):
    arg = m.group(1).strip('"')
    if "$result" in arg or "${result}" in arg:
        checked += [arg.replace("${result}", w).replace("$result", w) for w in words]
    elif "$" not in arg:
        checked.append(arg)
emitted = {"wifi3_" + m.group(1) for m in re.finditer(r"^sta_case (\S+)", guest, re.M)}
emitted |= set(re.findall(r"RESULT (wifi3_\w+)=", guest))
missing = [c for c in checked if c not in emitted]
print(f"gate checks: {' '.join(checked)}")
print(f"guest emits: {' '.join(sorted(emitted))}")
for c in missing:
    print(f"gate checks RESULT {c}=OK but the guest never emits it")
sys.exit(1 if missing else 0)
PY
check $? "wifi3 gate checks the RESULT names wifi3_check.sh emits"

# 2. wifi5g: the initramfs_recovery applet list for the wifi5g fixture
#    carries touch, ls and tail (called by wifi5g_check.sh itself) and
#    which (called by usb_port_service.sh's assoc_ok), and the fixture
#    exports PATH so the external `which` applet sees /fixture in it.
grep -qw "touch" "$WIFI5G_CHECK" && grep -qw "ls" "$WIFI5G_CHECK" && grep -qw "tail" "$WIFI5G_CHECK"
check $? "wifi5g_check.sh calls touch, ls and tail"
grep -q "which wpa_cli" "$USB_PORT"
check $? "usb_port_service.sh assoc_ok calls which wpa_cli"
applets=$(grep -A1 'initramfs_recovery "$fixture" "$HERE/wifi5g_check.sh"' "$QEMU_TEST" | tail -n 1)
for a in touch which ls tail; do
	case " $applets " in
		*" $a "*) ok "wifi5g fixture applet list has $a" ;;
		*) bad "wifi5g fixture applet list lacks $a" ;;
	esac
done

grep -q '^export PATH=/fixture:/bin:/sbin:/usr/bin$' "$WIFI5G_CHECK"
check $? "wifi5g_check.sh exports PATH including /fixture (for assoc_ok's which)"

# 3. validate.py check 5: evaluate both actual check expressions. The
#    rw-boot1 (stock root) check still expects the ath_hal line; the
#    slim-root check (lr-proof1-normal.log) passes a clean log and fails
#    if any stock 2.6 module line returns.
python3 - "$VALIDATE" <<'PY'
import ast, re, sys
src = open(sys.argv[1]).read()
rw_expr = slim_expr = None
for node in ast.walk(ast.parse(src)):
    if (isinstance(node, ast.Call) and isinstance(node.func, ast.Name)
            and node.func.id == "check" and len(node.args) == 3
            and isinstance(node.args[0], ast.Constant) and node.args[0].value == 5
            and isinstance(node.args[2], ast.Constant)
            and isinstance(node.args[2].value, str)):
        seg = ast.get_source_segment(src, node.args[1]) or ""
        if "Loading module" not in seg:
            continue
        if "slim_log" in seg:
            slim_expr = seg
        elif "boot_log" in seg:
            rw_expr = seg
print(f"rw check 5 expression:   {rw_expr}")
print(f"slim check 5 expression: {slim_expr}")
bad = 0
def ev(expr, log):
    return eval(expr, {"__builtins__": {}}, {"re": re, "boot_log": log, "slim_log": log})
if rw_expr is None:
    print("FAIL - no rw-boot1 Loading module check found"); bad += 1
else:
    for name, log, want in [("stock rw log (ath_hal present)", "Loading module ath_hal\n", True),
                            ("clean log (ath_hal absent)", "RESULT overlay_files=OK\n", False)]:
        got = ev(rw_expr, log)
        print(f"{'ok  ' if got == want else 'FAIL'} - rw: {name}: check gives {got}, want {want}")
        bad += got != want
if slim_expr is None:
    print("FAIL - no slim-root Loading module absence check found"); bad += 1
else:
    clean = "handing over to stock /sbin/init\nRESULT overlay_files=OK\n"
    for name, log, want in [("clean slim log", clean, True),
                            ("Loading module ath_hal returned", clean + "Loading module ath_hal\n", False),
                            ("Loading module asf returned", clean + "Loading module asf\n", False),
                            ("Loading module athrs_gmac returned", clean + "Loading module athrs_gmac\n", False)]:
        got = ev(slim_expr, log)
        print(f"{'ok  ' if got == want else 'FAIL'} - slim: {name}: check gives {got}, want {want}")
        bad += got != want
if "lr-proof1-normal.log" not in src:
    print("FAIL - validate.py never reads lr-proof1-normal.log"); bad += 1
sys.exit(1 if bad else 0)
PY
rc=$?
check $rc "validate.py check 5: rw ath_hal proof kept, slim-root absence enforced"

[ "$fail" = 0 ] && echo "qemu wifi gates: all checks passed"
exit "$fail"
