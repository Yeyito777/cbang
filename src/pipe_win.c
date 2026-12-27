#ifdef _WIN32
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

const char *cb_stage_problem(void) { return NULL; }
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

/* Protect only the digest. Passing a full driver cache through DPAPI
 * blocked the window thread for over 1.5 s on an 18 MB cache. The file is
 * a DWORD length, that many protected bytes, then the ordinary driver data.
 * Bound the header before calling DPAPI, and verify every byte of the
 * payload before the caller checks the Vulkan header. */
enum { HEADER_LIMIT = 4096 };

void *cb_pipe_cache_read(size_t *bytes) {
    *bytes = 0;
    if (!device.cbData) return NULL;
    int64_t n;
    int fd = cb_game_open(cb_win_appdir(), file, &n);
    if (fd < 0) return NULL;
    BYTE header[HEADER_LIMIT], *data = NULL;
    DWORD len;
    if (_read(fd, &len, sizeof len) == sizeof len && len && len <= sizeof header &&
        _read(fd, header, len) == (int)len) {
        n -= (int64_t)sizeof len + len;
        DATA_BLOB blob = { len, header }, plain;
        if (n > 0 && n <= CB_PIPE_CACHE_LIMIT &&
            CryptUnprotectData(&blob, NULL, &device, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
            if (plain.cbData == sizeof loaded && (data = malloc((size_t)n))) {
                if (_read(fd, data, (unsigned)n) == n && digest(data, (DWORD)n, loaded) &&
                    !memcmp(loaded, plain.pbData, sizeof loaded)) {
                    *bytes = (size_t)n;
                    hit = 1;
                } else {
                    free(data);
                    data = NULL;
                }
            }
            LocalFree(plain.pbData);
        }
    }
    _close(fd);
    return data;
}

void cb_pipe_cache_write(const void *data, size_t n) {
    BYTE sum[32];
    if (!device.cbData || !data || !n || n > CB_PIPE_CACHE_LIMIT ||
        !digest(data, (DWORD)n, sum) || (hit && !memcmp(loaded, sum, 32))) return;
    DATA_BLOB plain = { sizeof sum, sum }, blob;
    if (!CryptProtectData(&plain, NULL, &device, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &blob)) return;
    if (blob.cbData && blob.cbData <= HEADER_LIMIT) {
        size_t prefix = sizeof blob.cbData + blob.cbData;
        BYTE *buf = malloc(prefix + n);
        if (buf) {
            memcpy(buf, &blob.cbData, sizeof blob.cbData);
            memcpy(buf + sizeof blob.cbData, blob.pbData, blob.cbData);
            memcpy(buf + prefix, data, n);
            if (!cb_game_put(cb_win_appdir(), file, buf, prefix + n)) {
                memcpy(loaded, sum, sizeof loaded);
                hit = 1;
            }
            free(buf);
        }
    }
    LocalFree(blob.pbData);
}
#endif
