/* gcc -std=gnu11 -D_WIN32_WINNT=0x0a00 -Isrc -static tests/windows/pipeline.c src/pipe_win.c src/winfs.c src/util.c src/assets.c -lshell32 -lole32 -luuid -lcrypt32 -lbcrypt -o cache.exe
 * Run from an interactive Windows account. No Vulkan driver needed. */
#include "cbang.h"
#include "stage_cache.h"
#include "winfs.h"
#include "winspawn.h"
#include <shlobj.h>
#include <wincrypt.h>
#include <assert.h>
#include <io.h>

static const char file[] = "cache/pipelines@1";
static const char payload[] = "first\0second";
static const char gpu[] = "device\0driver";

static void miss(void) {
    size_t n = 1;
    assert(!cb_pipe_cache_read(&n) && !n);
}

static void check_cache(const char *name) {
    _putenv_s("CBANG_CACHE", "");
    _putenv_s("CBANG_STAGE_CACHE", "");
    cb_stage_open(".", CB_SPV, gpu, sizeof gpu);
    assert(!cb_pipe_cache_enabled());
    miss();                          /* No private directory outside a bundle. */
    assert(cb_win_data(name) == 0);
    const char *root = cb_win_appdir();
    cb_stage_open(".", CB_SPV, gpu, sizeof gpu);
    miss();
    assert(cb_pipe_cache_enabled());
    cb_pipe_cache_write(payload, sizeof payload);
    cb_stage_close();

    cb_stage_open(".", CB_SPV, "other driver", 12);
    miss();
    cb_stage_open(".", CB_SPV, gpu, sizeof gpu);
    size_t n;
    void *p = cb_pipe_cache_read(&n);
    assert(p && n == sizeof payload && !memcmp(p, payload, n));
    free(p);

    int64_t bytes;
    int fd = cb_game_open(root, file, &bytes);
    assert(fd >= 0 && bytes > 32 && bytes < 4096);
    unsigned char buf[4096];
    assert(_read(fd, buf, sizeof buf) == bytes);
    _close(fd);
    assert(cb_pipe_cache_enabled());
    cb_pipe_cache_write(payload, sizeof payload);
    fd = cb_game_open(root, file, &bytes);
    unsigned char check[4096];
    assert(fd >= 0 && _read(fd, check, sizeof check) == bytes && !memcmp(buf, check, bytes));
    _close(fd);

    cb_stage_close();
    _putenv_s("CBANG_STAGE_CACHE", "off");
    cb_stage_open(".", CB_SPV, gpu, sizeof gpu);
    miss();
    _putenv_s("CBANG_STAGE_CACHE", "");
    cb_stage_open(".", CB_SPV, gpu, sizeof gpu);
    buf[0] ^= 1;
    assert(!cb_game_put(root, file, buf, bytes));
    miss();
    buf[0] ^= 1;
    buf[bytes - 1] ^= 1;
    assert(!cb_game_put(root, file, buf, bytes));
    miss();                          /* Driver byte changed after sealing. */
    buf[bytes - 1] ^= 1;
    assert(!cb_game_put(root, file, buf, bytes / 2));
    miss();
    cb_stage_close();
    assert(!cb_game_remove(root, file));
    assert(RemoveDirectoryW(cb_wpath(xfmt("%s/cache", root))));
    assert(RemoveDirectoryW(cb_wpath(xfmt("%s/data", root))));
}

int main(int argc, char **argv) {
    if (argc == 2 && !strncmp(argv[1], "cbang-cache-", 12) && cb_name_ok(argv[1])) {
        check_cache(argv[1]);
        return 0;
    }
    assert(argc == 1);
    DATA_BLOB sample = { 1, (BYTE *)"x" }, protected;
    if (!CryptProtectData(&sample, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &protected)) {
        printf("Windows pipeline cache skipped (no Data Protection in this session, error %lu)\n", GetLastError());
        return 0;
    }
    LocalFree(protected.pbData);
    /* The app directory is pinned for the life of the process. */
    PWSTR base;
    assert(SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &base)));
    char *name = xfmt("cbang-cache-%s", process_name());
    char *dir = xfmt("%s/%s", cb_utf8(base), name);
    CoTaskMemFree(base);
    assert(!file_exists(dir));
    const char *args[] = { self_path(), name, NULL };
    HANDLE child = cb_spawn(self_path(), args, NULL, NULL, GetStdHandle(STD_ERROR_HANDLE), NULL);
    assert(child && WaitForSingleObject(child, 30000) == WAIT_OBJECT_0);
    DWORD status;
    assert(GetExitCodeProcess(child, &status) && !status);
    CloseHandle(child);
    assert(RemoveDirectoryW(cb_wpath(dir)));
    puts("Windows pipeline cache passed");
    return 0;
}
