/* net.c: the network as a floor device.
 *
 * UDP packets and TCP connections. Nothing here waits: a call does what can
 * be done at once and says so. Sockets and addresses are integer handles,
 * checked on every use; a program never sees an IP address except as text it
 * asked for. What travels in the packets is the program's business. */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#include <errno.h>
#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#define MAX_SOCK 1024
#define MAX_ADDR 4096
#define MAX_PACKET 65507
#define LOOKUPS 8

enum { S_FREE, S_UDP, S_LISTEN, S_CONN };
enum { C_CONNECTING, C_OPEN, C_CLOSED };

#ifdef _WIN32
typedef SOCKET NetFd;
static WSAEVENT activity;

/* The holder resets this before polling. Work already there shows in the
 * poll, and anything arriving after it signals the same event. */
void *net_event(void) {
    if (activity) WSAResetEvent(activity);
    return activity;
}

static int socket_error(void) {
    switch (WSAGetLastError()) {
    case WSAEWOULDBLOCK: return EWOULDBLOCK;
    case WSAENOBUFS: return ENOBUFS;
    case WSAEMSGSIZE: return EMSGSIZE;
    case WSAEINTR: return EINTR;
    case WSAECONNREFUSED: return ECONNREFUSED;
    case WSAECONNRESET: return ECONNRESET;
    case WSAEMFILE: return EMFILE;
    default: return EIO;
    }
}
#else
typedef int NetFd;
#define INVALID_SOCKET (-1)
#define closesocket close
static int socket_error(void) { return errno; }
#endif

typedef struct {
    int kind;
    NetFd fd;
    int state;
    uint32_t gen;
    int v4;                 /* the machine gave us no IPv6: an IPv4-only socket */
    char *local;            /* a listener on this path, not on a port */
    int made;               /* its directory was made for it */
    int32_t from;           /* UDP: who sent the packet last received. TCP: the other end */
    int left;               /* the program was woken for what is here, and has taken nothing of it since */
} Sock;

typedef struct {
    struct sockaddr_in6 a;  /* IPv4 addresses are kept in their IPv6 form */
    uint32_t gen;
    uint64_t used;          /* when it was last named, for choosing which to forget */
    int live;
} Addr;

static Sock socks[MAX_SOCK];
static Addr addrs[MAX_ADDR];
static uint64_t clock_now;
static int started;
static uint64_t sent_packets, sent_bytes, got_packets, got_bytes, refused_busy;

/* name lookups can take seconds, so they run on a thread of their own */
typedef struct {
    char name[256];
    int port;
    int state;              /* 0 free, 1 running, 2 found, 3 not found */
    struct sockaddr_in6 result;
    uint64_t used;
} Lookup;
static Lookup lookups[LOOKUPS];
static pthread_mutex_t lookup_mu = PTHREAD_MUTEX_INITIALIZER;

unsigned long long cb_files_before;     /* the limit it had, for the programs it starts; 0: as it is */

static int net_start(void) {
    if (started) return 1;
#ifdef _WIN32
    /* Name lookups may still be running at a restart. Keep Winsock and
     * the one wake event for the life of the process. */
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 0;
    activity = WSACreateEvent();
    if (!activity) { WSACleanup(); return 0; }
#else
    signal(SIGPIPE, SIG_IGN);       /* writing to a connection the other end closed is an Error, not a signal */
    struct rlimit rl;               /* a server holds many connections */
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < 4096) {
        cb_files_before = rl.rlim_cur;
        rl.rlim_cur = rl.rlim_max < 4096 ? rl.rlim_max : 4096;
        setrlimit(RLIMIT_NOFILE, &rl);
    }
#endif
    started = 1;
    return 1;
}

/* ---- handles ---- */
static Sock *get_sock(int32_t h, int kind) {
    uint32_t idx = (uint32_t)h & 0xFFF, gen = (uint32_t)h >> 12;
    if (h <= 0 || idx == 0 || idx >= MAX_SOCK || socks[idx].kind == S_FREE || socks[idx].gen != gen) return NULL;
    if (kind && socks[idx].kind != kind) return NULL;
    return &socks[idx];
}

static int take_sock(int kind, NetFd fd, Sock **out, int32_t *handle) {
    for (uint32_t i = 1; i < MAX_SOCK; i++) {
        if (socks[i].kind != S_FREE) continue;
        uint32_t gen = socks[i].gen + 1;
        if (gen >= (1u << 19)) gen = 1;
        memset(&socks[i], 0, sizeof socks[i]);
        socks[i].kind = kind;
        socks[i].fd = fd;
        socks[i].gen = gen;
        *out = &socks[i];
        *handle = (int32_t)((gen << 12) | i);
        return 0;
    }
    return CB_E_TOOMANY;
}

static void drop_sock(Sock *s) {
    if (s->fd != INVALID_SOCKET) closesocket(s->fd);
#ifndef _WIN32
    if (s->kind == S_LISTEN && s->local) {
        unlink(s->local);
        char *slash = strrchr(s->local, '/');
        if (s->made && slash) { *slash = 0; rmdir(s->local); }
        free(s->local);
    }
#endif
    uint32_t gen = s->gen;
    memset(s, 0, sizeof *s);
    s->gen = gen;
}

static Addr *get_addr(int32_t h) {
    uint32_t idx = (uint32_t)h & 0xFFF, gen = (uint32_t)h >> 12;
    if (h <= 0 || !addrs[idx].live || addrs[idx].gen != gen) return NULL;
    addrs[idx].used = ++clock_now;
    return &addrs[idx];
}

/* The handle for an address: the one it already has, or a new one. When the
 * table is full, the address named longest ago is forgotten; its handle goes
 * stale rather than quietly meaning someone else. */
static int32_t intern(const struct sockaddr_in6 *a) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 16; i++) h = (h ^ a->sin6_addr.s6_addr[i]) * 16777619u;
    h = (h ^ a->sin6_port) * 16777619u;
    uint32_t oldest = 0, free_at = 0;
    for (uint32_t k = 0; k < 16; k++) {             /* a few places it may live */
        uint32_t i = (h + k * 7u) % (MAX_ADDR - 1) + 1;
        Addr *e = &addrs[i];
        if (e->live && e->a.sin6_port == a->sin6_port && !memcmp(&e->a.sin6_addr, &a->sin6_addr, 16) && e->a.sin6_scope_id == a->sin6_scope_id) {
            e->used = ++clock_now;
            return (int32_t)((e->gen << 12) | i);
        }
        if (!e->live && !free_at) free_at = i;
        if (e->live && (!oldest || e->used < addrs[oldest].used)) oldest = i;
    }
    uint32_t i = free_at ? free_at : oldest;
    Addr *e = &addrs[i];
    uint32_t gen = e->gen + 1;
    if (gen >= (1u << 19)) gen = 1;
    memset(e, 0, sizeof *e);
    e->a = *a;
    e->gen = gen;
    e->live = 1;
    e->used = ++clock_now;
    return (int32_t)((gen << 12) | i);
}

static void to_v6(const struct sockaddr *sa, struct sockaddr_in6 *out) {
    memset(out, 0, sizeof *out);
    out->sin6_family = AF_INET6;
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)sa;
        out->sin6_addr = s6->sin6_addr;
        out->sin6_port = s6->sin6_port;
        out->sin6_scope_id = s6->sin6_scope_id;
    } else {
        const struct sockaddr_in *s4 = (const struct sockaddr_in *)sa;
        out->sin6_addr.s6_addr[10] = out->sin6_addr.s6_addr[11] = 0xFF;
        memcpy(&out->sin6_addr.s6_addr[12], &s4->sin_addr, 4);
        out->sin6_port = s4->sin_port;
    }
}

static int is_v4(const struct sockaddr_in6 *a) { return IN6_IS_ADDR_V4MAPPED(&a->sin6_addr); }

/* the form the socket wants; 0 if this socket cannot reach that address */
static int for_socket(const Sock *s, const struct sockaddr_in6 *a, struct sockaddr_storage *out, socklen_t *len) {
    memset(out, 0, sizeof *out);
    if (!s->v4) {
        memcpy(out, a, sizeof *a);
        *len = sizeof *a;
        return 1;
    }
    if (!is_v4(a)) return 0;
    struct sockaddr_in *s4 = (struct sockaddr_in *)out;
    s4->sin_family = AF_INET;
    s4->sin_port = a->sin6_port;
    memcpy(&s4->sin_addr, &a->sin6_addr.s6_addr[12], 4);
    *len = sizeof *s4;
    return 1;
}

static int nonblocking(NetFd fd, int kind) {
#ifdef _WIN32
    /* Selecting events also makes the socket nonblocking. An accepted
     * socket inherits its listener's events, so set its own here too. */
    long mask = kind == S_LISTEN ? FD_ACCEPT : kind == S_UDP ? FD_READ : FD_READ | FD_CONNECT | FD_CLOSE;
    return SetHandleInformation((HANDLE)fd, HANDLE_FLAG_INHERIT, 0) && !WSAEventSelect(fd, activity, mask);
#else
    (void)kind;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    return 1;
#endif
}

static void option(NetFd fd, int level, int name, int value) {
    setsockopt(fd, level, name, (const char *)&value, sizeof value);
}

/* a socket that takes both IPv4 and IPv6 where the machine has IPv6 */
static NetFd open_fd(int kind, int *v4) {
    int type = kind == S_UDP ? SOCK_DGRAM : SOCK_STREAM;
    NetFd fd = socket(AF_INET6, type, 0);
    *v4 = 0;
    if (fd != INVALID_SOCKET) {
        option(fd, IPPROTO_IPV6, IPV6_V6ONLY, 0);
    } else {
        fd = socket(AF_INET, type, 0);
        *v4 = 1;
    }
    if (fd == INVALID_SOCKET) return INVALID_SOCKET;
    if (!nonblocking(fd, kind)) { closesocket(fd); return INVALID_SOCKET; }
#ifdef SO_NOSIGPIPE
    option(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
    return fd;
}

static int bind_any(NetFd fd, int v4, int port) {
    if (v4) {
        struct sockaddr_in a = { 0 };
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        return bind(fd, (struct sockaddr *)&a, sizeof a);
    }
    struct sockaddr_in6 a = { 0 };
    a.sin6_family = AF_INET6;
    a.sin6_port = htons((uint16_t)port);
    return bind(fd, (struct sockaddr *)&a, sizeof a);
}

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

/* ---- addresses ---- */
static void *lookup_main(void *arg) {
    Lookup *l = arg;
    char name[256], port[16];
    pthread_mutex_lock(&lookup_mu);
    snprintf(name, sizeof name, "%s", l->name);
    snprintf(port, sizeof port, "%d", l->port);
    pthread_mutex_unlock(&lookup_mu);
    struct addrinfo hints = { 0 }, *res = NULL;
    hints.ai_socktype = SOCK_DGRAM;
    int rc = getaddrinfo(name, port, &hints, &res);
    pthread_mutex_lock(&lookup_mu);
    l->state = 3;
    if (rc == 0 && res) {
        /* an IPv4 answer if there is one: it works on every machine */
        struct addrinfo *pick = res;
        for (struct addrinfo *p = res; p; p = p->ai_next)
            if (p->ai_family == AF_INET) { pick = p; break; }
        to_v6(pick->ai_addr, &l->result);
        l->state = 2;
    }
    pthread_mutex_unlock(&lookup_mu);
    if (res) freeaddrinfo(res);
    return NULL;
}

/* A numeric address answers at once. A name is looked up in the background:
 * Busy until the answer is in, then the address, or NotFound. */
static int n_resolve(CbCtx *c, CbSlice name, int32_t port, int32_t *out) {
    if (cb_restoring()) return CB_E_BUSY;
    if (!net_start()) return CB_E_IO;
    int n = cb_textlen(name);
    if (n <= 0 || n > 255) return CB_E_BADNAME;
    if (port < 0 || port > 65535) return CB_E_BOUNDS;
    c->budget -= 200;
    char host[256], service[16];
    memcpy(host, name.p, (size_t)n);
    host[n] = 0;
    snprintf(service, sizeof service, "%d", port);
    if (!strcmp(host, "localhost")) strcpy(host, "127.0.0.1");
    struct addrinfo hints = { 0 }, *res = NULL;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, service, &hints, &res) == 0 && res) {
        struct sockaddr_in6 a;
        to_v6(res->ai_addr, &a);
        freeaddrinfo(res);
        *out = intern(&a);
        return 0;
    }
    if (res) freeaddrinfo(res);
    int rc = CB_E_BUSY;
    pthread_mutex_lock(&lookup_mu);
    Lookup *slot = NULL, *spare = NULL;
    for (int i = 0; i < LOOKUPS; i++) {
        Lookup *l = &lookups[i];
        if (l->state && l->port == port && !strcmp(l->name, host)) { slot = l; break; }
        if (l->state != 1 && (!spare || l->state == 0 || (spare->state != 0 && l->used < spare->used))) spare = l;
    }
    if (slot) {
        slot->used = ++clock_now;
        if (slot->state == 2) { *out = intern(&slot->result); rc = 0; }
        else if (slot->state == 3) { slot->state = 0; rc = CB_E_NOTFOUND; }     /* asking again looks again */
    } else if (spare) {
        memset(spare, 0, sizeof *spare);
        snprintf(spare->name, sizeof spare->name, "%s", host);
        spare->port = port;
        spare->state = 1;
        spare->used = ++clock_now;
        pthread_t t;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &attr, lookup_main, spare)) { spare->state = 0; rc = CB_E_IO; }
        pthread_attr_destroy(&attr);
    }
    pthread_mutex_unlock(&lookup_mu);
    return rc;
}

/* writes "1.2.3.4:5000" or "[::1]:5000" into dst; returns its length, 0 for a stale address */
static int32_t n_address(CbCtx *c, int32_t addr, CbSlice dst) {
    (void)c;
    Addr *a = get_addr(addr);
    char text[96] = "";
    if (a) {
        char ip[64] = "";
        if (is_v4(&a->a)) {
            inet_ntop(AF_INET, &a->a.sin6_addr.s6_addr[12], ip, sizeof ip);
            snprintf(text, sizeof text, "%s:%d", ip, ntohs(a->a.sin6_port));
        } else {
            inet_ntop(AF_INET6, &a->a.sin6_addr, ip, sizeof ip);
            snprintf(text, sizeof text, "[%s]:%d", ip, ntohs(a->a.sin6_port));
        }
    }
    size_t n = strlen(text);
    if (n > dst.n) n = dst.n;
    memcpy(dst.p, text, n);
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    return (int32_t)n;
}

/* the port a socket or listener is on (useful after opening on port 0); 0 if it is not one */
static int32_t n_port(CbCtx *c, int32_t sock) {
    (void)c;
    Sock *s = get_sock(sock, 0);
    if (!s) return 0;
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    if (getsockname(s->fd, (struct sockaddr *)&ss, &len)) return 0;
    return ss.ss_family == AF_INET6 ? ntohs(((struct sockaddr_in6 *)&ss)->sin6_port) : ntohs(((struct sockaddr_in *)&ss)->sin_port);
}

static int n_close(CbCtx *c, int32_t sock) {
    (void)c;
    Sock *s = get_sock(sock, 0);
    if (!s) return CB_E_BADHANDLE;
    drop_sock(s);
    return 0;
}

/* ---- UDP ---- */
static int u_open(CbCtx *c, int32_t port, int32_t *out) {
    if (cb_restoring()) return CB_E_BUSY;
    if (!net_start()) return CB_E_IO;
    if (port < 0 || port > 65535) return CB_E_BOUNDS;
    c->budget -= 1000;
    int v4;
    NetFd fd = open_fd(S_UDP, &v4);
    if (fd == INVALID_SOCKET) return CB_E_IO;
    option(fd, SOL_SOCKET, SO_RCVBUF, 1 << 20);
    option(fd, SOL_SOCKET, SO_SNDBUF, 1 << 20);
    if (bind_any(fd, v4, port)) { closesocket(fd); return CB_E_IO; }
    Sock *s;
    int e = take_sock(S_UDP, fd, &s, out);
    if (e) { closesocket(fd); return e; }
    s->v4 = v4;
    return 0;
}

/* Busy if the system cannot take the packet right now: send it again later, or let it go */
static int u_send(CbCtx *c, int32_t sock, int32_t addr, CbSlice data, int32_t n) {
    Sock *s = get_sock(sock, S_UDP);
    Addr *a = get_addr(addr);
    if (!s || !a) return CB_E_BADHANDLE;
    if (n < 0 || (uint32_t)n > data.n) return CB_E_BOUNDS;
    if (n > MAX_PACKET) return CB_E_TOOBIG;
    c->budget -= n / 64 + 50;
    struct sockaddr_storage ss;
    socklen_t len;
    if (!for_socket(s, &a->a, &ss, &len)) return CB_E_IO;
    ssize_t put = sendto(s->fd, data.p, (size_t)n, SEND_FLAGS, (struct sockaddr *)&ss, len);
    if (put < 0) {
        int e = socket_error();
        if (e == EAGAIN || e == EWOULDBLOCK || e == ENOBUFS) { refused_busy++; return CB_E_BUSY; }
        return e == EMSGSIZE ? CB_E_TOOBIG : CB_E_IO;
    }
    sent_packets++;
    sent_bytes += (uint64_t)put;
    return 0;
}

/* the next packet that has arrived: its length, or -1 if none is waiting. One longer than dst is cut to fit. */
static int u_recv(CbCtx *c, int32_t sock, CbSlice dst, int32_t *out) {
    Sock *s = get_sock(sock, S_UDP);
    if (!s) return CB_E_BADHANDLE;
    c->budget -= 50;
    for (int tries = 0; tries < 8; tries++) {
        struct sockaddr_storage ss;
        socklen_t len = sizeof ss;
        ssize_t got = recvfrom(s->fd, dst.p, dst.n, 0, (struct sockaddr *)&ss, &len);
        if (got < 0) {
            int e = socket_error();
            if (e == EAGAIN || e == EWOULDBLOCK) { *out = -1; return 0; }
            if (e == EINTR || e == ECONNREFUSED || e == ECONNRESET) continue;   /* news about an earlier send, not a packet */
#ifdef _WIN32
            if (e != EMSGSIZE) return CB_E_IO;
            got = dst.n;      /* Winsock filled the buffer, then discarded the tail */
#else
            return CB_E_IO;
#endif
        }
        struct sockaddr_in6 from;
        to_v6((struct sockaddr *)&ss, &from);
        s->from = intern(&from);
        s->left = 0;
        got_packets++;
        got_bytes += (uint64_t)got;
        c->budget -= got / 64;
        *out = (int32_t)got;
        return 0;
    }
    *out = -1;
    return 0;
}

/* who sent the packet last received on this socket; 0 if none yet */
static int32_t u_from(CbCtx *c, int32_t sock) {
    (void)c;
    Sock *s = get_sock(sock, S_UDP);
    return s ? s->from : 0;
}

/* ---- TCP ---- */
static int t_listen(CbCtx *c, int32_t port, int32_t *out) {
    if (cb_restoring()) return CB_E_BUSY;
    if (!net_start()) return CB_E_IO;
    if (port < 0 || port > 65535) return CB_E_BOUNDS;
    c->budget -= 1000;
    int v4;
    NetFd fd = open_fd(S_LISTEN, &v4);
    if (fd == INVALID_SOCKET) return CB_E_IO;
#ifdef _WIN32
    /* SO_REUSEADDR would let a second listener take a port still in use. */
    option(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
    option(fd, SOL_SOCKET, SO_REUSEADDR, 1);       /* a server started again takes its port back at once */
#endif
    if (bind_any(fd, v4, port) || listen(fd, 128)) { closesocket(fd); return CB_E_IO; }
    Sock *s;
    int e = take_sock(S_LISTEN, fd, &s, out);
    if (e) { closesocket(fd); return e; }
    s->v4 = v4;
    return 0;
}

static void tune_conn(NetFd fd) {
    option(fd, IPPROTO_TCP, TCP_NODELAY, 1);       /* what is written goes out now */
#ifdef SO_NOSIGPIPE
    option(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
}

/* the next connection someone has made: its handle, or 0 if nobody is waiting */
static int t_accept(CbCtx *c, int32_t listener, int32_t *out) {
    Sock *l = get_sock(listener, S_LISTEN);
    if (!l) return CB_E_BADHANDLE;
    c->budget -= 200;
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    NetFd fd = accept(l->fd, (struct sockaddr *)&ss, &len);
    if (fd == INVALID_SOCKET) {
        *out = 0;
        int e = socket_error();
        return e == EMFILE || e == ENFILE ? CB_E_TOOMANY : 0;
    }
    l->left = 0;
    if (!nonblocking(fd, S_CONN)) { closesocket(fd); return CB_E_IO; }
    if (!l->local) tune_conn(fd);
    Sock *s;
    int e = take_sock(S_CONN, fd, &s, out);
    if (e) { closesocket(fd); return e; }
    if (!l->local) {
        struct sockaddr_in6 from;
        to_v6((struct sockaddr *)&ss, &from);
        s->from = intern(&from);
    }
    s->state = C_OPEN;
    s->v4 = l->v4;
    return 0;
}

/* starts connecting and returns at once; tcp_state says when it is open */
static int t_connect(CbCtx *c, int32_t addr, int32_t *out) {
    if (cb_restoring()) return CB_E_BUSY;
    if (!net_start()) return CB_E_IO;
    Addr *a = get_addr(addr);
    if (!a) return CB_E_BADHANDLE;
    c->budget -= 1000;
    int v4;
    NetFd fd = open_fd(S_CONN, &v4);
    if (fd == INVALID_SOCKET) return CB_E_IO;
    tune_conn(fd);
    Sock probe = { .v4 = v4 };
    struct sockaddr_storage ss;
    socklen_t len;
    if (!for_socket(&probe, &a->a, &ss, &len)) { closesocket(fd); return CB_E_IO; }
    int rc = connect(fd, (struct sockaddr *)&ss, len);
#ifdef _WIN32
    if (rc && WSAGetLastError() != WSAEWOULDBLOCK) { closesocket(fd); return CB_E_IO; }
#else
    if (rc && errno != EINPROGRESS) { closesocket(fd); return CB_E_IO; }
#endif
    Sock *s;
    int e = take_sock(S_CONN, fd, &s, out);
    if (e) { closesocket(fd); return e; }
    s->v4 = v4;
    s->from = addr;
    s->state = rc == 0 ? C_OPEN : C_CONNECTING;
    return 0;
}

#ifdef _WIN32
/* WSAPoll can miss failed connects on older Windows 10 releases. */
static int connection_state(NetFd fd) {
    fd_set wrote = { 0 }, failed;
    FD_SET(fd, &wrote);
    failed = wrote;
    struct timeval now = { 0 };
    if (select(0, NULL, &wrote, &failed, &now) <= 0) return C_CONNECTING;
    return FD_ISSET(fd, &failed) ? C_CLOSED : C_OPEN;
}
#endif

/* finds out whether a connection in the making has been made */
static void settle(Sock *s) {
    if (s->state != C_CONNECTING) return;
#ifdef _WIN32
    s->state = connection_state(s->fd);
    if (s->state != C_CONNECTING) s->left = 0;
#else
    struct pollfd p = { .fd = s->fd, .events = POLLOUT };
    if (poll(&p, 1, 0) <= 0) return;
    s->left = 0;
    int err = 0;
    socklen_t len = sizeof err;
    if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &err, &len) || err || (p.revents & (POLLERR | POLLHUP))) s->state = C_CLOSED;
    else s->state = C_OPEN;
#endif
}

/* NET_CONNECTING, NET_OPEN or NET_CLOSED; a handle that is not a connection counts as closed */
static int32_t t_state(CbCtx *c, int32_t conn) {
    (void)c;
    Sock *s = get_sock(conn, S_CONN);
    if (!s) return C_CLOSED;
    settle(s);
    return s->state;
}

/* how many of the n bytes were taken: all, some, or none if the connection is full or still being made */
static int t_send(CbCtx *c, int32_t conn, CbSlice data, int32_t n, int32_t *out) {
    Sock *s = get_sock(conn, S_CONN);
    if (!s) return CB_E_BADHANDLE;
    if (n < 0 || (uint32_t)n > data.n) return CB_E_BOUNDS;
    settle(s);
    *out = 0;
    if (s->state == C_CLOSED) return CB_E_IO;
    if (s->state == C_CONNECTING || n == 0) return 0;
    c->budget -= n / 64 + 50;
    ssize_t put = send(s->fd, data.p, (size_t)n, SEND_FLAGS);
    if (put < 0) {
        int e = socket_error();
        if (e == EAGAIN || e == EWOULDBLOCK || e == EINTR) return 0;
        s->state = C_CLOSED;
        return CB_E_IO;
    }
    sent_bytes += (uint64_t)put;
    *out = (int32_t)put;
    return 0;
}

/* bytes read into dst: 0 if nothing has arrived, -1 once the other end has closed and all it sent was read */
static int t_recv(CbCtx *c, int32_t conn, CbSlice dst, int32_t *out) {
    Sock *s = get_sock(conn, S_CONN);
    if (!s) return CB_E_BADHANDLE;
    settle(s);
    c->budget -= 50;
    *out = 0;
    if (s->state == C_CLOSED) { *out = -1; return 0; }
    if (s->state == C_CONNECTING || dst.n == 0) return 0;
    ssize_t got = recv(s->fd, dst.p, dst.n, 0);
    if (got < 0) {
        int e = socket_error();
        if (e == EAGAIN || e == EWOULDBLOCK || e == EINTR) return 0;
        s->state = C_CLOSED;
        *out = -1;
        return 0;
    }
    if (got == 0) { s->state = C_CLOSED; *out = -1; return 0; }
    s->left = 0;
    got_bytes += (uint64_t)got;
    c->budget -= got / 64;
    *out = (int32_t)got;
    return 0;
}

/* ---- local sockets: other programs on this machine, named by a path ----
 * The same byte streams as TCP: what comes back from these is a listener or a
 * connection, used with tcp_accept, tcp_state, tcp_send, tcp_recv, net_close. */
#ifdef _WIN32
/* A listener must be private to this user. There is no Unix-mode path
 * protection here, and a TCP port on loopback would not be private. */
static int l_connect(CbCtx *c, CbSlice path, int32_t *out) {
    (void)c; (void)path; (void)out;
    return cb_restoring() ? CB_E_BUSY : CB_E_NOTFOUND;
}

static int l_listen(CbCtx *c, CbSlice path, int32_t *out) { return l_connect(c, path, out); }
#else
static int local_addr(CbSlice path, struct sockaddr_un *a) {
    int n = cb_textlen(path);
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    if (n <= 0 || (size_t)n >= sizeof a->sun_path) return 0;
    memcpy(a->sun_path, path.p, (size_t)n);
    return 1;
}

static int local_fd(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    return fd;
}

static int l_connect(CbCtx *c, CbSlice path, int32_t *out) {
    if (cb_restoring()) return CB_E_BUSY;
    if (!net_start()) return CB_E_IO;
    struct sockaddr_un a;
    if (!local_addr(path, &a)) return CB_E_BADNAME;
    c->budget -= 1000;
    int fd = local_fd();
    if (fd < 0) return CB_E_IO;
    int rc = connect(fd, (struct sockaddr *)&a, sizeof a);
    if (rc && errno != EINPROGRESS && errno != EAGAIN) {
        int e = errno == ENOENT || errno == ECONNREFUSED || errno == ENOTSOCK ? CB_E_NOTFOUND : CB_E_IO;   /* nothing is listening there */
        close(fd);
        return e;
    }
    Sock *s;
    int e = take_sock(S_CONN, fd, &s, out);
    if (e) { close(fd); return e; }
    s->state = rc == 0 ? C_OPEN : C_CONNECTING;
    return 0;
}

static int l_listen(CbCtx *c, CbSlice path, int32_t *out) {
    if (cb_restoring()) return CB_E_BUSY;
    if (!net_start()) return CB_E_IO;
    struct sockaddr_un a;
    if (!local_addr(path, &a)) return CB_E_BADNAME;
    c->budget -= 1000;
    struct stat st;
    if (lstat(a.sun_path, &st) == 0) {
        /* a socket left behind by an earlier run is replaced; anything else is not ours to remove */
        if (!S_ISSOCK(st.st_mode)) return CB_E_BADNAME;
        int probe = local_fd();
        int in_use = probe >= 0 && connect(probe, (struct sockaddr *)&a, sizeof a) == 0;
        if (probe >= 0) close(probe);
        if (in_use) return CB_E_BUSY;
        unlink(a.sun_path);
    }
    char *name = strdup(a.sun_path), *slash = name ? strrchr(name, '/') : NULL;
    if (!name) return CB_E_NOMEM;
    int made = 0, fd = local_fd();
    for (char *p = name; slash > name && (p = strchr(p + 1, '/')); ) {     /* the directories that are missing */
        *p = 0;
        int new = mkdir(name, 0700) == 0;
        if (p == slash) made = new;
        *p = '/';
    }
    if (fd < 0) { free(name); return CB_E_IO; }
    if (bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 64)) {
        int none = errno == ENOENT || errno == ENOTDIR;
        close(fd);
        free(name);
        return none ? CB_E_NOTFOUND : CB_E_IO;
    }
    chmod(name, 0600);
    Sock *s;
    int e = take_sock(S_LISTEN, fd, &s, out);
    if (e) { close(fd); unlink(name); free(name); return e; }
    s->local = name;
    s->made = made;
    return 0;
}

#endif

#ifdef _WIN32
/* The CRT's copy may use the active code page. Fetch the wide value from
 * the system and convert it before truncating to the caller's byte count. */
static char *environment(const char *key) {
    wchar_t name[256];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, key, -1, name, 256)) return NULL;
    DWORD cap = GetEnvironmentVariableW(name, NULL, 0);
    if (!cap || cap > 32768) return NULL;
    wchar_t *wide = malloc(cap * sizeof *wide);
    if (!wide) return NULL;
    DWORD n = GetEnvironmentVariableW(name, wide, cap);
    char *value = NULL;
    if (n && n < cap) {
        value = malloc(3 * cap);
        if (value && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, value, (int)(3 * cap), NULL, NULL)) {
            free(value);
            value = NULL;
        }
    }
    free(wide);
    return value;
}
#endif

/* the value of an environment variable, as text; returns its length, 0 if it is not set */
static int32_t n_env(CbCtx *c, CbSlice name, CbSlice dst) {
    (void)c;
    char key[256];
    int n = cb_textlen(name);
    char *v = NULL;
    if (n > 0 && n < (int)sizeof key) {
        memcpy(key, name.p, (size_t)n);
        key[n] = 0;
#ifdef _WIN32
        v = environment(key);
#else
        v = getenv(key);
#endif
    }
    size_t len = v ? strlen(v) : 0;
    if (len > dst.n) len = dst.n;
    if (len) memcpy(dst.p, v, len);
#ifdef _WIN32
    free(v);
#endif
    if (len < dst.n) memset((uint8_t *)dst.p + len, 0, dst.n - len);
    return (int32_t)len;
}

/* the address at the other end; 0 if this is not a connection */
static int32_t t_peer(CbCtx *c, int32_t conn) {
    (void)c;
    Sock *s = get_sock(conn, S_CONN);
    return s ? s->from : 0;
}

/* what to wait on for something to arrive, or a connection to be made; how many were written to p.
 * With `held`, sockets the program was woken for and has taken nothing from are passed over, and *held says whether any were. */
int net_poll(struct pollfd *p, int max, int *held) {
    int n = 0;
    for (int i = 1; started && i < MAX_SOCK && n < max; i++) {
        Sock *s = &socks[i];
        if (s->kind == S_FREE || (s->kind == S_CONN && s->state == C_CLOSED)) continue;
        if (held && s->left) { *held = 1; continue; }
#ifdef _WIN32
        if (s->kind == S_CONN && s->state == C_CONNECTING && connection_state(s->fd) == C_CLOSED) {
            s->state = C_CLOSED;
            cb_notify();       /* the holder must wake even when WSAPoll sees nothing */
            continue;
        }
#endif
        p[n++] = (struct pollfd){ .fd = s->fd, .events = s->kind == S_CONN && s->state == C_CONNECTING ? POLLOUT : POLLIN };
    }
    return n;
}

/* The program is woken for those of the n that net_poll wrote to p that have something. */
void net_wakes(const struct pollfd *p, int n) {
    for (int i = 1, k = 0; i < MAX_SOCK && k < n; i++)
        if (socks[i].kind != S_FREE && socks[i].fd == p[k].fd) socks[i].left = p[k++].revents != 0;
}

int net_resume(DeviceState *d, int load) {
    for (int i = 1; i < MAX_SOCK; i++) {
        if (socks[i].kind != S_FREE || d->sockets[i] >= (1u << 19)) return -1;
        if (load) socks[i].gen = d->sockets[i];
        else d->sockets[i] = socks[i].gen;
    }
    for (int i = 1; i < MAX_ADDR; i++) {
        if (addrs[i].live || d->addresses[i] >= (1u << 19)) return -1;
        if (load) addrs[i].gen = d->addresses[i];
        else d->addresses[i] = addrs[i].gen;
    }
    return 0;
}

void net_stats(Buf *b) {
    int n[4] = { 0 }, known = 0;
    for (int i = 1; i < MAX_SOCK; i++) n[socks[i].kind]++;
    for (int i = 1; i < MAX_ADDR; i++) known += addrs[i].live;
    if (!started) { buf_puts(b, "network: not used yet\n"); return; }
    buf_printf(b, "network: %d UDP sockets, %d listeners, %d connections, %d addresses known\n", n[S_UDP], n[S_LISTEN], n[S_CONN], known);
    buf_printf(b, "  sent %llu packets, %llu KB in all; received %llu packets, %llu KB in all; %llu sends refused as busy\n", (unsigned long long)sent_packets,
               (unsigned long long)(sent_bytes / 1024), (unsigned long long)got_packets, (unsigned long long)(got_bytes / 1024), (unsigned long long)refused_busy);
}

/* the program starts again: everything it held is let go, and the addresses it knew are forgotten (their handles go stale) */
void net_restart(void) {
    net_shutdown();
    for (int i = 0; i < MAX_ADDR; i++) addrs[i].live = 0;
    pthread_mutex_lock(&lookup_mu);
    for (int i = 0; i < LOOKUPS; i++)
        if (lookups[i].state != 1) lookups[i].state = 0;        /* one under way finishes into its own slot, unasked for */
    pthread_mutex_unlock(&lookup_mu);
}

void net_shutdown(void) {
    for (int i = 1; i < MAX_SOCK; i++)
        if (socks[i].kind != S_FREE) drop_sock(&socks[i]);
}

void net_fill_host(CbHost *h) {
    h->net_resolve = n_resolve;
    h->net_address = n_address;
    h->net_port = n_port;
    h->net_close = n_close;
    h->udp_open = u_open;
    h->udp_send = u_send;
    h->udp_recv = u_recv;
    h->udp_from = u_from;
    h->tcp_listen = t_listen;
    h->tcp_accept = t_accept;
    h->tcp_connect = t_connect;
    h->tcp_state = t_state;
    h->tcp_send = t_send;
    h->tcp_recv = t_recv;
    h->tcp_peer = t_peer;
    h->local_connect = l_connect;
    h->local_listen = l_listen;
    h->env_read = n_env;
}
