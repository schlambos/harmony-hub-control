# Source inside a disposable Linux container with NET_ADMIN and SYS_ADMIN (and
# unconfined apparmor/seccomp where required). Creates only the mh-http-* veth/
# namespace and a fake plug at 10.200.1.2; the hub side is 10.200.1.1.

http_namespace_stop() {
  if [ -f /tmp/mh-http-plug.pid ]; then
    kill "$(cat /tmp/mh-http-plug.pid)" 2>/dev/null || true
    rm -f /tmp/mh-http-plug.pid
  fi
  ip netns del mh-http-plug 2>/dev/null || true
  ip link del mh-http-hub 2>/dev/null || true
}

http_namespace_start() {
  http_namespace_stop
  ip netns add mh-http-plug
  ip link add mh-http-hub type veth peer name mh-http-peer
  ip link set mh-http-peer netns mh-http-plug
  ip addr add 10.200.1.1/24 dev mh-http-hub
  ip netns exec mh-http-plug ip addr add 10.200.1.2/24 dev mh-http-peer
  ip link set mh-http-hub up
  ip netns exec mh-http-plug ip link set mh-http-peer up
  ip netns exec mh-http-plug ip link set lo up
  ip netns exec mh-http-plug python3 /repo/tools/http-devices-test/mock_plug.py \
    --bind 10.200.1.2 --port 8080 >/tmp/mh-http-plug.log 2>&1 &
  echo $! >/tmp/mh-http-plug.pid
  python3 - <<'PY'
import http.client
import time
for attempt in range(100):
    try:
        conn = http.client.HTTPConnection("10.200.1.2", 8080, timeout=0.2)
        conn.request("GET", "/rpc/Switch.GetStatus?id=0")
        reply = conn.getresponse()
        reply.read()
        conn.close()
        break
    except OSError:
        time.sleep(0.05)
else:
    raise SystemExit("fake plug did not start; see /tmp/mh-http-plug.log")
PY
}
