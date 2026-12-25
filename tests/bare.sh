#!/bin/sh
# cbang's own C on a machine that has only a C compiler, no SDL, X11, Vulkan or sound: no error and no warning.
# (gpu_vulkan.c is only built where Vulkan is)
set -eu
[ "$(uname -s)" = Linux ] || { echo 'without libraries: only looked at on Linux'; exit 0; }
out=$(ls src/*.c | grep -v gpu_vulkan | xargs -P "$(getconf _NPROCESSORS_ONLN)" -I{} "${CC:-cc}" -S -o /dev/null -std=gnu11 -Wall -Wextra -Wno-format-nonliteral -Wno-missing-field-initializers -D_GNU_SOURCE {} 2>&1) && [ -z "$out" ] || { printf '%s\n' "$out"; exit 1; }
echo 'without libraries: ok'
