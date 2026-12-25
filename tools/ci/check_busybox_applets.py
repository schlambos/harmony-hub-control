#!/usr/bin/env python3
"""[CI] Hub-side shell must only use commands the 3.0 hub actually has.

3.0 replaced the stock BusyBox 1.13.4 and the gap-filling busybox-extra
with one complete BusyBox 1.37 in the slim root's /bin/busybox, and
installed its applet links at the stock locations. The authoritative
applet list is third_party/busybox-1.37.0/applets.txt, generated from the
built binary; this checker fails when a hub script calls a command that is
neither one of those applets, an ash builtin of that build, a payload
binary, a known stock-firmware binary, nor a function the script defines.

It also resolves simple variable indirection (`$BB`, `$SHA256`,
`$INSMOD`, `$K6LOOP`, ...) so a command hidden behind a variable is
checked as the command it runs, and it treats the retired
`busybox-extra` (and a `busybox <applet>` invocation) as the same applet
list. The stock 1.13 rules still live on main for 2.x.

Old 1.13-only workarounds (ls -l size tricks, `which` instead of
`command -v`) are no longer required; the slim root has wc, readlink,
sha256sum and a `command` builtin.
"""
from __future__ import annotations

import ast
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

#: every applet link the complete BusyBox 1.37 build installs. Generated
#: from the built binary (`make install CONFIG_PREFIX=...`) and committed
#: beside its config, patch and README.
APPLET_LIST = REPO / "third_party/busybox-1.37.0/applets.txt"

def _busybox_applets() -> set[str]:
    try:
        lines = APPLET_LIST.read_text(encoding="utf-8").splitlines()
    except OSError:
        lines = []
    return {line.strip().rsplit("/", 1)[-1] for line in lines if line.strip()}

BUSYBOX_APPLETS = _busybox_applets()
#: the BusyBox applet itself (`busybox <applet>`), which applets.txt omits
BUSYBOX_APPLETS.add("busybox")

#: syslogd options that must stay off, as in the stock 1.13.4. With SYSLOGD_CFG, 1.37 quits on Logitech's
#: /etc/syslog.conf (a shell fragment); with REMOTE_LOG, 1.37.0 drops every message it receives unless -L is
#: given (upstream fc466720, fixed in 1.38.0).
SYSLOGD_OFF = ("CONFIG_FEATURE_SYSLOGD_CFG", "CONFIG_FEATURE_REMOTE_LOG")
BUSYBOX_CONFIG = REPO / "third_party/busybox-1.37.0/busybox.config"

#: the applets 3.0 depends on by name (see docs/BUSYBOX.md). `command` is an
#: ash builtin, checked through ASH_BUILTINS below.
REQUIRED_APPLETS = {
    "ash", "sh", "init", "udhcpc", "sed", "awk", "mkdir", "insmod",
    "rmmod", "lsmod", "losetup", "sha256sum", "wc", "readlink", "ls",
}

#: ash builtins of the complete 1.37 build (SHELL_ASH, ASH_BASH_COMPAT and
#: ASH_CMDCMD). `command` and `source` are builtins here; on 1.13 they were
#: not, which is why the old checker could not allow them.
ASH_BUILTINS = set(
    ". : [ alias break cd command continue echo eval exec exit export false "
    "getopts hash local printf pwd read readonly return set shift source test "
    "times trap true type ulimit umask unalias unset wait".split()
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

# Present only on an upgraded 2.x hub whose legacy TV is not converted yet.
# main() allows these names only in payload/scripts/init.sh, nowhere else.
LEGACY_TV_FALLBACK = {"androidtv_service.sh", "webos_service.sh", "codex_androidtv", "codex_webos"}

# Built on-hub from stock /usr/bin/hal by `codex_usbeth hal-copy` and load-checked
# before moving into place in payload/scripts/rcS.local (#783).
RCS_LOCAL_BUILT = {"hal_remotes.codex-new"}

# Command-position words that must never appear in the installers' remote
# shell strings: commands the complete BusyBox 1.37 does not provide (the
# 1.13 list is on main; 3.0 needs none of it).
DENYLIST = set("curl fgrep".split())

# Options the stock BusyBox 1.13 grep rejects ("invalid option"), probed on
# the 2.6.31 hub VM (stock rootfs): -E, -x, -w, -A, -B and -C. hub_update.sh
# used `grep -Fxq` for the held-open check, which then failed on every hub.
# On 3.0 only hub_update.sh still runs on the stock BusyBox, before the hub
# has migrated, so only it is held to this list (STOCK_HUB_SCRIPTS).
STOCK_GREP_MISSING = set("ExwABC")
STOCK_HUB_SCRIPTS = {"hub_update.sh"}

SHELL_KEYWORDS = {
    "if", "then", "else", "elif", "fi", "while", "until", "do", "done",
    "for", "case", "esac", "in", "{", "}", "!", "time", "function",
}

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
    # Every script and helper the release installs by absolute path.
    for sub in ("payload/scripts", "payload/helpers"):
        d = REPO / sub
        if d.is_dir():
            names |= {p.name for p in d.iterdir() if p.is_file()}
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


ASSIGN_RE = re.compile(r"(?:^|[;\n]\s*)(?:local\s+|export\s+|readonly\s+)?([A-Za-z_][A-Za-z0-9_]*)=(\S*)")


def assignments(text: str) -> dict[str, str]:
    """Simple NAME=value assignments, including NAME=${OTHER:-default}.

    Values stay as written; a value that names another variable is resolved
    lazily, so `BB=$BUSYBOX` and `SHA256=${TOOL:-sha256sum}` both work.
    """
    table: dict[str, str] = {}
    for m in ASSIGN_RE.finditer(text):
        value = m.group(2).strip("'\"")
        table[m.group(1)] = value
    return table


def resolve_word(word: str, table: dict[str, str], depth: int = 0) -> str:
    """Resolve $NAME / ${NAME} / ${NAME:-default} against assignments."""
    if depth > 8:
        return word
    m = re.fullmatch(r"\$\{?([A-Za-z_][A-Za-z0-9_]*)(?::-([^}]*))?\}?", word)
    if not m:
        return word
    name, default = m.group(1), m.group(2)
    value = table.get(name)
    if value is None or value == "":
        return default if default is not None else word
    return resolve_word(value, table, depth + 1)


def command_tokens(words: list[str], table: dict[str, str]) -> tuple[int, list[str]] | None:
    """Skip assignments/keywords, resolving a $VARIABLE command word.

    Returns (index into words, resolved words from that point). A variable
    that expands to `busybox applet` (or `busybox-extra applet`) yields both
    tokens, so the applet check below sees the real command.
    """
    i = 0
    while i < len(words):
        w = words[i]
        if re.match(r"^[A-Za-z_][A-Za-z0-9_]*=", w):
            i += 1
        elif w in SHELL_KEYWORDS:
            i += 1
        elif re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", w) and i + 1 < len(words) and words[i + 1] == "()":
            return None
        else:
            resolved = resolve_word(w, table)
            if resolved != w and resolved.split():
                return i, resolved.split() + words[i + 1:]
            return i, words[i:]
    return None


def check_shell_text(label: str, text: str, allowed: set[str], findings: list[str],
                     stock_grep: bool = False) -> None:
    table = assignments(text)
    functions = defined_functions(text)
    for lineno, words in segments(text):
        got = command_tokens(words, table)
        if got is None:
            continue
        _, rest_words = got
        word = rest_words[0]
        rest = rest_words[1:]
        if not plausible_command(word) or word in functions:
            continue
        if word == "busybox" or word.endswith("/busybox"):
            applet = rest[0] if rest else ""
            if applet and not applet.startswith("-") and applet not in BUSYBOX_APPLETS:
                findings.append(f"{label}:{lineno}: `busybox {applet}` is not a BusyBox 1.37 applet")
            continue
        if word == "busybox-extra" or word.endswith("/busybox-extra"):
            findings.append(
                f"{label}:{lineno}: `{word}` is retired (3.0 has one BusyBox: /bin/busybox)")
            continue
        base = word.rsplit("/", 1)[-1]
        if "/" in word:
            if word.startswith("/pkg/"):
                continue  # payload-installed Lua path
            if word.startswith("/data/codex/") and base in allowed:
                continue  # a payload binary/script this release installs
            if base not in allowed and base not in BUSYBOX_APPLETS:
                findings.append(f"{label}:{lineno}: `{word}` is not on a 3.0 hub")
            continue
        if stock_grep and word == "grep":
            for opt in rest:
                if not opt.startswith("-") or opt == "-" or "$" in opt:
                    continue
                if opt.startswith("--"):
                    continue
                bad = sorted(set(opt[1:]) & STOCK_GREP_MISSING)
                if bad:
                    findings.append(f"{label}:{lineno}: `grep {opt}`: the stock grep has no -{', -'.join(bad)}")
                    break
        if word not in allowed and word not in BUSYBOX_APPLETS:
            findings.append(
                f"{label}:{lineno}: `{word}` is not a BusyBox 1.37 applet, ash builtin, payload or stock-firmware command")


def looks_like_shell(s: str) -> bool:
    # Remote commands in the installers are compound one-liners; plain
    # messages ("free RAM ...", "yes") are not shell and must not be
    # scanned for English words that happen to be applet names.
    return any(sep in s for sep in (";", "||", "&&", " | "))


def check_denylist_text(label: str, text: str, findings: list[str]) -> None:
    """Remote shell strings: flag commands BusyBox 1.37 does not have."""
    if not looks_like_shell(text):
        return
    table = assignments(text)
    for lineno, words in segments(text):
        got = command_tokens(words, table)
        if got is None:
            continue
        _, rest_words = got
        word = rest_words[0]
        rest = rest_words[1:]
        if not plausible_command(word):
            continue
        if word in ("busybox", "/bin/busybox", "/usr/bin/busybox") and rest:
            applet = rest[0]
            if applet in DENYLIST:
                findings.append(f"{label}:{lineno}: remote shell uses `busybox {applet}`, which BusyBox 1.37 lacks")
            continue
        if word == "busybox-extra" or word.endswith("/busybox-extra"):
            findings.append(f"{label}:{lineno}: remote shell uses retired `busybox-extra`")
            continue
        if word.rsplit("/", 1)[-1] in DENYLIST:
            findings.append(f"{label}:{lineno}: remote shell uses `{word}`, which BusyBox 1.37 lacks")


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
    if not BUSYBOX_APPLETS - {"busybox"}:
        print(f"check_busybox_applets: {APPLET_LIST} is missing or empty")
        return 2
    missing = sorted(REQUIRED_APPLETS - BUSYBOX_APPLETS)
    if missing:
        findings.append(f"{APPLET_LIST}: missing required applets: {', '.join(missing)}")
    config = BUSYBOX_CONFIG.read_text(encoding="utf-8").splitlines()
    findings += [f"{BUSYBOX_CONFIG}: {name} must be off (3.0 has no system log otherwise)"
                 for name in SYSLOGD_OFF if f"# {name} is not set" not in config]
    if "command" not in ASH_BUILTINS:
        findings.append("ASH_BUILTINS: missing the `command` builtin")
    allowed = BUSYBOX_APPLETS | ASH_BUILTINS | payload_basenames() | STOCK_FIRMWARE
    for target in argv[1:] or SHELL_TARGETS:
        p = Path(target)
        target_allowed = allowed
        if p == REPO / "payload/scripts/init.sh":
            target_allowed = allowed | LEGACY_TV_FALLBACK
        elif p == REPO / "payload/scripts/rcS.local":
            target_allowed = allowed | RCS_LOCAL_BUILT
        check_shell_text(str(p), p.read_text(encoding="utf-8", errors="replace"), target_allowed, findings,
                         stock_grep=p.name in STOCK_HUB_SCRIPTS)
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
        print(f"check_busybox_applets: {len(findings)} finding(s); hub-side shell may only use the complete BusyBox 1.37 applets (plus ash builtins, payload and stock-firmware commands). See docs/BUSYBOX.md.")
        return 1
    print("check_busybox_applets: hub-side shell uses only complete-BusyBox-1.37 commands")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
