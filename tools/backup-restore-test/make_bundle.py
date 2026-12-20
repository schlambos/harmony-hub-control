#!/usr/bin/env python3
"""Builds an owner bundle (v2 or v3) from a directory of hub files, for the
memory probe and for fixtures. Reads a hub backup laid out as
<dir>/resources/*.json|png and <dir>/codex/*. Secrets, MACs and account
tokens are masked: nothing it writes carries the source's Wi-Fi, MQTT
password, Bluetooth addresses or Logitech login.

  make_bundle.py <hub-dir> <out.json> [--v2]
"""
import base64, json, os, re, sys

def read(path, default=None):
    try:
        with open(path, encoding="utf-8", errors="surrogateescape") as f:
            return f.read()
    except OSError:
        return default

def mask(text):
    text = re.sub(r'(?i)\b([0-9a-f]{2}:){5}[0-9a-f]{2}\b', 'AA:BB:CC:DD:EE:FF', text)
    text = re.sub(r'"(authToken|cloudAuth|challengeSecret|password|psk|token)"\s*:\s*"[^"]*"', r'"\1":"MASKED"', text)
    return text

def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    root, out = sys.argv[1], sys.argv[2]
    v2 = "--v2" in sys.argv
    res = os.path.join(root, "resources")
    files = {}
    for name in ("DeviceList", "FunctionList", "ProtocolList", "ActivityList", "MapList", "AutomationConfig"):
        files[name + ".json"] = mask(read(os.path.join(res, name + ".json"), "{}"))
    files["mqtt-config.json"] = '{"enabled":false,"broker":{"host":"192.0.2.5","password":"MASKED"},"baseTopic":"harmony/hub"}'
    files["wpa_supplicant.conf"] = 'network={\n  ssid="MASKED"\n  psk="MASKED"\n}\n'
    files["bt-devices.json"] = mask(read(os.path.join(root, "codex", "bt-devices.json"), '{"version":1,"devices":[]}'))
    files["activity-restrictions.json"] = '{"version":1,"activities":{}}'
    files["cloud-blocker.conf"] = "1\n"
    bundle = {"format": "harmony-owner-bundle-v2", "files": files}
    if not v2:
        bundle = {"format": "harmony-owner-bundle-v3", "formatVersion": 3, "source": {"hubId": "15390924"}, "files": files}
        tz = read(os.path.join(root, "codex", "timezone.conf"))
        if tz: files["timezone.conf"] = tz
        for name in ("two_screen.conf", "multi_remote.conf"):
            v = read(os.path.join(root, "codex", name))
            if v is not None: files[name] = v
        for name in sorted(os.listdir(res)):
            p = os.path.join(res, name)
            if name in ("Settings.json", "ContentUser.json", "CapabilityList.json") or re.fullmatch(r"C[DS]_\d+\.json", name):
                files["resources/" + name] = mask(read(p))
            elif re.fullmatch(r"\d+_[A-Za-z0-9-]+(_small)?\.png", name):
                with open(p, "rb") as f:
                    files["resources/" + name] = base64.b64encode(f.read()).decode()
        files["resources/index.json"] = "{}"
        # Same-hub-only settings: masked like the rest (the webos client key
        # is the last TSV field). The Android TV private key is masked by
        # omission; its certificates are public and ride along as base64.
        for name in ("bthid_target", "bthid_profile", "usb_eth.conf"):
            v = read(os.path.join(root, "codex", name))
            if v: files[name] = mask(v)
        def mask_webos_tsv(text):
            lines = []
            for line in mask(text).splitlines():
                fields = line.split("\t")
                if len(fields) >= 6: fields[5] = "MASKED"
                lines.append("\t".join(fields))
            return "\n".join(lines) + ("\n" if text.endswith("\n") else "")
        for folder in ("androidtv", "webos"):
            folder_path = os.path.join(root, "codex", folder)
            if not os.path.isdir(folder_path): continue
            for name in sorted(os.listdir(folder_path)):
                p = os.path.join(folder_path, name)
                if os.path.islink(p) or not os.path.isfile(p): continue
                if name == "client.key.der": continue
                if os.path.getsize(p) == 0 or os.path.getsize(p) > 2 * 1024 * 1024: continue
                if name.endswith(".der"):
                    with open(p, "rb") as f:
                        files[folder + "/" + name] = base64.b64encode(f.read()).decode()
                elif name.endswith(".tsv"):
                    text = read(p)
                    files[folder + "/" + name] = mask_webos_tsv(text) if folder == "webos" else mask(text)
        files["account/Context.json"] = '{"AccountId-":0}'
        files["account/preferences"] = '{"mode":3,"remoteId":15390924,"authToken":"MASKED"}'
        files["account/statedigest"] = '{"activityId":"-1","activityStatus":0}'
        files["account/policymgr.json"] = '{"default_hbus_http":{"hardExpires":"never"}}'
    with open(out, "w") as f:
        json.dump(bundle, f, separators=(",", ":"))
    print(out, os.path.getsize(out), "bytes")

main()
