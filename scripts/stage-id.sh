#!/bin/sh
# Called at link time with the translator archive and the host files
# defining its ABI and policy. A missing digest tool disables reuse.
set -eu
if command -v sha256sum >/dev/null 2>&1; then
    digest() { sha256sum "$@"; }
elif command -v shasum >/dev/null 2>&1; then
    digest() { shasum -a 256 "$@"; }
else
    exit 0
fi
parts=$(digest "$@") || exit 0
sum=$(printf '%s\n' "$parts" | digest) || exit 0
printf '%s' "${sum%% *}"
