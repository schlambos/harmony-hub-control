"""Catalog host fallback (#470): lb-svcs.myharmony.com is gone; svcs (the host
Discovery hands out) is tried first, then cf-svcs, then lb-svcs last. No network."""
import sys
import unittest
import urllib.error
import urllib.parse
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import harmony_catalog as hc  # noqa: E402


class FakeResponse:
    status = 200

    def __enter__(self):
        return self

    def __exit__(self, *_):
        return None

    def read(self):
        return b'{"AccountId": "acct-1"}'


class FakeOpener:
    def __init__(self, dead_hosts):
        self.dead_hosts = set(dead_hosts)
        self.seen = []

    def open(self, request, timeout=None):
        host = urllib.parse.urlsplit(request.full_url).hostname
        self.seen.append(host)
        if host in self.dead_hosts:
            raise urllib.error.URLError("name or service not known")
        return FakeResponse()


def client_with(dead_hosts):
    client = hc.JsonClient()
    client._opener = FakeOpener(dead_hosts)
    return client


class HostFallbackTest(unittest.TestCase):
    def test_candidate_order_is_own_host_first_then_catalog_hosts(self):
        self.assertEqual(hc.CATALOG_HOSTS,
                         ("svcs.myharmony.com", "cf-svcs.myharmony.com", "lb-svcs.myharmony.com"))
        self.assertEqual(
            hc.catalog_host_candidates("https://lb-svcs.myharmony.com/a/b?x=1"),
            ["https://lb-svcs.myharmony.com/a/b?x=1",
             "https://svcs.myharmony.com/a/b?x=1",
             "https://cf-svcs.myharmony.com/a/b?x=1"])
        self.assertEqual(hc.catalog_host_candidates("https://untrusted.example/a"),
                         ["https://untrusted.example/a"])

    def test_preferred_address_moves_only_the_retired_host(self):
        self.assertEqual(
            hc.preferred_catalog_address(
                "https://lb-svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json2/SearchGlobalDevices"),
            "https://svcs.myharmony.com/HarmonyPlatform/DeviceManager.svc/json2/SearchGlobalDevices")
        self.assertEqual(
            hc.load_balancer_address("https://svcs.myharmony.com/x/"),
            "https://svcs.myharmony.com/x/")
        self.assertEqual(
            hc.preferred_catalog_address("http://revue.logitech.com/DigitalHome/tv/GetSupportPolicy2"),
            "http://revue.logitech.com/DigitalHome/tv/GetSupportPolicy2")
        self.assertTrue(hc.HARMONY_SIGNIN_URL.startswith("https://svcs.myharmony.com/"))

    def test_transport_failure_falls_through_in_order(self):
        client = client_with({"lb-svcs.myharmony.com", "svcs.myharmony.com"})
        status, payload = client.post(
            "https://lb-svcs.myharmony.com/CompositeSecurityServices/Security.svc/json2/signin",
            {}, token="fixture-bearer")
        self.assertEqual(status, 200)
        self.assertEqual(payload, {"AccountId": "acct-1"})
        self.assertEqual(client._opener.seen,
                         ["lb-svcs.myharmony.com", "svcs.myharmony.com", "cf-svcs.myharmony.com"])

    def test_all_hosts_dead_says_plainly(self):
        client = client_with(hc.CATALOG_HOSTS)
        with self.assertRaises(hc.CatalogError) as caught:
            client.post(hc.HARMONY_SIGNIN_URL, {}, token="fixture-bearer")
        self.assertEqual(str(caught.exception), hc.SERVICE_GONE_MESSAGE)
        self.assertNotIn("try again", str(caught.exception))

    def test_foreign_hosts_are_refused_before_sending(self):
        client = client_with(set())
        with self.assertRaises(hc.CatalogError) as caught:
            client.post("https://untrusted.example/CompositeSecurityServices/Security.svc/json2/signin",
                        {}, token="fixture-bearer")
        self.assertIn("refusing an unexpected catalog endpoint", str(caught.exception))
        self.assertEqual(client._opener.seen, [])


if __name__ == "__main__":
    unittest.main()
