#!/bin/sh
# CPU only. Run from the source root.
set -eu
if [ "$(uname -s)" = Darwin ] && [ "${METAL_STAGE_CACHE:-0}" != 1 ]; then exit 0; fi
d=$(mktemp -d /tmp/cbang-stages.XXXXXX)
trap 'rm -rf "$d"' EXIT
mkdir -m 700 "$d/program" "$d/cache"
build() {
    ${CC:-cc} -std=gnu11 ${CFLAGS:--O1} -DCB_STAGE_BUILD='"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"' \
        -Dfstat=test_fstat tests/stage_cache.c src/stage_cache.c src/cccache.c src/util.c "$@" -o "$d/test"
}
build
(cd "$d" && ./test write)
if [ "$(uname -s)" = Darwin ]; then
    build -DCB_STAGE_COMMONCRYPTO
elif pkg-config --atleast-version=3.0 libcrypto 2>/dev/null; then
    build -DCB_STAGE_OPENSSL $(pkg-config --cflags libcrypto) -ldl
fi
(cd "$d" && ./test read)
rm -f "$d"/cache/stage@*
(cd "$d" && ./test)
