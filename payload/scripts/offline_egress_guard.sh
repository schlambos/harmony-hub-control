#!/bin/sh

# The GUARD_* variables move paths for tools/usb-eth-test/test_guard.py only.
PATH=${GUARD_PATH:-/usr/sbin:/usr/bin:/sbin:/bin}
BLOCKER=${GUARD_BLOCKER:-/data/codex/cloud_blocker.conf}
GATEWAY_STATE=${GUARD_GATEWAY_STATE:-/var/volatile/codex-default-gateway}
PID_FILE=${GUARD_PID_FILE:-/var/run/codex-offline-egress.pid}
LAN_DEV_FILE=${GUARD_LAN_DEV_FILE:-/var/run/codex-lan-dev}
SYS=${GUARD_SYS:-/sys}
# usb_eth_service.sh's "Wi-Fi off while the cable works": its state file and
# its monitor's pid file (see wifi_watchdog).
USBETH_WIFI_OFF=${GUARD_USBETH_WIFI_OFF:-/var/run/codex-usb-eth-wifi-off}
USBETH_PID=${GUARD_USBETH_PID:-/var/run/codex-usb-eth-worker.pid}
USBETH_SERVICE=${GUARD_USBETH_SERVICE:-/data/codex/usb_eth_service.sh}
# IPv6 is local-only: link-local plus unique-local (fc00::/7) for Matter
# on-network commissioning and Thread border routers (D13), never a global
# SLAAC/DHCPv6 address, a global route or an IPv6 default route. The cloud
# blocker is IPv4-only, so an IPv6 default route would route straight around
# it. All knobs are here so the guard can be exercised off-hub.
IPV6_SYS=${GUARD_IPV6_SYS:-/proc/sys/net/ipv6}
IP6=${GUARD_IP6:-ip}
# Tells usb_eth_service.sh this running guard has wifi_watchdog. A guard from
# before it keeps running its old code after an upgrade until the hub
# restarts, and usb_eth_service.sh won't turn Wi-Fi off without the watchdog.
CAPS_FILE=${GUARD_CAPS_FILE:-/var/run/codex-offline-egress.caps}
# RAM, capped, one rotation: on 6.18 every /cache write lands on mtd4, and an
# uncapped log there eventually fills the partition the hub boots from. The
# flash breadcrumb (codex_breadcrumb.sh) keeps what has to survive a reboot.
LOG=${GUARD_LOG:-/var/volatile/codex-init.log}
LOG_MAX_BYTES=${GUARD_LOG_MAX_BYTES:-32768}
# wifi_link_watchdog's state ("answered misses due", due in seconds of uptime).
LINK_STATE=${GUARD_LINK_STATE:-/var/run/codex-wifi-link}
UPTIME=${GUARD_UPTIME:-/proc/uptime}
# The resolvers the hub asks, and the host routes kept for them (see
# ensure_dns_routes). DNS_MAX is the libc resolver's MAXNS.
RESOLV=${GUARD_RESOLV:-/etc/resolv.conf}
DNS_STATE=${GUARD_DNS_STATE:-/var/run/codex-dns-routes}
DNS_MAX=3

# While the default route is removed, the private (RFC 1918) ranges stay
# routed through the saved gateway, so hosts on other private subnets (for
# example another VLAN behind the same router) can still reach the hub and get
# replies. The internet stays unreachable.
PRIVATE_ROUTES="10.0.0.0/255.0.0.0 172.16.0.0/255.240.0.0 192.168.0.0/255.255.0.0"

# Keep the log at 32 KB plus one rotation, before each of our own appends.
rotate_log() {
  [ -f "$LOG" ] || return 0
  _n=$(wc -c < "$LOG" 2>/dev/null | tr -d "[:space:]")
  case "$_n" in ''|*[!0-9]*) return 0 ;; esac
  [ "$_n" -gt "$LOG_MAX_BYTES" ] || return 0
  rm -f "$LOG.1"
  mv "$LOG" "$LOG.1"
}

# usb_eth_service.sh's worker is running (its pid file names a live process).
usbeth_worker_alive() {
  pid=$(sed -n '1p' "$USBETH_PID" 2>/dev/null)
  case "$pid" in *[!0-9]*|"") return 1 ;; esac
  kill -0 "$pid" 2>/dev/null
}

# The interface LAN traffic goes through: Wi-Fi (ath0), or a USB Ethernet
# adapter (usb_eth_service.sh writes LAN_DEV_FILE). The adapter only while
# the service's worker runs (nothing else watches the cable), it has an
# address and the saved gateway is on its subnet, so a route through it can
# actually be added; otherwise Wi-Fi.
lan_dev() {
  dev=$(sed -n '1p' "$LAN_DEV_FILE" 2>/dev/null)
  case "$dev" in
    eth[0-9]|eth[0-9][0-9]|usb[0-9]|usb[0-9][0-9]) ;;
    *) echo ath0; return ;;
  esac
  usbeth_worker_alive || { echo ath0; return; }
  # The hub's gateway, as usb_eth_service.sh's hub_gateway() sees it: the one
  # saved while the blocker is on; with it off the default route's (the saved
  # file can be stale from when it was on), else the saved one.
  gw=""
  blocker_enabled || gw=$(default_gateway "$dev")
  [ -n "$gw" ] || gw=$(sed -n '1p' "$GATEWAY_STATE" 2>/dev/null)
  case "$gw" in *[!0-9.]*) gw="" ;; esac
  if [ -d "$SYS/class/net/$dev" ] && route -n 2>/dev/null | awk -v d="$dev" -v g="$gw" '
      function ip(s,   p) { split(s, p, "."); return ((p[1] * 256 + p[2]) * 256 + p[3]) * 256 + p[4] }
      function masked(a, m,   r, bit) {  # a AND m, without bitwise operators
        r = 0
        for (bit = 2147483648; bit >= 1; bit /= 2) {
          if (a >= bit && m >= bit) r += bit
          if (a >= bit) a -= bit
          if (m >= bit) m -= bit
        }
        return r
      }
      $8 == d && $2 == "0.0.0.0" && $1 != "224.0.0.0" {
        if (g == "" || masked(ip(g), ip($3)) == ip($1)) ok = 1
      }
      END { exit !ok }'
  then
    echo "$dev"
  else
    echo ath0
  fi
}

blocker_enabled() {
  [ ! -f /etc/melodious-off ] && [ -f "$BLOCKER" ] && [ "$(sed -n '1p' "$BLOCKER")" = "1" ]
}

# The gateway of a default route through Wi-Fi, or through the interface
# carrying local traffic ($1, usb_eth_service.sh's cable once it passed its
# gateway check). A USB Ethernet adapter on another network gets a default
# route from its own DHCP, and that router must never become the hub's
# gateway. Any default route only while Wi-Fi has no address (a hub on the
# cable alone).
default_gateway() {
  _wifi_ip=$(ifconfig ath0 2>/dev/null | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p')
  route -n 2>/dev/null |
    awk -v lan="$1" -v alone="$([ -z "$_wifi_ip" ] && echo 1)" '
      $1 == "0.0.0.0" && $4 ~ /G/ {
        if ($8 == "ath0" || ($8 == lan && lan != "")) { print $2; found = 1; exit }
        if (alone == "1" && any == "") any = $2
      }
      END { if (!found && any != "") print any }'
}

any_default_route() {
  route -n 2>/dev/null | awk '$1 == "0.0.0.0" && $4 ~ /G/ { f = 1 } END { exit !f }'
}

# The multicast route on the LAN interface. When that changes, the new one
# is added first and the old one removed only after, so there's always one.
ensure_multicast_route() {
  # One read of the table per tick: the devices that have the route now.
  MCAST_DEVS=$(route -n 2>/dev/null | awk '$1 == "224.0.0.0" && $3 == "240.0.0.0" { printf "%s ", $8 }')
  case " $MCAST_DEVS" in
    *" $LAN "*) ;;
    *) route add -net 224.0.0.0 netmask 240.0.0.0 dev "$LAN" >/dev/null 2>&1 || return ;;
  esac
  for OLD in $MCAST_DEVS; do
    [ "$OLD" = "$LAN" ] || route del -net 224.0.0.0 netmask 240.0.0.0 dev "$OLD" >/dev/null 2>&1
  done
}

# Sets SAVED_GATEWAY to the gateway saved before the default route was
# removed. Fails if there is none.
load_saved_gateway() {
  [ -s "$GATEWAY_STATE" ] || return 1
  SAVED_GATEWAY=$(sed -n '1p' "$GATEWAY_STATE")
  case "$SAVED_GATEWAY" in
    *[!0-9.]*|"") return 1 ;;
  esac
}

# Prints "net mask" for each PRIVATE_ROUTES range that is routed through
# gateway $2 ($1 = via), or that is routed neither through it on the LAN
# interface nor on the hub's own link ($1 = missing).
private_routes() {
  route -n 2>/dev/null | awk -v want="$1" -v g="$2" -v d="$LAN" -v list="$PRIVATE_ROUTES" '
    BEGIN {
      cnt = split(list, ent, " ")
      for (i = 1; i <= cnt; i++) { split(ent[i], p, "/"); n[i] = p[1]; m[i] = p[2] }
    }
    { for (i = 1; i <= cnt; i++)
        if ($1 == n[i] && $3 == m[i]) {
          if ($2 == g && (want == "via" || $8 == d)) via[i] = 1
          if ($2 == "0.0.0.0") onlink[i] = 1
        } }
    END {
      for (i = 1; i <= cnt; i++)
        if ((want == "via" && via[i]) || (want == "missing" && !via[i] && !onlink[i]))
          print n[i], m[i]
    }'
}

# Each missing range is routed through gateway $1 on the LAN interface. Only
# once that worked are routes left behind through an earlier gateway or
# interface removed, so a range is never left without a route.
ensure_private_routes() {
  private_routes missing "$1" | while read NET MASK; do
    if route add -net "$NET" netmask "$MASK" gw "$1" dev "$LAN" >/dev/null 2>&1; then
      rotate_log
      echo "$(date) codex offline egress guard routed $NET/$MASK via $1 on $LAN" >> "$LOG"
      route -n 2>/dev/null |
        awk -v n="$NET" -v m="$MASK" -v g="$1" -v d="$LAN" \
          '$1 == n && $3 == m && $2 != "0.0.0.0" && !($2 == g && $8 == d) { print $2, $8 }' |
        while read OLDGW OLDDEV; do
          route del -net "$NET" netmask "$MASK" gw "$OLDGW" dev "$OLDDEV" >/dev/null 2>&1
        done
    fi
  done
}

# Once the default route is back it covers the private ranges. Left in place,
# they would keep pointing at the old gateway if it changes.
clear_private_routes() {
  private_routes via "$1" | while read NET MASK; do
    if route del -net "$NET" netmask "$MASK" gw "$1" >/dev/null 2>&1; then
      rotate_log
      echo "$(date) codex offline egress guard removed route to $NET/$MASK via $1" >> "$LOG"
    fi
  done
}

# The resolvers in resolv.conf (udhcpc writes them on every lease and renewal,
# the USB Ethernet service when it has none), at most DNS_MAX like the libc
# resolver (MAXNS), valid IPv4 addresses only.
resolver_ips() {
  awk -v max="$DNS_MAX" '
    $1 == "nameserver" && n < max && $2 ~ /^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$/ {
      split($2, p, ".")
      if (p[1] > 255 || p[2] > 255 || p[3] > 255 || p[4] > 255) next
      if ($2 == "0.0.0.0" || $2 == "255.255.255.255") next
      print $2
      n++
    }' "$RESOLV" 2>/dev/null
}

# Prints each address in $* that no route covers but the default route and
# host routes (a host route is one of ours, or the clock sync's for one query):
# on the LAN, in a private range the guard routes, loopback, on a connected
# public-numbered subnet.
unrouted_ips() {
  route -n 2>/dev/null | awk -v list="$*" '
    function ip(s,   p) { split(s, p, "."); return ((p[1] * 256 + p[2]) * 256 + p[3]) * 256 + p[4] }
    function masked(a, m,   r, bit) {  # a AND m, without bitwise operators
      r = 0
      for (bit = 2147483648; bit >= 1; bit /= 2) {
        if (a >= bit && m >= bit) r += bit
        if (a >= bit) a -= bit
        if (m >= bit) m -= bit
      }
      return r
    }
    BEGIN { cnt = split(list, want, " ") }
    $3 != "0.0.0.0" && $3 != "255.255.255.255" && $1 ~ /^[0-9.]+$/ && $3 ~ /^[0-9.]+$/ {
      for (i = 1; i <= cnt; i++)
        if (masked(ip(want[i]), ip($3)) == ip($1)) covered[i] = 1
    }
    END { for (i = 1; i <= cnt; i++) if (!covered[i]) print want[i] }'
}

# The host routes now in the table, as "address,gateway,interface" words.
host_route_words() {
  route -n 2>/dev/null | awk '$3 == "255.255.255.255" { printf "%s,%s,%s ", $1, $2, $8 }'
}

# With the default route gone, a resolver on a public address (an ISP's,
# 8.8.8.8, a Pi-hole on a routed subnet) is unreachable, so no name resolves,
# the NTP servers' included, and the clock never sets (#551). Each such
# resolver gets a host route through the saved gateway on the LAN interface
# ($1 = gateway), and nothing else is routed: the internet, Logitech's
# addresses included, stays unreachable (the cloud DNS and HTTP guards in
# netservicestarter.lua refuse the names too). DNS_STATE lists the routes
# kept here ("address gateway interface"), so the clock sync's own temporary
# host routes are never touched. Read every tick, this follows DHCP renewals
# (udhcpc rewrites resolv.conf), a new gateway, the USB Ethernet cable, and a
# route the kernel dropped with its interface.
ensure_dns_routes() {
  _all=$(resolver_ips)
  # udhcpc truncates resolv.conf before it writes the lease's servers: keep
  # the routes for that moment rather than drop and re-add every one.
  [ -n "$_all" ] || return 0
  _need=" $(echo $(unrouted_ips $_all)) "
  _words=" $(host_route_words)"
  # Routes from earlier passes that no longer apply: a resolver DHCP replaced,
  # a new gateway, another LAN interface.
  if [ -s "$DNS_STATE" ]; then
    while read _ip _gw _dev; do
      [ -n "$_ip" ] || continue
      case "$_need" in *" $_ip "*) [ "$_gw $_dev" = "$1 $LAN" ] && continue ;; esac
      route del -host "$_ip" gw "$_gw" dev "$_dev" >/dev/null 2>&1
      rotate_log
      echo "$(date) codex offline egress guard removed route to DNS server $_ip via $_gw on $_dev" >> "$LOG"
    done < "$DNS_STATE"
  fi
  _new=""
  for _ip in $_need; do
    case "$_words" in
      *" $_ip,$1,$LAN "*) ;;
      *)
        route add -host "$_ip" gw "$1" dev "$LAN" >/dev/null 2>&1 || continue
        rotate_log
        echo "$(date) codex offline egress guard routed DNS server $_ip via $1 on $LAN" >> "$LOG" ;;
    esac
    _new="${_new:+$_new
}$_ip $1 $LAN"
  done
  save_dns_state "$_new"
}

# The blocker is off: the default route carries DNS again, so the host routes
# made here go.
clear_dns_routes() {
  [ -s "$DNS_STATE" ] || return 0
  while read _ip _gw _dev; do
    [ -n "$_ip" ] || continue
    route del -host "$_ip" gw "$_gw" dev "$_dev" >/dev/null 2>&1
    rotate_log
    echo "$(date) codex offline egress guard removed route to DNS server $_ip via $_gw on $_dev" >> "$LOG"
  done < "$DNS_STATE"
  rm -f "$DNS_STATE"
}

# The state file is in RAM, but this runs every 2 s: write it only on a change.
save_dns_state() {
  if [ -z "$1" ]; then
    rm -f "$DNS_STATE"
  elif [ "$1" != "$(cat "$DNS_STATE" 2>/dev/null)" ]; then
    printf '%s\n' "$1" > "$DNS_STATE"
  fi
}

# usb_eth_service.sh's worker moves local traffic to its cable (and can turn
# Wi-Fi off) while the cable works, and hands everything back when it
# stops. If the worker has gone (crashed, killed) while it had the LAN or
# Wi-Fi was off, nothing would watch the cable any more, and a cable that
# keeps its link but stops working would keep the hub's replies: have the
# service undo it all (usb_eth_service.sh recover: Wi-Fi reconnected,
# codex-lan-dev cleared, routes and ARP restored). lan_dev() already
# ignores codex-lan-dev without a worker. If recover can't run or finish,
# at least reconnect Wi-Fi here; the next tick tries again. This guard is
# always running (init.sh respawns it).

# IPv6 stays local: link-local (fe80::/10) plus unique-local (fc00::/7),
# and nothing else. The hub's cloud blocker is IPv4-only, so a global
# SLAAC/DHCPv6 address, a global route or an IPv6 default route would be a
# way around it. Matter on-network commissioning needs link-local IPv6 and
# its multicast (ff02::fb mDNS, ff02::1); reaching Thread devices through a
# border router needs ULA (D13): the border router advertises the Thread
# mesh's ULA prefix as an OFF-LINK route, in a Route Information Option
# (RFC 4191) in its router advertisements on the Wi-Fi LAN, and that RIO
# route is the only way to reach Thread devices - the IPv4 default route
# is deliberately absent and no IPv6 default may exist. So RAs are accepted
# (accept_ra=1: autoconfiguration stays ON, the kernel forms link-local and
# SLAAC addresses only under it; forwarding stays off, so the hub is a
# host, never a router) and the sysctls below shape what an RA may install:
#   accept_ra_defrtr=0: the kernel never installs an RA default route, so
#     no IPv6 default exists at any moment, not even between an RA and the
#     next tick;
#   accept_ra_rt_info_max_plen=64 (min_plen=0): a RIO installs its route
#     only with prefix length 1..64 (the Thread mesh /64; plen 0 is refused
#     with defrtr=0, anything longer is ignored). The sysctls exist only
#     with CONFIG_IPV6_ROUTE_INFO (stage-2 has it, PR #533).
# What is left for the per-tick pruning (every 2 s in the monitor loop): a
# global SLAAC address can still briefly form between an RA and the next
# tick (the SLAAC prefix itself stays accepted, only its global address is
# pruned) and is then deleted, as is any global route and any IPv6 default
# from another source (manual, DHCPv6, an RA received before this guard
# first ran). Kept: link-local, ULA addresses, on-link ULA prefix routes
# and ULA RIO routes (fc00::/7 destination via the border router's
# link-local next hop). There is no ip6tables in the 6.18 hub kernel, and
# none is needed: defrtr=0 leaves no default route ever and pruning leaves
# no route a global destination could be sent over and no global source
# address to answer one. The defaults also apply to interfaces created
# later. On stock 2.6.31 there is no IPv6 and this is a no-op.
ipv6_ula_only() {
  [ -d "$IPV6_SYS" ] || return 0
  _f=""
  for _f in forwarding accept_redirects accept_source_route; do
    for _d in all default; do
      _p="$IPV6_SYS/conf/$_d/$_f"
      [ -w "$_p" ] && echo 0 > "$_p" 2>/dev/null || true
    done
  done
  for _d in all default; do
    _p="$IPV6_SYS/conf/$_d/accept_ra"
    [ -w "$_p" ] && echo 1 > "$_p" 2>/dev/null || true
    _p="$IPV6_SYS/conf/$_d/accept_ra_defrtr"
    [ -w "$_p" ] && echo 0 > "$_p" 2>/dev/null || true
    _p="$IPV6_SYS/conf/$_d/accept_ra_rt_info_max_plen"
    [ -w "$_p" ] && echo 64 > "$_p" 2>/dev/null || true
    _p="$IPV6_SYS/conf/$_d/accept_ra_rt_info_min_plen"
    [ -w "$_p" ] && echo 0 > "$_p" 2>/dev/null || true
  done
  for _if in "$SYS"/class/net/*; do
    [ -d "$_if" ] || continue
    _n=${_if##*/}
    _p="$IPV6_SYS/conf/$_n/accept_ra"
    [ -w "$_p" ] && echo 1 > "$_p" 2>/dev/null || true
    _p="$IPV6_SYS/conf/$_n/accept_ra_defrtr"
    [ -w "$_p" ] && echo 0 > "$_p" 2>/dev/null || true
    _p="$IPV6_SYS/conf/$_n/accept_ra_rt_info_max_plen"
    [ -w "$_p" ] && echo 64 > "$_p" 2>/dev/null || true
    _p="$IPV6_SYS/conf/$_n/accept_ra_rt_info_min_plen"
    [ -w "$_p" ] && echo 0 > "$_p" 2>/dev/null || true
    _p="$IPV6_SYS/conf/$_n/forwarding"
    [ -w "$_p" ] && echo 0 > "$_p" 2>/dev/null || true
  done
  # No global unicast address, whatever put it there (SLAAC, DHCPv6, manual).
  # Filtered by prefix here, not by "scope global": busybox ip may ignore the
  # scope argument, and deleting the link-local address would break Matter
  # commissioning. Link-local is fe80::/10 (fe8*/fe9*/fea*/feb*), unique-
  # local fc00::/7 (fc*/fd*), multicast ff00::/8, loopback ::1: those stay.
  $IP6 -6 -o addr show 2>/dev/null | while read -r _idx _name _fam _addr _rest; do
    [ -n "$_addr" ] || continue
    case "$_addr" in
      fe8*|fe9*|fea*|feb*|fc*|fd*|ff*|::1*) ;;
      *) $IP6 -6 addr del "$_addr" dev "$_name" >/dev/null 2>&1 || true ;;
    esac
  done
  # No IPv6 default route and no global route: accept_ra_defrtr=0 above
  # means an RA never installs a default (or a plen-0 RIO route) at all,
  # so this is defence in depth for defaults/routes from other sources. ULA
  # stays reachable over its on-link prefix route and over a RIO route
  # (fc00::/7 destination via the border router's link-local next hop).
  # Link-local fe80::/10, unique-local fc00::/7, multicast ff00::/8 and ::1
  # stay.
  $IP6 -6 route show 2>/dev/null | while read -r _dst _rest; do
    case "$_dst" in
      default|*:*) ;; # examined below
      *) continue ;;
    esac
    case "$_dst" in
      default)
        _n=0
        while [ "$_n" -lt 8 ] && $IP6 -6 route del default >/dev/null 2>&1; do
          _n=$((_n + 1))
        done
        ;;
      fe8*|fe9*|fea*|feb*|fc*|fd*|ff*|::1|::) ;;
      *) $IP6 -6 route del "$_dst" >/dev/null 2>&1 || true ;;
    esac
  done
  return 0
}

wifi_watchdog() {
  [ -f "$USBETH_WIFI_OFF" ] || [ -f "$LAN_DEV_FILE" ] || return 0
  usbeth_worker_alive && return 0
  if [ -x "$USBETH_SERVICE" ]; then
    out=$("$USBETH_SERVICE" recover 2>/dev/null)
    rc=$?
    case "$out" in
      *recovered*) rotate_log; echo "$(date) codex offline egress guard restored local traffic on Wi-Fi (the USB Ethernet worker had stopped)" >> "$LOG" ;;
    esac
    [ "$rc" = 0 ] && return 0
  fi
  [ -f "$USBETH_WIFI_OFF" ] || return 0
  # Only once wpa_supplicant took it (exit 0 and no FAIL reply): otherwise
  # the state file stays and the next tick tries again.
  out=$(wpa_cli -i ath0 reconnect 2>/dev/null) || return 0
  case "$out" in *FAIL*) return 0 ;; esac
  rm -f "$USBETH_WIFI_OFF"
  rotate_log
  echo "$(date) codex offline egress guard reconnected Wi-Fi (the USB Ethernet monitor had stopped)" >> "$LOG"
}

# The stock /usr/bin/netmonitor keeps Wi-Fi working when the access point
# stops passing traffic while wpa_supplicant still reports the link up
# (wpa_state COMPLETED): every 30 s it pings the gateway and, once that has
# answered, runs "wpa_cli reassociate" after 5 misses in a row. It finds the
# gateway in the default route, which this guard removes while the blocker
# is on, so it never pings and that recovery never runs (#202). This is the
# same check against the saved gateway, for as long as the blocker keeps the
# default route away and Wi-Fi carries local traffic. A gateway that has
# never answered (one that ignores ping) never triggers it, as with
# netmonitor. Not associated at all, wpa_supplicant reconnects by itself.
# A miss is retried on the next tick, as netmonitor retries at once; ping
# gives up after 5 s, so a pass with the gateway gone takes that long.
wifi_link_watchdog() {
  if ! blocker_enabled || [ "$LAN" != ath0 ] || [ -f "$USBETH_WIFI_OFF" ]; then
    rm -f "$LINK_STATE"
    return 0
  fi
  now=$(sed -n '1s/[. ].*//p' "$UPTIME" 2>/dev/null)
  case "$now" in *[!0-9]*|"") return 0 ;; esac
  set -- $(sed -n '1p' "$LINK_STATE" 2>/dev/null)
  answered=${1:-0} misses=${2:-0} due=${3:-0}
  case "$answered$misses$due" in *[!0-9]*) answered=0 misses=0 due=0 ;; esac
  [ "$now" -ge "$due" ] || return 0
  load_saved_gateway || return 0
  due=$((now + 30))
  if [ "$(wpa_cli -i ath0 status 2>/dev/null | sed -n 's/^wpa_state=//p')" != COMPLETED ]; then
    misses=0
  elif ping "$SAVED_GATEWAY" 2>/dev/null | grep "is alive" >/dev/null; then
    answered=1 misses=0
  elif [ "$answered" = 1 ]; then
    misses=$((misses + 1))
    if [ "$misses" -ge 5 ]; then
      misses=0
      if wpa_cli -i ath0 reassociate >/dev/null 2>&1; then
        rotate_log
        echo "$(date) codex offline egress guard reassociated Wi-Fi (gateway $SAVED_GATEWAY stopped answering)" >> "$LOG"
      fi
    else
      due=$now
    fi
  fi
  echo "$answered $misses $due" > "$LINK_STATE"
}

enforce_once() {
  wifi_watchdog
  LAN=$(lan_dev)
  ensure_multicast_route
  ipv6_ula_only
  CURRENT_GATEWAY=$(default_gateway "$LAN")
  if blocker_enabled; then
    [ -n "$CURRENT_GATEWAY" ] && echo "$CURRENT_GATEWAY" > "$GATEWAY_STATE"
    # Every default route goes, trusted or not (an adapter's own DHCP adds one).
    if any_default_route && route del default >/dev/null 2>&1; then
      rotate_log
      echo "$(date) codex offline egress guard removed a default route${CURRENT_GATEWAY:+ (gateway $CURRENT_GATEWAY)}" >> "$LOG"
    fi
    if load_saved_gateway; then
      ensure_private_routes "$SAVED_GATEWAY"
      ensure_dns_routes "$SAVED_GATEWAY"
    fi
    return
  fi

  clear_dns_routes
  load_saved_gateway || return
  if [ -z "$CURRENT_GATEWAY" ]; then
    if route add default gw "$SAVED_GATEWAY" dev "$LAN" >/dev/null 2>&1; then
      rotate_log
      echo "$(date) codex offline egress guard restored default route via $SAVED_GATEWAY" >> "$LOG"
      CURRENT_GATEWAY=$SAVED_GATEWAY
    fi
  fi
  if [ -n "$CURRENT_GATEWAY" ]; then
    clear_private_routes "$SAVED_GATEWAY"
  fi
}

# tick: one pass of the monitor loop, for tools/usb-eth-test/test_guard.py.
if [ "$1" = "tick" ]; then
  enforce_once
  wifi_link_watchdog
  exit 0
fi

if [ "$1" != "monitor" ]; then
  enforce_once
  exit 0
fi

if [ -f "$PID_FILE" ]; then
  EXISTING_PID=$(sed -n '1p' "$PID_FILE")
  case "$EXISTING_PID" in
    *[!0-9]*|"") ;;
    *)
      if kill -0 "$EXISTING_PID" 2>/dev/null; then
        exit 0
      fi
      ;;
  esac
fi

echo $$ > "$PID_FILE"
echo wifi-watchdog > "$CAPS_FILE"
_ticks=0
# On INT or TERM, clean up and exit (init.sh's loop starts a new guard):
# before, the trap only removed the pid file and the guard kept running
# without it. HUP is ignored: a guard an installer started over SSH has no
# respawn loop until the next boot, and must outlive that session.
trap 'rm -f "$PID_FILE" "$CAPS_FILE"' 0
trap '' 1
trap 'rm -f "$PID_FILE" "$CAPS_FILE"; exit 0' 2 15
while true; do
  # The pid file names this guard: put it back if something removed it
  # (usb_eth_service.sh turns Wi-Fi off only while this guard's pid is there).
  _owner=$(sed -n '1p' "$PID_FILE" 2>/dev/null)
  if [ "$_owner" != "$$" ] && ! { [ -n "$_owner" ] && kill -0 "$_owner" 2>/dev/null; }; then
    echo $$ > "$PID_FILE"
  fi
  enforce_once
  wifi_link_watchdog
  # This loop is the only thing on the hub that keeps running forever, so it
  # is what bounds the log a daemon writing through its inherited stdout can
  # grow: one size check a minute, not one per 2 s tick.
  _ticks=$((_ticks + 1))
  if [ "$_ticks" -ge 30 ]; then
    _ticks=0
    rotate_log
  fi
  sleep 2
done
