#!/usr/bin/env python3
"""Turn remote_matrix.py results into the state-by-flow table (matrix.md).

Cell outcomes, per SPRINT 3:
  ok        the remote is set up and in sync
  repaired  the hub repaired the state by itself (the remote then synced)
  told      the user is told exactly what to do (a verdict that names the
            cause and the action, and no factory-reset advice it doesn't need)
  FAIL      silent failure, wrong verdict, needless factory-reset advice, or
            a resync nobody asked for
  n/a       the flow does not apply (no Repair button offered and none needed)

  python3 tools/hub-vm/remote_matrix_report.py [DIR]
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FLOWS = ["pair", "first-sync", "manual-sync", "auto-sync", "change-sync", "reboot-sync", "diagnostic", "repair"]
RESET_WORDS = ("Factory reset", "factory reset", "Factory-reset", "factory-reset")
# Verdicts that tell the user what to do about a hub that is not set up right.
TELLS = {"hub_state_invalid", "account_conflict", "fetch_failed", "no_screen_remote"}
# What a refused save has to say for the person to know what to do next.
SAVE_TELLS = ("The cloud blocker is off", "Turn the cloud blocker on in Settings, System")


def needless_reset(code, detail, expect):
    """Factory-reset advice is only right for a true account conflict."""
    if not any(w in (detail or "") for w in RESET_WORDS):
        return False
    return not (code == "account_conflict" and expect == "told_reset")


def dead_end(detail):
    """A verdict whose only action is 'attach this report' tells the user nothing to do."""
    d = detail or ""
    return "Attach this report" in d and not any(
        w in d for w in ("Repair hub setup", "Turn the cloud blocker", "lift it off", "Lift the remote",
                         "set it back on", "Settings, System"))


def told(rec):
    v = rec.get("diag_capture", {})
    return v.get("verdict") in TELLS and not dead_end(v.get("detail"))


def cell(rec, flow):
    c = rec.get("cells", {}).get(flow, {})
    res = c.get("result") or []
    synced = rec.get("self_repaired") and "repaired" or "ok"
    if flow in ("pair", "first-sync", "manual-sync"):
        r = res[0] if res else "none"
        if r in ("synced", "paired"):
            return synced, r
        return ("told" if told(rec) else "FAIL"), r
    if flow == "auto-sync":
        r = res[0] if res else "none"
        # Nothing changed: anything that fetches is a resync nobody asked for.
        if r in ("unchanged", "nothing_to_fetch"):
            return "ok", r
        if cell(rec, "first-sync")[0] in ("told", "FAIL"):
            return cell(rec, "first-sync")[0], r
        if r == "synced":
            return "FAIL", "unasked resync"
        return cell(rec, "first-sync")[0] if cell(rec, "first-sync")[0] == "told" else "FAIL", r
    if flow == "change-sync":
        # After a save the remote must pull exactly once, then be quiet.
        if res[:1] == ["synced"] and all(x in ("unchanged", "nothing_to_fetch") for x in res[1:]):
            return synced, ",".join(res)
        first = cell(rec, "first-sync")[0]
        if first == "told":
            return "told", ",".join(res)
        # A save the hub refuses in cloud mode is right to refuse: the cell is
        # "told" when the answer says what that means and what to do.
        save = c.get("save") or {}
        if save.get("http") == 503 and all(w in (save.get("error") or "") for w in SAVE_TELLS):
            return "told", "save refused: " + (save.get("error") or "")[:60]
        return "FAIL", "%s (save: %s %s)" % (",".join(res) or "none", save.get("http"), (save.get("error") or "")[:70])
    if flow == "reboot-sync":
        if not res:
            return "FAIL", "none"
        if cell(rec, "first-sync")[0] in ("told", "FAIL"):
            return cell(rec, "first-sync")[0], ",".join(res)
        if any(x == "synced" for x in res):
            return "FAIL", "unasked resync: " + ",".join(res)
        if all(x in ("unchanged", "nothing_to_fetch") for x in res):
            return "ok", ",".join(res)
        first = cell(rec, "first-sync")[0]
        return ("told" if first == "told" else "FAIL"), ",".join(res)
    if flow == "diagnostic":
        code = rec.get("diag_capture", {}).get("verdict")
        detail = rec.get("diag_capture", {}).get("detail", "")
        idle = rec.get("diag_idle", {}).get("verdict")
        first = (rec.get("cells", {}).get("first-sync", {}).get("result") or ["none"])[0]
        if needless_reset(code, detail, rec.get("expect")):
            return "FAIL", "%s + needless factory reset" % code
        if first == "synced":
            return ("ok" if code == "completed" else "FAIL"), "%s (idle %s)" % (code, idle)
        return ("told" if told(rec) else "FAIL"), "%s (idle %s)%s" % (
            code, idle, " dead end: only 'attach this report'" if dead_end(detail) else "")
    if flow == "repair":
        if c.get("offered") is False:
            first = (rec.get("cells", {}).get("first-sync", {}).get("result") or ["none"])[0]
            if first == "synced":
                return "n/a", "not needed"
            return ("told" if told(rec) else "FAIL"), "not offered"
        r = (c.get("result") or ["none"])[0]
        return ("repaired" if r == "synced" else "FAIL"), "repair -> %s" % r
    return "?", ""


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "work", "remote-matrix")
    recs = []
    for name in sorted(os.listdir(d)):
        if name.endswith(".json"):
            with open(os.path.join(d, name)) as f:
                recs.append(json.load(f))
    counts = {}
    lines = ["| state | " + " | ".join(FLOWS) + " |", "|---" * (len(FLOWS) + 1) + "|"]
    notes = []
    for rec in recs:
        if rec.get("error"):
            lines.append("| %s | %s |" % (rec["state"], " | ".join(["error"] * len(FLOWS))))
            notes.append("- %s: %s" % (rec["state"], rec["error"]))
            continue
        row = []
        for fl in FLOWS:
            o, why = cell(rec, fl)
            counts[o] = counts.get(o, 0) + 1
            row.append(o)
            if o == "FAIL":
                notes.append("- %s / %s: %s" % (rec["state"], fl, why))
        lines.append("| %s | %s |" % (rec["state"], " | ".join(row)))
    out = "\n".join(lines) + "\n\nCounts: " + ", ".join("%s %d" % kv for kv in sorted(counts.items())) + \
        "\n\nFailures:\n" + "\n".join(notes) + "\n"
    with open(os.path.join(d, "matrix.md"), "w") as f:
        f.write(out)
    print(out)


if __name__ == "__main__":
    main()
