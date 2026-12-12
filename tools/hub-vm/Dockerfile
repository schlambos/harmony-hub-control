# Linux build host for the hub-vm Malta kernel (build-kernel.sh).
# Base image and cross-compiler versions are pinned; build-kernel.sh checks
# the compiler version again. Runs natively on arm64 or amd64 Docker.
FROM ubuntu:24.04@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        bc bison flex make gcc libc6-dev libssl-dev libelf-dev perl python3 cpio xz-utils patch \
        ca-certificates curl file kmod \
        gcc-13-mips-linux-gnu=13.3.0-6ubuntu2~24.04cross1 libc6-dev-mips-cross \
    && rm -rf /var/lib/apt/lists/* \
    && for t in gcc cpp gcc-ar gcc-nm gcc-ranlib; do \
        ln -s /usr/bin/mips-linux-gnu-$t-13 /usr/local/bin/mips-linux-gnu-$t; done
