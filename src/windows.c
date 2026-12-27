#ifdef _WIN32
/* Native Windows entry. The compiler is a console program. A packaged
 * application has a GUI entry and supplies its defaults in cb_app_start. */
#include "cbang.h"
#include "winfs.h"
#ifdef CB_APP
#include "floor.h"
#endif
#include <windows.h>

static const char *bundle;
const char *cb_bundle(void) { return bundle; }

/* A prebuilt application must never consult or compile loose source.
 * The two names in the index are hashes, never paths. */
int cb_load_bundle(const char *dir, CompileResult *res, char assets_id[17]) {
    const char *hex = "0123456789abcdef";
    size_t len = 0;
    char *index = read_file(xfmt("%s/binary/windows.txt", dir), &len);
    if (!index || len != 34 || strspn(index, hex) != 16 || index[16] != ' ' ||
        strspn(index + 17, hex) != 16 || index[33] != '\n') {
        fprintf(stderr, "cbang: missing or malformed binary/windows.txt\n");
        free(index);
        return -1;
    }
    memset(res, 0, sizeof *res);
    memcpy(res->code_hash, index, 16);
    memcpy(assets_id, index + 17, 16);
    assets_id[16] = 0;
    free(index);
    int n = snprintf(res->lib_path, sizeof res->lib_path, "%s/binary/%s.dll", dir, res->code_hash);
    if (n < 0 || (size_t)n >= sizeof res->lib_path || !file_exists(res->lib_path) ||
        !file_exists(xfmt("%s/binary/%s.meta", dir, res->code_hash))) {
        fprintf(stderr, "cbang: missing packaged library or metadata for %s\n", res->code_hash);
        return -1;
    }
    return 0;
}

int cb_main(int argc, char **argv);

#ifdef CB_APP
int cb_app_start(const char *dir, int *argc, char ***argv);

static const char *launch_error =
    "The application files are missing or unreadable.\n\n"
    "Right-click the ZIP, choose Extract All, then open the EXE in the extracted folder. "
    "Keep the binary folder next to it. If you use OneDrive, make the entire folder available offline.";
static int need_vulkan;

void cb_require_vulkan(void) { need_vulkan = 1; }

/* Called on the boot thread, after window attachment and before init.
 * A pixel-buffer app can run normally without Vulkan. */
int cb_bundle_graphics(CbHost *h) {
    if (need_vulkan && !h->gpu_ok(NULL)) {
        char detail[1024] = { 0 };
        h->gpu_message(NULL, (CbSlice){ detail, sizeof detail - 1 });
        launch_error = xfmt("%s needs Vulkan 1.3.\n\n"
                            "Install the latest graphics driver for your Intel, AMD or NVIDIA GPU, "
                            "then reopen %s. If the GPU cannot run Vulkan 1.3, use a newer GPU.%s%s",
                            bundle, bundle, *detail ? "\n\n" : "", detail);
        fprintf(stderr, "%s\n", launch_error);
        return 1;
    }
    launch_error = NULL;
    return 0;
}

static int bundled(int argc, char **argv) {
    const char *path = self_path(), *slash = strrchr(path, '/');
    if (!slash) return 1;
#ifdef CB_APP_NAME
    bundle = CB_APP_NAME;
#else
    const char *name = slash + 1, *ext = strrchr(name, '.');
    if (!ext || ext == name) return 1;
    bundle = xstrndup(name, ext - name);
#endif
    char *dir = xstrndup(path, slash - path);
    /* Explorer can unpack just the EXE into a temporary directory.
     * Fail before opening a window, creating saves or touching the GPU. */
    if (!file_exists(xfmt("%s/binary/windows.txt", dir))) {
        fprintf(stderr, "%s\n", launch_error);
        return 1;
    }
    if (cb_win_data(bundle)) {
        launch_error = "The local save folder could not be opened. Check that you can write to LocalAppData and have free disk space.";
        fprintf(stderr, "cbang: cannot open local application data for %s\n", bundle);
        return 1;
    }
    /* Explorer supplies no standard error stream. Leave a launch log
     * beside the data directory, never in the installation. */
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    /* A second launch just raises the existing window. Opening its log
     * for writing would truncate the original process's diagnostics. */
    int copy;
    if ((!err || err == INVALID_HANDLE_VALUE) && !cb_copies(dir, &copy, 1)) {
        wchar_t *log = cb_wpath(xfmt("%s/last.log", cb_win_appdir()));
        if (log && _wfreopen(log, L"w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
        free(log);
    }
    if (cb_app_start(dir, &argc, &argv)) return 1;
    return cb_main(argc, argv);
}
#endif

int wmain(int argc, wchar_t **wide) {
    /* The Windows CRT buffers redirected stderr until exit. A live
     * client needs the startup verdict and any Errors during the run. */
    setvbuf(stderr, NULL, _IONBF, 0);
    char **argv = xalloc(((size_t)argc + 1) * sizeof *argv);
    for (int i = 0; i < argc; i++) {
        argv[i] = cb_utf8(wide[i]);
        if (!argv[i]) { fputs("cbang: invalid Unicode in arguments\n", stderr); return 1; }
    }
#ifdef CB_APP
    if (argc <= 1 || strcmp(argv[1], "--cbang")) {
        int result = bundled(argc, argv);
        if (result && launch_error && argc == 1) {
            wchar_t *message = cb_wide(launch_error), *title = bundle ? cb_wide(bundle) : NULL;
            MessageBoxW(NULL, message, title, MB_ICONERROR);
            free(message);
            free(title);
        }
        return result;
    }
#endif
    return cb_main(argc, argv);
}
#endif
