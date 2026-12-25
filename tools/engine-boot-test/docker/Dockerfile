# engine-boot-test: the tools needed to start the hub's own Lua engine (the
# stock MIPS32 big-endian /usr/bin/lua and luaworks) inside a chroot of the
# stock firmware, under qemu user-mode emulation.
#
# - qemu-user-static: a static qemu-mips, so it still runs after chroot.
# - util-linux: unshare (already in the base image; listed so it stays).
# - iproute2: gives the private network namespace an address to start on.
# - net-tools: route and ifconfig for the real egress guard in --routes.
# - python3: drives codex_webui over HTTP for run.sh --webui (webui_checks.py)
#   from inside the same private network namespace.
#
# Nothing from the firmware or the repository is copied in: both are mounted
# read-only at run time by ../run.sh.
FROM debian:bookworm-slim

RUN apt-get update \
    && apt-get install -y --no-install-recommends qemu-user-static util-linux iproute2 net-tools python3 \
    && rm -rf /var/lib/apt/lists/*
