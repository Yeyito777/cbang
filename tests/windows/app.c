/* Build this fixture with WIN_APP=tests/windows/app.c. Like a packaged
 * game, it always loads the binary/ beside the executable. */
#include "cbang.h"
int cb_app_start(const char *dir, int *argc, char ***argv) {
    char **v = xalloc(((size_t)*argc + 2) * sizeof *v);
    v[0] = (*argv)[0];
    v[1] = (char *)dir;
    memcpy(v + 2, *argv + 1, (size_t)*argc * sizeof *v);
    *argv = v;
    (*argc)++;
    return 0;
}
