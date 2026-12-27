"""Settings from environment variables.

Nothing here has a built-in hub: HUB_HOST is required. Credentials are kept
out of repr() and out of every log line and browser response.
"""

import ipaddress
import re
from collections.abc import Mapping
from dataclasses import dataclass, field, replace
from pathlib import Path
from urllib.parse import urlsplit

# Remote families (EquadID prefixes of MapList identifiers, docs/API.md "RF
# remotes"). 16417 is every remote with a screen (Touch, Ultimate, Ultimate
# One/Home, Elite, 950); 16414 the Smart Control; 16422/16423 the Companion.
KNOWN_FAMILIES = ("16417", "16414", "16422", "16423")

# The stock HBus channel on :8088 only checks this Origin (docs/PROTOCOLS.md
# section 6; Android/iOS HBusWebSocketClient send the same value).
DEFAULT_HBUS_ORIGIN = "http://sl.dhg.myharmony.com"

_HOSTNAME_RE = re.compile(
    r"^(?=.{1,253}$)[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?"
    r"(?:\.[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?)*$"
)
_HUB_ID_RE = re.compile(r"^[0-9]{1,20}$")


class ConfigError(ValueError):
    """A setting is missing or invalid. The message names the variable, never a secret."""


@dataclass(frozen=True, slots=True)
class Timing:
    """Every deadline the gateway uses, in seconds. Tests pass short values."""

    hub_connect_timeout: float = 5.0
    hub_ping_interval: float = 20.0
    hub_ping_timeout: float = 10.0
    backoff_min: float = 1.0
    backoff_max: float = 30.0
    request_timeout: float = 8.0
    activity_timeout: float = 60.0
    state_resync_interval: float = 60.0
    http_timeout: float = 15.0
    config_initial_wait: float = 2.0
    config_retry_min: float = 2.0
    config_retry_max: float = 60.0
    # Hold timings, as codex_webui.c hold_run() drives the engine:
    hold_repeat_after: float = 0.380  # first engine heartbeat after press
    hold_heartbeat: float = 0.200  # engine heartbeat interval (hardware stops after 500 ms without one)
    hold_lease: float = 0.700  # browser lease: renew at least this often
    hold_max: float = 30.0  # hard cap per hold
    hold_min_press: float = 0.170  # release never earlier than this after press
    hold_refusal_wait: float = 0.150  # how long a press waits for an engine refusal
    hold_reply_ttl: float = 2.0  # how long heartbeat/release replies are watched
    shutdown_grace: float = 2.0
    # Command admission (admission.py):
    # A tap or hold start still unsent after this is refused as expired. A maximum, not a delay:
    # with free capacity a command goes out at once.
    command_max_age: float = 0.25
    activity_max_age: float = 3.0  # the same for an activity start
    transition_timeout: float = 60.0  # an accepted activity start not confirmed by then is "unconfirmed"
    transition_settle: float = 3.0  # a stable, different activity this long after the ACK ends the switch
    hub_write_timeout: float = 2.0  # one frame write to the hub; longer means the connection is broken
    # Activity icons (images.py):
    image_timeout: float = 5.0  # one image or feature check from the hub, whole response
    image_missing_retry_min: float = 30.0  # an image the hub didn't have is asked for again after this,
    image_missing_retry_max: float = 900.0  # doubling up to this (or at once when contentVersion moves)
    image_unsupported_retry: float = 600.0  # a hub without the image API is checked again after this
    image_error_retry_min: float = 5.0  # an unreachable hub or refused sign-in: first wait,
    image_error_retry_max: float = 120.0  # doubling up to this
    # Home Assistant live state (ha_state.py), read only while a browser is connected:
    ha_state_interval: float = 3.0  # one read of the hub's /api/ha-state; the hub web app's own pace
    ha_state_timeout: float = 5.0  # one read, whole response
    ha_state_unsupported_retry: float = 600.0  # a hub without /api/ha-state is asked again after this
    ha_state_error_retry_min: float = 5.0  # an unreachable hub or refused sign-in: first wait,
    ha_state_error_retry_max: float = 120.0  # doubling up to this


@dataclass(frozen=True, slots=True)
class Limits:
    """Caps. The control rates are a pace a person reaches, not a measured hub limit (ARCHITECTURE.md)."""

    max_pending_requests: int = 64  # normal hub requests awaiting a reply
    priority_pending_reserve: int = 8  # extra room only releases and heartbeats may use
    max_client_inflight: int = 4  # control commands of one browser, queued or awaiting the hub
    max_queued_commands: int = 4  # control commands waiting to be sent, all browsers
    max_open_commands: int = 2  # taps sent and awaiting the hub's reply, all browsers
    control_rate_per_second: float = 8.0  # per browser
    control_rate_burst: int = 8
    global_control_rate_per_second: float = 12.0  # all browsers together
    global_control_rate_burst: int = 16
    renew_rate_per_second: float = 20.0  # hold.renew per browser (5/s needed)
    renew_rate_burst: int = 10
    max_open_heartbeats: int = 2  # unanswered hold heartbeats before the next is skipped
    client_queue_size: int = 64
    max_clients: int = 32
    browser_message_max_bytes: int = 16 * 1024
    hub_message_max_bytes: int = 2 * 1024 * 1024
    config_max_bytes: int = 32 * 1024 * 1024
    client_rate_per_second: float = 40.0
    client_rate_burst: int = 40
    recent_hold_ids: int = 64
    # Activity icons (images.py): the hub's own limits are 512 KB and 512x512 (docs/API.md "Remote images").
    image_max_bytes: int = 512 * 1024
    image_max_side: int = 512
    image_cache_entries: int = 64
    image_cache_bytes: int = 4 * 1024 * 1024
    image_downloads: int = 1  # images fetched from the hub at the same time
    image_missing_entries: int = 256  # remembered missing images
    # Home Assistant live state: the hub keeps at most 64 states and a 64 KiB push (docs/API.md).
    ha_state_max_bytes: int = 96 * 1024
    ha_state_max_states: int = 64


@dataclass(frozen=True, slots=True, repr=False)
class Settings:
    hub_host: str
    hub_http_port: int = 8080
    hub_hbus_port: int = 8088
    hub_id: str | None = None
    hub_http_user: str | None = None
    hub_http_password: str | None = None
    public_origins: tuple[str, ...] = ()
    allowed_hosts: tuple[str, ...] = ()
    listen_host: str = "127.0.0.1"
    listen_port: int = 8090
    family_order: tuple[str, ...] = KNOWN_FAMILIES
    hbus_origin: str = DEFAULT_HBUS_ORIGIN
    log_level: str = "info"
    # The browser UI (webui.py): "auto" serves it when its sources are found,
    # "off" never serves it. web_ui_dir is a directory staged with
    # `python -m melodious_gateway.webui stage`; None builds the assets from
    # the repository's own files.
    web_ui: str = "auto"
    web_ui_dir: Path | None = None
    timing: Timing = field(default_factory=Timing)
    limits: Limits = field(default_factory=Limits)

    def __repr__(self) -> str:
        return (
            f"Settings(hub={self.hub_host!r}, http_port={self.hub_http_port}, "
            f"hbus_port={self.hub_hbus_port}, hub_id={'set' if self.hub_id else 'discover'}, "
            f"hub_auth={'set' if self.hub_http_user else 'none'}, "
            f"public_origins={list(self.public_origins)!r}, listen={self.listen_host}:{self.listen_port})"
        )

    __str__ = __repr__

    @property
    def url_host(self) -> str:
        return f"[{self.hub_host}]" if ":" in self.hub_host else self.hub_host

    @property
    def hub_http_base(self) -> str:
        return f"http://{self.url_host}:{self.hub_http_port}"

    @property
    def hub_hbus_http_base(self) -> str:
        return f"http://{self.url_host}:{self.hub_hbus_port}"

    def hbus_ws_url(self, hub_id: str) -> str:
        return f"ws://{self.url_host}:{self.hub_hbus_port}/?domain=svcs.myharmony.com&hubId={hub_id}"

    @property
    def basic_auth(self) -> tuple[str, str] | None:
        if self.hub_http_user is None or self.hub_http_password is None:
            return None
        return (self.hub_http_user, self.hub_http_password)

    def with_overrides(self, **changes) -> "Settings":
        return replace(self, **changes)

    @classmethod
    def from_env(cls, env: Mapping[str, str]) -> "Settings":
        def text(name: str) -> str | None:
            value = env.get(name)
            if value is None:
                return None
            value = value.strip()
            return value or None

        host = text("HUB_HOST")
        if host is None:
            raise ConfigError("HUB_HOST is required: the Harmony Hub's IP address or hostname")
        host = normalize_hub_host(host)

        hub_id = text("HUB_ID")
        if hub_id is not None and not _HUB_ID_RE.fullmatch(hub_id):
            raise ConfigError("HUB_ID must be the numeric Hub ID (digits only)")

        user = text("HUB_HTTP_USER")
        password = env.get("HUB_HTTP_PASSWORD")
        password_file = text("HUB_HTTP_PASSWORD_FILE")
        if password and password_file:
            raise ConfigError("set HUB_HTTP_PASSWORD or HUB_HTTP_PASSWORD_FILE, not both")
        if password_file:
            path = Path(password_file)
            try:
                password = path.read_text(encoding="utf-8").rstrip("\r\n")
            except OSError as error:
                raise ConfigError(f"HUB_HTTP_PASSWORD_FILE cannot be read ({error.__class__.__name__})") from None
        if password == "":
            password = None
        if (user is None) != (password is None):
            raise ConfigError("HUB_HTTP_USER and a hub password must be set together")
        if user is not None and ":" in user:
            raise ConfigError("HUB_HTTP_USER must not contain ':'")

        origins = tuple(
            normalize_public_origin(item, "PUBLIC_ORIGIN") for item in _split_list(text("PUBLIC_ORIGIN"))
        )
        allowed_hosts = tuple(
            _normalize_allowed_host(item) for item in _split_list(text("ALLOWED_HOSTS"))
        )

        families = _split_list(text("REMOTE_FAMILY_ORDER"))
        if families:
            unknown = [f for f in families if f not in KNOWN_FAMILIES]
            if unknown or len(set(families)) != len(families):
                raise ConfigError(
                    "REMOTE_FAMILY_ORDER must list distinct families from " + ", ".join(KNOWN_FAMILIES)
                )
            family_order = tuple(families)
        else:
            family_order = KNOWN_FAMILIES

        hbus_origin = text("HUB_HBUS_ORIGIN") or DEFAULT_HBUS_ORIGIN
        if normalize_origin(hbus_origin) is None:
            raise ConfigError("HUB_HBUS_ORIGIN must be an http(s) origin")

        limits = Limits(
            control_rate_per_second=_positive(text("CONTROL_RATE_PER_CLIENT"), "CONTROL_RATE_PER_CLIENT", 8.0, 100.0),
            control_rate_burst=int(_positive(text("CONTROL_BURST_PER_CLIENT"), "CONTROL_BURST_PER_CLIENT", 8, 100, whole=True)),
            global_control_rate_per_second=_positive(text("CONTROL_RATE_GLOBAL"), "CONTROL_RATE_GLOBAL", 12.0, 200.0),
            global_control_rate_burst=int(_positive(text("CONTROL_BURST_GLOBAL"), "CONTROL_BURST_GLOBAL", 16, 200, whole=True)),
            max_queued_commands=int(_positive(text("CONTROL_QUEUE_MAX"), "CONTROL_QUEUE_MAX", 4, 256, whole=True)),
            max_open_commands=int(_positive(text("CONTROL_MAX_OPEN"), "CONTROL_MAX_OPEN", 2, 16, whole=True)),
        )
        timing = Timing(
            command_max_age=_positive(text("CONTROL_MAX_AGE_MS"), "CONTROL_MAX_AGE_MS", 250, 10000, whole=True) / 1000,
        )

        web_ui = (text("WEB_UI") or "auto").lower()
        if web_ui not in {"auto", "off"}:
            raise ConfigError("WEB_UI must be auto or off")
        web_ui_dir = text("WEB_UI_DIR")

        log_level = (text("LOG_LEVEL") or "info").lower()
        if log_level not in {"critical", "error", "warning", "info", "debug"}:
            raise ConfigError("LOG_LEVEL must be one of critical, error, warning, info, debug")

        return cls(
            hub_host=host,
            hub_http_port=_port(text("HUB_HTTP_PORT"), "HUB_HTTP_PORT", 8080),
            hub_hbus_port=_port(text("HUB_HBUS_PORT"), "HUB_HBUS_PORT", 8088),
            hub_id=hub_id,
            hub_http_user=user,
            hub_http_password=password,
            public_origins=origins,
            allowed_hosts=allowed_hosts,
            listen_host=text("LISTEN_HOST") or "127.0.0.1",
            listen_port=_port(text("LISTEN_PORT"), "LISTEN_PORT", 8090),
            family_order=family_order,
            hbus_origin=hbus_origin,
            log_level=log_level,
            web_ui=web_ui,
            web_ui_dir=Path(web_ui_dir) if web_ui_dir else None,
            timing=timing,
            limits=limits,
        )


def _split_list(value: str | None) -> list[str]:
    if not value:
        return []
    return [item.strip() for item in value.split(",") if item.strip()]


def _positive(value: str | None, name: str, default: float, maximum: float, *, whole: bool = False) -> float:
    if value is None:
        return default
    try:
        number = int(value) if whole else float(value)
    except ValueError:
        raise ConfigError(f"{name} must be a {'whole ' if whole else ''}number") from None
    if not 0 < number <= maximum:
        raise ConfigError(f"{name} must be above 0 and at most {maximum:g}")
    return number


def _port(value: str | None, name: str, default: int) -> int:
    if value is None:
        return default
    if not value.isdigit():
        raise ConfigError(f"{name} must be a port number")
    port = int(value)
    if not 1 <= port <= 65535:
        raise ConfigError(f"{name} must be between 1 and 65535")
    return port


def is_ip_literal(host: str) -> bool:
    try:
        ipaddress.ip_address(host)
    except ValueError:
        return False
    return True


def normalize_hub_host(value: str) -> str:
    host = value.strip()
    if host.startswith("[") and host.endswith("]"):
        host = host[1:-1]
    if is_ip_literal(host):
        return str(ipaddress.ip_address(host))
    if "://" in host or "/" in host or "@" in host:
        raise ConfigError("HUB_HOST must be a bare IP address or hostname, without scheme, port or path")
    if host.endswith("."):
        host = host[:-1]
    if not _HOSTNAME_RE.fullmatch(host):
        raise ConfigError("HUB_HOST must be a bare IP address or hostname, without scheme, port or path")
    return host.lower()


def _normalize_allowed_host(value: str) -> str:
    host = value.strip().lower().rstrip(".")
    if host.startswith("[") and host.endswith("]"):
        host = host[1:-1]
    if is_ip_literal(host):
        return str(ipaddress.ip_address(host))
    if not _HOSTNAME_RE.fullmatch(host):
        raise ConfigError("ALLOWED_HOSTS must list bare hostnames (no scheme, port or path)")
    return host


_DEFAULT_PORTS = {"http": 80, "https": 443}


def normalize_origin(value: str | None) -> str | None:
    """scheme://host[:port], lowercased, default port dropped; None when it isn't an http(s) origin."""
    if not value:
        return None
    value = value.strip()
    try:
        parts = urlsplit(value)
        port = parts.port
    except ValueError:
        return None
    scheme = parts.scheme.lower()
    if scheme not in _DEFAULT_PORTS or not parts.hostname:
        return None
    if parts.username is not None or parts.password is not None:
        return None
    if parts.path not in ("", "/") or parts.query or parts.fragment:
        return None
    host = parts.hostname.lower().rstrip(".")
    if ":" in host:
        host = f"[{host}]"
    if port is None or port == _DEFAULT_PORTS[scheme]:
        return f"{scheme}://{host}"
    return f"{scheme}://{host}:{port}"


def normalize_public_origin(value: str, name: str) -> str:
    origin = normalize_origin(value)
    if origin is None:
        raise ConfigError(f"{name} entries must look like https://remote.example.org (scheme, host, optional port)")
    return origin
