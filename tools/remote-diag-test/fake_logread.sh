#!/bin/sh
# Stand-in for BusyBox "logread -f" in the capture tests. Like the real one it
# first replays what is already in the ring, then follows. The capture sets
# REMOTE_DIAG_NONCE in the environment of the command it starts; this prints
# that marker the way syslog would after the older lines, so the capture can
# tell old from new.
#
#   FAKE_LOGREAD_DIR   where the fixture logs are
#   FAKE_LOGREAD_PID   a file that receives this process's id
#   FAKE_LOGREAD_MODE  normal (default: a remote that syncs but never ends it),
#                      done (the remote ends its sync), ws_end (a web app's own
#                      setup.sync?end, which is not the remote's), flood (far
#                      more than 64 KiB) or silent
echo $$ > "$FAKE_LOGREAD_PID"
trap 'exit 0' TERM INT HUP
cat "$FAKE_LOGREAD_DIR/history.log"
echo "Dec 11 09:15:00.000 hubhost user.notice codex_webui[999]: remote setup check begin $REMOTE_DIAG_NONCE"
case "${FAKE_LOGREAD_MODE:-normal}" in
normal)
	cat "$FAKE_LOGREAD_DIR/redaction_input.log"
	grep -v 'setup.sync?end' "$FAKE_LOGREAD_DIR/success.log"
	;;
done)
	cat "$FAKE_LOGREAD_DIR/redaction_input.log" "$FAKE_LOGREAD_DIR/success.log"
	;;
ws_end)
	echo 'Dec 11 09:15:05.000 hubhost user.notice luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: websocket ] [ id: 4 ] [ cmd: setup.sync?end ]'
	;;
flood)
	i=0
	while [ "$i" -lt 4000 ]; do
		echo "Dec 11 09:15:03.300 hubhost user.notice luaworks[326]: cs.netservicestarter [33]: codex offline guard served local resource Resource$i for 192.0.2.$((i % 250 + 1)) padding padding padding padding"
		i=$((i + 1))
	done
	;;
silent) ;;
esac
while :; do
	sleep 1 &
	wait $!
done
