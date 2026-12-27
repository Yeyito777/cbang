/* From the repository root with MinGW-w64 (or its cross compiler):
 * gcc -std=gnu11 -D_WIN32_WINNT=0x0A00 -Isrc -static tests/windows/files.c src/winfs.c src/util.c src/assets.c -lshell32 -lole32 -luuid -lbcrypt -o files.exe
 * To force an NTFS replacement during a guarded read, substitute
 * -DCB_TEST_RENAME for src/winfs.c in that command.
 * Run files.exe on Windows, or wine64 ./files.exe. Use a writable directory
 * on a local volume. Each run uses its own directory and LocalAppData name.
 * To interrupt more saves with randomized timing, pass a count and seed,
 * for example files.exe --kills 32 1234. */
#include "cbang.h"
#include "winfs.h"
#include "winspawn.h"
#include <errno.h>
#include <io.h>
#include <pthread.h>
#include <shlobj.h>

#define check(e) do { if (!(e)) { fprintf(stderr, "line %d: %s (errno %d, Win32 %lu)\n", \
    __LINE__, #e, errno, GetLastError()); exit(1); } } while (0)

#ifdef CB_TEST_RENAME
/* Replace just after the reader checks the link count, before it verifies
 * the name. Only this test build interposes on the Windows call. */
static const char *replace_dir;
static BOOL WINAPI query_name(HANDLE h, FILE_INFO_BY_HANDLE_CLASS kind, void *info, DWORD size) {
    if (replace_dir && kind == FileNameInfo) {
        const char *dir = replace_dir;
        replace_dir = NULL;
        check(!cb_game_put(dir, "data/slot", "next", 4));
    }
    return GetFileInformationByHandleEx(h, kind, info, size);
}
#define GetFileInformationByHandleEx query_name
#include "winfs.c"
#undef GetFileInformationByHandleEx
#endif

static void rmdir_at(const char *dir, const char *name) {
    char *path = *name ? xfmt("%s/%s", dir, name) : NULL;
    wchar_t *w = cb_wpath(path ? path : dir);
    check(w && RemoveDirectoryW(w));
    free(w);
    free(path);
}

static void contents(const char *path, const char *expected) {
    size_t n;
    char *data = read_file(path, &n);
    check(data && n == strlen(expected) && !memcmp(data, expected, n));
    free(data);
}

static void snapshot(const char *dir) {
    /* The same manifest id, version and bytes as the Linux snapshot. */
    const char bytes[] = "a\x1a\0\xff\n";
    const char *rel = "changeable/assets/pics/sky.ppm";
    check(!cb_game_put(dir, rel, bytes, 5));
    char id[17];
    check(!cb_snapshot_assets(dir, id) && !strcmp(id, "2c1bab8ac522896b"));
    check(!cb_game_remove(dir, rel));
    Manifest *m = cb_manifest_load(dir, id);
    check(m && m->version == 1159891307 && m->n == 1);
    const Asset *a = cb_manifest_find(m, "pics/sky.ppm");
    check(a && a->size == 5 && a->version == 0x68ee0f41);
    char *path = xfmt("%s/binary/assets/%s", dir, a->hash);
    size_t n;
    char *data = read_file(path, &n);
    check(data && n == 5 && !memcmp(bytes, data, n));
    free(data);
    cb_manifest_free(m);
    check(!cb_unlink(path) && !cb_unlink(xfmt("%s/binary/assets-%s.txt", dir, id)));
    rmdir_at(dir, "binary/assets");
    rmdir_at(dir, "binary");
    rmdir_at(dir, "changeable/assets/pics");
    rmdir_at(dir, "changeable/assets");
    rmdir_at(dir, "changeable");
}

/* Model a scanner that temporarily has the file open. The actual operation
 * has to complete on its own while the timer releases the conflicting handle. */
typedef struct { HANDLE reader, timer, closed; } Scan;
static VOID CALLBACK release_reader(void *arg, BOOLEAN timed_out) {
    (void)timed_out;
    Scan *s = arg;
    CloseHandle(s->reader);
    SetEvent(s->closed);
}

static void scan(Scan *s, const wchar_t *path, DWORD share) {
    s->reader = CreateFileW(path, GENERIC_READ, share, NULL, OPEN_EXISTING, 0, NULL);
    check(s->reader != INVALID_HANDLE_VALUE);
    s->closed = CreateEventW(NULL, TRUE, FALSE, NULL);
    check(s->closed && CreateTimerQueueTimer(&s->timer, NULL, release_reader, s, 30, 0, WT_EXECUTEONLYONCE));
}

static void finish_scan(Scan *s) {
    check(WaitForSingleObject(s->closed, 3000) == WAIT_OBJECT_0);
    DeleteTimerQueueTimer(NULL, s->timer, INVALID_HANDLE_VALUE);
    CloseHandle(s->closed);
}

static void sharing(const char *dir) {
    const char *rel = "data/scan";
    char *path = cb_abspath(xfmt("%s/%s", dir, rel));
    wchar_t *wide = cb_wpath(path);
    check(!cb_game_put(dir, rel, "first", 5));

    Scan s;
    scan(&s, wide, FILE_SHARE_READ);
    check(!cb_game_put(dir, rel, "second", 6));
    finish_scan(&s);
    scan(&s, wide, 0);
    int64_t size;
    int fd = cb_game_open(dir, rel, &size);
    char bytes[6];
    check(fd >= 0 && size == 6 && _read(fd, bytes, 6) == 6 && !memcmp(bytes, "second", 6));
    _close(fd);
    finish_scan(&s);

    scan(&s, wide, FILE_SHARE_READ);
    check(!write_file(path, "third", 5));
    finish_scan(&s);
    scan(&s, wide, 0);
    contents(path, "third");
    finish_scan(&s);
    scan(&s, wide, 0);
    fd = cb_disk_open(path, &size);
    check(fd >= 0 && size == 5 && _read(fd, bytes, 5) == 5 && !memcmp(bytes, "third", 5));
    _close(fd);
    finish_scan(&s);

    HANDLE deny = CreateFileW(wide, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    check(deny != INVALID_HANDLE_VALUE);
    check(!read_file(path, NULL) && errno == EACCES);
    CloseHandle(deny);
    check(!cb_game_remove(dir, rel));
    free(wide);
    free(path);
}

static void *let_go(void *file) {
    Sleep(300);
    CloseHandle(file);
    return NULL;
}

static void paths(const char *dir) {
    check(!cb_wide("\xff") && !cb_wide("\xc0\x80"));
    const char *bad[] = { "../out", "a/./b", "d/COM1.txt", "lPt9", "aux.a", "a/Prn", "Nul", "con/lock",
                          "dir./file", "a.", "c:/x", "a:b", "\\\\host", "a\\b", "d//f", NULL };
    for (int i = 0; bad[i]; i++) check(!cb_name_ok(bad[i]));
    check(cb_name_ok("world/auxiliary.file") && cb_name_ok("CONTEXT/COM10.dat"));
    int64_t size;
    check(cb_disk_open("C:relative", &size) < 0 && errno == EINVAL);
    check(cb_disk_open("//./pipe/foo", &size) < 0 && errno == EINVAL);
    check(cb_disk_open("C:/file:stream", &size) < 0 && errno == EINVAL);
    check(cb_game_put(dir, "data/../other", "x", 1) < 0);
    const char *save = "data/slot";
    check(!cb_game_put(dir, save, "old", 3));
    check(!cb_game_put(dir, save, "new", 3));
    char *path = cb_abspath(xfmt("%s/%s", dir, save));
    wchar_t *wide = cb_wpath(path);
    /* A refused replace may not delete the previous version. */
    HANDLE deny = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    check(deny != INVALID_HANDLE_VALUE);
    check(cb_game_put(dir, save, "different", 9) < 0);
    CloseHandle(deny);
    contents(path, "new");
    /* As a virus scanner does: it has the save open for a moment, or for
     * longer but with others free to delete it (NTFS on Windows 10). */
    pthread_t scanner;
    deny = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    check(deny != INVALID_HANDLE_VALUE && !pthread_create(&scanner, NULL, let_go, deny));
    check(!cb_game_put(dir, save, "held", 4));
    pthread_join(scanner, NULL);
    deny = CreateFileW(wide, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    check(deny != INVALID_HANDLE_VALUE && !pthread_create(&scanner, NULL, let_go, deny));
    int held = cb_game_open(dir, save, &size);
    check(held >= 0 && size == 4);
    _close(held);
    pthread_join(scanner, NULL);
    deny = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    check(deny != INVALID_HANDLE_VALUE);
    int replaced = !cb_game_put(dir, save, "new", 3);
    if (!replaced) puts("a save others read cannot be replaced here");
    /* A reader already inside the old file keeps seeing those bytes. */
    char held_bytes[4];
    DWORD got;
    check(ReadFile(deny, held_bytes, sizeof held_bytes, &got, NULL) && got == 4 && !memcmp(held_bytes, "held", 4));
    CloseHandle(deny);
    contents(path, replaced ? "new" : "held");
#ifdef CB_TEST_RENAME
    if (replaced) {
        replace_dir = dir;
        int reader = cb_game_open(dir, save, &size);
        check(!replace_dir && reader >= 0);
        char bytes[4];
        check(_read(reader, bytes, sizeof bytes) == size);
        check((size == 3 && !memcmp(bytes, "new", 3)) || (size == 4 && !memcmp(bytes, "next", 4)));
        _close(reader);
        contents(path, "next");
        puts("replacement during guarded read passed");
    }
#endif
    /* A save made read-only is refused at once, not waited for. */
    check(!cb_game_put(dir, save, "new", 3) && SetFileAttributesW(wide, FILE_ATTRIBUTE_READONLY));
    ULONGLONG began = GetTickCount64();
    check(cb_game_put(dir, save, "different", 9) < 0 && GetTickCount64() - began < 500);
    DWORD attrs = GetFileAttributesW(wide);
    check(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY));
    check(SetFileAttributesW(wide, FILE_ATTRIBUTE_NORMAL));
    char bytes[4] = { 0 };
    int fd = cb_disk_open(path, &size);
    check(fd >= 0 && size == 3 && _read(fd, bytes, 3) == 3 && !strcmp(bytes, "new"));
    _close(fd);

    /* A second link cannot be used to read a file from outside data/. */
    wchar_t *link = cb_wpath(xfmt("%s/other", dir));
    check(CreateHardLinkW(link, wide, NULL));
    check(cb_game_open(dir, save, &size) < 0 && cb_game_lock(dir, save) < 0);
    check(!cb_game_remove(dir, save));
    check(GetFileAttributesW(link) != INVALID_FILE_ATTRIBUTES && DeleteFileW(link));
    free(link);
    free(wide);
    free(path);
    /* Beyond MAX_PATH, even if the test executable has no manifest. */
    char name[181];
    memset(name, 'x', sizeof name - 1);
    name[sizeof name - 1] = 0;
    char *nested = xfmt("%s/%s", dir, name);
    char *deep = xfmt("data/%s", name);
    check(!cb_mkdir(nested) && !cb_game_put(nested, deep, "long", 4));
    fd = cb_game_open(nested, deep, &size);
    check(fd >= 0 && size == 4);
    _close(fd);
    check(!cb_game_remove(nested, deep));
    rmdir_at(nested, "data");
    rmdir_at(nested, "");

    /* Symlinks may require developer mode or elevated rights on Windows. */
    wchar_t *alias = cb_wpath(xfmt("%s/data/link", dir)), *target = cb_wpath(dir);
    if (CreateSymbolicLinkW(alias, target, SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) &&
        GetFileAttributesW(alias) != INVALID_FILE_ATTRIBUTES) {
        check(cb_game_put(dir, "data/link/out", "x", 1) < 0);
        check(!cb_game_dir(dir, "data/link/"));
        check(RemoveDirectoryW(alias));
    } else puts("directory symlink unavailable");
    free(alias);
    free(target);
    rmdir_at(dir, "data");
}

/* Publish each generation before the byte that names it. After a kill the
 * world can be one generation ahead, but never torn or behind that byte. */
enum { SAVE_SIZE = 4 * 1024 * 1024 };
static void writer(const char *app) {
    check(!cb_win_data(app));
    const char *dir = cb_win_appdir();
    check(dir && cb_game_lock(dir, "data/lock") >= 0);
    unsigned char *bytes = xalloc(SAVE_SIZE);
    for (int i = 1; i <= 64; i++) {
        memset(bytes, i, SAVE_SIZE - i);
        check(!cb_game_put(dir, "data/world", bytes, SAVE_SIZE - i));
        check(!cb_game_put(dir, "data/latest", bytes, 1));
    }
}

static int interrupt(const char *app, DWORD delay) {
    PWSTR base = NULL;
    check(SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &base)));
    char *root = cb_utf8(base);
    CoTaskMemFree(base);
    check(root);
    char *dir = xfmt("%s/%s", root, app);
    free(root);
    check(!file_exists(dir));
    const char *args[] = { self_path(), "--writer", app, NULL };
    HANDLE job = cb_job();
    check(job);
    HANDLE child = cb_spawn(self_path(), args, NULL, NULL, NULL, job);
    check(child);
    char *path = xfmt("%s/data/world", dir), *latest = xfmt("%s/data/latest", dir);
    ULONGLONG end = GetTickCount64() + 15000;
    while (!file_exists(latest)) {
        check(GetTickCount64() < end && WaitForSingleObject(child, 1) == WAIT_TIMEOUT);
    }
    check(cb_game_lock(dir, "data/lock") < 0 && errno == EAGAIN);
    check(WaitForSingleObject(child, delay) == WAIT_TIMEOUT);
    check(TerminateProcess(child, 99) && WaitForSingleObject(child, 5000) == WAIT_OBJECT_0);
    CloseHandle(child);
    CloseHandle(job);
    int fd = cb_game_lock(dir, "data/lock");
    check(fd >= 0);
    _close(fd);
    size_t n;
    char *mark = read_file(latest, &n);
    check(mark && n == 1 && mark[0] > 0 && mark[0] <= 64);
    char *data = read_file(path, &n);
    check(data && n && (data[0] == mark[0] || data[0] == mark[0] + 1));
    check(data[0] <= 64 && n == (size_t)(SAVE_SIZE - data[0]));
    for (size_t i = 1; i < n; i++) check(data[i] == data[0]);
    int ahead = data[0] != mark[0];
    free(mark);
    free(data);
    check(!cb_game_remove(dir, "data/latest"));
    check(!cb_game_remove(dir, "data/lock") && !cb_game_remove(dir, "data/world"));
    /* A crash at creation or rename can leave an unpublished dot file. */
    CbDir *d = cb_game_dir(dir, "data/");
    check(d);
    const char *leaf;
    while ((leaf = cb_readdir(d)))
        if (!strncmp(leaf, ".cb-", 4)) check(!cb_unlink(xfmt("%s/data/%s", dir, leaf)));
    cb_closedir(d);
    rmdir_at(dir, "data");
    rmdir_at(dir, "");
    free(latest);
    free(path);
    free(dir);
    return ahead;
}

int main(int argc, char **argv) {
    unsigned long rounds = 1;
    if (argc == 4 && !strcmp(argv[1], "--kills")) {
        rounds = strtoul(argv[2], NULL, 10);
        check(rounds > 0 && rounds <= 1000);
        srand((unsigned)strtoul(argv[3], NULL, 10));
    } else if (argc > 1) {
        check(argc == 3 && !strcmp(argv[1], "--writer") && !strncmp(argv[2], "cbang-files-", 12));
        writer(argv[2]);
        return 0;
    }
    char *app = xfmt("cbang-files-%s", process_name());
    char *dir = xfmt("%s 雪山 🍁", app);
    check(!cb_mkdir(dir));
    sharing(dir);
    paths(dir);
    snapshot(dir);
    rmdir_at(dir, "");
    int ahead = 0;
    for (unsigned long i = 0; i < rounds; i++) ahead += interrupt(app, i ? rand() % 32 : 0);
    if (rounds > 1) printf("%lu interrupted saves passed (%d between publications)\n", rounds, ahead);
    puts("Windows files passed");
    return 0;
}
