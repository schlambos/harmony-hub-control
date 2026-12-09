# Example: LAN dimmer

From the repository root, with Zig 0.16.0 on `PATH`:

```sh
sh examples/lan-dimmer/build.sh /path/to/lan-dimmer.mpk
```

Install the package in **Settings → Plugins** or with
`/data/codex/bin/plugin-service --install /path/to/lan-dimmer.mpk` over SSH.
Choose the LAN dimmer type and give it a name and an IPv4 address. It does
not require pairing. On a test host that runs the worker and fixture in the
same network namespace, `python3 examples/lan-dimmer/fake_device.py` and
`127.0.0.1` provide a local device. The example ships as source and is
never installed by default.

The independent device protocol is HTTP on TCP 8383. There are three
zero-body POSTs: `/toggle` switches between zero and 50, `/raise` adds 10
up to 100, and `/lower` subtracts 10 down to zero. The reply is a JSON object
with an integer `level` from 0 through 100. GET `/level` reads it. Toggle is
a one-shot command; increments and decrements may be repeated by the remote.
