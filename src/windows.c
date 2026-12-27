#ifdef _WIN32
/* Native Windows entry. The compiler is a console program. A packaged
 * application has a GUI entry and supplies its defaults in cb_app_start. */
#include "cbang.h"
#include "winfs.h"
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

static int bundled(int argc, char **argv) {
    const char *path = self_path(), *slash = strrchr(path, '/');
    if (!slash) return 1;
    const char *name = slash + 1, *ext = strrchr(name, '.');
    if (!ext || ext == name) return 1;
    bundle = xstrndup(name, ext - name);
    if (cb_win_data(bundle)) {
        fprintf(stderr, "cbang: cannot open local application data for %s\n", bundle);
        return 1;
    }
    /* Explorer supplies no standard error stream. Leave a launch log
     * beside the data directory, never in the installation. */
    char *dir = xstrndup(path, slash - path);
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
        if (result && argc == 1)
            MessageBoxW(NULL, L"The application could not start. Extract the complete folder from the ZIP and check your graphics driver.",
                        wide[0], MB_ICONERROR);
        return result;
    }
#endif
    return cb_main(argc, argv);
}
#endif
