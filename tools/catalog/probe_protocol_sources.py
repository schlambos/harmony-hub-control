#!/usr/bin/env python3
"""Ask Logitech, read-only, where a catalog device's IR protocols can come from.

    python3 tools/catalog/probe_protocol_sources.py arcam avr390

It signs in like harmony_catalog.py (saved tokens first), downloads the
device's commands, works out which protocols they use, and then tries every
read operation in Logitech's discovery list that could carry protocol
records. For each attempt it prints the HTTP status and which needed
protocols came back, then a verdict per protocol. Nothing is created or
changed in your account: every call here is a Get/List read.

Redacted responses go to --output (default /tmp/melodious-protocol-probe)
so they can be read afterwards; the account id never appears in them.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import urllib.parse
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from harmony_catalog import (  # noqa: E402
    DEFAULT_TOKEN_FILE,
    CatalogError,
    GlobalCatalogClient,
    JsonClient,
    client_id,
    ensure_session,
    is_valid_protocol_record,
    preferred_catalog_address,
    redact,
    search_matches,
)

USER_PROTOCOL_LIST = "UserAccountDirector/ProtocolList"
DEVICE_PROTOCOL_LIST = "DeviceManager/ProtocolList"
BY_ACCOUNT_AND_GLOBAL_ID = "DeviceManager/GetGlobalDevicesByAccountAndGlobalDeviceID"
API_HEADERS = {"x-logitech-api-version": "1"}


def needed_protocols(commands: object) -> dict[int, str]:
    """ProtocolId -> protocol name for every G:<name>: KeyCode command."""
    needed: dict[int, str] = {}
    for cmd in commands if isinstance(commands, list) else []:
        if not isinstance(cmd, dict):
            continue
        keycode, pid = cmd.get("KeyCode"), cmd.get("ProtocolId")
        if not (isinstance(keycode, str) and keycode.startswith("G:")):
            continue
        if isinstance(pid, int) and not isinstance(pid, bool) and pid > 0:
            needed.setdefault(pid, keycode[2:].split(":", 1)[0])
    return needed


def protocol_records(value: object) -> list[dict]:
    """Every dict anywhere in `value` whose __type mentions Protocol."""
    found: list[dict] = []
    if isinstance(value, dict):
        if "Protocol" in str(value.get("__type", "")):
            found.append(value)
        for item in value.values():
            found.extend(protocol_records(item))
    elif isinstance(value, list):
        for item in value:
            found.extend(protocol_records(item))
    return found


def protocol_keys(value: object) -> set[str]:
    """Key names anywhere in `value` that mention protocol."""
    keys: set[str] = set()
    if isinstance(value, dict):
        for key, item in value.items():
            if "protocol" in str(key).lower():
                keys.add(str(key))
            keys |= protocol_keys(item)
    elif isinstance(value, list):
        for item in value:
            keys |= protocol_keys(item)
    return keys


def _account_url(template: str, account_id: str) -> str:
    return re.sub(r"\{accountId\}|%7BaccountId%7D", urllib.parse.quote(account_id, safe=""),
                  template, flags=re.IGNORECASE)


def attempts(operations: dict, account_id: str, global_id) -> list[tuple[str, str, str, str, object]]:
    """(operation, method, shown url, real url, body) for each read to try.
    Operations missing from discovery are skipped and reported by the caller."""
    plan = []
    for identifier in (USER_PROTOCOL_LIST, DEVICE_PROTOCOL_LIST):
        op = operations.get(identifier)
        if op is None:
            continue
        for json2 in (True, False):
            shown = preferred_catalog_address(op.endpoint(json2=json2))
            plan.append((identifier, "GET", shown, _account_url(shown, account_id), None))
    op = operations.get(BY_ACCOUNT_AND_GLOBAL_ID)
    if op is not None:
        # Discovery's Address already ends in the operation and its query
        # (".../json/GetGlobalDevicesByAccountAndGlobalDeviceID?accountId={accountId}"),
        # so the Name is not appended. The body shape is unknown (no stock
        # client calls it); try the shapes the sibling Get operations take.
        base = preferred_catalog_address(op.address)
        for shown in (base, base.replace("/json/", "/json2/")):
            real = _account_url(shown, account_id)
            plan.append((BY_ACCOUNT_AND_GLOBAL_ID, "POST", shown, real, [global_id]))
            plan.append((BY_ACCOUNT_AND_GLOBAL_ID, "POST", shown, real, {"globalDeviceIds": [global_id]}))
            plan.append((BY_ACCOUNT_AND_GLOBAL_ID, "POST", shown, real, {"globalDeviceId": global_id}))
        sep = "&" if "?" in base else "?"
        shown = f"{base}{sep}globalDeviceId={global_id}"
        plan.append((BY_ACCOUNT_AND_GLOBAL_ID, "GET", shown, _account_url(shown, account_id), None))
    return plan


def _scrub(value: object, account_id: str) -> object:
    text = json.dumps(redact(value), ensure_ascii=False)
    if account_id:
        text = text.replace(account_id, "[ACCOUNT]")
    return json.loads(text)


def probe(client, catalog: GlobalCatalogClient, account_id: str, global_id, needed: dict[int, str],
          out_dir: Path | None, emit=print) -> dict[int, list[str]]:
    """Run every attempt; return ProtocolId -> list of 'operation (METHOD url)' that delivered it."""
    operations = catalog.operations()
    delivered: dict[int, list[str]] = {pid: [] for pid in needed}
    for identifier in (USER_PROTOCOL_LIST, DEVICE_PROTOCOL_LIST, BY_ACCOUNT_AND_GLOBAL_ID):
        if identifier not in operations:
            emit(f"  {identifier}: not in Logitech's discovery list for this sign-in; skipped")
    token = catalog._bearer
    for n, (identifier, method, shown, real, body) in enumerate(attempts(operations, account_id, global_id), 1):
        try:
            if method == "GET":
                status, payload = client.get(real, token=token, headers=API_HEADERS)
            else:
                status, payload = client.post(real, body, token=token, headers=API_HEADERS)
        except CatalogError as error:
            emit(f"  [{n}] {identifier} {method} {shown}: {error}")
            continue
        records = [r for r in protocol_records(payload) if isinstance(r.get("Id-"), int)]
        valid = {r["Id-"]: r for r in records if is_valid_protocol_record(r)}
        hits = sorted(pid for pid in needed if pid in valid)
        label = f"{identifier} ({method} {shown}" + (f" body {json.dumps(body)}" if body is not None else "") + ")"
        for pid in hits:
            delivered[pid].append(label)
        message = payload.get("Message") if isinstance(payload, dict) else None
        keys = sorted(protocol_keys(payload) - {"__type"})
        emit(f"  [{n}] {label}: HTTP {status}"
             + (f" \"{str(message)[:120]}\"" if message else "")
             + f"; {len(records)} protocol records ({len(valid)} usable)"
             + (f"; needed found: {', '.join(f'{needed[p]} ({p})' for p in hits)}" if hits else "; needed found: none")
             + (f"; protocol keys seen: {', '.join(keys)}" if keys else ""))
        if out_dir is not None:
            out_dir.mkdir(parents=True, exist_ok=True)
            (out_dir / f"attempt-{n:02d}.json").write_text(json.dumps({
                "operation": identifier, "method": method, "url": shown, "body": body,
                "status": status, "response": _scrub(payload, account_id),
            }, ensure_ascii=False, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return delivered


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("manufacturer")
    parser.add_argument("model")
    parser.add_argument("--pick", type=int, default=0, help="which search match to use (default 0; see harmony_catalog.py --list)")
    parser.add_argument("--output", default="/tmp/melodious-protocol-probe", help="where redacted responses go")
    args = parser.parse_args(argv)
    out_dir = Path(args.output).expanduser()
    try:
        with JsonClient() as client:
            session = ensure_session(client, DEFAULT_TOKEN_FILE, client_id())
            catalog = GlobalCatalogClient(client, session)
            catalog.signin()
            matches = search_matches(catalog.search(args.manufacturer, args.model))
            if not 0 <= args.pick < len(matches):
                print(f"No catalog match {args.pick} for {args.manufacturer} {args.model} ({len(matches)} matches).")
                return 1
            match = matches[args.pick]
            global_id = match.get("Id-")
            devices = catalog.global_devices([global_id])
            if not isinstance(devices, list) or not devices or not isinstance(devices[0], dict):
                raise CatalogError("GetGlobalDevices did not return the device")
            device = devices[0]
            commands = catalog.global_language_commands(device.get("DefaultGlobalLanguageVersionId"))
            needed = needed_protocols(commands)
            print(f"Device: {match.get('Manufacturer', '')} {match.get('DeviceModel', '')} (global id {global_id}), "
                  f"{len(commands) if isinstance(commands, list) else 0} commands.")
            print("Needs: " + (", ".join(f"{name} ({pid})" for pid, name in sorted(needed.items())) or "no protocols"))
            device_keys = sorted(protocol_keys(device) | protocol_keys(commands))
            device_records = protocol_records(device) + protocol_records(commands)
            print(f"Device package itself: {len(device_records)} protocol records; protocol keys: {', '.join(device_keys) or 'none'}")
            print("Attempts (all reads):")
            delivered = probe(client, catalog, session.account_id, global_id, needed, out_dir)
    except CatalogError as error:
        print(f"probe_protocol_sources: {error}", file=sys.stderr)
        return 1
    print("Verdict:")
    for pid, name in sorted(needed.items()):
        sources = delivered.get(pid) or []
        print(f"  {name} ({pid}): " + (f"FETCHED from {sources[0]}" + (f" (+{len(sources) - 1} more)" if len(sources) > 1 else "")
                                       if sources else "NOT returned by any read operation"))
    print(f"Redacted responses: {out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
