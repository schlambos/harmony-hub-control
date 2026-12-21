#!/bin/sh
# Host test of the mtd5 recovery-key provisioning helper (tools/stage-recovery-key.sh).
#
#   sh build/kernel6-sprint1/tests/recovery_key_test.sh
#
# Uses an already-mounted fake store root, so no MTD or mount is needed:
# the writer must publish the authenticated public key at
# kernel6/recovery/authorized_keys with mode 0600 and byte-identical
# readback, and must refuse private keys, missing sources, and content
# that is not an OpenSSH public key.
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SCRIPT="$HERE/../tools/stage-recovery-key.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/k6-recovery-key.XXXXXX")
trap 'rm -rf "$T"' EXIT HUP INT TERM
fail=0
ok() { echo "ok   - $1"; }
bad() { echo "FAIL - $1"; fail=1; }
check() { if [ "$1" = 0 ]; then ok "$2"; else bad "$2"; fi; }

[ -f "$SCRIPT" ] || { echo "FAIL - missing $SCRIPT"; exit 1; }
sh -n "$SCRIPT"; check $? "stage-recovery-key.sh parses"

cat > "$T/bb" <<'BB'
#!/bin/sh
case "$1" in
	sha256sum) shift; if command -v sha256sum >/dev/null 2>&1; then exec sha256sum "$@"; else exec shasum -a 256 "$@"; fi ;;
	realpath) shift; exec realpath "$@" ;;
	flock) exit 0 ;;
	*) exec "$@" ;;
esac
BB
chmod 0755 "$T/bb"
export BUSYBOX="$T/bb"

mkdir -p "$T/store"
PUB="$T/id_ed25519.pub"
printf 'ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIFakeMigrationKeyMaterialForTestOnly00 migration@hub\n' > "$PUB"

out=$(RECOVERY_KEY_ROOT="$T/store" sh "$SCRIPT" "$PUB" 2>&1)
echo "$out" | grep -q "provisioned"
check $? "public key is provisioned onto the store"
dest="$T/store/kernel6/recovery/authorized_keys"
[ -f "$dest" ] && cmp -s "$dest" "$PUB"
check $? "published authorized_keys is byte-identical to the authenticated public key"
mode=$(stat -c %a "$dest" 2>/dev/null || stat -f %Lp "$dest")
[ "$mode" = "600" ]
check $? "authorized_keys has mode 0600 (got $mode)"
[ ! -e "$T/store/kernel6/recovery/.authorized_keys.new" ]
check $? "no temporary file is left behind"

out=$(RECOVERY_KEY_ROOT="$T/store" sh "$SCRIPT" "$PUB" 2>&1)
echo "$out" | grep -q "provisioned"
check $? "provisioning is idempotent"

rm -rf "$T/store2" && mkdir -p "$T/store2"
printf '%s\n' '-----BEGIN OPENSSH PRIVATE KEY-----' 'fake' '-----END OPENSSH PRIVATE KEY-----' > "$T/id_ed25519"
out=$(RECOVERY_KEY_ROOT="$T/store2" sh "$SCRIPT" "$T/id_ed25519" 2>&1)
echo "$out" | grep -q "refusing to copy a private key"
check $? "a private key is refused"
[ ! -e "$T/store2/kernel6/recovery/authorized_keys" ]
check $? "the refused private key wrote nothing"

out=$(RECOVERY_KEY_ROOT="$T/store2" sh "$SCRIPT" "$T/does-not-exist.pub" 2>&1)
echo "$out" | grep -q "is not a regular file\|cannot resolve"
check $? "a missing source is refused"

printf 'not a key at all\n' > "$T/junk.pub"
out=$(RECOVERY_KEY_ROOT="$T/store2" sh "$SCRIPT" "$T/junk.pub" 2>&1)
echo "$out" | grep -q "no OpenSSH public key line\|not OpenSSH public keys"
check $? "non-key content is refused"
[ ! -e "$T/store2/kernel6/recovery/authorized_keys" ]
check $? "the refused content wrote nothing"

out=$(RECOVERY_KEY_ROOT="$T/store2" sh "$SCRIPT" 2>&1)
echo "$out" | grep -q "expected the public key"
check $? "no source is refused"

if [ "$fail" -ne 0 ]; then
	echo "recovery_key_test: FAILURES" >&2
	exit 1
fi
echo "ok: recovery key provisioning publishes only the authenticated public key, mode 0600, byte-verified"
