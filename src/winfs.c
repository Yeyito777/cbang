#ifdef _WIN32
/* winfs.c: use wide Windows APIs even when the current code page is not UTF-8. */
#include "cbang.h"
#include "winfs.h"
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <shlobj.h>

static int failed(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_DIRECTORY: errno = ENOENT; break;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: errno = EEXIST; break;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: errno = EACCES; break;
    case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: errno = EINVAL; break;
    case ERROR_FILENAME_EXCED_RANGE: errno = ENAMETOOLONG; break;
    case ERROR_NO_UNICODE_TRANSLATION: errno = EILSEQ; break;
    default: errno = EIO; break;
    }
    return -1;
}

wchar_t *cb_wide(const char *utf8) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (!n) { failed(GetLastError()); return NULL; }
    wchar_t *w = xalloc((size_t)n * sizeof *w);
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, w, n)) {
        failed(GetLastError()); free(w); return NULL;
    }
    return w;
}

char *cb_utf8(const wchar_t *wide) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0, NULL, NULL);
    if (!n) { failed(GetLastError()); return NULL; }
    char *s = xalloc((size_t)n);
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, s, n, NULL, NULL)) {
        failed(GetLastError()); free(s); return NULL;
    }
    return s;
}

/* Resolve . and .. before adding the prefix: with it Windows takes them
 * literally. Converting the separators also covers paths from self_path. */
static wchar_t *absolute(const char *path) {
    if (!path || !*path) { errno = EINVAL; return NULL; }
    wchar_t *p = cb_wide(path);
    if (!p) return NULL;
    for (wchar_t *s = p; *s; s++) if (*s == L'/') *s = L'\\';
    DWORD n = GetFullPathNameW(p, 0, NULL, NULL);
    if (!n) { failed(GetLastError()); free(p); return NULL; }
    wchar_t *w = xalloc((size_t)n * sizeof *w);
    DWORD len = GetFullPathNameW(p, n, w, NULL);
    DWORD err = GetLastError();
    free(p);
    if (!len || len >= n) { failed(err); free(w); return NULL; }
    return w;
}

wchar_t *cb_wpath(const char *path) {
    wchar_t *w = absolute(path);
    if (!w || !wcsncmp(w, L"\\\\?\\", 4) || !wcsncmp(w, L"\\\\.\\", 4)) return w;
    int unc = !wcsncmp(w, L"\\\\", 2);
    wchar_t *out = xalloc((wcslen(w) + 9) * sizeof *out);
    wcscpy(out, unc ? L"\\\\?\\UNC\\" : L"\\\\?\\");
    wcscat(out, w + (unc ? 2 : 0));
    free(w);
    return out;
}

char *cb_abspath(const char *path) {
    wchar_t *w = absolute(path);
    if (!w) return NULL;
    for (wchar_t *s = w; *s; s++) if (*s == L'\\') *s = L'/';
    char *out = cb_utf8(w);
    free(w);
    return out;
}

static int descriptor(HANDLE h) {
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
    if (fd == -1) CloseHandle(h);
    return fd;
}

#define SHARE_ALL (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)

/* A scanner may hold a file for tens of milliseconds. Bound the backoff
 * to 95 ms of requested sleep. Never wait on a game's advisory lock. */
static int retry_share(unsigned attempt) {
    static const DWORD delay[] = { 1, 2, 4, 8, 16, 32, 32 };
    if (attempt >= sizeof delay / sizeof *delay) return 0;
    Sleep(delay[attempt]);
    return 1;
}

static HANDLE open_read(const wchar_t *path, DWORD flags) {
    for (unsigned attempt = 0; ; attempt++) {
        HANDLE h = CreateFileW(path, GENERIC_READ, SHARE_ALL, NULL, OPEN_EXISTING, flags, NULL);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION) return h;
        if (!retry_share(attempt)) return h;
    }
}

FILE *cb_fopen(const char *path, const char *mode) {
    wchar_t *w = cb_wpath(path);
    if (!w) return NULL;
    FILE *f = NULL;
    if (!strcmp(mode, "rb")) {
        /* Readers must not stop a writer putting the next version in place. */
        HANDLE h = open_read(w, 0);
        if (h == INVALID_HANDLE_VALUE) failed(GetLastError());
        else {
            int fd = descriptor(h);
            if (fd != -1 && !(f = _fdopen(fd, mode))) _close(fd);
        }
    } else {
        wchar_t *m = cb_wide(mode);
        if (m) f = _wfopen(w, m);
        free(m);
    }
    free(w);
    return f;
}

int cb_mkdir(const char *path) {
    wchar_t *w = cb_wpath(path);
    if (!w) return -1;
    int rc = CreateDirectoryW(w, NULL) ? 0 : failed(GetLastError());
    free(w);
    return rc;
}

int cb_unlink(const char *path) {
    wchar_t *w = cb_wpath(path);
    if (!w) return -1;
    int rc = DeleteFileW(w) ? 0 : failed(GetLastError());
    free(w);
    return rc;
}

int cb_rename(const char *from, const char *to) {
    wchar_t *src = cb_wpath(from), *dst = cb_wpath(to);
    int rc = -1;
    if (src && dst) rc = MoveFileExW(src, dst, MOVEFILE_REPLACE_EXISTING) ? 0 : failed(GetLastError());
    free(src);
    free(dst);
    return rc;
}

static DWORD attributes(const char *path) {
    wchar_t *w = cb_wpath(path);
    if (!w) return INVALID_FILE_ATTRIBUTES;
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES) failed(GetLastError());
    free(w);
    return a;
}

int cb_isdir(const char *path) {
    DWORD a = attributes(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

int file_exists(const char *path) { return attributes(path) != INVALID_FILE_ATTRIBUTES; }

struct CbDir {
    HANDLE find;
    WIN32_FIND_DATAW entry;
    char *name;
};

CbDir *cb_opendir(const char *path) {
    char *pattern = xfmt("%s%s*", path, *path && strchr("/\\", path[strlen(path)-1]) ? "" : "/");
    wchar_t *w = cb_wpath(pattern);
    free(pattern);
    if (!w) return NULL;
    CbDir *d = xalloc(sizeof *d);
    d->find = FindFirstFileW(w, &d->entry);
    if (d->find == INVALID_HANDLE_VALUE) { failed(GetLastError()); free(d); d = NULL; }
    free(w);
    return d;
}

const char *cb_readdir(CbDir *d) {
    if (d->name && !FindNextFileW(d->find, &d->entry)) {
        DWORD err = GetLastError();
        if (err == ERROR_NO_MORE_FILES) errno = 0;
        else failed(err);
        return NULL;
    }
    free(d->name);
    d->name = cb_utf8(d->entry.cFileName);
    return d->name;
}

int cb_dir_isdir(CbDir *d) { return !!(d->entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY); }
int cb_dir_islink(CbDir *d) { return !!(d->entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT); }
int64_t cb_dir_size(CbDir *d) { return ((uint64_t)d->entry.nFileSizeHigh << 32) | d->entry.nFileSizeLow; }

void cb_closedir(CbDir *d) {
    FindClose(d->find);
    free(d->name);
    free(d);
}

/* A virus scanner, an indexer or a backup can hold a file for a moment,
 * often just after we last wrote it. Give it up to a second of real time:
 * a save is worth a late tick. Never wait indefinitely for another app. */
static int again(int *slept, DWORD error) {
    if (*slept >= 1000 || (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED &&
                           error != ERROR_USER_MAPPED_FILE)) return 0;
    int ms = *slept < 4 ? 1 : *slept < 100 ? *slept / 4 : 25;
    Sleep(ms);
    *slept += ms;
    return 1;
}

/* Puts an open file in place of the one at path. On Windows 10 and NTFS
 * the first form replaces even a file others are reading, as on Unix, if
 * they allowed it to be deleted. Elsewhere it fails and the second one
 * has to wait for them. */
static int rename_open(HANDLE h, const wchar_t *path) {
    DWORD bytes = (DWORD)wcslen(path) * sizeof *path;
    DWORD len = sizeof(FILE_RENAME_INFO) + bytes, err;
    FILE_RENAME_INFO *r = xalloc(len);
    r->FileNameLength = bytes;
    memcpy(r->FileName, path, bytes);
    /* These need not be in the compiler's headers: FileRenameInfoEx, and
     * its flags in place of ReplaceIfExists (replace, POSIX semantics). */
    const FILE_INFO_BY_HANDLE_CLASS rename_ex = 22;
    const DWORD unix_way = 1 | 2;
    for (int slept = 0; ; ) {
        memcpy(r, &unix_way, sizeof unix_way);
        if (SetFileInformationByHandle(h, rename_ex, r, len)) break;
        memset(r, 0, sizeof unix_way);
        r->ReplaceIfExists = TRUE;
        if (SetFileInformationByHandle(h, FileRenameInfo, r, len)) break;
        err = GetLastError();
        DWORD a = GetFileAttributesW(path);     /* these it will always refuse */
        if ((a != INVALID_FILE_ATTRIBUTES && a & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY)) || !again(&slept, err)) {
            free(r);
            SetLastError(err);
            return 0;
        }
    }
    free(r);
    return 1;
}

/* Use a private, newly created file in the same directory. The rename is
 * one operation on its open handle. Never truncate or unlink the old one,
 * even when the volume is full or another program has it open. */
static int put(const wchar_t *path, const void *data, size_t n, int save) {
    static unsigned serial;
    char *me = process_name();
    char *leaf = xfmt(".cb-%s-%u.tmp", me, __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED));
    free(me);
    size_t dir = (size_t)(wcsrchr(path, L'\\') + 1 - path);
    wchar_t *tmp = xalloc((dir + strlen(leaf) + 1) * sizeof *tmp);
    memcpy(tmp, path, dir * sizeof *tmp);
    for (size_t i = 0; leaf[i]; i++) tmp[dir+i] = (wchar_t)leaf[i];
    free(leaf);
    /* As soon as it is renamed readers can reach this handle, even
     * before we get to CloseHandle. They must be able to open it. */
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE | DELETE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD err = GetLastError();
    free(tmp);
    if (h == INVALID_HANDLE_VALUE) return failed(err);

    /* If interrupted while filling a save, leave no unfinished file. */
    FILE_DISPOSITION_INFO drop = { TRUE };
    int marked = save && SetFileInformationByHandle(h, FileDispositionInfo, &drop, sizeof drop);
    const uint8_t *p = data;
    while (n) {
        DWORD chunk = n > (1u << 24) ? 1u << 24 : (DWORD)n, wrote;
        if (!WriteFile(h, p, chunk, &wrote, NULL) || !wrote) goto bad;
        n -= wrote;
        p += wrote;
    }
    if (save) {
        FILE_DISPOSITION_INFO keep = { FALSE };
        if (!FlushFileBuffers(h) || (marked && !SetFileInformationByHandle(h, FileDispositionInfo, &keep, sizeof keep))) goto bad;
    }
    if (rename_open(h, path)) { CloseHandle(h); return 0; }
bad:
    err = GetLastError();
    SetFileInformationByHandle(h, FileDispositionInfo, &drop, sizeof drop);
    CloseHandle(h);
    return failed(err);
}

int write_file(const char *path, const char *data, size_t n) {
    wchar_t *w = cb_wpath(path);
    if (!w) return -1;
    int rc = put(w, data, n, 0);
    free(w);
    return rc;
}

static char *known_folder(REFKNOWNFOLDERID id) {
    PWSTR path = NULL;
    HRESULT hr = SHGetKnownFolderPath(id, 0, NULL, &path);
    char *out = SUCCEEDED(hr) ? cb_utf8(path) : NULL;
    CoTaskMemFree(path);
    if (!out) { errno = EIO; return NULL; }
    for (char *p = out; *p; p++) if (*p == '\\') *p = '/';
    return out;
}

/* Keep a directory in place while using its children. A junction is a
 * reparse point too. Check the handle we keep, as well as the name for
 * filesystems that only expose link attributes through the directory. */
static HANDLE directory(const wchar_t *path, int create, int writable, DWORD *volume) {
    if (create && !CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        failed(GetLastError()); return NULL;
    }
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES | (writable ? FILE_ADD_FILE : 0),
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) { failed(GetLastError()); return NULL; }
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(h, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || (GetFileAttributesW(path) & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(h); errno = EACCES; return NULL;
    }
    if (volume) *volume = info.dwVolumeSerialNumber;
    return h;
}

static char *appdir;
const char *cb_win_appdir(void) { return appdir; }

int cb_win_data(const char *app) {
    if (!app || !cb_name_ok(app) || strchr(app, '/')) return -1;
    if (appdir) return -1;
    char *base = known_folder(&FOLDERID_LocalAppData);
    if (!base) return -1;
    char *dir = xfmt("%s/%s", base, app);
    free(base);
    wchar_t *w = cb_wpath(dir);
    HANDLE pin = w ? directory(w, 1, 0, NULL) : NULL;
    free(w);
    if (!pin) { free(dir); return -1; }
    char *data = xfmt("%s/data", dir);
    w = cb_wpath(data);
    free(data);
    HANDLE d = w ? directory(w, 1, 1, NULL) : NULL;
    free(w);
    if (!d) { CloseHandle(pin); free(dir); return -1; }
    CloseHandle(d);
    appdir = dir;           /* keep pin for the lifetime of the game */
    return 0;
}

/* The root is the program directory, or an application directory above.
 * A program's own names have already passed cb_name_ok (at most 200
 * bytes). Pin each parent without permitting rename or deletion. */
typedef struct { wchar_t *path; HANDLE parent[104]; int n; DWORD volume; } Guard;

static void release(Guard *g) {
    int saved = errno;
    while (g->n) CloseHandle(g->parent[--g->n]);
    free(g->path);
    errno = saved;
}

static int below(Guard *g, const char *root, const char *rel, int create, int writable) {
    wchar_t *w = cb_wpath(root);
    if (!w) return -1;
    size_t n = wcslen(w);
    g->path = xalloc((n + strlen(rel) + 2) * sizeof *w);
    memcpy(g->path, w, n * sizeof *w);
    free(w);
    if (n && g->path[n-1] != L'\\') g->path[n++] = L'\\';
    for (const char *p = rel; *p; p++) {
        if (*p != '/') {
            if (*p == '\\' || *p == ':' || (*p == '.' && (!p[1] || p[1] == '/'))) {
                errno = EINVAL; release(g); return -1;
            }
            g->path[n++] = (wchar_t)*p;
            continue;
        }
        if (g->n >= (int)(sizeof g->parent / sizeof *g->parent)) { errno = ENAMETOOLONG; release(g); return -1; }
        HANDLE h = directory(g->path, create, writable && !strchr(p + 1, '/'), &g->volume);
        if (!h) { release(g); return -1; }
        g->parent[g->n++] = h;
        g->path[n++] = L'\\';
    }
    return 0;
}

/* Some filesystems expose a link as its target even when opened with
 * OPEN_REPARSE_POINT. Check the actual file against its pinned parent too.
 * The root itself may legitimately have a different spelling. */
static FILE_NAME_INFO *volume_name(HANDLE h) {
    /* FileNameInfo is relative to the volume. It works for long paths
     * even where GetFinalPathNameByHandleW stops at MAX_PATH. */
    for (int large = 0; large < 2; large++) {
        DWORD len = sizeof(FILE_NAME_INFO) + (large ? 32768 : 512) * sizeof(wchar_t);
        FILE_NAME_INFO *info = malloc(len + sizeof(wchar_t));
        if (!info) return NULL;
        if (GetFileInformationByHandleEx(h, FileNameInfo, info, len)) {
            info->FileName[info->FileNameLength / sizeof(wchar_t)] = 0;
            return info;
        }
        DWORD err = GetLastError();
        free(info);
        if (err != ERROR_MORE_DATA && err != ERROR_INSUFFICIENT_BUFFER) break;
    }
    return NULL;
}

static int same_child(HANDLE h, const Guard *g, DWORD volume) {
    if (!g->n || g->volume != volume) return 0;
    FILE_NAME_INFO *file = volume_name(h), *parent = volume_name(g->parent[g->n-1]);
    wchar_t *slash = file ? wcsrchr(file->FileName, L'\\') : NULL;
    int ok = slash && parent && !_wcsicmp(slash, wcsrchr(g->path, L'\\'));
    if (ok) { *slash = 0; ok = !_wcsicmp(file->FileName, parent->FileName); }
    free(file);
    free(parent);
    return ok;
}

static int plain(HANDLE h, int64_t *size, const Guard *own, int *replaced) {
    if (h == INVALID_HANDLE_VALUE) return failed(GetLastError());
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileType(h) != FILE_TYPE_DISK) { CloseHandle(h); errno = ENOENT; return -1; }
    if (!GetFileInformationByHandle(h, &info)) { CloseHandle(h); errno = EIO; return -1; }
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { CloseHandle(h); errno = ENOENT; return -1; }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || (own && info.nNumberOfLinks > 1)) goto denied;
    if (own && !same_child(h, own, info.dwVolumeSerialNumber)) {
        /* NTFS can unlink an open reader's file during the name check.
         * Ask again after the mismatch. Never accept the unmatched handle. */
        FILE_STANDARD_INFO state;
        if (replaced && GetFileInformationByHandleEx(h, FileStandardInfo, &state, sizeof state) &&
            state.DeletePending && !state.NumberOfLinks) *replaced = 1;
        goto denied;
    }
    *size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    return descriptor(h);
denied:
    CloseHandle(h);
    errno = EACCES;
    return -1;
}

int cb_game_open(const char *root, const char *rel, int64_t *size) {
    Guard g = { 0 };
    if (below(&g, root, rel, 0, 0)) return -1;
    /* Keep the parents pinned across both scanner waits and replacements.
     * Bound retries even if another process continually replaces the file. */
    int fd, slept = 0, retries = 0;
    for (;;) {
        HANDLE h = CreateFileW(g.path, GENERIC_READ, SHARE_ALL, NULL, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION &&
            again(&slept, ERROR_SHARING_VIOLATION)) continue;
        int replaced = 0;
        fd = plain(h, size, &g, &replaced);
        if (!replaced || ++retries == 8) break;
    }
    release(&g);
    return fd;
}

int cb_game_put(const char *root, const char *rel, const void *data, size_t n) {
    Guard g = { 0 };
    if (below(&g, root, rel, 1, 0)) return -1;
    int rc = put(g.path, data, n, 1);
    release(&g);
    return rc;
}

int cb_game_remove(const char *root, const char *rel) {
    Guard g = { 0 };
    if (below(&g, root, rel, 0, 0)) return -1;
    int rc = DeleteFileW(g.path) ? 0 : failed(GetLastError());
    release(&g);
    return rc;
}

CbDir *cb_game_dir(const char *root, const char *rel) {
    Guard g = { 0 };
    if (below(&g, root, rel, 0, 0)) return NULL;       /* rel ends in / */
    char *path = cb_utf8(g.path);
    CbDir *d = path ? cb_opendir(path) : NULL;
    free(path);
    release(&g);
    return d;
}

/* The caller's quota on the volume it will save to, including when
 * running from another drive with saves under LocalAppData. */
int cb_game_space(const char *root, int64_t *size) {
    Guard g = { 0 };
    if (below(&g, root, "data/", 0, 0)) {
        if (errno != ENOENT) return -1;
        g.path = cb_wpath(root);
        if (!g.path) return -1;
    }
    ULARGE_INTEGER bytes;
    BOOL ok = GetDiskFreeSpaceExW(g.path, &bytes, NULL, NULL);
    release(&g);
    if (!ok) return -1;
    *size = bytes.QuadPart > INT64_MAX ? INT64_MAX : (int64_t)bytes.QuadPart;
    return 0;
}

int cb_game_lock(const char *root, const char *rel) {
    Guard g = { 0 };
    if (below(&g, root, rel, 1, 1)) return -1;
    HANDLE h = CreateFileW(g.path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    int64_t size;
    int fd = plain(h, &size, &g, NULL);
    release(&g);
    if (fd < 0) return -1;
    /* A byte far beyond the end: readers may still read the lock file. */
    OVERLAPPED where = { 0 };
    where.OffsetHigh = 0x40000000;
    if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &where)) return fd;
    DWORD err = GetLastError();
    _close(fd);
    errno = err == ERROR_LOCK_VIOLATION ? EAGAIN :
            err == ERROR_NOT_SUPPORTED || err == ERROR_INVALID_FUNCTION ? ENOTSUP : EIO;
    return -1;
}

/* --allow files: absolute drive paths, / on the current drive or ~/.
 * No device namespaces, named pipes, streams or drive-relative paths. */
int cb_disk_open(const char *path, int64_t *size) {
    if (!strncmp(path, "~/", 2)) {
        char *home = known_folder(&FOLDERID_Profile);
        if (!home) return -1;
        char *full = xfmt("%s%s", home, path + 1);
        free(home);
        int fd = cb_disk_open(full, size);
        free(full);
        return fd;
    }
    int drive = ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':';
    const char *p = path + 2 * drive;
    if ((*p != '/' && *p != '\\') || p[1] == '/' || p[1] == '\\' || strchr(p, ':')) { errno = EINVAL; return -1; }
    wchar_t *w = cb_wpath(path);
    if (!w) return -1;
    HANDLE h = open_read(w, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS);
    int fd = plain(h, size, NULL, NULL);
    free(w);
    return fd;
}
#endif
