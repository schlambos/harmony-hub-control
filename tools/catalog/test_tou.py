"""Harmony terms flow after a browser sign-in: userinfo, offer, changeclaims,
access-token-only sign-in. Stubbed network throughout; no real account."""
import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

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
                         "harmony_catalog: terms check: userinfo HTTP 200, harmony_tou_accepted=false\n")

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


if __name__ == "__main__":
    unittest.main()
