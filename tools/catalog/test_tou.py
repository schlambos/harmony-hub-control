"""Harmony terms flow after a browser sign-in: userinfo, offer, changeclaims,
access-token-only sign-in. Stubbed network throughout; no real account."""
import contextlib
import email.message
import io
import json
import sys
import tempfile
import unittest
import urllib.error
import urllib.request
import urllib.response
import warnings
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import harmony_catalog as hc  # noqa: E402

CID = "test-client"
FRESH = hc.LipTokens("acc-secret", "id-secret", "ref-secret")


class FakeClient:
    """Records every call; answers userinfo, changeclaims and Harmony sign-in."""

    def __init__(self, *, userinfo=(200, {"harmony_tou_accepted": True}),
                 userinfo_error=None, changeclaims_status=200, signin_status=200):
        self.calls = []
        self._userinfo = userinfo
        self._userinfo_error = userinfo_error
        self._changeclaims_status = changeclaims_status
        self._signin_status = signin_status

    def get(self, url, *, token=None, headers=None):
        self.calls.append(("GET", url, None, token))
        if self._userinfo_error is not None:
            raise self._userinfo_error
        return self._userinfo

    def post(self, url, payload, *, token=None, headers=None):
        self.calls.append(("POST", url, payload, token))
        if url == hc.CHANGECLAIMS_URL:
            return self._changeclaims_status, {}
        if url == hc.HARMONY_SIGNIN_URL:
            if self._signin_status != 200:
                return self._signin_status, {}
            return 200, {"AccountId": "acct-1"}
        raise AssertionError(f"Unexpected POST {url}")

    def post_form(self, url, fields):
        raise AssertionError("a fresh browser sign-in never refreshes")


class TouFlowTests(unittest.TestCase):
    def _session(self, client, confirm_tou):
        with tempfile.TemporaryDirectory() as tmp:
            token_file = Path(tmp) / "harmony_token.json"
            session = hc.ensure_session(client, token_file, CID,
                                        signin=lambda: FRESH, confirm_tou=confirm_tou)
            saved = hc.load_tokens(token_file)
        return session, saved

    def test_unaccepted_accepting_signs_in_with_access_token_only_after_changeclaims(self):
        client = FakeClient(userinfo=(200, {"harmony_tou_accepted": False}))

        def confirm(tou_url):
            client.calls.append(("OFFER", tou_url, None, None))
            return True

        session, saved = self._session(client, confirm)
        self.assertEqual(session.account_id, "acct-1")
        self.assertEqual([c[0] for c in client.calls], ["GET", "OFFER", "POST", "POST"])
        self.assertEqual(client.calls[0][1], f"{hc.USERINFO_URL}?client_id={CID}")
        self.assertEqual(client.calls[0][3], "acc-secret")
        self.assertEqual(client.calls[1][1], hc.HARMONY_TOU_URL)
        self.assertEqual(client.calls[2][1], hc.CHANGECLAIMS_URL)
        self.assertEqual(client.calls[2][2], {
            "harmony_data_consent": False,
            "harmony_optin_accepted": False,
            "harmony_tou_accepted": True,
            "client_id": CID,
        })
        self.assertEqual(client.calls[2][3], "acc-secret")
        self.assertEqual(client.calls[3][1], hc.HARMONY_SIGNIN_URL)
        # The id_token is dropped, as in Logitech's app: access token only.
        self.assertEqual(client.calls[3][2], {"access_token": "acc-secret"})
        self.assertEqual(session.tokens.access_token, "acc-secret")
        self.assertEqual(session.tokens.id_token, "")
        self.assertEqual(session.tokens.refresh_token, "ref-secret")
        # The tokens as exchanged are what was saved, before the terms check.
        self.assertEqual(saved, FRESH)

    def test_refusal_stops_with_the_plain_message_and_never_signs_in(self):
        client = FakeClient(userinfo=(200, {"harmony_tou_accepted": False}))
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(hc.CatalogError) as caught:
                hc.ensure_session(client, Path(tmp) / "harmony_token.json", CID,
                                  signin=lambda: FRESH, confirm_tou=lambda _url: False)
        self.assertEqual(str(caught.exception), hc.TOU_REFUSAL_MESSAGE)
        self.assertEqual(
            str(caught.exception),
            "Logitech's Harmony terms need accepting before device codes can be downloaded. "
            "You can accept them here or in Logitech's Harmony app.")
        self.assertEqual([c[0] for c in client.calls], ["GET"])

    def test_accepted_account_goes_straight_to_signin_unchanged(self):
        client = FakeClient(userinfo=(200, {"harmony_tou_accepted": True}))

        def confirm(_url):
            raise AssertionError("an accepted account is never offered the terms")

        session, _saved = self._session(client, confirm)
        self.assertEqual(session.account_id, "acct-1")
        self.assertEqual(session.tokens, FRESH)
        posts = [c for c in client.calls if c[0] == "POST"]
        self.assertEqual(len(posts), 1)
        self.assertEqual(posts[0][1], hc.HARMONY_SIGNIN_URL)
        self.assertEqual(posts[0][2], {"access_token": "acc-secret", "id_token": "id-secret"})

    def test_failed_userinfo_falls_back_to_signin_as_before(self):
        for userinfo, error in (
            ((200, {"harmony_tou_accepted": True}), hc.CatalogError("could not reach accounts.logi.com")),
            ((500, {}), None),
            ((200, {"unrelated": True}), None),
            ((200, None), None),
        ):
            with self.subTest(userinfo=userinfo, error=error):
                client = FakeClient(userinfo=userinfo, userinfo_error=error)

                def confirm(_url):
                    raise AssertionError("a failed userinfo call never offers the terms")

                session, _saved = self._session(client, confirm)
                self.assertEqual(session.account_id, "acct-1")
                self.assertEqual(session.tokens, FRESH)
                posts = [c for c in client.calls if c[0] == "POST"]
                self.assertEqual(len(posts), 1)
                self.assertEqual(posts[0][2], {"access_token": "acc-secret", "id_token": "id-secret"})

    def test_changeclaims_refusal_says_try_again_later(self):
        client = FakeClient(userinfo=(200, {"harmony_tou_accepted": False}), changeclaims_status=403)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(hc.CatalogError) as caught:
                hc.ensure_session(client, Path(tmp) / "harmony_token.json", CID,
                                  signin=lambda: FRESH, confirm_tou=lambda _url: True)
        self.assertEqual(str(caught.exception),
                         "Logitech did not accept the Harmony terms; try again later (HTTP 403)")
        self.assertEqual([c[1] for c in client.calls if c[0] == "POST"], [hc.CHANGECLAIMS_URL])

    def test_post_browser_403_points_at_logitech_not_at_credentials(self):
        client = FakeClient(userinfo=(200, {"harmony_tou_accepted": True}), signin_status=403)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(hc.CatalogError) as caught:
                hc.ensure_session(client, Path(tmp) / "harmony_token.json", CID,
                                  signin=lambda: FRESH, confirm_tou=lambda _url: True)
        self.assertEqual(
            str(caught.exception),
            "Logitech refused the sign-in; this is on Logitech's side or your account. "
            "Check you can sign in at https://www.logitech.com/my-account, then try again later (HTTP 403)")
        self.assertNotIn("browser sign-in will run next", str(caught.exception))
        # The saved-token path keeps the old hint: a browser step may still run next.
        with self.assertRaises(hc.CatalogError) as caught:
            hc.harmony_signin(FakeClient(signin_status=403), FRESH)
        self.assertEqual(
            str(caught.exception),
            "Harmony rejected the bootstrap: HTTP 403 -- the saved sign-in may have expired; "
            "the browser sign-in will run next")

    def test_terms_check_line_for_already_accepted_account(self):
        client = FakeClient(userinfo=(200, {"harmony_tou_accepted": True}))
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            session, _saved = self._session(client, lambda _url: True)
        self.assertEqual(session.account_id, "acct-1")
        self.assertEqual(out.getvalue(), "")
        self.assertEqual(err.getvalue(),
                         "harmony_catalog: terms check: userinfo HTTP 200, harmony_tou_accepted=true\n")

    def test_terms_check_line_for_failed_userinfo(self):
        for userinfo, error, expected in (
            ((200, {"harmony_tou_accepted": True}), hc.CatalogError("could not reach accounts.logi.com"),
             "harmony_catalog: terms check: userinfo failed, harmony_tou_accepted=absent\n"),
            ((500, {}), None,
             "harmony_catalog: terms check: userinfo HTTP 500, harmony_tou_accepted=absent\n"),
        ):
            with self.subTest(userinfo=userinfo, error=error):
                client = FakeClient(userinfo=userinfo, userinfo_error=error)
                out, err = io.StringIO(), io.StringIO()
                with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                    session, _saved = self._session(client, lambda _url: True)
                self.assertEqual(session.account_id, "acct-1")
                self.assertEqual(out.getvalue(), "")
                self.assertEqual(err.getvalue(), expected)

    def test_terms_check_line_for_absent_field(self):
        for userinfo in ((200, {"unrelated": True}), (200, None)):
            with self.subTest(userinfo=userinfo):
                client = FakeClient(userinfo=userinfo)
                out, err = io.StringIO(), io.StringIO()
                with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                    session, _saved = self._session(client, lambda _url: True)
                self.assertEqual(session.account_id, "acct-1")
                self.assertEqual(out.getvalue(), "")
                self.assertEqual(err.getvalue(),
                                 "harmony_catalog: terms check: userinfo HTTP 200, harmony_tou_accepted=absent\n")

    def test_terms_check_line_for_accepted_then_refused(self):
        client = FakeClient(userinfo=(200, {"harmony_tou_accepted": False}), signin_status=403)
        out, err = io.StringIO(), io.StringIO()
        with tempfile.TemporaryDirectory() as tmp:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                with self.assertRaises(hc.CatalogError) as caught:
                    hc.ensure_session(client, Path(tmp) / "harmony_token.json", CID,
                                      signin=lambda: FRESH, confirm_tou=lambda _url: True)
        self.assertEqual(
            str(caught.exception),
            "Logitech refused the sign-in; this is on Logitech's side or your account. "
            "Check you can sign in at https://www.logitech.com/my-account, then try again later (HTTP 403)")
        self.assertEqual(out.getvalue(), "")
        self.assertEqual(err.getvalue(),
                         "harmony_catalog: terms check: userinfo HTTP 200, harmony_tou_accepted=false\n"
                         "harmony_catalog: final sign-in reply: HTTP 403, "
                         "host=unknown, url_changed=unknown, server=unknown, body=unknown\n")

    def test_terms_check_line_for_declined_terms(self):
        client = FakeClient(userinfo=(200, {"harmony_tou_accepted": False}))
        out, err = io.StringIO(), io.StringIO()
        with tempfile.TemporaryDirectory() as tmp:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                with self.assertRaises(hc.CatalogError) as caught:
                    hc.ensure_session(client, Path(tmp) / "harmony_token.json", CID,
                                      signin=lambda: FRESH, confirm_tou=lambda _url: False)
        self.assertEqual(str(caught.exception), hc.TOU_REFUSAL_MESSAGE)
        self.assertEqual(out.getvalue(), "")
        self.assertEqual(err.getvalue(),
                         "harmony_catalog: terms check: userinfo HTTP 200, harmony_tou_accepted=false\n")


class TerminalConfirmTests(unittest.TestCase):
    def test_terminal_prompt_prints_the_terms_link_and_reads_a_yes(self):
        class Tty:
            @staticmethod
            def isatty():
                return True

        prompts = []

        def ask(prompt):
            prompts.append(prompt)
            return "y"

        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertTrue(hc.terminal_tou_confirm(hc.HARMONY_TOU_URL, stdin=Tty(), ask=ask))
        self.assertEqual(
            out.getvalue(),
            "Logitech's Harmony Terms of Use and Privacy Policy need accepting before device codes "
            "can be downloaded.\n"
            f"Read the terms at {hc.HARMONY_TOU_URL}\n")
        self.assertEqual(prompts, ["Accept Logitech's Harmony Terms of Use and Privacy Policy? [y/N] "])
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertFalse(hc.terminal_tou_confirm(hc.HARMONY_TOU_URL, stdin=Tty(), ask=lambda _p: ""))

    def test_terminal_prompt_is_a_no_without_a_terminal(self):
        class Pipe:
            @staticmethod
            def isatty():
                return False

        def ask(_prompt):
            raise AssertionError("a pipe is never asked")

        self.assertFalse(hc.terminal_tou_confirm(hc.HARMONY_TOU_URL, stdin=Pipe(), ask=ask))


class FakeTransport(urllib.request.BaseHandler):
    """Scripted replies under urllib's own redirect and error handling. Opens no socket."""

    def __init__(self, *replies):
        self.replies = list(replies)
        self.seen = []
        self.opener = urllib.request.OpenerDirector()
        for handler in (self, urllib.request.HTTPErrorProcessor(), urllib.request.HTTPRedirectHandler(),
                        urllib.request.HTTPDefaultErrorHandler()):
            self.opener.add_handler(handler)

    def https_open(self, request):
        self.seen.append(request.full_url.partition("?")[0])
        reply = self.replies.pop(0)
        if callable(reply):
            raise reply()
        status, headers, body = reply
        message = email.message.Message()
        for name, value in headers.items():
            message[name] = value
        response = urllib.response.addinfourl(io.BytesIO(body), message, request.full_url, status)
        response.msg = "LEAK reason"
        return response


def dead_host():
    return urllib.error.URLError("LEAK host is down")


def as_a_normal_run(call, *args):
    """unittest shows the ResourceWarning for urllib's unclosed error; a normal run ignores it."""
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", ResourceWarning)
        return call(*args)


ACCEPTED = (200, {}, b'{"harmony_tou_accepted": true}')
UNACCEPTED = (200, {}, b'{"harmony_tou_accepted": false}')
REFRESHED = (200, {}, b'{"access_token": "new-acc", "id_token": "new-id"}')
SIGNED_IN = (200, {}, b'{"AccountId": "acct-1"}')
EARLIER_REFUSAL = (403, {"Server": "nginx"}, b'{"ErrorCode": 77}')
TERMS_TRUE = "harmony_catalog: terms check: userinfo HTTP 200, harmony_tou_accepted=true\n"
TERMS_FALSE = "harmony_catalog: terms check: userinfo HTTP 200, harmony_tou_accepted=false\n"


def refused(clues, status=403):
    """The diagnostic line, then the error exactly as it was before."""
    return (f"harmony_catalog: final sign-in reply: HTTP {status}, {clues}\n"
            "harmony_catalog: Logitech refused the sign-in; this is on Logitech's side or your account. "
            f"Check you can sign in at https://www.logitech.com/my-account, then try again later (HTTP {status})\n")


class FinalSigninReplyLineTests(unittest.TestCase):
    def _main(self, *replies, saved=False, options=()):
        """The real main() and JsonClient over scripted replies."""
        transport = FakeTransport(*replies)
        out, err = io.StringIO(), io.StringIO()
        with tempfile.TemporaryDirectory() as tmp:
            token_file = Path(tmp) / "harmony_token.json"
            if saved:
                hc.save_tokens(hc.LipTokens("old-acc", "old-id", "old-ref"), token_file)
            package = {"resources": {"global_language_commands": [], "selected_match": {}}}
            with mock.patch.object(urllib.request, "build_opener", return_value=transport.opener), \
                    mock.patch.multiple(hc, DEFAULT_TOKEN_FILE=token_file, browser_signin=lambda *_: FRESH,
                                        terminal_tou_confirm=lambda _url: True,
                                        fetch_package=lambda *_, **__: package), \
                    contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = as_a_normal_run(hc.main, ["Sony", "STR-DG720", "--output", tmp, *options])
        self.assertEqual(transport.replies, [], "a scripted reply was never asked for")
        return code, out.getvalue(), err.getvalue(), transport.seen

    def test_already_accepted_then_refused(self):
        code, out, err, seen = self._main(ACCEPTED, (403, {"Server": "Microsoft-IIS/10.0"}, b""))
        self.assertEqual((code, out), (1, ""))
        self.assertEqual(err, TERMS_TRUE + refused(
            "host=svcs.myharmony.com, url_changed=no, server=microsoft-iis, body=empty"))
        self.assertEqual(seen, [hc.USERINFO_URL, hc.HARMONY_SIGNIN_URL])

    def test_just_accepted_then_refused(self):
        code, out, err, seen = self._main(UNACCEPTED, (200, {}, b"{}"), (403, {"Server": "Microsoft-IIS/10.0"}, b""))
        self.assertEqual((code, out), (1, ""))
        self.assertEqual(err, TERMS_FALSE + refused(
            "host=svcs.myharmony.com, url_changed=no, server=microsoft-iis, body=empty"))
        self.assertEqual(seen, [hc.USERINFO_URL, hc.CHANGECLAIMS_URL, hc.HARMONY_SIGNIN_URL])

    def test_different_refusals_give_different_lines(self):
        same = "host=svcs.myharmony.com, url_changed=no"
        page = b"<!DOCTYPE html><html><body>Blocked</body></html>"
        for status, replies, clues in (
            (403, [(403, {"Server": "Microsoft-IIS/10.0"}, b'{"ErrorCode": 5, "Message": "Access is denied."}')],
             f"{same}, server=microsoft-iis, body=json, error_code=5"),
            (403, [(403, {}, b"null")], f"{same}, server=unknown, body=json"),
            (403, [(403, {"Server": "CloudFront"}, page)], f"{same}, server=cloudfront, body=html"),
            (403, [(403, {"Server": "Fixture/1.0", "Content-Type": "text/html"}, b"<h1>Blocked</h1>")],
             f"{same}, server=other, body=html"),
            (403, [(403, {}, b"<!doctype html><title>Blocked</title>")], f"{same}, server=unknown, body=html"),
            (403, [(403, {"Content-Type": "text/html"}, b"\r\n")], f"{same}, server=unknown, body=empty"),
            (403, [(403, {}, b"Forbidden")], f"{same}, server=unknown, body=other"),
            (204, [(204, {}, b"")], f"{same}, server=unknown, body=empty"),
            # The next catalog host answering for a dead one is not a redirect.
            (403, [dead_host, (403, {"Server": "awselb/2.0"}, page)],
             "host=cf-svcs.myharmony.com, url_changed=no, server=awselb, body=html"),
            (403, [(302, {"Location": "/blocked"}, b""), (403, {}, page)],
             "host=svcs.myharmony.com, url_changed=yes, server=unknown, body=html"),
            (403, [(302, {"Location": "https://blocked.example/"}, b""), (403, {}, page)],
             "host=other, url_changed=yes, server=unknown, body=html"),
            # urllib won't follow this one, so the catalog host is still what answered.
            (302, [(302, {"Location": "com.logitech.harmony://lidsoauth"}, b"")], f"{same}, server=unknown, body=empty"),
        ):
            with self.subTest(clues=clues):
                code, out, err, _seen = self._main(ACCEPTED, *replies)
                self.assertEqual((code, out), (1, ""))
                self.assertEqual(err, TERMS_TRUE + refused(clues, status))

    def test_anything_but_a_short_number_in_error_code_is_left_out(self):
        for payload in ({"ErrorCode": "5"}, {"ErrorCode": True}, {"ErrorCode": -5}, {"ErrorCode": 5.5},
                        {"ErrorCode": 100000}, {"ErrorCode": [5]}, {"AccountId": 12345}, [5]):
            with self.subTest(payload=payload):
                _code, _out, err, _seen = self._main(ACCEPTED, (403, {}, json.dumps(payload).encode()))
                self.assertEqual(err, TERMS_TRUE + refused(
                    "host=svcs.myharmony.com, url_changed=no, server=unknown, body=json"))

    def test_only_the_final_reply_is_described(self):
        code, out, err, seen = self._main(EARLIER_REFUSAL, REFRESHED, EARLIER_REFUSAL, ACCEPTED, (403, {}, b""), saved=True)
        self.assertEqual((code, out), (1, ""))
        self.assertEqual(err, TERMS_TRUE + refused(
            "host=svcs.myharmony.com, url_changed=no, server=unknown, body=empty"))
        self.assertEqual(seen, [hc.HARMONY_SIGNIN_URL, hc.OAUTH_TOKEN_URL, hc.HARMONY_SIGNIN_URL,
                                hc.USERINFO_URL, hc.HARMONY_SIGNIN_URL])

    def test_nothing_new_is_printed_without_a_final_refusal(self):
        for label, saved, replies, code, stderr in (
            ("saved sign-in works", True, [SIGNED_IN], 0, ""),
            ("renewed sign-in works after a silent refusal", True, [EARLIER_REFUSAL, REFRESHED, SIGNED_IN], 0, ""),
            ("browser sign-in works after silent refusals", True,
             [EARLIER_REFUSAL, EARLIER_REFUSAL, ACCEPTED, SIGNED_IN], 0, TERMS_TRUE),
            ("only the terms check fails", False, [EARLIER_REFUSAL, SIGNED_IN], 0,
             "harmony_catalog: terms check: userinfo HTTP 403, harmony_tou_accepted=absent\n"),
            ("the terms were not saved", False, [UNACCEPTED, EARLIER_REFUSAL], 1, TERMS_FALSE
             + "harmony_catalog: Logitech did not accept the Harmony terms; try again later (HTTP 403)\n"),
            ("no host answers the final sign-in", True,
             [EARLIER_REFUSAL, EARLIER_REFUSAL, ACCEPTED, dead_host, dead_host, dead_host], 1,
             TERMS_TRUE + f"harmony_catalog: {hc.SERVICE_GONE_MESSAGE}\n"),
        ):
            with self.subTest(label):
                got_code, out, err, _seen = self._main(*replies, saved=saved)
                self.assertEqual((got_code, err), (code, stderr))
                self.assertNotIn("sign-in reply", out)

    def test_a_refused_catalog_call_prints_nothing_new(self):
        code, out, err, _seen = self._main(SIGNED_IN, SIGNED_IN, EARLIER_REFUSAL, saved=True, options=["--list"])
        self.assertEqual((code, out, err), (1, "", "harmony_catalog: discovery failed with HTTP 403\n"))

    def test_untrusted_text_never_reaches_the_output(self):
        leak = "LEAK\r\n harmony_catalog: forged"
        redirect = (302, {"Location": "https://leak.example/LEAK?access_token=LEAK"}, b"")
        for kind, body, family, server in (
            ("json", json.dumps({"ErrorCode": leak, "Message": leak, "AccountId": leak, leak: leak}).encode(),
             "nginx", f"nginx/{leak}"),
            ("html", f"<html><title>{leak}</title></html>".encode(), "other", leak),
            ("other", leak.encode(), "other", f"Fixture/{leak}"),
        ):
            with self.subTest(kind):
                headers = {"Server": server, "Set-Cookie": f"sid={leak}", "WWW-Authenticate": leak}
                code, out, err, _seen = self._main(ACCEPTED, redirect, (403, headers, body))
                self.assertEqual((code, out), (1, ""))
                for secret in ("leak", "forged", *FRESH.to_dict().values()):
                    self.assertNotIn(secret, err.lower())
                self.assertEqual(err, TERMS_TRUE + refused(f"host=other, url_changed=yes, server={family}, body={kind}"))
                self.assertEqual(len(err.splitlines()), 3)

    def test_missing_or_malformed_metadata_keeps_the_original_error(self):
        for url, clues in (
            (None, "host=unknown, url_changed=unknown, server=unknown, body=empty"),
            ("https://[LEAK", "host=unknown, url_changed=unknown, server=unknown, body=unknown"),
        ):
            with self.subTest(url=url):
                code, out, err, _seen = self._main(
                    EARLIER_REFUSAL, EARLIER_REFUSAL, ACCEPTED,
                    lambda: urllib.error.HTTPError(url, 403, "LEAK", None, io.BytesIO(b"")), saved=True)
                self.assertEqual((code, out), (1, ""))
                self.assertEqual(err, TERMS_TRUE + refused(clues))

    def test_client_still_returns_the_status_and_decoded_json(self):
        for body, payload in ((b"", None), (b"<html>", None), (b'{"ErrorCode": 5}', {"ErrorCode": 5})):
            client = hc.JsonClient()
            client._opener = FakeTransport((403, {}, body)).opener
            self.assertEqual(as_a_normal_run(client.post, hc.HARMONY_SIGNIN_URL, {}), (403, payload))


if __name__ == "__main__":
    unittest.main()
