# Fire TV inject helper (third-party)

The on-device helper the Fire TV plugin pushes to the TV and runs as the ADB
shell user. It listens on TCP 16999 for one command per line
(`KEY <keycode>`, `DOWN <keycode>`, `UP <keycode>`, `STATE`) and injects
Android key events via `InputManager.injectInputEvent`, which is roughly
15 ms per key instead of about a second for a fresh `adb shell input`.

- Upstream: <https://github.com/mohnen/ha-firetv-rest-remote>
  (`device/InjectServer.java`, `device/inject.jar`), by Markus Mohnen.
- Licence: MIT — see `LICENSE.upstream` (Copyright (c) 2026 Markus Mohnen).
  Reuse was permitted by the author on 2026-12-12
  (<https://github.com/mohnen/ha-firetv-rest-remote/issues/1#issuecomment-7657878014>).
- Pinned upstream commit:
  `7c4eead9915bc574fb0c500bc98e9d826f4a1b6d`
- Pinned jar: the upstream `inject.jar`, shipped **byte for byte**
  (SHA-256 `2a291260deaee3f85f98feb5a6dfca97fe04d8f86e45b79fbdf33860e35bf5f9`,
  3965 bytes). We verified `InjectServer.java` compiles and dexes with a
  current `javac`/`d8`, but the result is not byte-identical to upstream's
  (different d8 version), so the upstream jar — the one tested on a Fire TV
  Omni — is shipped as-is rather than a rebuild.
- The worker checks this SHA-256 on the TV after pushing and only re-pushes
  when it differs.

`tools/plugins/build_plugin.sh … --embed firetv_jar=third_party/firetv-inject/inject.jar`
embeds `inject.jar` into the plugin worker at build time; nothing here is read from flash at runtime (the plugin
jail has no files).
