import pytest

from melodious_gateway.config import ConfigError, Settings, normalize_origin
from melodious_gateway.security import OriginPolicy, split_host_header


def test_hub_host_is_required_and_there_is_no_default_hub():
    with pytest.raises(ConfigError, match="HUB_HOST"):
        Settings.from_env({})


def test_defaults():
    settings = Settings.from_env({"HUB_HOST": "hub.example.test"})
    assert settings.hub_http_port == 8080
    assert settings.hub_hbus_port == 8088
    assert settings.hub_id is None
    assert settings.basic_auth is None
    assert settings.public_origins == ()
    assert settings.hbus_ws_url("123") == "ws://hub.example.test:8088/?domain=svcs.myharmony.com&hubId=123"


@pytest.mark.parametrize("host", ["http://hub", "hub/x", "user@hub", "hub:8080", "-bad", "", "  "])
def test_hub_host_rejects_urls_and_junk(host):
    with pytest.raises(ConfigError):
        Settings.from_env({"HUB_HOST": host})


def test_ipv6_hub_host_is_bracketed_in_urls():
    settings = Settings.from_env({"HUB_HOST": "[fd00::12]", "HUB_HBUS_PORT": "9000"})
    assert settings.hub_host == "fd00::12"
    assert settings.hub_http_base == "http://[fd00::12]:8080"
    assert settings.hbus_ws_url("1").startswith("ws://[fd00::12]:9000/")


@pytest.mark.parametrize("name", ["HUB_HTTP_PORT", "HUB_HBUS_PORT", "LISTEN_PORT"])
@pytest.mark.parametrize("value", ["0", "70000", "abc", "-1"])
def test_ports_are_validated(name, value):
    with pytest.raises(ConfigError, match=name):
        Settings.from_env({"HUB_HOST": "hub", name: value})


def test_hub_id_must_be_numeric():
    with pytest.raises(ConfigError, match="HUB_ID"):
        Settings.from_env({"HUB_HOST": "hub", "HUB_ID": "12ab"})
    assert Settings.from_env({"HUB_HOST": "hub", "HUB_ID": "987"}).hub_id == "987"


def test_credentials_need_both_parts_and_never_show_in_repr(tmp_path):
    with pytest.raises(ConfigError):
        Settings.from_env({"HUB_HOST": "hub", "HUB_HTTP_USER": "owner"})
    with pytest.raises(ConfigError):
        Settings.from_env({"HUB_HOST": "hub", "HUB_HTTP_PASSWORD": "pw-value"})
    settings = Settings.from_env({"HUB_HOST": "hub", "HUB_HTTP_USER": "owner", "HUB_HTTP_PASSWORD": "pw-value"})
    assert settings.basic_auth == ("owner", "pw-value")
    assert "pw-value" not in repr(settings) and "pw-value" not in str(settings)
    secret = tmp_path / "pw"
    secret.write_text("from-file\n", encoding="utf-8")
    settings = Settings.from_env({"HUB_HOST": "hub", "HUB_HTTP_USER": "owner", "HUB_HTTP_PASSWORD_FILE": str(secret)})
    assert settings.basic_auth == ("owner", "from-file")
    with pytest.raises(ConfigError) as error:
        Settings.from_env({"HUB_HOST": "hub", "HUB_HTTP_USER": "o", "HUB_HTTP_PASSWORD_FILE": str(tmp_path / "missing")})
    assert "missing" not in str(error.value)


def test_public_origin_is_normalized_and_validated():
    settings = Settings.from_env({"HUB_HOST": "hub", "PUBLIC_ORIGIN": "HTTPS://Remote.Example.test:443/, http://a.test:8080"})
    assert settings.public_origins == ("https://remote.example.test", "http://a.test:8080")
    for bad in ["remote.example.test", "https://x.test/path", "ftp://x.test", "https://user@x.test", "https://x.test?q"]:
        with pytest.raises(ConfigError, match="PUBLIC_ORIGIN"):
            Settings.from_env({"HUB_HOST": "hub", "PUBLIC_ORIGIN": bad})


def test_remote_family_order():
    settings = Settings.from_env({"HUB_HOST": "hub", "REMOTE_FAMILY_ORDER": "16414,16417"})
    assert settings.family_order == ("16414", "16417")
    with pytest.raises(ConfigError):
        Settings.from_env({"HUB_HOST": "hub", "REMOTE_FAMILY_ORDER": "16414,99999"})
    with pytest.raises(ConfigError):
        Settings.from_env({"HUB_HOST": "hub", "REMOTE_FAMILY_ORDER": "16414,16414"})


def test_normalize_origin():
    assert normalize_origin("https://a.test") == "https://a.test"
    assert normalize_origin("http://A.test:80") == "http://a.test"
    assert normalize_origin("http://[FD00::1]:8090") == "http://[fd00::1]:8090"
    assert normalize_origin("null") is None
    assert normalize_origin("") is None
    assert normalize_origin(None) is None


def test_split_host_header():
    assert split_host_header("gw.local:8090") == ("gw.local", 8090)
    assert split_host_header("[fd00::1]:80") == ("fd00::1", 80)
    assert split_host_header("192.0.2.4") == ("192.0.2.4", None)
    assert split_host_header("a@b") is None
    assert split_host_header("") is None


def _policy(**env):
    return OriginPolicy(Settings.from_env({"HUB_HOST": "hub", **env}))


def test_host_policy_blocks_unknown_names():
    policy = _policy(PUBLIC_ORIGIN="https://remote.example.test", ALLOWED_HOSTS="gateway.lan")
    assert policy.host_allowed("192.0.2.4:8090")
    assert policy.host_allowed("[fd00::1]:8090")
    assert policy.host_allowed("localhost:8090")
    assert policy.host_allowed("remote.example.test")
    assert policy.host_allowed("gateway.lan:8090")
    assert not policy.host_allowed("rebind.attacker.test:8090")
    assert not policy.host_allowed(None)


def test_origin_policy():
    policy = _policy(PUBLIC_ORIGIN="https://remote.example.test")
    # Behind the proxy: the configured public origin.
    assert policy.origin_allowed("https://remote.example.test", "remote.example.test")
    # Direct access: same origin on an allowed host.
    assert policy.origin_allowed("http://192.0.2.4:8090", "192.0.2.4:8090")
    # Another site, or a port mismatch, or a missing Origin.
    assert not policy.origin_allowed("https://evil.test", "192.0.2.4:8090")
    assert not policy.origin_allowed("http://192.0.2.4:9999", "192.0.2.4:8090")
    assert not policy.origin_allowed(None, "192.0.2.4:8090")
    # DNS rebinding: same-origin, but on a name the gateway doesn't serve.
    assert not policy.origin_allowed("http://rebind.attacker.test:8090", "rebind.attacker.test:8090")
    # Forwarded headers play no part; the http variant of the public origin is not the public origin.
    assert not policy.origin_allowed("http://remote.example.test", "192.0.2.4:8090")


def test_admission_settings():
    settings = Settings.from_env({"HUB_HOST": "hub"})
    assert settings.limits.control_rate_per_second == 8.0 and settings.limits.control_rate_burst == 8
    assert settings.limits.global_control_rate_per_second == 12.0 and settings.limits.global_control_rate_burst == 16
    assert settings.limits.max_queued_commands == 4 and settings.limits.max_open_commands == 2
    assert settings.timing.command_max_age == 0.25 and settings.timing.activity_max_age == 3.0
    assert settings.limits.priority_pending_reserve == 8
    settings = Settings.from_env({
        "HUB_HOST": "hub", "CONTROL_RATE_PER_CLIENT": "4.5", "CONTROL_BURST_PER_CLIENT": "5",
        "CONTROL_RATE_GLOBAL": "9", "CONTROL_BURST_GLOBAL": "10", "CONTROL_QUEUE_MAX": "20",
        "CONTROL_MAX_OPEN": "1", "CONTROL_MAX_AGE_MS": "800",
    })
    limits = settings.limits
    assert (limits.control_rate_per_second, limits.control_rate_burst) == (4.5, 5)
    assert (limits.global_control_rate_per_second, limits.global_control_rate_burst) == (9.0, 10)
    assert (limits.max_queued_commands, limits.max_open_commands) == (20, 1)
    assert settings.timing.command_max_age == 0.8
    for name, value in [("CONTROL_RATE_PER_CLIENT", "0"), ("CONTROL_RATE_PER_CLIENT", "abc"),
                        ("CONTROL_BURST_PER_CLIENT", "2.5"), ("CONTROL_QUEUE_MAX", "100000"),
                        ("CONTROL_MAX_AGE_MS", "-5")]:
        with pytest.raises(ConfigError, match=name):
            Settings.from_env({"HUB_HOST": "hub", name: value})
