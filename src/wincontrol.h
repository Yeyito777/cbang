/* Local control for the Windows holder. One message per command. We always
 * create the next instance before handing this one to a command (which may
 * reply from another thread many ticks later). When the process exits
 * Windows removes the pipe and the named event claiming the copy number. */
#include <io.h>

static struct {
    HANDLE pipe;
    OVERLAPPED io;
    int reading;
    double deadline;
    char line[2048];
    SECURITY_DESCRIPTOR sd;
    SECURITY_ATTRIBUTES sa;
    DWORD acl[64];
} control;

/* The default pipe ACL also allows reads by other users. Use an explicit
 * DACL, and check the server's identity too before sending it a command. */
typedef union { TOKEN_USER user; BYTE bytes[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]; } PipeUser;
static int pipe_user(HANDLE process, PipeUser *user) {
    HANDLE token;
    DWORD size;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return 0;
    int ok = GetTokenInformation(token, TokenUser, user, sizeof *user, &size);
    CloseHandle(token);
    return ok;
}

/* Both a user's launches and commands name the directory itself, even through
 * a junction, a different drive spelling or an 8.3 name. */
static int pipe_key(const char *dir, char key[17]) {
    wchar_t *name = cb_wpath(dir);
    if (!name) return 0;
    HANDLE h = CreateFileW(name, FILE_READ_ATTRIBUTES, FILE_SHARE_DELETE | FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(name);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION info;
    int ok = GetFileInformationByHandle(h, &info);
    CloseHandle(h);
    if (!ok) return 0;
    DWORD id[] = { info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow };
    PipeUser user;
    if (!pipe_user(GetCurrentProcess(), &user)) return 0;
    PSID sid = user.user.User.Sid;
    hash_hex(fnv1a(sid, GetLengthSid(sid), fnv1a(id, sizeof id, FNV_SEED)), key);
    return 1;
}

static void pipe_name(const char *key, int copy, char *out, size_t n) {
    snprintf(out, n, "\\\\.\\pipe\\cbang-%s-%d", key, copy);
}

static void sock_name(const char *dir, int copy, char *out, size_t n) {
    char key[17];
    if (pipe_key(dir, key)) pipe_name(key, copy, out, n);
    else if (n) out[0] = 0;
}

static int pipe_exists(const char *path) {
    return *path && (WaitNamedPipeA(path, NMPWAIT_NOWAIT) || GetLastError() == ERROR_SEM_TIMEOUT);
}

int cb_copies(const char *dir, int *numbers, int max) {
    char key[17], path[108];
    if (!pipe_key(dir, key)) return 0;
    int n = 0;
    for (int i = 1; i <= CB_MAX_COPIES && n < max; i++) {
        pipe_name(key, i, path, sizeof path);
        if (pipe_exists(path)) numbers[n++] = i;
    }
    return n;
}

static ULONG pipe_server(HANDLE pipe) {
    ULONG pid;
    PipeUser self, peer;
    if (!GetNamedPipeServerProcessId(pipe, &pid)) return 0;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return 0;
    int ok = pipe_user(process, &peer) && pipe_user(GetCurrentProcess(), &self) &&
             EqualSid(self.user.User.Sid, peer.user.User.Sid);
    CloseHandle(process);
    return ok ? pid : 0;
}

static HANDLE pipe_instance(int first) {
    return CreateNamedPipeA(sock_path, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES, 16384, sizeof control.line, 0, &control.sa);
}

static void pipe_listen(void) {
    control.reading = 0;
    ResetEvent(control.io.hEvent);
    if (ConnectNamedPipe(control.pipe, &control.io) || GetLastError() != ERROR_IO_PENDING)
        SetEvent(control.io.hEvent);   /* a client may already have connected, even gone again */
}

static int server_start(void) {
    PipeUser user;
    PACL acl = (PACL)control.acl;
    if (!pipe_user(GetCurrentProcess(), &user) ||
        !InitializeAcl(acl, sizeof control.acl, ACL_REVISION) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, user.user.User.Sid) ||
        !InitializeSecurityDescriptor(&control.sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&control.sd, TRUE, acl, FALSE)) goto failed;
    control.sa = (SECURITY_ATTRIBUTES){ sizeof control.sa, &control.sd, FALSE };
    char key[17];
    if (!pipe_key(prog_dir, key)) goto failed;
    for (copy_no = 1; copy_no <= CB_MAX_COPIES; copy_no++) {
        pipe_name(key, copy_no, sock_path, sizeof sock_path);
        /* Claim the number with the listener's event too: some versions
         * of Wine ignore FILE_FLAG_FIRST_PIPE_INSTANCE. */
        char name[80];
        snprintf(name, sizeof name, "Global\\cbang-%s-%d", key, copy_no);
        control.io.hEvent = CreateEventA(&control.sa, TRUE, FALSE, name);
        if (!control.io.hEvent) goto failed;
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            control.pipe = pipe_instance(1);
            if (control.pipe == INVALID_HANDLE_VALUE) goto failed;
            pipe_listen();
            return 0;
        }
        CloseHandle(control.io.hEvent);
        if (!run_opts->many) {
            if (cb_bundle() && !run_opts->headless) {
                char *reply = NULL;
                int shown = !cb_client(prog_dir, "window show", 1, &reply) && !strncmp(reply, "ok", 2);
                free(reply);
                if (shown) return 1;
            }
            fprintf(stderr, "cbang: %s is already running; use `cbang apply %s` to change it\n", prog_dir, prog_dir);
            return -1;
        }
    }
    fprintf(stderr, "cbang: %d copies of %s are running already\n", CB_MAX_COPIES, prog_dir);
    return -1;
failed:
    fprintf(stderr, "cbang: cannot open control pipe for %s (Windows error %lu)\n", prog_dir, GetLastError());
    return -1;
}

static void pipe_cancel(HANDLE pipe, OVERLAPPED *io) {
    DWORD n;
    CancelIoEx(pipe, io);
    GetOverlappedResult(pipe, io, &n, TRUE);
}

static void server_close(void) {
    pipe_cancel(control.pipe, &control.io);
    CloseHandle(control.pipe);
    CloseHandle(control.io.hEvent);
}

/* Neither a connection still to send a command nor an abandoned connection
 * may hold up the game. Only dispatch a complete message. */
static int pipe_command(char **line) {
    DWORD n = 0;
    if (WaitForSingleObject(control.io.hEvent, 0) != WAIT_OBJECT_0) {
        if (!control.reading || now_ms() < control.deadline) return -1;
        pipe_cancel(control.pipe, &control.io);
    } else if (control.reading) {
        if (!GetOverlappedResult(control.pipe, &control.io, &n, FALSE)) n = 0;
    } else {
        ResetEvent(control.io.hEvent);
        if (!ReadFile(control.pipe, control.line, sizeof control.line - 1, &n, &control.io)) {
            if (GetLastError() == ERROR_IO_PENDING) {
                control.reading = 1;
                control.deadline = now_ms() + 2000;
                return -1;
            }
            n = 0;
        }
    }
    HANDLE ready = control.pipe;
    HANDLE next = pipe_instance(0);
    if (next == INVALID_HANDLE_VALUE) {
        DisconnectNamedPipe(ready);
        pipe_listen();
        return -1;
    }
    control.pipe = next;
    pipe_listen();
    if (n && control.line[n - 1] == '\n') {
        control.line[n - 1] = 0;
        *line = control.line;
        int fd = _open_osfhandle((intptr_t)ready, _O_BINARY | _O_NOINHERIT | _O_RDWR);
        if (fd >= 0) return fd;
    }
    CloseHandle(ready);
    return -1;
}

static void pipe_reply(int fd, const Buf *reply) {
    HANDLE pipe = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED io = { .hEvent = CreateEventW(NULL, TRUE, FALSE, NULL) };
    if (io.hEvent) {
        DWORD n;
        if (!WriteFile(pipe, reply->p, (DWORD)reply->n + 1, &n, &io) && GetLastError() == ERROR_IO_PENDING &&
            WaitForSingleObject(io.hEvent, 2000) != WAIT_OBJECT_0) pipe_cancel(pipe, &io);
        CloseHandle(io.hEvent);
    }
    /* Close, never DisconnectNamedPipe: the client can still drain the bytes. */
    _close(fd);
}

/* A client opens in byte-read mode, so a large reply can be read in pieces.
 * Never retry a command after writing it. */
static int pipe_request(const char *path, const char *cmd, Buf *b) {
    size_t size = strlen(cmd) + 1;
    if (!*path || size >= sizeof control.line) return -1;
    HANDLE pipe;
    ULONGLONG until = GetTickCount64() + 5000;
    for (;;) {
        pipe = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY || GetTickCount64() >= until || !WaitNamedPipeA(path, 5000)) return -1;
    }
    char msg[sizeof control.line], buf[8192];
    memcpy(msg, cmd, size);
    msg[size - 1] = '\n';
    DWORD n;
    int rc = -1;
    ULONG server = pipe_server(pipe);
    if (server && !strcmp(cmd, "window show")) AllowSetForegroundWindow(server);
    if (server && WriteFile(pipe, msg, (DWORD)size, &n, NULL) && n == size) {
        while (ReadFile(pipe, buf, sizeof buf, &n, NULL) && n) buf_putn(b, buf, n);
        if (b->n && !b->p[b->n - 1]) { b->n--; rc = 0; }
    }
    CloseHandle(pipe);
    return rc;
}
