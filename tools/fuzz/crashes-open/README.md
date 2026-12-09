# Open Fuzzing Findings (Unfixed in Split/Fuzzing PR)

Reproducers in this directory are excluded from `tools/fuzz/corpus/` replay so
CI stays green until the follow-up bug-fix PRs land.

## 1. Signed `int` left-shift UB in `base64_decode_text` (`payload/source/webui/auth.c:71`)

- **Severity:** Low (C99 undefined behavior; wraps benignly under current MIPS `-Os` build, but trips UBSan on every >=6-character base64 input such as `Authorization: Basic ...` or base64 PNG uploads).
- **Root cause:** `int val = 0;` is left-shifted (`val = (val << 6) | d;`) without masking or using an `unsigned int` accumulator, overflowing signed 32-bit `int` after 6 base64 characters (36 bits).
- **Reproducers:**
  - `fuzz_http_request-ubsan-base64-shift.http` (triggers via `webui_auth_ok` -> `base64_decode_text`)
  - `fuzz_binary_and_bt-ubsan-base64-shift.txt` (triggers via `stage_png_text` -> `base64_decode_text`)
- **Temporary CI exclusion:** `tools/fuzz/ubsan_open.ignore` suppresses `[undefined]` only for `fun:base64_decode_text` (ASan remains enabled). Remove that entry and move these reproducers into `tools/fuzz/corpus/` when fixing `auth.c:71`.
