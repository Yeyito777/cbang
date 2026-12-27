# Private Unix sockets have no Windows equivalent in the floor. Use TCP
# loopback and let the server choose its port. Keep all wake timing checks.
s/^int lis;/int port; int lis;/
s/lis = try local_listen(path);/lis = try tcp_listen(0); port = net_port(lis);/
/if (conn == 0) { conn = try local_connect/c\
    if (conn == 0) {\
        int p = 0;\
        for (int i = 0; i < n; i++) { p = p * 10 + try b[i] - '0'; }\
        conn = try tcp_connect(try net_resolve("127.0.0.1", p));\
    }\
    if (tcp_state(conn) != NET_OPEN) { return; }\
    if (begun == 0L) { begun = utc_ms(); int s = try tcp_send(conn, b, 1); return; }
/^export CBANG_TEST_SOCK=/d
/^i=0; until \[ -S /c\
i=0; until port=$("$CB" dump "$d/a" port 2>/dev/null | sed -n 's/^.*port = //p') \&\& [ "${port:-0}" -gt 0 ]; do\
    i=$((i+1)); [ $i -lt 200 ] || { cat "$d/log.a"; exit 1; }; sleep .05\
done
s/^CBANG_TEST_CALL=1 /CBANG_TEST_CALL=$port /
