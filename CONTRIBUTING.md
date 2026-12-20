# Contributing

This project is intended for a small trusted team working on a rooted Harmony
Hub replacement runtime.

## Rules

- Keep the repository focused on the post-root web UI and runtime.
- Do not add rooting tools, vulnerability writeups, firmware dumps, or device
  backups.
- Do not commit SSH keys, MQTT passwords, Home Assistant tokens, hub-specific
  credentials, or personal network details.
- Keep the HTML page unauthenticated unless the team explicitly decides to
  change the product policy.
- Prefer small pull requests with a short test note.
- The hub HTTP server (`codex_webui`) lives as separate GNU99 C modules under
  `payload/source/webui/` (`main.c` + core/route modules) with a fixed link
  order in `payload/source/webui/SOURCES`. Keep generated asset headers
  included only from `payload/source/webui/assets.c`, add any new `.c` file to
  `SOURCES`, and run `sh tools/repin.sh codex_webui` after C or web UI edits.

## Branch flow

- Open Melodious 2.x fixes, features, and framework improvements against `main`.
- Open Melodious 3.0 work (Linux 6.18 and larger architecture changes) against
  `next`. Keep `next` current by merging `main` into it regularly. `next`
  merges back only when 3.0 ships.

See [Continuous integration](docs/CI.md) for workflow triggers and local checks.

Before handing a change to someone else, run at least:

```powershell
.\install_webui.ps1 -HubHost <test-hub-ip> -KeyPath "$env:USERPROFILE\.ssh\<root-key-file>"
```

Then verify the page loads, the relevant feature works, and rollback still
finds the hub-side backup.
