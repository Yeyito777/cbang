/* Cache only the result of a successful checked translation or validation.
 * No GPU pointers, executable driver cache, WGSL source or file paths.
 * A broken, busy, untrusted or unavailable cache is an ordinary miss. */
#include "cbang.h"
#include "cccache.h"
#include "stage_cache.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef CB_STAGE_BUILD
#define CB_STAGE_BUILD ""
#endif

static int directory = -1;
static CbSha identity;

/* Refuse symlinks, writable ancestors and any path through the program.
 * Allow a sticky temporary parent but never use it as the private directory.
 * The @ in the actual file names also puts them outside cb_name_ok. */
static int private_dir(const char *program) {
    struct stat root, st;
    if (!program || stat(program, &root) || !S_ISDIR(root.st_mode) ||
        geteuid() != getuid() || getegid() != getgid()) return -1;
    const char *own = getenv("CBANG_STAGE_CACHE"), *cc = getenv("CBANG_CACHE");
    const char *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    char path[PATH_MAX];
    int n;
    if (own && *own) n = snprintf(path,sizeof path,"%s",own);
    else if (cc && *cc) n = snprintf(path,sizeof path,"%s/stages",cc);
    else if (xdg && *xdg == '/') n = snprintf(path,sizeof path,"%s/cbang/stages",xdg);
    else if (home && *home == '/') n = snprintf(path,sizeof path,"%s/.cache/cbang/stages",home);
    else return -1;
    if (n < 1 || (size_t)n >= sizeof path || path[0] != '/') return -1;
    int fd = open("/",O_RDONLY|O_CLOEXEC|O_DIRECTORY);
    if (fd < 0) return -1;
    char *next, *part = strtok_r(path,"/",&next);
    for (;;) {
        if (fstat(fd,&st) || (st.st_dev == root.st_dev && st.st_ino == root.st_ino) ||
            (st.st_uid != geteuid() && st.st_uid != 0) ||
            ((st.st_mode & 022) && !(st.st_mode & S_ISVTX))) break;
        if (!part) {
            if (st.st_uid == geteuid() && !(st.st_mode & 077)) return fd;
            break;
        }
        if (!strcmp(part,".") || !strcmp(part,"..")) break;
        int flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
        int child = openat(fd,part,flags);
        if (child < 0 && errno == ENOENT && (!mkdirat(fd,part,0700) || errno == EEXIST))
            child = openat(fd,part,flags);
        if (child < 0) break;
        close(fd);
        fd = child;
        part = strtok_r(NULL,"/",&next);
    }
    close(fd);
    return -1;
}

void cb_stage_open(const char *program, int backend, const void *device, size_t bytes) {
    if (sizeof(CB_STAGE_BUILD) != 65 || !device || !bytes || directory >= 0) return;
    directory = private_dir(program);
    if (directory < 0) return;
    const char version[] = "cb-stage-1/" CB_VERSION "/" CB_STAGE_BUILD;
    cb_sha_begin(&identity);
    cb_sha_add(&identity,version,sizeof version);
    cb_sha_add(&identity,&backend,sizeof backend);
    cb_sha_add(&identity,device,bytes);
}

void cb_stage_close(void) {
    if (directory >= 0) close(directory);
    directory = -1;
}

/* Each key has a small set of possible slots. Use an empty slot first,
 * otherwise evict the oldest record among them. Bound the whole directory
 * without a scan on the path to the first frame. */
enum { SLOTS = 512, PROBES = 16, LIMIT = 1024 * 1024 };
typedef struct {
    char key[65], sum[65];
    unsigned char info[sizeof(CbShader) - offsetof(CbShader,bytes)];
} Record;

static void checksum(Record *r, const void *data, size_t n, char sum[65]) {
    CbSha sha;
    cb_sha_begin(&sha);
    cb_sha_add(&sha,r->key,sizeof r->key);
    cb_sha_add(&sha,r->info,sizeof r->info);
    if (n) cb_sha_add(&sha,data,n);
    cb_sha_end(&sha,sum);
}

static int read_all(int fd, void *data, size_t n) {
    char *p = data;
    while (n) {
        ssize_t k = read(fd,p,n);
        if (k <= 0) return 0;
        p += k;
        n -= k;
    }
    return 1;
}

/* The translator returns malloc memory with a trailing zero, even when
 * the translated program consists of words. Keep exactly that ownership. */
static int unpack(int fd, int target, size_t bytes, Record *r, CbShader *out) {
    CbShader s = {0};
    memcpy((char *)&s + offsetof(CbShader,bytes),r->info,sizeof r->info);
    if (s.bytes != bytes || !!out != !!bytes || s.nbindings > 64 || s.nshared > 16 ||
        s.nsizes > 64 || !memchr(s.entry,0,sizeof s.entry)) return 0;
    if (out) {
        unsigned char *p = malloc(bytes + 1);
        if (!p) return 0;
        if (!read_all(fd,p,bytes) || (target == CB_SPV &&
            (bytes < 20 || bytes % 4 || *(uint32_t *)p != 0x07230203))) { free(p); return 0; }
        p[bytes] = 0;
        s.data = p;
    }
    char sum[65];
    checksum(r,s.data,bytes,sum);
    if (memcmp(sum,r->sum,sizeof sum)) { free(s.data); return 0; }
    if (out) *out = s;
    return 1;
}

static int lookup(const char key[65], int target, CbShader *out, char dest[32]) {
    unsigned hash = (unsigned)strtoul(key+56,NULL,16);
    time_t oldest = 0;
    for (unsigned i = 0; i < PROBES; i++) {
        unsigned slot = (hash + i * ((hash >> 16) | 1)) % SLOTS;
        char name[32];
        snprintf(name,sizeof name,"stage@%03x",slot);
        int fd = openat(directory,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
        if (fd < 0) {
            if (errno == ENOENT) strcpy(dest,name);
            return 0;
        }
        struct stat st;
        Record r;
        int valid = !fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
                    !(st.st_mode & 077) && st.st_nlink == 1 && st.st_size >= (off_t)sizeof r &&
                    st.st_size <= (off_t)(sizeof r + LIMIT) && read_all(fd,&r,sizeof r);
        int same = valid && !memcmp(key,r.key,sizeof r.key);
        int hit = same && unpack(fd,target,(size_t)st.st_size - sizeof r,&r,out);
        close(fd);
        if (hit) return 1;
        if (!valid || same) { strcpy(dest,name); return 0; }
        if (!i || st.st_mtime < oldest) { oldest = st.st_mtime; strcpy(dest,name); }
    }
    return 0;
}

/* Lock only writers, across threads and processes. After a crash the
 * next writer can safely remove the one unfinished file. No wait or fsync. */
static void publish(const char *name, const char key[65], const CbShader *s) {
    if (!*name || (s && (!s->bytes || s->bytes > LIMIT))) return;
    Record r = {0};
    memcpy(r.key,key,sizeof r.key);
    if (s) memcpy(r.info,(const char *)s + offsetof(CbShader,bytes),sizeof r.info);
    checksum(&r,s ? s->data : NULL,s ? s->bytes : 0,r.sum);
    int lock = openat(directory,"stage@lock",O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
    if (lock < 0) return;
    if (!flock(lock,LOCK_EX|LOCK_NB)) {
        const char *tmp = "stage@new";
        unlinkat(directory,tmp,0);
        int fd = openat(directory,tmp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
        if (fd >= 0) {
            int ok = write(fd,&r,sizeof r) == sizeof r &&
                     (!s || write(fd,s->data,s->bytes) == (ssize_t)s->bytes);
            if (close(fd) || !ok || renameat(directory,tmp,directory,name)) unlinkat(directory,tmp,0);
        }
    }
    close(lock);
}

static int checked(const void *text, size_t n, int target, int stage, CbShader *out, char *err, size_t cap) {
    char name[32] = "", key[65];
    if (directory >= 0 && text && n && n <= LIMIT) {
        CbSha sha = identity;
        cb_sha_add(&sha,&target,sizeof target);
        cb_sha_add(&sha,&stage,sizeof stage);
        cb_sha_add(&sha,text,n);
        cb_sha_end(&sha,key);
        if (lookup(key,target,out,name)) {
            if (err && cap) err[0] = 0;
            return 1;
        }
    }
    int ok = out ? cb_shader_translate(text,n,target,stage,out,err,cap) : cb_shader_validate(text,n,err,cap);
    if (ok && *name) publish(name,key,out);
    return ok;
}

int cb_stage_validate(const void *text, size_t n, char *err, size_t cap) {
    return checked(text,n,0,0,NULL,err,cap);
}

int cb_stage_translate(const void *text, size_t n, int target, int stage, CbShader *out, char *err, size_t cap) {
    if (!out) return cb_shader_translate(text,n,target,stage,out,err,cap);
    return checked(text,n,target,stage,out,err,cap);
}
