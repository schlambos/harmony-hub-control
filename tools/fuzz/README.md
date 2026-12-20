# Fuzzing the webui parsers

Seven libFuzzer targets cover the hub HTTP server's untrusted-input parsers
(`payload/source/webui/`). Nothing here is linked into the hub binary;
clang/libFuzzer is host and CI tooling only.

| Target | Covers |
| --- | --- |
| `fuzz_http_request` | `parse_http_request`, `read_request` (socketpair), Content-Length framing, origin/CSRF checks, Basic auth, 1 MiB / 2 MiB body caps |
| `fuzz_form_url` | `url_decode`, `form_value`, `query_value`, `path_is`, NTP/TZ validators |
| `fuzz_semantic_json` | `semantic_json_parse`, semantic equality, activity-restrictions parser |
| `fuzz_adhoc_json` | ad-hoc JSON scanners, catalog import, HA states, favorites, bundle walk/decode, import validators |
| `fuzz_paths_and_pairing` | path validators, pairing templates/SSDP/host allowlist, secret redaction, WPA parsing |
| `fuzz_binary_and_bt` | PNG IHDR, HAL IR timings, WebSocket frames, Bluetooth/Switch 2 parsers |
| `fuzz_remote_diag` | remote setup diagnostics: log line redactor and capture filter, saved-state parsers, capture scanner, verdict, POST body parser |

```sh
# Deterministic seed-corpus replay under ASan+UBSan (any host compiler,
# including Apple Clang); also runs as the fuzz-corpus suite in run_suites.sh
sh tools/fuzz/run_fuzz.sh --corpus-only

# libFuzzer smoke run, 30s per target (Homebrew LLVM on macOS, system clang on Linux)
sh tools/fuzz/run_fuzz.sh --time 30

# Deep run with an evolving, merged corpus cache (what fuzz-nightly.yml does)
sh tools/fuzz/run_fuzz.sh --time 600 --jobs 2 --corpus-dir build/fuzz/corpus-cache --merge
```

Seed corpora live in `corpus/<target>/` (byte-exact; `.gitattributes` marks
them binary). CI runs a ~3-minute smoke run on PRs that touch
`payload/source/webui/` or `tools/fuzz/`, and a nightly 60-minute deep run.

Every corpus file must replay clean under ASan **and** UBSan, with no
allow-list: `run_fuzz.sh` builds every target with
`-fno-sanitize-recover=all`, so one finding fails the run. A finding that is
not fixed yet gets a reproducer committed here as a normal corpus file and an
issue, never an ignore entry.
