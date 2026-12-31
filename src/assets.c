/* assets.c: the files under changeable/assets/ as a running program sees them.
 *
 * A program never reads the live directory. `cbang apply` (and a fresh start)
 * takes a snapshot: every file is copied into binary/assets/ under the hash of
 * its content, and a manifest lists name -> hash. The holder switches manifest
 * at the same tick boundary as the code, so a half-edited file is never seen
 * and a level and the code that reads it arrive together. */
#include "cbang.h"
#include <errno.h>
#ifdef _WIN32
#include "winfs.h"
#include <io.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define MAX_ASSET_BYTES (256L * 1024 * 1024)

/* the same rule the floor applies to every name a program passes it */
int cb_name_ok(const char *s) {
    size_t n = strlen(s);
    if (n == 0 || n > 200 || s[0] == '/' || s[n - 1] == '/') return 0;
#ifdef _WIN32
    /* Win32 also recognises these as devices with a suffix ("NUL.txt"),
     * and ignores trailing dots. Reject ambiguous names at every level. */
    for (const char *p = s; p; ) {
        size_t k = strcspn(p, "./");
        if (k == 3 && (!_strnicmp(p, "con", 3) || !_strnicmp(p, "prn", 3) ||
                       !_strnicmp(p, "aux", 3) || !_strnicmp(p, "nul", 3))) return 0;
        if (k == 4 && p[3] >= '0' && p[3] <= '9' && (!_strnicmp(p, "com", 3) || !_strnicmp(p, "lpt", 3))) return 0;
        p = strchr(p, '/');
        if (p) p++;
    }
#endif
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        int ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' ||
                 ch == '-' || ch == '/';
        if (!ok) return 0;
        if (ch == '.' && s[i + 1] == '.') return 0;
        if (ch == '/' && s[i + 1] == '/') return 0;
#ifdef _WIN32
        if (ch == '.' && (!s[i + 1] || s[i + 1] == '/')) return 0;
#endif
    }
    return 1;
}

typedef struct { char *name; char hash[33]; long size; } Entry;
static Entry *entries;
static int nentries;

static int cmp_entry(const void *a, const void *b) { return strcmp(((const Entry *)a)->name, ((const Entry *)b)->name); }

static void walk(const char *root, const char *rel, const char *store) {
#ifdef _WIN32
    char *dir = xfmt("changeable/assets/%s%s", rel, rel[0] ? "/" : "");
    Loc none = { 0 };
    CbDir *d = cb_game_dir(root, dir);
    if (!d) {
        if (errno != ENOENT) diag(none, "cannot open asset directory %s", dir);
        return;
    }
    const char *leaf;
    while ((leaf = cb_readdir(d))) {
        if (leaf[0] == '.') continue;
        char *name = rel[0] ? xfmt("%s/%s", rel, leaf) : xstrdup(leaf);
        char *path = xfmt("%s%s", dir, leaf);
        if (cb_dir_islink(d)) { diag(none, "cannot snapshot asset link %s", path); continue; }
        if (cb_dir_isdir(d) && cb_name_ok(name)) { walk(root, name, store); continue; }
        int64_t size = cb_dir_size(d);
#else
    char *dir = rel[0] ? xfmt("%s/%s", root, rel) : xstrdup(root);
    Loc none = { 0 };
    DIR *d = opendir(dir);
    if (!d) {
        /* Only the root is optional. Every child was just listed. */
        if (*rel || errno != ENOENT) diag(none, "cannot open asset directory %s: %s", dir, strerror(errno));
        return;
    }
    struct dirent *de;
    for (;;) {
        errno = 0;
        de = readdir(d);
        if (!de) break;
        if (de->d_name[0] == '.') continue;
        char *name = rel[0] ? xfmt("%s/%s", rel, de->d_name) : xstrdup(de->d_name);
        char *path = xfmt("%s/%s", root, name);
        struct stat st;
        if (stat(path, &st)) { diag(none, "cannot inspect asset %s: %s", path, strerror(errno)); continue; }
        if (S_ISDIR(st.st_mode)) { walk(root, name, store); continue; }
        if (!S_ISREG(st.st_mode)) continue;
        int64_t size = st.st_size;
#endif
        if (!cb_name_ok(name)) {
            diag(none, "asset '%s' has a name programs cannot use: keep to letters, digits, '.', '_', '-' and '/'", name);
            continue;
        }
        if (size > MAX_ASSET_BYTES) { diag(none, "asset '%s' is larger than %ld MB", name, MAX_ASSET_BYTES >> 20); continue; }
        size_t len;
#ifdef _WIN32
        int fd = cb_game_open(root, path, &size);
        if (fd < 0) { diag(none, "cannot open asset %s", path); continue; }
        if (size > MAX_ASSET_BYTES) { _close(fd); diag(none, "asset %s grew while reading", path); continue; }
        len = (size_t)size;
        char *data = xalloc(len);
        int got = _read(fd, data, (unsigned)len);
        _close(fd);
        if (got != size) { free(data); data = NULL; }
#else
        char *data = read_file(path, &len);
#endif
        if (!data) { diag(none, "cannot read asset %s", path); continue; }
        Entry e;
        e.name = name;
        e.size = (long)len;
        cb_content_hash(data, len, e.hash);
        char *dest = xfmt("%s/%s", store, e.hash);
        if (!file_exists(dest)) {
            if (write_file(dest, data, len)) diag(none, "cannot store asset %s", name);
        }
        free(data);
        PUSH(entries, nentries, e);
    }
    if (errno) diag(none, "cannot list asset directory %s", dir);
#ifdef _WIN32
    cb_closedir(d);
#else
    closedir(d);
#endif
}

/* snapshots changeable/assets; writes the manifest and returns its id */
int cb_snapshot_assets(const char *dir, char id[17]) {
    char *bin = xfmt("%s/binary", dir), *store = xfmt("%s/binary/assets", dir);
#ifdef _WIN32
    cb_mkdir(bin);
    cb_mkdir(store);
#else
    mkdir(bin, 0755);
    mkdir(store, 0755);
#endif
    entries = NULL;
    nentries = 0;
    int before = cb_nerrors;
#ifdef _WIN32
    walk(dir, "", store);
#else
    walk(xfmt("%s/changeable/assets", dir), "", store);
#endif
    if (cb_nerrors != before) return -1;
    return cb_finish_snapshot(dir, id);
}

/* Only in the apply client, after snapshotting normal assets. Dot names
 * cannot collide with user files: walk() skips them at every level. */
int cb_add_warm_asset(const char *dir, int index, const char *text) {
    Entry e = { .name = xfmt(".cbang/prewarm/%d.wgsl", index), .size = (long)strlen(text) };
    cb_content_hash(text, e.size, e.hash);
    for (int i = 0; i < nentries; i++)
        if (!strcmp(entries[i].hash, e.hash)) return 0;
    char *dest = xfmt("%s/binary/assets/%s", dir, e.hash);
    if (!file_exists(dest)) {
        if (write_file(dest, text, e.size)) return -1;
    }
    PUSH(entries, nentries, e);
    return 0;
}

int cb_finish_snapshot(const char *dir, char id[17]) {
    char *bin = xfmt("%s/binary", dir);
    if (nentries > 1) qsort(entries, (size_t)nentries, sizeof *entries, cmp_entry);
    Buf b = { 0 };
    buf_puts(&b, "");
    for (int i = 0; i < nentries; i++) buf_printf(&b, "%s %ld %s\n", entries[i].hash, entries[i].size, entries[i].name);
    hash_hex(fnv1a(b.p, b.n, FNV_SEED), id);
    char *mpath = xfmt("%s/assets-%s.txt", bin, id);
    if (!file_exists(mpath) && write_file(mpath, b.p, b.n)) {
        Loc none = { 0 };
        diag(none, "cannot write %s", mpath);
        return -1;
    }
    return 0;
}

Manifest *cb_manifest_load(const char *dir, const char *id) {
    char *text = read_file(xfmt("%s/binary/assets-%s.txt", dir, id), NULL);
    if (!text) return NULL;
    Manifest *m = xalloc(sizeof *m);
    snprintf(m->id, sizeof m->id, "%.16s", id);
    m->version = (int32_t)(strtoull(id, NULL, 16) & 0x7FFFFFFF) | 1;
    char *line = text;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char hash[33];
        long size;
        int used = 0;
        if (sscanf(line, "%32s %ld %n", hash, &size, &used) >= 2 && used > 0 &&
            strspn(hash, "0123456789abcdef") == 32 && size >= 0 && size <= MAX_ASSET_BYTES && cb_name_ok(line + used)) {
            Asset a;
            a.name = xstrdup(line + used);
            memcpy(a.hash, hash, 33);
            a.size = size;
            char head[9];
            memcpy(head, hash, 8);
            head[8] = 0;
            a.version = (int32_t)(strtoul(head, NULL, 16) & 0x7FFFFFFF) | 1;
            PUSH(m->items, m->n, a);
        }
        line = nl ? nl + 1 : NULL;
    }
    free(text);
    return m;
}

void cb_manifest_free(Manifest *m) {
    if (!m) return;
    for (int i = 0; i < m->n; i++) free(m->items[i].name);
    free(m->items);
    free(m);
}

const Asset *cb_manifest_find(const Manifest *m, const char *name) {
    if (!m) return NULL;
    int lo = 0, hi = m->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(name, m->items[mid].name);
        if (!c) return &m->items[mid];
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return NULL;
}
