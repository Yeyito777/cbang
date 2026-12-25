#!/bin/sh
# CPU only. Run from the source root.
set -eu
d=$(mktemp -d /tmp/cbang-stages.XXXXXX)
trap 'rm -rf "$d"' EXIT
mkdir -m 700 "$d/program" "$d/cache"
${CC:-cc} -std=gnu11 ${CFLAGS:--O1} -DCB_STAGE_BUILD='"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"' \
    tests/stage_cache.c src/stage_cache.c src/cccache.c src/util.c -o "$d/test"
(cd "$d" && ./test)
