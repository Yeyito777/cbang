/* assets.c: the files under changeable/assets/ as a running program sees them.
 *
 * A program never reads the live directory. `cbang apply` (and a fresh start)
 * takes a snapshot: every file is copied into binary/assets/ under the hash of
 * its content, and a manifest lists name -> hash. The holder switches manifest
 * at the same tick boundary as the code, so a half-edited file is never seen
 * and a level and the code that reads it arrive together. */
#include "cbang.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_ASSET_BYTES (256L * 1024 * 1024)

/* the same rule the floor applies to every name a program passes it */
int cb_name_ok(const char *s) {
    size_t n = strlen(s);
    if (n == 0 || n > 200 || s[0] == '/' || s[n - 1] == '/') return 0;
    for (size_t i = 0; i < n; i++) {
        char ch = s[i];
        int ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' ||
                 ch == '-' || ch == '/';
        if (!ok) return 0;
        if (ch == '.' && s[i + 1] == '.') return 0;
        if (ch == '/' && s[i + 1] == '/') return 0;
    }
    return 1;
}

typedef struct { char *name; char hash[33]; long size; } Entry;
static Entry *entries;
static int nentries;

static int cmp_entry(const void *a, const void *b) { return strcmp(((const Entry *)a)->name, ((const Entry *)b)->name); }

static void walk(const char *root, const char *rel, const char *store) {
    char *dir = rel[0] ? xfmt("%s/%s", root, rel) : xstrdup(root);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    Loc none = { 0 };
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char *name = rel[0] ? xfmt("%s/%s", rel, de->d_name) : xstrdup(de->d_name);
        char *path = xfmt("%s/%s", root, name);
        struct stat st;
        if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) { walk(root, name, store); continue; }
        if (!S_ISREG(st.st_mode)) continue;
        if (!cb_name_ok(name)) {
            diag(none, "asset '%s' has a name programs cannot use: keep to letters, digits, '.', '_', '-' and '/'", name);
            continue;
        }
        if (st.st_size > MAX_ASSET_BYTES) { diag(none, "asset '%s' is larger than %ld MB", name, MAX_ASSET_BYTES >> 20); continue; }
        size_t len;
        char *data = read_file(path, &len);
        if (!data) { diag(none, "cannot read asset %s", path); continue; }
        Entry e;
        e.name = name;
        e.size = (long)len;
        cb_content_hash(data, len, e.hash);
        char *dest = xfmt("%s/%s", store, e.hash);
        if (!file_exists(dest)) {
            char *tmp = xfmt("%s.tmp%d", dest, (int)getpid());
            if (write_file(tmp, data, len) || rename(tmp, dest)) diag(none, "cannot store asset %s", name);
        }
        free(data);
        PUSH(entries, nentries, e);
    }
    closedir(d);
}

/* snapshots changeable/assets; writes the manifest and returns its id */
int cb_snapshot_assets(const char *dir, char id[17]) {
    char *bin = xfmt("%s/binary", dir), *store = xfmt("%s/binary/assets", dir);
    mkdir(bin, 0755);
    mkdir(store, 0755);
    entries = NULL;
    nentries = 0;
    int before = cb_nerrors;
    walk(xfmt("%s/changeable/assets", dir), "", store);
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
        char *tmp = xfmt("%s.tmp%d", dest, (int)getpid());
        if (write_file(tmp, text, e.size) || rename(tmp, dest)) return -1;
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
    m->version = (int32_t)(strtoul(id, NULL, 16) & 0x7FFFFFFF) | 1;
    char *line = text;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char hash[33];
        long size;
        int used = 0;
        if (sscanf(line, "%32s %ld %n", hash, &size, &used) >= 2 && used > 0 && strlen(hash) == 32 && cb_name_ok(line + used)) {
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
