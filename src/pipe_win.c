/* The packaged application's private per-user directory holds one bounded
 * driver cache, outside the save tree. DPAPI ties it to the current user
 * and the same Vulkan device key used on Linux. A miss is always harmless. */
#include "stage_cache.h"
#include "winfs.h"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <io.h>
#include <stdlib.h>

static const char file[] = "cache/pipelines@1";
static BYTE device_id[512], loaded[32];
static DATA_BLOB device;
static int hit;

int cb_pipe_cache_enabled(void) { return device.cbData != 0; }

void cb_stage_close(void) {
    device.cbData = 0;
    hit = 0;
}

void cb_stage_open(const char *program, int backend, const void *key, size_t n) {
    (void)program;
    cb_stage_close();
    const char *env = getenv("CBANG_STAGE_CACHE");
    if (!env || !*env) env = getenv("CBANG_CACHE");
    if (!cb_win_appdir() || (env && *env) || backend != CB_SPV || !key || !n || n > sizeof device_id) return;
    device.pbData = memcpy(device_id, key, n);
    device.cbData = (DWORD)n;
}

static int digest(const void *p, DWORD n, BYTE out[32]) {
    BCRYPT_ALG_HANDLE alg;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0)) return 0;
    int ok = !BCryptHash(alg, NULL, 0, (BYTE *)p, n, out, 32);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

/* The file contains a digest of the payload followed by its DPAPI blob.
 * Verify the result independently, then let Vulkan check the inner header. */
void *cb_pipe_cache_read(size_t *bytes) {
    *bytes = 0;
    if (!device.cbData) return NULL;
    int64_t n;
    int fd = cb_game_open(cb_win_appdir(), file, &n);
    if (fd < 0) return NULL;
    BYTE *buf = n > 32 && n <= CB_PIPE_CACHE_LIMIT + 4096 ? malloc((size_t)n) : NULL;
    int ok = buf && _read(fd, buf, (unsigned)n) == n;
    _close(fd);
    void *data = NULL;
    if (ok) {
        DATA_BLOB blob = { (DWORD)n - 32, buf + 32 }, plain;
        if (CryptUnprotectData(&blob, NULL, &device, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
            if (plain.cbData && plain.cbData <= CB_PIPE_CACHE_LIMIT &&
                digest(plain.pbData, plain.cbData, loaded) && !memcmp(loaded, buf, 32)) {
                data = malloc(plain.cbData);
                if (data) {
                    memcpy(data, plain.pbData, plain.cbData);
                    *bytes = plain.cbData;
                    hit = 1;
                }
            }
            LocalFree(plain.pbData);
        }
    }
    free(buf);
    return data;
}

void cb_pipe_cache_write(const void *data, size_t n) {
    BYTE sum[32];
    if (!device.cbData || !data || !n || n > CB_PIPE_CACHE_LIMIT ||
        !digest(data, (DWORD)n, sum) || (hit && !memcmp(loaded, sum, 32))) return;
    DATA_BLOB plain = { (DWORD)n, (BYTE *)data }, blob;
    if (!CryptProtectData(&plain, NULL, &device, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &blob)) return;
    if (blob.cbData <= CB_PIPE_CACHE_LIMIT + 4096 - 32) {
        BYTE *buf = malloc(blob.cbData + 32);
        if (buf) {
            memcpy(buf, sum, 32);
            memcpy(buf + 32, blob.pbData, blob.cbData);
            if (!cb_game_put(cb_win_appdir(), file, buf, blob.cbData + 32)) {
                memcpy(loaded, sum, 32);
                hit = 1;
            }
            free(buf);
        }
    }
    LocalFree(blob.pbData);
}
