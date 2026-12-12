# Linux build and test host for the sprint1 kernel (build.sh, qemu_test.sh).
# Base image and package versions are pinned; build.sh checks the compiler version again.
FROM ubuntu:24.04@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        bc bison flex make gcc libc6-dev libssl-dev libelf-dev perl python3 cpio xz-utils \
        autoconf automake libtool unzip \
        patch bzip2 \
        ca-certificates curl file kmod device-tree-compiler squashfs-tools \
        e2fsprogs dosfstools fdisk util-linux \
        gcc-13-mips-linux-gnu=13.3.0-6ubuntu2~24.04cross1 libc6-dev-mips-cross \
        u-boot-tools=2025.10-0ubuntu0.24.04.4 \
        qemu-system-mips=1:8.2.2+ds-0ubuntu1.20 \
    && rm -rf /var/lib/apt/lists/* \
    && for t in gcc cpp gcc-ar gcc-nm gcc-ranlib; do \
        ln -s /usr/bin/mips-linux-gnu-$t-13 /usr/local/bin/mips-linux-gnu-$t; done
