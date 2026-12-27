#!/usr/bin/env bash
# Same POSIX paths in sh tests whether the Windows CLI runs under MSYS2 or Wine.
# Keep real program exit statuses and flush every line while the holder runs.
args=()
for arg; do
    if [[ -n ${WINE:-} && $arg == /* ]]; then arg=Z:$arg; fi
    args+=("$arg")
done
# A status poll often starts Wine's desktop alongside the first holder.
# Explorer can inherit stderr for the holder's lifetime. There is no text
# to normalize when the caller has discarded both streams.
if [[ -n ${WINE:-} && /dev/fd/1 -ef /dev/null && /dev/fd/2 -ef /dev/null ]]; then
    exec "$WINE" "$CBANG_EXE" "${args[@]}"
fi
# A shared file or pipe must see the cross-stream ordering of the original.
if [[ ${CBANG_MERGE_OUTPUT:-} == 1 ]]; then
    ${WINE:+"$WINE"} "$CBANG_EXE" "${args[@]}" 2>&1 | sed -u 's/\r$//'
    exit "${PIPESTATUS[0]}"
fi
# Wait for both filters. Tests may open a redirected file as soon as this
# command returns, including after the child exits on an error.
exec 3> >(sed -u 's/\r$//')
out=$!
exec 4> >(sed -u 's/\r$//' >&2)
err=$!
${WINE:+"$WINE"} "$CBANG_EXE" "${args[@]}" >&3 2>&4 3>&- 4>&-
status=$?
exec 3>&- 4>&-
wait "$out" "$err"
exit "$status"
