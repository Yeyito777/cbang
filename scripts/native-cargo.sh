#!/bin/sh
# The WGSL frontend needs Rust >= 1.87. Respect CARGO/RUSTC and handle
# machines where an older system toolchain shadows rustup's stable one.
set -eu
suitable() {
    command -v "${CARGO:-cargo}" >/dev/null &&
    "${RUSTC:-rustc}" --version 2>/dev/null |
        awk -F '[ .]' '/^rustc / {ok = ($2 > 1 || ($2 == 1 && $3 >= 87))} END { exit !ok }'
}
if ! suitable && [ -z "${CARGO:-}${RUSTC:-}" ]; then
    arch=$(uname -m)
    if [ "$arch" = arm64 ]; then arch=aarch64; fi
    for bin in "${RUSTUP_HOME:-$HOME/.rustup}"/toolchains/stable-"$arch"-*/bin; do
        [ -x "$bin/rustc" ] || continue
        PATH="$bin:$PATH"
        export PATH
        break
    done
fi
if ! suitable; then
    [ "$1" = probe ] || echo 'Native GPU builds require Cargo and Rust 1.87 or later. Use NATIVE=0 for the portable build.' >&2
    exit 1
fi
if [ "$1" = probe ]; then echo yes; exit 0; fi
export CARGO_TARGET_DIR="$PWD/build/translator"
exec "${CARGO:-cargo}" "$@" --manifest-path native-shader/Cargo.toml --locked
