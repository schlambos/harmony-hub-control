#!/usr/bin/env python3
"""[CI] Hub-side shell must only use commands the stock hub actually has.

The hub's BusyBox 1.13 has 63 applets (the symlinks in /bin, /usr/bin,
/sbin, /usr/sbin on a stock hub; there is no `--list`, and wc/head/tail/
sort/stat/df/mktemp/find/tar/timeout/grep -E/sync/... are not among
them). Scripts that call a missing applet fail silently there: rc1's
codex_breadcrumb.sh sized its log with `wc -c`, never trimmed, and
filled 494 KB of Hub 1's 5 MiB data partition, which then broke the
desktop install. This check scans every hub-side shell script (and the
remote shell strings in install_webui.py/.ps1, denylist mode) and fails
when a command is neither a stock applet, an ash builtin of the hub's
sh, a payload binary, a known stock-firmware binary, nor a function the
script defines itself. `grep -E`/`egrep` and `busybox <applet>` with a
missing applet are flagged too; `/data/codex/bin/busybox-extra <cmd>`
is checked against busybox-extra's own applet list (docs/BUSYBOX.md).

The stock lists below were probed live on Hub 1 (2026-12-11):
`ls -l` of the bin dirs filtered to `-> busybox` for applets, and
`PATH=/nonexistent /bin/sh -c 'type <name>'` for builtins (printf, echo,
test, true, false, local, type, hash, wait, ulimit, alias, unalias are
builtins; getopts, jobs, bg, fg and command are NOT).
"""
from __future__ import annotations

import ast
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

STOCK_APPLETS = set(
    "insmod awk pidof chmod ifconfig id top cp sleep ifup grep md5sum renice nice "
    "cut kill killall init time mount ln syslogd run-parts unzip ls halt [[ sh "
    "umount [ mkdir sed ifdown test mv klogd rm hostname ps cat route vi dmesg "
    "touch rmmod getty expr modprobe reboot tr which uname logread udhcpc lsmod "
    "ash ping login poweroff date dirname echo".split()
)

ASH_BUILTINS = set(
    ". : [ alias break cd continue echo eval exec exit export false hash local "
    "printf pwd read readonly return set shift test times trap true type ulimit "
    "umask unalias unset wait".split()
)

# Stock firmware binaries (real files, not busybox applets) that hub-side
# scripts legitimately run. Verified present on Hub 1 (2026-12-11) in
# /bin, /usr/bin, /sbin or /usr/sbin, except nart/iperf: rcS.local calls
# them only behind [ -e ... ] guards (absent on some hub revisions).
STOCK_FIRMWARE = {
    "hciconfig", "hciattach", "bccmd", "memtester", "netmonitor", "wpa_cli",
    "wpa_supplicant", "wlanconfig", "iwconfig", "iwpriv", "nart", "iperf",
    # Defined by the stock /etc/init.d/rcS, which sources rcS.local.
    "load_modules",
}

# busybox-extra (BusyBox 1.37.0, payload/bin/busybox-extra) applets, per
# docs/BUSYBOX.md. Invoking it by its full path is always fine; the applet
# name after it must be one of these (its own --install option aside).
BUSYBOX_EXTRA_APPLETS = set(
    "basename cmp dd df du egrep env false find flock free grep head hexdump "
    "md5sum mkfifo mktemp nohup od pgrep pidof pkill printf readlink realpath "
    "rmdir seq setsid sha256sum sort stat sync tail tee timeout true truncate "
    "uniq uptime usleep watch wc xargs yes arp arping diff fuser gunzip gzip "
    "ip less logger lsof nc netstat nslookup ping strings sysctl tar traceroute "
    "wget".split()
)

# Options the stock BusyBox 1.13 grep rejects ("invalid option"), probed on
# the 2.6.31 hub VM (stock rootfs): -E, -x, -w, -A, -B and -C. hub_update.sh
# used `grep -Fxq` for the held-open check, which then failed on every hub.
STOCK_GREP_MISSING = set("ExwABC")

SHELL_KEYWORDS = {
    "if", "then", "else", "elif", "fi", "while", "until", "do", "done",
    "for", "case", "esac", "in", "{", "}", "!", "time", "function",
}

# Command-position words that must never appear in the installers' remote
# shell strings: applets the stock BusyBox lacks.
DENYLIST = set(
    "wc head tail sort stat mktemp flock df free find tar timeout sha256sum "
    "basename readlink rmdir sync tee seq truncate uniq egrep fgrep env dd "
    "du cmp od hexdump strings yes gzip gunzip wget curl".split()
)

SHELL_TARGETS = sorted(
    [str(p) for p in (REPO / "payload/scripts").glob("*.sh")]
    + [str(REPO / "payload/scripts/rcS.local"),
       str(REPO / "payload/scripts/dropbear"),
       str(REPO / "payload/scripts/dropbearkey"),
       str(REPO / "desktop/src/hub-update/hub_update.sh")]
)
INSTALLER_TARGETS = [REPO / "install_webui.py", REPO / "install_webui.ps1",
                     REPO / "restore_backup.ps1"]


def payload_basenames() -> set[str]:
    names = {p.name for p in (REPO / "payload/bin").iterdir() if p.is_file()}
    # Installed by absolute path from payload/scripts and payload helpers.
    names |= {"codex_breadcrumb.sh", "init.sh", "offline_egress_guard.sh",
              "recovery_ap.sh", "usb_eth_service.sh", "androidtv_service.sh",
              "webos_service.sh", "dropbear", "dropbearkey"}
    return names


def tokenize(text: str):
    """(kind, value, lineno) tokens: WORDs and OPs (NL ; ;; | || && & ( )).

    Quote-aware; comments dropped. $(...) contents are tokenized as
    commands too; $((...)) arithmetic is one opaque word. Redirections
    (<, >, >>, 2>&1, ...) and their target word are dropped.
    """
    tokens = []
    cur: list[str] = []
    cur_line = 1
    line = 1
    i = 0
    in_single = in_double = False
    skip_target = False

    def flush_word():
        nonlocal skip_target
        if cur:
            word = "".join(cur)
            cur.clear()
            if skip_target:
                skip_target = False
            else:
                tokens.append(("WORD", word, cur_line))

    def flush_op(op):
        flush_word()
        tokens.append(("OP", op, line))

    while i < len(text):
        ch = text[i]
        if ch == "\n":
            line += 1
            if in_single or in_double:
                if cur:
                    cur.append(ch)
            else:
                flush_op("NL")
                skip_target = False
            i += 1
            continue
        if in_single:
            if ch == "'":
                in_single = False
            else:
                if not cur:
                    cur_line = line
                cur.append(ch)
            i += 1
            continue
        if in_double:
            if ch == '"':
                in_double = False
            elif ch == "\\" and i + 1 < len(text):
                if not cur:
                    cur_line = line
                cur.append(text[i + 1])
                i += 1
            elif ch == "$" and i + 1 < len(text) and text[i + 1] == "(":
                # Command substitution inside quotes: opaque (nested
                # quotes inside it would otherwise derail quote tracking;
                # the word carries a $ and is skipped as a command).
                if not cur:
                    cur_line = line
                depth = 0
                j = i + 1
                sub_single = sub_double = False
                while j < len(text):
                    cj = text[j]
                    if cj == "\n":
                        line += 1
                    elif sub_single:
                        if cj == "'":
                            sub_single = False
                    elif sub_double:
                        if cj == '"':
                            sub_double = False
                    elif cj == "'":
                        sub_single = True
                    elif cj == '"':
                        sub_double = True
                    elif cj == "(":
                        depth += 1
                    elif cj == ")":
                        depth -= 1
                        if depth == 0:
                            break
                    j += 1
                cur.append("$X")
                i = j
            else:
                if not cur:
                    cur_line = line
                cur.append(ch)
            i += 1
            continue
        # Unquoted.
        if ch == "'":
            in_single = True
            if not cur:
                cur_line = line
        elif ch == '"':
            in_double = True
            if not cur:
                cur_line = line
        elif ch == "#" and not cur:
            while i < len(text) and text[i] != "\n":
                i += 1
            continue
        elif ch == "$" and text[i + 1:i + 3] == "((":
            # Arithmetic expansion: opaque.
            if not cur:
                cur_line = line
            depth = 0
            j = i + 1
            while j < len(text):
                if text[j] == "(":
                    depth += 1
                elif text[j] == ")":
                    depth -= 1
                    if depth == 0:
                        break
                elif text[j] == "\n":
                    line += 1
                j += 1
            cur.append("$X")
            i = j
        elif ch == "$" and i + 1 < len(text) and text[i + 1] == "(":
            if not cur:
                cur_line = line
            cur.append("$(")
            flush_op("(")
            i += 1  # at '('; consumed as the OP next iteration handling below
            i += 1
            continue
        elif ch in "<>":
            # Redirection: drop an fd-number prefix already in cur, the
            # operator run, an optional &fd suffix, else the target word.
            if cur and "".join(cur).isdigit():
                cur.clear()
            else:
                flush_word()
            while i < len(text) and text[i] in "<>":
                i += 1
            if i < len(text) and text[i] == "&":
                i += 1
                while i < len(text) and (text[i].isdigit() or text[i] == "-"):
                    i += 1
                skip_target = False
            else:
                skip_target = True
            continue
        elif ch == ";":
            if i + 1 < len(text) and text[i + 1] == ";":
                flush_op(";;")
                i += 2
            else:
                flush_op(";")
                i += 1
            continue
        elif ch == "|":
            if i + 1 < len(text) and text[i + 1] == "|":
                flush_op("||")
                i += 2
            else:
                flush_op("|")
                i += 1
            continue
        elif ch == "&":
            if i + 1 < len(text) and text[i + 1] == "&":
                flush_op("&&")
                i += 2
            else:
                flush_op("&")
                i += 1
            continue
        elif ch in "()`":
            flush_op("(" if ch == "(" else ")" if ch == ")" else "(")
            i += 1
            continue
        elif ch in " \t\r":
            flush_word()
        elif ch == "\\" and i + 1 < len(text):
            if not cur:
                cur_line = line
            if text[i + 1] == "\n":
                line += 1
            else:
                cur.append(text[i + 1])
            i += 1
        else:
            if not cur:
                cur_line = line
            cur.append(ch)
        i += 1
    flush_word()
    return tokens


def segments(text: str):
    """Yield (lineno, words) command segments, skipping case patterns and
    for-loop headers (their words are not commands)."""
    case_expect_pattern: list[bool] = []
    words: list[str] = []
    seg_line = 1

    def take():
        nonlocal words
        got = (seg_line, words)
        words = []
        return got

    for kind, value, lineno in tokenize(text):
        if kind == "WORD":
            if not words:
                seg_line = lineno
            words.append(value)
            continue
        op = value
        if op == ")":
            if case_expect_pattern and case_expect_pattern[-1]:
                case_expect_pattern[-1] = False
                words = []  # pattern segment: not commands
                continue
            got_line, got = take()
            if got:
                yield got_line, got
            continue
        # Any other operator ends the current segment.
        got_line, got = take()
        if got:
            first = got[0]
            if first == "esac":
                if case_expect_pattern:
                    case_expect_pattern.pop()
                continue
            if case_expect_pattern and case_expect_pattern[-1]:
                continue  # still in a multi-line pattern
            if first == "for":
                continue  # header: `for x in ...` words are not commands
            yield got_line, got
            if first == "case":
                case_expect_pattern.append(True)
                continue
        if op == ";;" and case_expect_pattern:
            case_expect_pattern[-1] = True
    if words:
        yield seg_line, words


def command_word(words: list[str]) -> int | None:
    i = 0
    while i < len(words):
        w = words[i]
        if re.match(r"^[A-Za-z_][A-Za-z0-9_]*=", w):
            i += 1
        elif w in SHELL_KEYWORDS:
            i += 1
        elif re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", w) and i + 1 < len(words) and words[i + 1] == "()":
            return None  # a definition
        else:
            return i
    return None


def defined_functions(text: str) -> set[str]:
    names = set(re.findall(r"(?m)^\s*([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*\)", text))
    return names


def plausible_command(word: str) -> bool:
    if "$" in word or word.startswith("-"):
        return False
    if any(c in word for c in "*?["):
        return False  # a glob/pattern fragment, not a command name
    if word[0].isdigit():
        return False
    return True


def check_shell_text(label: str, text: str, allowed: set[str], findings: list[str]) -> None:
    functions = defined_functions(text)
    for lineno, words in segments(text):
        idx = command_word(words)
        if idx is None:
            continue
        word = words[idx]
        if not plausible_command(word) or word in functions:
            continue
        rest = words[idx + 1:]
        if word in ("busybox", "/bin/busybox", "/usr/bin/busybox"):
            applet = rest[0] if rest else ""
            if applet not in STOCK_APPLETS and applet not in ("sh", "ash"):
                findings.append(f"{label}:{lineno}: `busybox {applet}` is not a stock BusyBox applet")
            continue
        if word == "busybox-extra" or word.endswith("/busybox-extra"):
            applet = rest[0] if rest else ""
            if applet and not applet.startswith("-") and applet not in BUSYBOX_EXTRA_APPLETS:
                findings.append(f"{label}:{lineno}: `{word} {applet}` is not a busybox-extra applet")
            continue
        base = word.rsplit("/", 1)[-1]
        if "/" in word:
            if word.startswith(("/data/codex/", "/pkg/")):
                continue  # payload-installed path; the binary is ours
            if base not in allowed:
                findings.append(f"{label}:{lineno}: `{word}` is not on a stock hub")
            continue
        if word == "grep":
            for opt in rest:
                if not opt.startswith("-") or opt == "-" or "$" in opt:
                    continue
                if opt.startswith("--"):
                    continue
                bad = sorted(set(opt[1:]) & STOCK_GREP_MISSING)
                if bad:
                    findings.append(f"{label}:{lineno}: `grep {opt}`: the stock grep has no -{', -'.join(bad)}")
                    break
            continue
        if word not in allowed:
            findings.append(f"{label}:{lineno}: `{word}` is not a stock BusyBox applet, ash builtin, payload or stock-firmware command")


def looks_like_shell(s: str) -> bool:
    # Remote commands in the installers are compound one-liners; plain
    # messages ("free RAM ...", "yes") are not shell and must not be
    # scanned for English words that happen to be applet names.
    return any(sep in s for sep in (";", "||", "&&", " | "))


def check_denylist_text(label: str, text: str, findings: list[str]) -> None:
    if not looks_like_shell(text):
        return
    for lineno, words in segments(text):
        idx = command_word(words)
        if idx is None:
            continue
        word = words[idx]
        if not plausible_command(word):
            continue
        if word in ("busybox", "/bin/busybox", "/usr/bin/busybox") and idx + 1 < len(words):
            applet = words[idx + 1]
            if applet in DENYLIST:
                findings.append(f"{label}:{lineno}: remote shell uses `busybox {applet}`, which the stock BusyBox lacks")
            continue
        if word == "grep":
            for opt in words[idx + 1:]:
                if opt.startswith("-") and "E" in opt[1:] and "$" not in opt:
                    findings.append(f"{label}:{lineno}: remote shell uses `grep {opt}`, which the stock grep rejects")
                    break
            continue
        if word.rsplit("/", 1)[-1] in DENYLIST:
            findings.append(f"{label}:{lineno}: remote shell uses `{word}`, which the stock BusyBox lacks")


def installer_strings(path: Path) -> list[tuple[int, str]]:
    text = path.read_text(encoding="utf-8", errors="replace")
    found: list[tuple[int, str]] = []
    if path.suffix == ".py":
        tree = ast.parse(text)
        docstring_ids = set()
        for node in ast.walk(tree):
            if isinstance(node, (ast.Module, ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                body = getattr(node, "body", [])
                if body and isinstance(body[0], ast.Expr) and isinstance(body[0].value, ast.Constant):
                    docstring_ids.add(id(body[0].value))  # prose, never a command
        for node in ast.walk(tree):
            if isinstance(node, ast.Constant) and isinstance(node.value, str) and id(node) not in docstring_ids:
                found.append((getattr(node, "lineno", 1), node.value))
    else:  # PowerShell: here-strings and double-quoted strings
        for m in re.finditer(r"@'(.*?)'@", text, re.S):
            found.append((text.count("\n", 0, m.start()) + 1, m.group(1)))
        for m in re.finditer(r'"(?:[^"`\\]|\\.)*"', text):
            found.append((text.count("\n", 0, m.start()) + 1, m.group(0)[1:-1]))
    return found


def main(argv: list[str]) -> int:
    findings: list[str] = []
    allowed = STOCK_APPLETS | ASH_BUILTINS | payload_basenames() | STOCK_FIRMWARE
    for target in argv[1:] or SHELL_TARGETS:
        p = Path(target)
        check_shell_text(str(p), p.read_text(encoding="utf-8", errors="replace"), allowed, findings)
    for path in INSTALLER_TARGETS:
        if not path.exists():
            continue
        for lineno, s in installer_strings(path):
            sub: list[str] = []
            check_denylist_text(f"{path}:{lineno}", s, sub)
            findings.extend(sub)
    for f in findings:
        print(f)
    if findings:
        print(f"check_busybox_applets: {len(findings)} finding(s); hub-side shell may only use the stock BusyBox 1.13 applets (plus ash builtins and payload binaries). See docs/BUSYBOX.md.")
        return 1
    print("check_busybox_applets: hub-side shell uses only stock-hub commands")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
