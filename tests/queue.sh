#!/bin/sh
# when ticks begin before the refresh (src/queue.h), against a display that is only arithmetic
set -eu
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-queue.XXXXXXXX")
trap 'rm -rf "$d"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc tests/queue.c -o "$d/queue" -lm
"$d/queue"
