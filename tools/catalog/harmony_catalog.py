#!/usr/bin/env python3
"""Download one device's command set from Logitech's catalog, on your computer.

This runs on your Mac/PC, never on the hub. It signs in to YOUR Logitech
account once, downloads the device you name, and writes a small JSON package
you then open in the web UI (Import codes -> Logitech catalog). The hub
never sees your sign-in.

    python3 tools/catalog/harmony_catalog.py Sony STR-DG720
    python3 tools/catalog/harmony_catalog.py Sony STR-DG720 --output ~/Downloads/

Sign-in is a browser OAuth flow, like the Harmony desktop app: the helper
opens Logitech's own login page in your browser (OAuth 2.0 + PKCE; no
password ever touches this program), Logitech redirects to the app's
callback address, and you paste that address into the helper's local bridge
page (or its terminal). Tokens go to ~/.melodious/harmony_token.json
(mode 0600); later runs refresh them silently. No APK and no client
secret: the client_id below is the public identifier of Logitech's own
Harmony desktop app, read out of Logitech's publicly served desktop web
bundle; override it with MELODIOUS_CLIENT_ID if Logitech ever rotates it.

Etiquette: the catalog is queried like the official app queries it, for one
device at a time. When the device needs an IR protocol your Logitech account
doesn't already have, the helper does what the Harmony app did: it adds the
device to your account (named "Melodious temp ..."), reads the account's
protocol list, and removes the device again. Nothing else in your account is
changed. Run it only for devices you own. Last verified against the live
service 2026-10-22.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import http.cookiejar
import http.server
import json
import os
import re
import secrets
import sys
import tempfile
import threading
import urllib.error
import urllib.parse
import urllib.request
import webbrowser
from dataclasses import dataclass
from pathlib import Path

# Logitech catalog hosts, best first (#470): lb-svcs.myharmony.com no longer
# resolves to any address (its ELB is gone, probed 2026-12-12), while
# svcs.myharmony.com answers every catalog path and is the host Discovery
# itself hands out; cf-svcs.myharmony.com answers them too. Requests try
# their own host first, then the others in this order, lb-svcs last.
CATALOG_HOSTS = ("svcs.myharmony.com", "cf-svcs.myharmony.com", "lb-svcs.myharmony.com")
SERVICE_GONE_MESSAGE = "Logitech has switched off the service Melodious uses to fetch device codes"
DISCOVERY_URL = "https://cf-svcs.myharmony.com/Discovery/Discovery.svc/json/GetJsonOperations"
DISCOVERY_CLIENT_TYPE = "Redbull 1.0"
OAUTH_AUTHORIZE_URL = "https://accounts.logi.com/identity/oauth2/authorize"
OAUTH_TOKEN_URL = "https://accounts.logi.com/identity/oauth2/token"
USERINFO_URL = "https://accounts.logi.com/identity/userinfo"
CHANGECLAIMS_URL = "https://accounts.logi.com/identity/changeclaims"
# Where Logitech's app sends the reader of its Harmony terms page.
HARMONY_TOU_URL = "https://files.myharmony.com/Assets/legal/en/termsofuse.html"
OAUTH_REDIRECT_URI = "com.logitech.harmony://lidsoauth"
# Logitech's Harmony desktop app: the LIP client its publicly served web
# bundle (sl.dhg.myharmony.com/desktop/...en.desktop-app-main) selects when
# running on a myharmony host. Verified at accounts.logi.com authorize
# 2026-10-22: this id renders the login page and bogus codes reach
# "code invalid"; the bundle's other twin (the non-myharmony branch)
# answers "The specified client_id is not valid.", so this is the live one.
DEFAULT_CLIENT_ID = "9d88df5e-7edf-4288-8634-26721cbe7add"
HARMONY_SIGNIN_URL = "https://svcs.myharmony.com/CompositeSecurityServices/Security.svc/json2/signin"
SEARCH_OPERATION = "DeviceManager/SearchGlobalDevices"
GLOBAL_DEVICES_OPERATION = "DeviceManager/GetGlobalDevices"
GLOBAL_LANGUAGE_COMMANDS_OPERATION = "DeviceManager/GetGlobalLanguageCommands"
COMMANDS_OPERATION = "DeviceManager/GetCommands"
PROTOCOL_LIST_OPERATION = "UserAccountDirector/ProtocolList"
# How stock Harmony got a new device's IR protocols: its desktop app saved the
# device to the account (en.desktop-app-main.js `saveDevices`), and Logitech
# then listed the device's protocols in the account's ProtocolList, which the
# hub synced (sync.lua:431). Logitech offers no protocol read by id or by
# device, so a protocol the account lacks comes the same way: add the device,
# read the list, remove the device (`device.delete` -> DeleteDevices).
DEVICE_LIST_OPERATION = "UserAccountDirector/SimpleRestGetDeviceList"
SAVE_DEVICE_OPERATION = "UserAccountDirector/SimpleRestSaveDeviceAndFeatures"
DELETE_DEVICES_OPERATION = "DeletionManager/DeleteDevices"
# Logitech's app only adds devices for the account of the hub it is set up
# with (`r.hub.accountId`), and sends a household with no active remote to
# its "remote not found" page. GetMyHousehold lists each account's Remotes,
# so an account with none is told so instead of written to.
HOUSEHOLD_OPERATION = "AccountManager/GetMyHousehold"
# Protocols a Melodious hub adds by itself (BUILTIN_PROTOCOLS in
# codex_webui.c): never worth an account write.
BUILTIN_HUB_PROTOCOLS = frozenset({
    "Toshiba 32 Bit", "Sony 15 Bit", "Sony 20 Bit", "Cambridge 32 Bit Dual", "Saitek 11 Bit", "MemorexO1 32 Bit", "Samsung 16 and 20 Bit",
})
TEMP_DEVICE_PREFIX = "Melodious temp"
PROTOCOL_LIST_TRIES = 3
PROTOCOL_LIST_RETRY_S = 2.0
TIMEOUT = 30.0
PACKAGE_SCHEMA = "0.2.0"
DEFAULT_TOKEN_FILE = Path.home() / ".melodious" / "harmony_token.json"
BRIDGE_PORT = 8765
BRIDGE_TIMEOUT = 300.0


class CatalogError(RuntimeError):
    pass


# --------------------------------------------------------------------------
# JSON over HTTPS with a cookie jar (the session cookies must travel)
# --------------------------------------------------------------------------
class JsonClient:
    def __init__(self, timeout: float = TIMEOUT) -> None:
        self._jar = http.cookiejar.CookieJar()
        self._opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self._jar))
        self._timeout = timeout

    def __enter__(self) -> "JsonClient":
        return self

    def __exit__(self, *_: object) -> None:
        return None

    def cookies(self) -> dict[str, str]:
        return {c.name: c.value or "" for c in self._jar}

    def _send(self, url: str, build) -> tuple[int, object]:
        """One request, falling through Logitech's catalog hosts on transport
        failures only (DNS, connect, timeout). An HTTP answer is the service
        speaking and is never retried on another host. Only Logitech's own
        hosts are accepted. If no host answers, say plainly that the service
        is gone instead of asking the user to try again."""
        host = (urllib.parse.urlsplit(url).hostname or "").lower()
        if host != "accounts.logi.com" and host not in CATALOG_HOSTS:
            raise CatalogError("refusing an unexpected catalog endpoint")
        candidates = catalog_host_candidates(url)
        for candidate in candidates:
            try:
                with self._opener.open(build(candidate), timeout=self._timeout) as response:
                    return self._reply(response.status, response, candidate)
            except urllib.error.HTTPError as error:
                return self._reply(error.code, error, candidate)
            except (urllib.error.URLError, OSError):
                continue
        if len(candidates) > 1:
            raise CatalogError(SERVICE_GONE_MESSAGE)
        raise CatalogError(f"could not reach {urllib.parse.urlsplit(url).netloc}") from None

    def _reply(self, status: int, response, candidate: str) -> tuple[int, object]:
        body = response.read()
        payload = _decode(body)
        if status != 200:
            try:
                self.refusal_clues = _refusal_clues(response, candidate, body, payload)
            except Exception:  # odd metadata must not hide the refusal, or leave an older reply's clues
                self.refusal_clues = None
        return status, payload

    def get(self, url: str, *, token: str | None = None,
            headers: dict[str, str] | None = None) -> tuple[int, object]:
        def build(candidate: str) -> urllib.request.Request:
            request = urllib.request.Request(candidate, method="GET")
            request.add_header("Accept", "application/json")
            request.add_header("User-Agent", os.environ.get("MELODIOUS_USER_AGENT", "melodious-catalog/1.0"))
            if token:
                request.add_header("Authorization", "Bearer " + token)
            for name, value in (headers or {}).items():
                request.add_header(name, value)
            return request
        return self._send(url, build)

    def post(self, url: str, payload: object, *, token: str | None = None,
             headers: dict[str, str] | None = None) -> tuple[int, object]:
        body = b"" if payload is None else json.dumps(payload).encode("utf-8")

        def build(candidate: str) -> urllib.request.Request:
            request = urllib.request.Request(candidate, data=body, method="POST")
            request.add_header("Content-Type", "application/json")
            request.add_header("Accept", "application/json")
            request.add_header("User-Agent", os.environ.get("MELODIOUS_USER_AGENT", "melodious-catalog/1.0"))
            if token:
                request.add_header("Authorization", "Bearer " + token)
            for name, value in (headers or {}).items():
                request.add_header(name, value)
            return request
        return self._send(url, build)

    def post_form(self, url: str, fields: dict[str, str]) -> tuple[int, object]:
        """One form-encoded POST (the OAuth token endpoint is not JSON)."""
        data = urllib.parse.urlencode(fields).encode("utf-8")

        def build(candidate: str) -> urllib.request.Request:
            request = urllib.request.Request(candidate, data=data, method="POST")
            request.add_header("Content-Type", "application/x-www-form-urlencoded")
            request.add_header("Accept", "application/json")
            request.add_header("User-Agent", os.environ.get("MELODIOUS_USER_AGENT", "melodious-catalog/1.0"))
            return request
        return self._send(url, build)


def _decode(body: bytes) -> object:
    if not body:
        return None
    try:
        return json.loads(body.decode("utf-8", errors="replace"))
    except ValueError:
        return None


# How known Server headers start, and the only words printed about them.
SERVER_FAMILIES = ("microsoft-iis", "microsoft-httpapi", "awselb", "cloudfront", "cloudflare", "akamai", "nginx", "apache")


def _refusal_clues(response, candidate: str, body: bytes, payload: object) -> str:
    """What kind of reply this non-200 was, in fixed words that are safe to
    paste in a public issue. Clues, not a diagnosis (#738)."""
    # After a redirect urllib won't follow, an HTTPError's url is the target; its fp is the reply itself.
    url = getattr(response.fp, "url", None) or response.url
    host = urllib.parse.urlsplit(url or "").hostname
    headers = response.headers or {}
    server = (headers.get("Server") or "").lower()
    kind = ("empty" if not body.strip()
            else "json" if payload is not None or body.strip() == b"null"
            else "html" if "html" in (headers.get("Content-Type") or "").lower()
            or re.search(rb"<(!doctype\s+)?html", body[:1024], re.IGNORECASE)
            else "other")
    # The error field stock Harmony reads from these services (harmonywebservices/core/common.lua:263).
    code = payload.get("ErrorCode") if isinstance(payload, dict) else None
    return (f"host={host if host in CATALOG_HOSTS else 'other' if host else 'unknown'}, "
            f"url_changed={'unknown' if not url else 'no' if url == candidate else 'yes'}, "
            f"server={next((s for s in SERVER_FAMILIES if server.startswith(s)), 'other') if server else 'unknown'}, "
            f"body={kind}" + (f", error_code={code}" if type(code) is int and 0 <= code < 100000 else ""))


def client_id() -> str:
    """The OAuth client: MELODIOUS_CLIENT_ID, else the Harmony desktop
    app's public identifier. It is a public client (PKCE, no secret)."""
    return os.environ.get("MELODIOUS_CLIENT_ID", "").strip() or DEFAULT_CLIENT_ID


# --------------------------------------------------------------------------
# browser OAuth sign-in (authorization code + PKCE, localhost bridge)
# --------------------------------------------------------------------------
def _b64url(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def pkce_pair() -> tuple[str, str]:
    """(code_verifier, S256 code_challenge), the desktop app's shape."""
    verifier = _b64url(secrets.token_bytes(48))
    challenge = _b64url(hashlib.sha256(verifier.encode("ascii")).digest())
    return verifier, challenge


def authorize_url(cid: str, challenge: str, state: str) -> str:
    query = urllib.parse.urlencode({
        "client_id": cid,
        "response_type": "code",
        "code_challenge_method": "S256",
        "code_challenge": challenge,
        "state": state,
        "redirect_uri": OAUTH_REDIRECT_URI,
        "scope": "openid",
    })
    return f"{OAUTH_AUTHORIZE_URL}?{query}"


_EMBEDDED_CALLBACK = re.compile(
    r"com\.logitech\.harmony://lidsoauth\?[^\s'\"<>]+", re.IGNORECASE)


def parse_callback(text: str, *, expected_state: str) -> str:
    """The authorization code out of a callback address.

    Takes the full com.logitech.harmony://lidsoauth?code=...&state=...
    address (or just its query string). Text around one embedded address
    is fine too - Chrome and Edge hide the address when no Harmony app is
    installed to receive it, and the place it surfaces is the browser
    console's "Failed to launch 'com.logitech.harmony://...'" message,
    which users paste whole. Two different embedded addresses are refused.
    The state must match what this run sent: a callback from any other
    sign-in attempt is refused, not exchanged. A bare string is refused
    too: it can't be checked, and the nonce on Logitech's
    id.logi.com/launch.html page looks just like a code.
    """
    candidate = (text or "").strip()
    embedded = _EMBEDDED_CALLBACK.findall(candidate)
    if embedded:
        if len(set(embedded)) > 1:
            raise CatalogError("that paste holds more than one callback address; paste only the latest one")
        candidate = embedded[0]
    if not candidate:
        raise CatalogError("nothing was pasted; paste the callback address from your browser")
    try:
        parts = urllib.parse.urlsplit(candidate)
    except ValueError:
        raise CatalogError("that is not a valid callback address") from None
    host = (parts.hostname or parts.netloc or "").lower()
    if host.endswith("logi.com") or candidate.lower().startswith(("id.logi.com/", "accounts.logi.com/")):
        raise CatalogError(
            "that is Logitech's own page, not the callback. It hands your browser a "
            "com.logitech.harmony://lidsoauth?code=... address, which Chrome does not show "
            "in the address bar; copy the com.logitech.harmony:// callback, not the launch page")
    if "://" in candidate and (parts.scheme.lower() != "com.logitech.harmony" or
                              parts.netloc != "lidsoauth" or parts.path or parts.fragment):
        raise CatalogError("that is not the callback address: it should start with "
                           "com.logitech.harmony://lidsoauth and carry code= and state=")
    query = parts.query if ("://" in candidate or candidate.startswith("?")) else candidate
    params = urllib.parse.parse_qs(query, keep_blank_values=True)
    error = (params.get("error") or [""])[0]
    if "error" in params:
        description = (params.get("error_description") or [""])[0]
        raise CatalogError(f"Logitech refused the sign-in: {error}" + (f" ({description})" if description else ""))
    code = (params.get("code") or [""])[0]
    state = (params.get("state") or [""])[0]
    if not code:
        raise CatalogError("that is not the callback address: it should start with "
                           "com.logitech.harmony://lidsoauth and carry code= and state=")
    if (not state or not expected_state or state != expected_state or
            len(params.get("code", [])) != 1 or len(params.get("state", [])) != 1):
        raise CatalogError("that callback belongs to a different sign-in attempt; sign in again from the tab this run opened")
    return code


def oauth_exchange(client: JsonClient, cid: str, *, code: str, verifier: str) -> LipTokens:
    status, payload = client.post_form(OAUTH_TOKEN_URL, {
        "grant_type": "authorization_code",
        "client_id": cid,
        "code_verifier": verifier,
        "redirect_uri": OAUTH_REDIRECT_URI,
        "code": code,
    })
    if status != 200:
        detail = ""
        if isinstance(payload, dict):
            detail = str(payload.get("error_description") or payload.get("error") or "")
        raise CatalogError(f"Logitech rejected the code exchange: HTTP {status}" + (f" ({detail})" if detail else "")
                           + "; codes work once and expire within minutes, so run the helper again to sign in afresh")
    return LipTokens.from_mapping(payload)


def oauth_refresh(client: JsonClient, tokens: LipTokens, cid: str) -> LipTokens:
    if not tokens.refresh_token:
        raise CatalogError("there is no refresh_token; a browser sign-in is needed")
    status, payload = client.post_form(OAUTH_TOKEN_URL, {
        "grant_type": "refresh_token",
        "client_id": cid,
        "refresh_token": tokens.refresh_token,
    })
    if status != 200:
        raise CatalogError(_rejected("Logitech rejected the renewal", status))
    return LipTokens.from_mapping(payload)


_BRIDGE_PAGE = """<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<title>Melodious catalog sign-in</title>
<meta name="viewport" content="width=device-width, initial-scale=1">
<style>body{font:16px/1.5 system-ui,sans-serif;max-width:34rem;margin:3rem auto;padding:0 1rem}
input,button{font:inherit;padding:.6rem;border-radius:.5rem}input{width:100%;box-sizing:border-box}
button{margin-top:.6rem;cursor:pointer}.hint{color:#666;font-size:.9rem}</style></head>
<body><h1>One more step</h1>
<p>After you sign in, your browser tries to open the Harmony app and lands
on an address starting with <code>com.logitech.harmony://lidsoauth</code>.
Copy that whole address from the address bar and paste it here.</p>
<p><strong>Stuck on Logitech's "Launch Application" page, where the button
does nothing?</strong> That page hands the address to an app Chrome and
Edge don't have, so nothing opens and the address never shows. Get it from
the browser console instead: on that page press F12 (Ctrl-Shift-J), open
the Console tab, click "Launch Application" once more, and copy the whole
red "Failed to launch 'com.logitech.harmony://lidsoauth?...'" message -
paste that whole message here.</p>
<form method="post" action="/callback">
<input name="callback" autocomplete="off" spellcheck="false"
 placeholder="com.logitech.harmony://lidsoauth?code=...&amp;state=...">
<button type="submit">Finish sign-in</button>
</form>
<p class="hint">This page is served by the helper on your own computer
(127.0.0.1 only). Your password is typed only on Logitech's page, never here.</p>
</body></html>
"""


def browser_signin(client: JsonClient, cid: str, *, opener=None, input_fn=None) -> LipTokens:
    """Sign in through the browser and return fresh tokens.

    Opens the authorize page, then waits for the callback address: pasted
    into the localhost bridge page, or into the terminal as a fallback.
    The pasted address is the only thing that travels back — the password
    is typed on Logitech's page and never reaches this program.
    """
    verifier, challenge = pkce_pair()
    state = secrets.token_urlsafe(24)
    url = authorize_url(cid, challenge, state)
    open_page = opener if opener is not None else webbrowser.open
    received: dict[str, str] = {}
    done = threading.Event()

    class BridgeHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):  # keep the terminal readable
            pass

        def _send(self, status: int, body: str) -> None:
            data = body.encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):  # noqa: N802 - http.server's name
            self._send(200, _BRIDGE_PAGE)

        def do_POST(self):  # noqa: N802 - http.server's name
            length = int(self.headers.get("Content-Length") or 0)
            fields = urllib.parse.parse_qs(self.rfile.read(length).decode("utf-8", "replace"))
            received["callback"] = (fields.get("callback") or [""])[0]
            self._send(200, "<!doctype html><title>Signed in</title>"
                            "<p>Sign-in received. You can close this tab and return to the terminal.</p>")
            done.set()

    server = None
    try:
        server = http.server.ThreadingHTTPServer(("127.0.0.1", BRIDGE_PORT), BridgeHandler)
    except OSError:
        server = None  # port busy or sandboxed: the terminal paste still works
    if server is not None:
        threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        print("Opening Logitech's sign-in page in your browser...")
        print(f"If it does not open, visit:\n  {url}")
        try:
            open_page(url)
        except Exception:
            pass
        if server is not None:
            print(f"After signing in, paste the callback address at http://127.0.0.1:{BRIDGE_PORT}/ "
                  "(it starts with com.logitech.harmony://lidsoauth).")
        print("If Logitech's page shows \"Launch Application\" and clicking does nothing:")
        print("on that page open the browser console (F12, then Console), click the button")
        print("again, and paste the whole red \"Failed to launch 'com.logitech.harmony://...'\" message.")
        print("Or paste that address here and press Enter (Ctrl-C to cancel):")
        callback = ""
        if server is not None:
            # Race the bridge paste against a terminal paste.
            pasted: dict[str, str] = {}

            def read_terminal() -> None:
                try:
                    pasted["text"] = (input_fn or input)()
                except (EOFError, KeyboardInterrupt):
                    pasted["text"] = ""
                done.set()

            threading.Thread(target=read_terminal, daemon=True).start()
            if not done.wait(BRIDGE_TIMEOUT):
                raise CatalogError("timed out waiting for the sign-in callback; run it again when ready")
            callback = received.get("callback") or pasted.get("text", "")
        else:
            try:
                callback = (input_fn or input)()
            except (EOFError, KeyboardInterrupt):
                callback = ""
        if not callback.strip():
            raise CatalogError("sign-in was cancelled before a callback arrived")
        code = parse_callback(callback, expected_state=state)
        return oauth_exchange(client, cid, code=code, verifier=verifier)
    finally:
        if server is not None:
            server.shutdown()
            server.server_close()


# --------------------------------------------------------------------------
# tokens on disk (0600, atomic)
# --------------------------------------------------------------------------
@dataclass(frozen=True)
class LipTokens:
    access_token: str
    id_token: str
    refresh_token: str | None = None

    @classmethod
    def from_mapping(cls, value: object) -> "LipTokens":
        if not isinstance(value, dict):
            raise CatalogError("the sign-in answer was not a JSON object")
        access, identity, refresh = value.get("access_token"), value.get("id_token"), value.get("refresh_token")
        if not isinstance(access, str) or not isinstance(identity, str):
            raise CatalogError("access_token or id_token is missing from the sign-in answer")
        return cls(access, identity, refresh if isinstance(refresh, str) else None)

    def to_dict(self) -> dict[str, str]:
        result = {"access_token": self.access_token, "id_token": self.id_token}
        if self.refresh_token:
            result["refresh_token"] = self.refresh_token
        return result


def save_tokens(tokens: LipTokens, token_file: Path) -> None:
    token_file.parent.mkdir(parents=True, exist_ok=True)
    handle, tmp_name = tempfile.mkstemp(dir=token_file.parent, prefix="." + token_file.name + ".", suffix=".tmp")
    tmp = Path(tmp_name)
    try:
        if os.name == "posix":
            os.fchmod(handle, 0o600)
        with os.fdopen(handle, "w", encoding="utf-8") as stream:
            json.dump(tokens.to_dict(), stream, ensure_ascii=False, indent=2, sort_keys=True)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(tmp, token_file)
        if os.name == "posix":
            token_file.chmod(0o600)
    except BaseException:
        tmp.unlink(missing_ok=True)
        raise


def load_tokens(token_file: Path) -> LipTokens | None:
    try:
        return LipTokens.from_mapping(json.loads(token_file.read_text(encoding="utf-8")))
    except (OSError, ValueError, CatalogError):
        return None


# --------------------------------------------------------------------------
# session: saved tokens, silent refresh, browser sign-in as last resort
# --------------------------------------------------------------------------
def _rejected(what: str, status: int) -> str:
    hint = " -- the saved sign-in may have expired; the browser sign-in will run next" if status in (401, 403) else ""
    return f"{what}: HTTP {status}{hint}"


# After the browser sign-in already ran: refuse to promise it will run
# next. Say it is on Logitech's side or the account's instead.
def _refused_after_browser(status: int) -> str:
    return ("Logitech refused the sign-in; this is on Logitech's side or your account. "
            f"Check you can sign in at https://www.logitech.com/my-account, then try again later (HTTP {status})")


TOU_REFUSAL_MESSAGE = ("Logitech's Harmony terms need accepting before device codes can be downloaded. "
                       "You can accept them here or in Logitech's Harmony app.")


@dataclass(frozen=True)
class HarmonySession:
    account_id: str
    tokens: LipTokens


def harmony_signin(client: JsonClient, tokens: LipTokens, *, after_browser_signin: bool = False) -> HarmonySession:
    body: dict[str, str] = {"access_token": tokens.access_token}
    if tokens.id_token:
        body["id_token"] = tokens.id_token
    status, payload = client.post(HARMONY_SIGNIN_URL, body, token=tokens.access_token)
    if status != 200:
        if after_browser_signin:
            clues = (getattr(client, "refusal_clues", None)
                     or "host=unknown, url_changed=unknown, server=unknown, body=unknown")
            print(f"harmony_catalog: final sign-in reply: HTTP {status}, {clues}", file=sys.stderr)
        raise CatalogError(_refused_after_browser(status) if after_browser_signin
                           else _rejected("Harmony rejected the bootstrap", status))
    if not isinstance(payload, dict):
        raise CatalogError("Harmony's signin did not return an object")
    account_id = payload.get("AccountId")
    if not isinstance(account_id, str):
        raise CatalogError("Harmony's signin did not return an AccountId")
    if payload.get("IsLockedOut") is True:
        raise CatalogError("the Harmony account is locked")
    return HarmonySession(account_id=account_id, tokens=tokens)


def terminal_tou_confirm(tou_url: str, *, stdin=None, ask=input) -> bool:
    """Ask in the terminal to accept Logitech's Harmony terms: print the
    terms link and read a yes/no. Anything but an interactive yes is a no."""
    stdin = stdin or sys.stdin
    if not stdin.isatty():
        return False
    print("Logitech's Harmony Terms of Use and Privacy Policy need accepting before device codes can be downloaded.")
    print(f"Read the terms at {tou_url}")
    answer = ask("Accept Logitech's Harmony Terms of Use and Privacy Policy? [y/N] ")
    return answer.strip().lower() in ("y", "yes")


def ensure_tou_accepted(client: JsonClient, tokens: LipTokens, cid: str, *, confirm_tou=None) -> LipTokens:
    """Mirror Logitech's app after the token exchange: read
    harmony_tou_accepted from identity/userinfo; if it is not accepted, ask,
    post the acceptance to identity/changeclaims, then sign in with the
    access token only. A failed userinfo call falls back to the tokens as
    exchanged, exactly as before this check."""
    try:
        status, payload = client.get(f"{USERINFO_URL}?client_id={urllib.parse.quote(cid, safe='')}",
                                     token=tokens.access_token)
    except Exception:
        print("harmony_catalog: terms check: userinfo failed, harmony_tou_accepted=absent", file=sys.stderr)
        return tokens
    if status != 200 or not isinstance(payload, dict) or "harmony_tou_accepted" not in payload:
        print(f"harmony_catalog: terms check: userinfo HTTP {status}, harmony_tou_accepted=absent", file=sys.stderr)
        return tokens
    print(f"harmony_catalog: terms check: userinfo HTTP {status}, "
          f"harmony_tou_accepted={'true' if payload['harmony_tou_accepted'] is True else 'false'}", file=sys.stderr)
    if payload["harmony_tou_accepted"] is True:
        return tokens
    if confirm_tou is None or not confirm_tou(HARMONY_TOU_URL):
        raise CatalogError(TOU_REFUSAL_MESSAGE)
    status, _payload = client.post(CHANGECLAIMS_URL, {
        "harmony_data_consent": False,
        "harmony_optin_accepted": False,
        "harmony_tou_accepted": True,
        "client_id": cid,
    }, token=tokens.access_token)
    if status != 200:
        raise CatalogError(f"Logitech did not accept the Harmony terms; try again later (HTTP {status})")
    return LipTokens(tokens.access_token, "", tokens.refresh_token)


def ensure_session(client: JsonClient, token_file: Path, cid: str, *, signin=None, confirm_tou=None) -> HarmonySession:
    """A signed-in Harmony session: saved tokens first, then a silent
    refresh, and only then the browser sign-in and the Harmony terms
    check (injectable for tests, so it never prompts on its own)."""
    tokens = load_tokens(token_file)
    if tokens is not None:
        try:
            return harmony_signin(client, tokens)
        except CatalogError:
            pass
        try:
            tokens = oauth_refresh(client, tokens, cid)
            save_tokens(tokens, token_file)
            return harmony_signin(client, tokens)
        except CatalogError:
            pass
    fresh = (signin or (lambda: browser_signin(client, cid)))()
    save_tokens(fresh, token_file)
    signin_tokens = ensure_tou_accepted(client, fresh, cid,
                                        confirm_tou=terminal_tou_confirm if confirm_tou is None else confirm_tou)
    return harmony_signin(client, signin_tokens, after_browser_signin=True)


# --------------------------------------------------------------------------
# catalog calls (one device; account writes only to fetch a missing protocol)
# --------------------------------------------------------------------------
def _swap_host(address: str, hosts: set[str], new_host: str) -> str:
    parts = urllib.parse.urlsplit(address)
    if parts.hostname not in hosts:
        return address
    netloc = new_host + (f":{parts.port}" if parts.port else "")
    return urllib.parse.urlunsplit((parts.scheme, netloc, parts.path, parts.query, parts.fragment))


def _with_host(address: str, host: str) -> str:
    parts = urllib.parse.urlsplit(address)
    netloc = host + (f":{parts.port}" if parts.port else "")
    return urllib.parse.urlunsplit((parts.scheme, netloc, parts.path, parts.query, parts.fragment))


def catalog_host_candidates(address: str) -> list[str]:
    """The same address on each catalog host: its own host first, then the rest."""
    host = (urllib.parse.urlsplit(address).hostname or "").lower()
    if host not in CATALOG_HOSTS:
        return [address]
    return [_with_host(address, h) for h in (host, *[h for h in CATALOG_HOSTS if h != host])]


def preferred_catalog_address(address: str) -> str:
    """Addresses Discovery hands out are used as given (svcs today); only the
    retired lb-svcs host is moved, to svcs (#470). The fallback order for a
    dead host is CATALOG_HOSTS, applied by catalog_host_candidates at send."""
    return _swap_host(address, {"lb-svcs.myharmony.com"}, "svcs.myharmony.com")


def load_balancer_address(address: str) -> str:
    """Legacy name for preferred_catalog_address, kept for existing callers."""
    return preferred_catalog_address(address)


@dataclass(frozen=True)
class Operation:
    identifier: str
    address: str
    name: str

    def endpoint(self, *, json2: bool = False) -> str:
        address = self.address
        if json2:
            address = address.replace("/json/", "/json2/")
        return address + self.name


def parse_operations(payload: object) -> dict[str, Operation]:
    if not isinstance(payload, dict) or not isinstance(payload.get("GetJsonOperationsResult"), list):
        raise CatalogError("discovery did not return an operation table")
    operations: dict[str, Operation] = {}
    for item in payload["GetJsonOperationsResult"]:
        if not isinstance(item, dict):
            continue
        identifier, address, name = item.get("Identifier"), item.get("Address"), item.get("Name")
        if isinstance(identifier, str) and identifier and isinstance(address, str) and address and isinstance(name, str) and name:
            operations[identifier] = Operation(identifier, address, name)
    if not operations:
        raise CatalogError("discovery carried no usable operation")
    return operations


class GlobalCatalogClient:
    def __init__(self, client: JsonClient, session: HarmonySession) -> None:
        self._client = client
        self._session = session
        self._operations: dict[str, Operation] | None = None

    @property
    def _bearer(self) -> str:
        return self._session.tokens.access_token

    def signin(self) -> HarmonySession:
        self._session = harmony_signin(self._client, self._session.tokens)
        return self._session

    def operations(self) -> dict[str, Operation]:
        if self._operations is None:
            status, payload = self._client.post(
                DISCOVERY_URL, {"clientTypeId": DISCOVERY_CLIENT_TYPE}, token=self._bearer,
                headers={"Content-Type": "application/json; charset=utf-8", "x-logitech-api-version": "1"})
            if status != 200:
                raise CatalogError(f"discovery failed with HTTP {status}")
            self._operations = parse_operations(payload)
        return dict(self._operations)

    def _post(self, identifier: str, data: object, *, json2: bool = False,
              fallback_name: str | None = None) -> object:
        table = self.operations()
        operation = table.get(identifier)
        if operation is None and fallback_name:
            sibling = table.get(COMMANDS_OPERATION)
            if sibling is not None:
                operation = Operation(identifier, sibling.address, fallback_name)
        if operation is None:
            raise CatalogError(f"unknown catalog operation: {identifier}")
        endpoint = preferred_catalog_address(operation.endpoint(json2=json2))
        status, payload = self._client.post(endpoint, data, token=self._bearer)
        message = payload.get("Message") if isinstance(payload, dict) else None
        if status == 400 and isinstance(message, str) and "Access is denied" in message:
            raise CatalogError("Logitech refused the catalog session; sign in again")
        if status != 200:
            raise CatalogError(f"{identifier} failed with HTTP {status}" + (f": {message}" if message else ""))
        if payload is None:
            raise CatalogError(f"{identifier} returned HTTP 200 without JSON")
        if isinstance(payload, dict):
            result_key = operation.name + "Result"
            if result_key in payload:
                return payload[result_key]
            if "Data" in payload:
                return payload["Data"]
        return payload

    def search(self, manufacturer: str, model: str, *, max_results: int = 50) -> object:
        if not manufacturer.strip() or not model.strip():
            raise CatalogError("the catalog searches by manufacturer AND model; both are needed (part of the model is enough)")
        return self._post(SEARCH_OPERATION, {
            "manufacturer": manufacturer, "modelNumber": model,
            "deviceType": 0, "searchType": 2, "maxResults": max_results,
        }, json2=True)

    def global_devices(self, device_ids: list) -> object:
        return self._post(GLOBAL_DEVICES_OPERATION, [i for i in device_ids if i is not None], json2=True)

    def global_language_commands(self, version_id) -> object:
        if version_id is None:
            raise CatalogError("the global language version id is missing")
        return self._post(GLOBAL_LANGUAGE_COMMANDS_OPERATION,
                          {"globalLanguageVersionId": {"Value": version_id}},
                          fallback_name="GetGlobalLanguageCommands")

    def _account_id(self) -> str:
        account_id = (self._session.account_id or "").strip()
        if not account_id or not re.fullmatch(r"[A-Za-z0-9._-]+", account_id):
            raise CatalogError("the Harmony session carries an invalid AccountId")
        return account_id

    def _account_call(self, identifier: str, *, body: object = None, json2: bool = True) -> object:
        """One call to an account-scoped operation: GET without a body, POST with one."""
        operation = self.operations().get(identifier)
        if operation is None:
            raise CatalogError(f"Logitech's service list has no {identifier} for this sign-in")
        endpoint = preferred_catalog_address(
            re.sub(r"\{accountId\}|%7BaccountId%7D", urllib.parse.quote(self._account_id(), safe=""),
                   operation.endpoint(json2=json2), flags=re.IGNORECASE))
        headers = {"x-logitech-api-version": "1"}
        if body is None:
            status, payload = self._client.get(endpoint, token=self._bearer, headers=headers)
        else:
            status, payload = self._client.post(endpoint, body, token=self._bearer, headers=headers)
        message = payload.get("Message") if isinstance(payload, dict) else None
        if status == 400 and isinstance(message, str) and "Access is denied" in message:
            raise CatalogError("Logitech refused the catalog session; sign in again")
        if status != 200:
            raise CatalogError(f"{identifier} failed with HTTP {status}" + (f": {message}" if message else ""))
        return payload

    def protocol_list(self) -> list[dict]:
        """Fetch the account's ProtocolList from Logitech's sync service
        (UserAccountDirector/ProtocolList, matching stock sync.lua:431-461).
        Returns [] when the operation is absent from discovery."""
        if PROTOCOL_LIST_OPERATION not in self.operations():
            return []
        return extract_protocol_list(self._account_call(PROTOCOL_LIST_OPERATION))

    def account_devices(self) -> list[dict]:
        """The devices on the account (stock `getDeviceList`)."""
        return extract_account_devices(self._account_call(DEVICE_LIST_OPERATION))

    def save_device(self, device: dict) -> object:
        """Add one device to the account, as stock `device.add` does."""
        return self._account_call(SAVE_DEVICE_OPERATION, body={
            "deviceList": [{"Device": device, "DeviceFeatures": None}],
            "accountId": self._account_id(),
        })

    def household(self) -> object:
        """The signed-in household (stock `getMyHousehold`: a POST with no body)."""
        return self._post(HOUSEHOLD_OPERATION, None, json2=True)

    def delete_devices(self, device_ids: list[int]) -> object:
        """Remove devices from the account, as stock `device.delete` does."""
        return self._post(DELETE_DEVICES_OPERATION, {
            "accountId": {"Value": self._account_id()},
            "deviceIds": [{"Value": int(i)} for i in device_ids],
        })


def extract_protocol_list(payload: object) -> list[dict]:
    """Extract the Protocols[] list from a UserAccountDirector/ProtocolList response."""
    if isinstance(payload, list):
        return [item for item in payload if isinstance(item, dict)]
    if not isinstance(payload, dict):
        return []
    for container_key in ("ProtocolListResult", "Data"):
        inner = payload.get(container_key)
        if isinstance(inner, dict) and isinstance(inner.get("Protocols"), list):
            return [item for item in inner["Protocols"] if isinstance(item, dict)]
        if isinstance(inner, list):
            return [item for item in inner if isinstance(item, dict)]
    protocols = payload.get("Protocols")
    if isinstance(protocols, list):
        return [item for item in protocols if isinstance(item, dict)]
    return []


def extract_account_devices(payload: object) -> list[dict]:
    """The Device objects in a DevicesWithFeatures answer (device list or save)."""
    if isinstance(payload, dict):
        for key in ("SimpleRestGetDeviceListResult", "SimpleRestSaveDeviceAndFeaturesResult", "Data"):
            if isinstance(payload.get(key), dict):
                payload = payload[key]
                break
    entries = payload.get("DevicesWithFeatures") if isinstance(payload, dict) else None
    if not isinstance(entries, list):
        raise CatalogError("Logitech's device list answer carried no DevicesWithFeatures")
    return [e["Device"] for e in entries if isinstance(e, dict) and isinstance(e.get("Device"), dict)]


def account_has_hub(household: object, account_id: str) -> bool | None:
    """Whether the signed-in account has a Harmony hub or remote registered,
    from a GetMyHousehold answer (Accounts[].Remotes[], as stock reads it);
    None when the answer doesn't say."""
    if isinstance(household, dict) and not isinstance(household.get("Accounts"), list):
        household = household.get("Household") or household.get("Data")
    accounts = household.get("Accounts") if isinstance(household, dict) else None
    if not isinstance(accounts, list):
        return None
    for account in accounts:
        if not isinstance(account, dict) or str(account.get("Id-", account.get("Id"))) != str(account_id):
            continue
        if account.get("IsRemoved") is True:
            return False
        remotes = account.get("Remotes")
        return isinstance(remotes, list) and any(isinstance(r, dict) and r.get("IsActiveRemote", True) is not False
                                                 for r in remotes)
    return False


def _device_id(device: dict) -> int | None:
    value = device.get("Id-")
    return value if isinstance(value, int) and not isinstance(value, bool) else None


# DeviceCapability -> TransportType bits, from the stock bundle's enums
# (BluetoothHid 17 -> 32, BluetoothAvrcp 20 -> 8, Infrared 30 -> 1).
_CAPABILITY_TRANSPORT = {17: 32, 20: 8, 30: 1}


def temp_device(match: dict, global_device: dict) -> dict:
    """The Device object stock `getBackendDeviceModel` builds for a catalog
    match (no auto-detected IP device, a hub remote), named so it is
    recognisable if it ever had to be removed by hand."""
    manufacturer = global_device.get("Manufacturer") or match.get("Manufacturer") or global_device.get("PrimaryManufacturerAlias") or ""
    model = global_device.get("Model") or match.get("DeviceModel") or global_device.get("PrimaryModelAlias") or ""
    capabilities = global_device.get("DeviceCapabilitiesWithPriority")
    if not isinstance(capabilities, list):
        capabilities = match.get("PrioritizedDeviceCapabilityList") if isinstance(match.get("PrioritizedDeviceCapabilityList"), list) else []
    transport = 0
    for item in capabilities:
        if isinstance(item, dict):
            transport |= _CAPABILITY_TRANSPORT.get(item.get("DeviceCapability"), 0)
    transport = transport or 1
    global_id = match.get("Id-", global_device.get("Id"))
    return {
        "IsScartCableSupported": False,
        "GlobalLanguageVersionId-": match.get("GlobalLanguageVersionId-", global_device.get("DefaultGlobalLanguageVersionId")),
        "GlobalDeviceSearchType": match.get("GlobalDeviceSearchType", 2),
        "ParentDevice-": global_id,
        "ActivityIds": None,
        "AutoDetectedDevice": None,
        "BTAddress": None,
        "Characterization": -1,
        "ControlPort": 1 if transport & 1 else None,
        "DeviceCapabilitiesWithPriority": capabilities,
        "DeviceClassification": 0,
        "DeviceOrder": 0,
        "DeviceSearchType": 2,
        "DeviceType": match.get("DeviceType", global_device.get("DeviceType")),
        "DongleIndex": 0,
        "DongleRFID": 0,
        "EncodedEdid": None,
        "GlobalDeviceVersionId-": global_id,
        "IsKeyboardAssociated": False,
        "IsMultiCode": bool(match.get("IsMultiCode", global_device.get("IsMultiCode", False))),
        "Manufacturer": manufacturer,
        "Model": model,
        "Name": f"{TEMP_DEVICE_PREFIX} {manufacturer} {model}".strip(),
        "ParentDeviceManufacturer": manufacturer,
        "ParentDeviceModel": model,
        "PictureId": None,
        "PrivateAddType": 0,
        "RegionalCharset": None,
        "SetupState": 1,
        "State": 1,
        "SuggestedDisplay": "DEFAULT",
        "Transport": transport,
    }


def is_valid_protocol_record(record: object) -> bool:
    """True when `record` looks like a usable Harmony IrProtocol definition."""
    if not isinstance(record, dict):
        return False
    if record.get("__type") != "IrProtocol":
        return False
    pid = record.get("Id-")
    if not isinstance(pid, int) or isinstance(pid, bool) or pid <= 0 or pid > 999999:
        return False
    name = record.get("Name")
    if not isinstance(name, str) or not name or len(name) > 127:
        return False
    if any(ch in name for ch in (":", "\"", "\\")) or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in name):
        return False
    freq = record.get("CarrierFrequency")
    if not isinstance(freq, (int, float)) or isinstance(freq, bool) or not (10000 <= freq <= 500000):
        return False
    if not isinstance(record.get("KeyCode"), dict):
        return False
    ir_segments = record.get("IRSegments")
    code_segments = record.get("CodeSegments")
    if not isinstance(ir_segments, list):
        return False
    if code_segments is not None and not isinstance(code_segments, list):
        return False
    has_ir = any(isinstance(s, dict) for s in ir_segments)
    has_code = isinstance(code_segments, list) and any(isinstance(s, dict) for s in code_segments)
    return has_ir or has_code


def needed_protocol_refs(commands: object) -> tuple[set[int], set[str]]:
    """Protocol IDs and G:<name>: protocol names referenced by a command list."""
    ids: set[int] = set()
    names: set[str] = set()
    if not isinstance(commands, list):
        return ids, names
    for cmd in commands:
        if not isinstance(cmd, dict):
            continue
        keycode = cmd.get("KeyCode")
        if isinstance(keycode, str) and keycode.startswith("G:"):
            parts = keycode[2:].split(":", 1)
            if parts and parts[0]:
                names.add(parts[0])
            pid = cmd.get("ProtocolId")
            if isinstance(pid, int) and not isinstance(pid, bool) and pid > 0:
                ids.add(pid)
    return ids, names


def select_needed_protocols(protocol_list: object, commands: object) -> list[dict]:
    """Filter a ProtocolList down to valid IrProtocol records needed by `commands`."""
    need_ids, need_names = needed_protocol_refs(commands)
    if not need_ids and not need_names:
        return []
    entries = extract_protocol_list(protocol_list) if not isinstance(protocol_list, list) else [
        item for item in protocol_list if isinstance(item, dict)
    ]
    selected: list[dict] = []
    seen_ids: set[int] = set()
    seen_names: set[str] = set()
    for proto in entries:
        if not is_valid_protocol_record(proto):
            continue
        pid = proto["Id-"]
        name = proto["Name"]
        if pid not in need_ids and name not in need_names:
            continue
        if pid in seen_ids or name in seen_names:
            continue
        seen_ids.add(pid)
        seen_names.add(name)
        selected.append(proto)
    return selected


# --------------------------------------------------------------------------
# the offline package (what the web UI opens)
# --------------------------------------------------------------------------
_SECRET_KEY = re.compile(
    r"(authorization|cookie|password|passwd|secret|access.?token|refresh.?token|id.?token|auth.?token|account.?id)",
    re.IGNORECASE)


def redact(value: object) -> object:
    if isinstance(value, dict):
        return {str(k): "[REDACTED]" if _SECRET_KEY.search(str(k)) else redact(v) for k, v in value.items()}
    if isinstance(value, list):
        return [redact(v) for v in value]
    return value


def build_package(*, manufacturer: str, model: str, search_result: object,
                  selected_match: object, global_device: object, language_commands: object,
                  protocols: object | None = None) -> dict:
    from datetime import datetime, timezone
    resources = {
        "search_result": redact(search_result),
        "selected_match": redact(selected_match),
        "global_device": redact(global_device),
        "global_language_commands": redact(language_commands),
    }
    if protocols is not None:
        resources["protocols"] = redact(protocols)
    return {
        "schema_version": PACKAGE_SCHEMA,
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "source": "logitech-catalog-via-melodious-helper",
        "query": {"manufacturer": manufacturer, "model": model},
        "resources": resources,
    }


def search_matches(search_result: object) -> list[dict]:
    if not isinstance(search_result, dict):
        raise CatalogError("SearchGlobalDevices did not return an object")
    matches = search_result.get("Matches")
    if matches is None:
        raise CatalogError("Logitech's catalog did not search: it needs the manufacturer AND the model")
    if not isinstance(matches, list):
        raise CatalogError("SearchGlobalDevices did not return Matches")
    return [m for m in matches if isinstance(m, dict)]


def fetch_package(client: JsonClient, session: HarmonySession, manufacturer: str, model: str,
                  *, pick=None, confirm=None, log=None) -> dict:
    with GlobalCatalogClient(client, session) as catalog:
        catalog.signin()
        raw = catalog.search(manufacturer, model)
        matches = search_matches(raw)
        if not matches:
            raise CatalogError(f"no catalog device matches {manufacturer} {model}")
        selected = pick(matches) if pick else matches[0]
        global_id = selected.get("Id-")
        if not isinstance(global_id, (int, str)) or isinstance(global_id, bool):
            raise CatalogError("the selected result carries no device id")
        result = catalog.global_devices([global_id])
        if not isinstance(result, list) or not result or not isinstance(result[0], dict):
            raise CatalogError("GetGlobalDevices did not return the device")
        global_device = result[0]
        version_id = global_device.get("DefaultGlobalLanguageVersionId")
        if not isinstance(version_id, (int, str)) or isinstance(version_id, bool):
            raise CatalogError("the device carries no language version id")
        commands = catalog.global_language_commands(version_id)
        protocols, fetch_note = fetch_needed_protocols(catalog, commands, match=selected, global_device=global_device,
                                                       confirm=confirm, log=log)
    package = build_package(manufacturer=manufacturer, model=model, search_result=raw,
                            selected_match=selected, global_device=global_device,
                            language_commands=commands, protocols=protocols)
    package["resources"]["protocol_fetch"] = fetch_note
    return package


def protocol_ids_by_name(commands: object) -> dict[str, int]:
    """Protocol name -> ProtocolId as the commands name them."""
    result: dict[str, int] = {}
    for cmd in commands if isinstance(commands, list) else []:
        if isinstance(cmd, dict) and isinstance(cmd.get("KeyCode"), str) and cmd["KeyCode"].startswith("G:"):
            pid = cmd.get("ProtocolId")
            name = cmd["KeyCode"][2:].split(":", 1)[0]
            if name and isinstance(pid, int) and not isinstance(pid, bool) and pid > 0:
                result.setdefault(name, pid)
    return result


def _refused(error: CatalogError) -> bool:
    return "refused the catalog session" in str(error)


def _describe_devices(devices: list[dict]) -> str:
    return ", ".join(f"{_device_id(d)} \"{d.get('Name') or ''}\"" for d in devices) or "none"


def fetch_protocols_by_adding_device(catalog: "GlobalCatalogClient", commands: object, match: dict,
                                     global_device: dict, missing: set[str], *, confirm=None, log=None,
                                     sleep=None) -> tuple[list[dict], dict]:
    """Get protocols the account lacks the way stock Harmony did: add the
    device to the account, read the account's ProtocolList, then remove the
    device again. Nothing is written unless the account has a hub or remote
    registered and `confirm(device_name, protocol_names)` says yes. Only
    devices that were not on the account before are ever removed. Returns
    the protocols found and a note for the package."""
    import time
    sleep = sleep or time.sleep
    log = log or (lambda _line: None)
    device = temp_device(match, global_device)
    note: dict = {"status": "failed", "device_name": device["Name"], "added_ids": [], "removed": False,
                  "detail": "", "operations": [HOUSEHOLD_OPERATION, DEVICE_LIST_OPERATION, SAVE_DEVICE_OPERATION,
                                               PROTOCOL_LIST_OPERATION, DELETE_DEVICES_OPERATION]}
    offered = catalog.operations()
    absent = [op for op in note["operations"] if op not in offered]
    if absent:
        note.update(status="not-offered", detail=f"Logitech's service list has no {', '.join(absent)} for this sign-in")
        return [], note
    try:
        has_hub = account_has_hub(catalog.household(), catalog._account_id())
    except CatalogError as error:
        if _refused(error):
            raise
        note["detail"] = f"could not check the Logitech account for a Harmony hub: {error}"
        return [], note
    if not has_hub:
        note.update(status="no-hub", detail="this Logitech account has no Harmony hub or remote registered, and "
                                            "Logitech only adds devices to an account that has one")
        return [], note
    if not (confirm and confirm(device["Name"], sorted(missing))):
        note.update(status="declined", detail="adding the device to your Logitech account wasn't allowed")
        return [], note
    try:
        before_devices = catalog.account_devices()
    except CatalogError as error:
        if _refused(error):
            raise
        note["detail"] = f"could not read the account's devices before adding: {error}"
        return [], note
    before = {_device_id(d) for d in before_devices}
    log(f"Logitech account devices before: {_describe_devices(before_devices)}")
    global_id = device["ParentDevice-"]
    protocols: list[dict] = []
    try:
        save_error = None
        try:
            catalog.save_device(device)
        except CatalogError as error:
            save_error = error
        after = catalog.account_devices()
        note["added_ids"] = sorted(
            i for d in after if (i := _device_id(d)) is not None and i not in before
            and (d.get("ParentDevice-") == global_id or d.get("GlobalDeviceVersionId-") == global_id
                 or d.get("Name") == device["Name"]))
        if save_error is not None and not note["added_ids"]:
            note["detail"] = f"Logitech didn't add the device to the account: {save_error}"
            return [], note
        for added_id in note["added_ids"]:
            log(f"ADDED {added_id} \"{device['Name']}\"")
        reads = 0
        while True:
            reads += 1
            protocols = [p for p in select_needed_protocols(catalog.protocol_list(), commands) if p["Name"] in missing]
            if {p["Name"] for p in protocols} >= missing or reads >= PROTOCOL_LIST_TRIES:
                break
            sleep(PROTOCOL_LIST_RETRY_S)
        for p in protocols:
            log(f"FETCHED {p['Id-']} {p['Name']}")
        note.update(status="ok", detail=f"{reads} ProtocolList read(s) with the device on the account")
    except CatalogError as error:
        note["detail"] = str(error)
    finally:
        if note["added_ids"]:
            try:
                catalog.delete_devices(note["added_ids"])
                after_devices = catalog.account_devices()
                left = {_device_id(d) for d in after_devices} & set(note["added_ids"])
                note["removed"] = not left
                if left:
                    note["remove_error"] = "the device was still on the account after removal"
                else:
                    log(f"REMOVED {', '.join(str(i) for i in note['added_ids'])}")
                same = {_device_id(d) for d in after_devices} == before
                log(f"Logitech account devices after: {_describe_devices(after_devices)}"
                    f" ({'same as before' if same else 'NOT the same as before'})")
            except CatalogError as error:
                note["remove_error"] = str(error)
    return protocols, note


def fetch_needed_protocols(catalog: "GlobalCatalogClient", commands: object, *, match: dict | None = None,
                           global_device: dict | None = None, confirm=None, log=None,
                           sleep=None) -> tuple[list[dict], dict]:
    """The protocol records `commands` need, plus a note saying where each
    came from (or that Logitech didn't provide it). The account's
    ProtocolList comes first; protocols a Melodious hub has built in need
    nothing; the rest come by briefly adding the device to the account
    (fetch_protocols_by_adding_device), only with `confirm`'s yes. Only an
    access-denied session raises."""
    need_ids, need_names = needed_protocol_refs(commands)
    note: dict = {"status": "not-needed", "detail": "", "needed": sorted(need_names),
                  "found": [], "missing": sorted(need_names), "operations": [],
                  "ids": protocol_ids_by_name(commands), "sources": {}}
    if not need_ids and not need_names:
        return [], note
    try:
        note["operations"] = sorted(i for i in catalog.operations() if "protocol" in i.lower())
        if PROTOCOL_LIST_OPERATION not in note["operations"]:
            note.update(status="not-offered",
                        detail=f"Logitech's service list has no {PROTOCOL_LIST_OPERATION} for this sign-in")
            return [], note
        account_protocols = catalog.protocol_list()
    except CatalogError as error:
        if _refused(error):
            raise
        note.update(status="failed", detail=str(error))
        return [], note
    protocols = select_needed_protocols(account_protocols, commands)
    for p in protocols:
        note["sources"][p["Name"]] = f"{PROTOCOL_LIST_OPERATION} (already on your Logitech account)"
    missing = need_names - {p["Name"] for p in protocols}
    for name in sorted(missing & BUILTIN_HUB_PROTOCOLS):
        note["sources"][name] = "built into the Melodious hub, nothing to fetch"
    missing -= BUILTIN_HUB_PROTOCOLS
    if missing and isinstance(match, dict) and isinstance(global_device, dict):
        extra, add_note = fetch_protocols_by_adding_device(catalog, commands, match, global_device, missing,
                                                           confirm=confirm, log=log, sleep=sleep)
        note["account_add"] = add_note
        have = {p["Id-"] for p in protocols}
        for p in extra:
            if p["Id-"] not in have:
                protocols.append(p)
                note["sources"][p["Name"]] = (f"{SAVE_DEVICE_OPERATION} then {PROTOCOL_LIST_OPERATION} "
                                              "(device added to your Logitech account, then removed)")
    found = sorted(p["Name"] for p in protocols)
    note.update(status="ok", detail=f"{len(account_protocols)} protocol records on the account",
                found=found, missing=sorted(missing - set(found)))
    return protocols, note


def protocol_report_lines(note: dict) -> list[str]:
    """One line per needed protocol: fetched from where, or not provided."""
    if not note or note.get("status") == "not-needed":
        return []
    ids = note.get("ids") or {}
    sources = note.get("sources") or {}
    add = note.get("account_add") or {}
    lines = []
    for name in note.get("needed") or []:
        label = f"{name} ({ids[name]})" if name in ids else name
        if name in sources and sources[name].startswith("built into"):
            lines.append(f"Protocol {label}: {sources[name]}.")
        elif name in sources:
            lines.append(f"Protocol {label}: fetched via {sources[name]}.")
        elif add.get("status") == "declined":
            lines.append(f"Protocol {label}: NOT fetched. It isn't on your Logitech account. Run again with "
                         "--allow-account-write (or answer yes) to let Melodious briefly add the device to your "
                         "Logitech account, fetch the protocol, and remove the device.")
        elif add.get("status") == "no-hub":
            lines.append(f"Protocol {label}: NOT fetched. This Logitech account has no Harmony hub or remote "
                         "registered, and Logitech only adds devices to an account that has one, so it can't "
                         "provide this protocol. Nothing was added to the account.")
        elif add.get("status") in ("failed", "not-offered") and add.get("detail"):
            lines.append(f"Protocol {label}: NOT fetched. Logitech didn't provide it: {add['detail']}.")
        elif note.get("status") in ("failed", "not-offered"):
            lines.append(f"Protocol {label}: NOT fetched. Logitech didn't provide it: {note.get('detail')}.")
        else:
            lines.append(f"Protocol {label}: NOT fetched. Logitech didn't list it for this device, "
                         f"even with the device added to the account.")
    if add.get("added_ids"):
        if add.get("removed"):
            lines.append(f"Logitech account: \"{add.get('device_name')}\" was added to read its protocols and has been removed.")
        else:
            lines.append(f"WARNING: \"{add.get('device_name')}\" was added to your Logitech account to read its protocols "
                         f"and could not be removed ({add.get('remove_error') or 'unknown error'}). "
                         "Remove it in the Harmony app or at myharmony.com.")
    return lines


def account_write_consent(allowed: bool, *, stdin=None, ask=input):
    """The yes/no for briefly adding a device to the Logitech account:
    --allow-account-write says yes, an interactive terminal is asked, and
    anything else (a script, a pipe) is a no."""
    stdin = stdin or sys.stdin

    def confirm(device_name: str, protocols: list[str]) -> bool:
        if allowed:
            return True
        if not stdin.isatty():
            return False
        answer = ask(f"{', '.join(protocols)} isn't on your Logitech account. To get it, Melodious will briefly add "
                     f"\"{device_name}\" to your Logitech account and then remove it. Continue? [y/N] ")
        return answer.strip().lower() in ("y", "yes")

    return confirm


def _slug(text: str) -> str:
    return re.sub(r"[^a-z0-9]+", "-", text.lower()).strip("-") or "x"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("manufacturer")
    parser.add_argument("model")
    parser.add_argument("--output", default=".", help="directory for the package (default: current)")
    parser.add_argument("--list", action="store_true", help="list matches and exit without downloading")
    parser.add_argument("--allow-account-write", action="store_true",
                        help="if the device needs an IR protocol your Logitech account doesn't have, briefly add "
                             "the device to the account to fetch it, then remove it (otherwise you're asked)")
    args = parser.parse_args(argv)

    try:
        cid = client_id()
        with JsonClient() as client:
            session = ensure_session(client, DEFAULT_TOKEN_FILE, cid)
            if args.list:
                with GlobalCatalogClient(client, session) as catalog:
                    catalog.signin()
                    matches = search_matches(catalog.search(args.manufacturer, args.model))
                for i, match in enumerate(matches):
                    print(f"{i}: {match.get('Manufacturer', '')} {match.get('DeviceModel', '')} "
                          f"[{match.get('DisplayText') or match.get('SelectedText') or ''}] id={match.get('Id-')}")
                if not matches:
                    print(f"No catalog matches for {args.manufacturer} {args.model}.")
                return 0
            package = fetch_package(client, session, args.manufacturer, args.model,
                                    confirm=account_write_consent(args.allow_account_write), log=print)
    except CatalogError as error:
        print(f"harmony_catalog: {error}", file=sys.stderr)
        return 1
    output = Path(args.output).expanduser() / f"harmony-catalog-{_slug(args.manufacturer)}-{_slug(args.model)}.json"
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(package, ensure_ascii=False, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    commands = package["resources"]["global_language_commands"]
    count = len(commands) if isinstance(commands, list) else 0
    bundled = package["resources"].get("protocols")
    proto_note = f", {len(bundled)} protocol{'s' if len(bundled) != 1 else ''}" if isinstance(bundled, list) and bundled else ""
    match = package["resources"]["selected_match"]
    print(f"Wrote {output} ({count} commands{proto_note} for {match.get('Manufacturer', '')} {match.get('DeviceModel', '')}).")
    for line in protocol_report_lines(package["resources"].get("protocol_fetch") or {}):
        print(line)
    print("Now open it in the web UI: device page -> Import codes -> Logitech catalog.")
    return 0


# `with` support without a socket to close: kept for call-site symmetry.
GlobalCatalogClient.__enter__ = lambda self: self
GlobalCatalogClient.__exit__ = lambda self, *_: None


if __name__ == "__main__":
    raise SystemExit(main())
