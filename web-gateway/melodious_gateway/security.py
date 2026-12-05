"""Host and Origin checks for browser requests.

The gateway never trusts X-Forwarded-* headers. Behind a reverse proxy the
public origin is configured explicitly (PUBLIC_ORIGIN); a proxy that keeps
the Host header (Caddy does by default) then passes both checks.

An Origin check is no authentication: anyone who can reach the gateway with
an allowed Origin can drive the hub. Access control belongs to the reverse
proxy (docs: web-gateway/ARCHITECTURE.md, "Security").
"""

import ipaddress
from urllib.parse import urlsplit

from .config import Settings, is_ip_literal, normalize_origin


def split_host_header(host: str | None) -> tuple[str, int | None] | None:
    """'name:8090' / '[fd00::1]:8090' / '192.0.2.1' -> (hostname, port). None when malformed."""
    if not host:
        return None
    host = host.strip()
    try:
        parts = urlsplit(f"//{host}")
        port = parts.port
    except ValueError:
        return None
    hostname = parts.hostname
    if not hostname or parts.username is not None or parts.path or parts.query or parts.fragment:
        return None
    hostname = hostname.lower().rstrip(".")
    if is_ip_literal(hostname):
        hostname = str(ipaddress.ip_address(hostname))
    return hostname, port


class OriginPolicy:
    def __init__(self, settings: Settings) -> None:
        self._origins = frozenset(settings.public_origins)
        hosts = set(settings.allowed_hosts) | {"localhost"}
        for origin in settings.public_origins:
            parsed = urlsplit(origin)
            if parsed.hostname:
                hosts.add(parsed.hostname.lower())
        self._hosts = frozenset(hosts)

    def host_allowed(self, host_header: str | None) -> bool:
        """IP literals, localhost, ALLOWED_HOSTS and PUBLIC_ORIGIN hosts.

        Refusing other names keeps DNS-rebinding pages (an attacker's name
        resolving to this gateway) from reading the API.
        """
        parsed = split_host_header(host_header)
        if parsed is None:
            return False
        hostname, _ = parsed
        return is_ip_literal(hostname) or hostname in self._hosts

    def origin_allowed(self, origin_header: str | None, host_header: str | None) -> bool:
        origin = normalize_origin(origin_header)
        if origin is None:
            return False
        if origin in self._origins:
            return True
        # Same origin, for direct access without a proxy: the Origin's host
        # and port must equal the Host header, which must itself be allowed.
        if not self.host_allowed(host_header):
            return False
        parsed_host = split_host_header(host_header)
        parsed_origin = urlsplit(origin)
        if parsed_host is None or parsed_origin.hostname is None:
            return False
        origin_host = parsed_origin.hostname.lower()
        if is_ip_literal(origin_host):
            origin_host = str(ipaddress.ip_address(origin_host))
        default_port = 443 if parsed_origin.scheme == "https" else 80
        origin_port = parsed_origin.port or default_port
        host_name, host_port = parsed_host
        return origin_host == host_name and origin_port == (host_port or default_port)
