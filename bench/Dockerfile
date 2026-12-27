# bench/Dockerfile — full multi-language benchmark toolchain.
#
# Separate from the dev image (../Dockerfile): much heavier (~3-4 GB) because it
# installs .NET, Rust, Go, and a JDK on top of the kama build toolchain. Based on the
# Emscripten SDK image (multi-arch: builds on Apple-Silicon podman) which already
# provides node + clang + python3 + emcc.
#
# Build:  bench/run build-image
#
# NOTE: use a multi-arch tag. `:latest` publishes arm64 so it runs NATIVELY on
# Apple-Silicon podman — pinned tags like :3.1.74 are amd64-only and would run
# under slow qemu emulation (which crashes rustc-LTO and `dotnet publish`).
FROM emscripten/emsdk:latest

ARG DEBIAN_FRONTEND=noninteractive
ARG TARGETARCH

# kama build deps + native toolchains + Lua + JDK + measurement tools.
# OpenJDK apt packages are arch-aware, so no TARGETARCH handling is needed. Java 21 is the
# LTS bundled by current Minecraft (Java Edition, 1.20.5+) — the standard HotSpot JVM we
# benchmark. If the base distro's repos ever lack openjdk-21, fall back to default-jdk-headless.
RUN apt-get update && apt-get install -y --no-install-recommends \
      bison flex make clang \
      gcc g++ \
      lua5.4 \
      openjdk-21-jdk-headless \
      time hyperfine \
      procps util-linux \
      curl ca-certificates xz-utils \
 && rm -rf /var/lib/apt/lists/*

# Go (official tarball; arch-aware). The peers are measured on their CURRENT stable release, not the one that was
# current when this file was written: a two-year-old Go or Rust would make every comparison against them flattering.
ARG GO_VERSION=1.27.3
RUN set -eux; \
    case "${TARGETARCH:-arm64}" in arm64) GOARCH=arm64;; *) GOARCH=amd64;; esac; \
    curl -fsSL "https://go.dev/dl/go${GO_VERSION}.linux-${GOARCH}.tar.gz" | tar -C /usr/local -xz
ENV PATH="/usr/local/go/bin:${PATH}" \
    GOTOOLCHAIN=local GOCACHE=/tmp/gocache GOPATH=/tmp/go

# Rust (rustup, minimal profile). At least the cargo that wrote bench/server/rust/Cargo.lock: current hyper-util and
# syn are edition 2024, which a 1.79 cargo cannot even parse.
ENV RUSTUP_HOME=/opt/rustup CARGO_HOME=/opt/cargo
RUN curl -fsSL https://sh.rustup.rs | sh -s -- -y --profile minimal --default-toolchain 1.97.1
ENV PATH="/opt/cargo/bin:${PATH}"

# KR-243's tokio arm: its crates, fetched once here from the committed lock, so a server run needs no network.
COPY bench/server/rust/Cargo.toml bench/server/rust/Cargo.lock /tmp/server-rust/
RUN mkdir -p /tmp/server-rust/src && echo 'fn main() {}' > /tmp/server-rust/src/main.rs \
 && cd /tmp/server-rust && cargo fetch --locked && rm -rf /tmp/server-rust

# .NET SDK (official install script; arch-aware).
RUN curl -fsSL https://dot.net/v1/dotnet-install.sh -o /tmp/dotnet-install.sh \
 && bash /tmp/dotnet-install.sh --channel 8.0 --install-dir /opt/dotnet \
 && rm /tmp/dotnet-install.sh
ENV PATH="/opt/dotnet:${PATH}" \
    DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1

# TypeScript (node comes from emsdk).
RUN npm i -g typescript@5.5.4

# Profiling the server arms (bench/run profile): perf for where the time goes, strace for the system calls. Ubuntu's
# `perf` is a wrapper that wants a linux-tools package for the RUNNING kernel, which a VM's kernel never has, so the
# versioned binary itself goes first on the PATH.
RUN apt-get update && apt-get install -y --no-install-recommends linux-tools-generic strace \
 && rm -rf /var/lib/apt/lists/* \
 && ln -s "$(ls -d /usr/lib/linux-tools/*/perf | head -1)" /usr/local/bin/perf

# Blood. Pre-alpha with no compatibility before 1.0, so the version and each tarball's
# digest are pinned here; moving them means re-checking bench/src/blood.
ARG BLOOD_VERSION=0.0.24
RUN set -eux; \
    case "${TARGETARCH:-arm64}" in \
      arm64) A=linux-arm64;  D=668b100fa33ad18a6ecd06977bf758c0c24eccdcdf2ea8f813d37d83c7f483d9;; \
      *)     A=linux-x86_64; D=e17a873659d8efbc8b772a50fdfda5d4caa34918f03d69b7bbc519028aceda94;; esac; \
    curl -fsSL -o /tmp/blood.tgz "https://github.com/anomalyco/blood/releases/download/v${BLOOD_VERSION}/blood-${BLOOD_VERSION}-$A.tar.gz"; \
    echo "$D  /tmp/blood.tgz" | sha256sum -c -; \
    mkdir -p /opt/blood; tar -xzf /tmp/blood.tgz -C /opt/blood --no-same-owner; rm /tmp/blood.tgz
ENV PATH="/opt/blood:${PATH}"

WORKDIR /work
