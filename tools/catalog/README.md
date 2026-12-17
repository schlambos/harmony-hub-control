# Logitech catalog helper

Downloads one device's command set from Logitech's own catalog, on your
computer, for import into Melodious. Use it only for devices you own.

It signs in to Logitech's servers, which can fail or go away. If they do, see
[If Logitech's catalog is unavailable](../../docs/DEVICES_AND_CODES_GUIDE.md#if-logitechs-catalog-is-unavailable)
for the sources that need nothing from Logitech.

```sh
python3 tools/catalog/harmony_catalog.py Sony STR-DG720
# writes harmony-catalog-sony-str-dg720.json
```

Then, in the web UI: open the device → **Import codes → Logitech catalog** →
open the package. The package also bundles the IR protocol definitions
its commands need, so the device arrives complete even on a hub that does
not have its protocol yet, including a blank hub. Anything still skipped
is listed in the sheet with its reason, not dropped silently.

Logitech only hands out IR protocol definitions through an account's
ProtocolList, which lists the protocols of the devices on that account
(it is what a hub's cloud sync downloads). Logitech offers no way to fetch
a protocol by itself. So when the device needs a protocol your account
doesn't have (and the hub doesn't have built in), the helper can do what
the Harmony app did when you added a device: add the device to your
Logitech account (named `Melodious temp <maker> <model>`), read the
ProtocolList, and remove the device again. Devices already on your account
are never touched.

It only does this with your OK: pass `--allow-account-write`, or answer
yes when it asks. Run from a script without the flag, it writes nothing and
tells you which protocol is missing.

```sh
python3 tools/catalog/harmony_catalog.py arcam avr390 --allow-account-write --output /tmp
```

Logitech's own app only adds devices to an account that has a Harmony hub
or remote registered, so the helper checks the account first. If it has
none, nothing is added and the helper says which protocol Logitech can't
provide and why.

With the account step, the helper prints the account's devices before,
`ADDED <id>`, `FETCHED <protocol id>`, `REMOVED <id>`, and the devices
after. It then prints one line per protocol: where it came from, or that
Logitech didn't provide it and why. If the temporary device couldn't be
removed it warns you, so you can remove it in the Harmony app or at
myharmony.com. The same details go into the
package (`resources.protocol_fetch`), so the sheet can name a missing
protocol.

## Signing in (no APK, no password in the terminal)

The first run opens Logitech's own login page in your browser — the same
OAuth flow the Harmony desktop app uses (authorization code + PKCE):

1. Sign in on Logitech's page. Your password is typed only there; this
   program never sees it, and there is no APK or client secret involved.
   The sign-in uses the public client identifier of Logitech's Harmony
   desktop app, read out of Logitech's publicly served desktop web bundle.
   If Logitech ever rotates it, set `MELODIOUS_CLIENT_ID` to the new one.
2. The browser then tries to open the Harmony app and lands on an address
   starting with `com.logitech.harmony://lidsoauth?code=...`. Copy that
   whole address from the address bar.
3. Paste it into the helper's bridge page (it opens
   `http://127.0.0.1:8765/` for you; 127.0.0.1 only) or into the terminal.

Tokens are kept at `~/.melodious/harmony_token.json` (mode `0600`), so
later runs refresh silently and usually skip the browser entirely.

### If Logitech's page shows "Launch Application" and clicking does nothing

That page (`id.logi.com/launch.html`) hands the
`com.logitech.harmony://lidsoauth?...` callback to the Harmony desktop
app. Without that app installed, Chrome and Edge have nothing to open:
the button looks dead and the callback never appears in the address
bar. The sign-in itself worked — only the hand-off has nowhere to go.

Get the callback from the browser console instead:

1. Stay on the "Launch Application" page and open the developer tools
   (F12), then the **Console** tab.
2. Click **Launch Application** once more.
3. Copy the whole red message, `Failed to launch
   'com.logitech.harmony://lidsoauth?code=...&state=...' because the
   scheme does not have a registered handler.`
4. Paste that whole message into the helper's bridge page or terminal.
   The helper takes the callback out of it (and checks it belongs to
   this sign-in attempt, like any other paste).

Or skip the browser dance: the Melodious desktop app and the Android
app sign in inside the app and catch the callback themselves
(**Import codes → Logitech catalog → Sign in**).

One more format note: the import opens only the packages this helper
(or the apps) write — a `harmony-catalog-*.json` with
`schema_version: "0.2.0"`. A raw JSON dump saved from MyHarmony or the
Harmony app is a different shape and is refused as the wrong format;
run the helper for that maker and model instead.

`--list` shows the catalog matches for a maker/model without downloading.

## How it behaves

- One device at a time, at the pace of the official app. The only change to
  your Logitech account is the temporary device described above, added and
  removed within seconds, only when a protocol is missing, and only with
  your OK.
- Credentials never leave your computer. The hub stays offline and never
  sees the sign-in; only the finished package (which carries no tokens)
  reaches it, through your browser.
- This uses Logitech's service with your own account. Logitech's terms
  govern your account; if they ever close this path, IRDB search and
  learning still work. Last verified against the live service 2026-10-22.
