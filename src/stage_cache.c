/* Stage records contain only successful checked translations or validations.
 * A separate record stores Vulkan's opaque pipeline cache for the same device.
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
#ifdef CB_STAGE_COMMONCRYPTO
#include <CommonCrypto/CommonDigest.h>
#elif defined(CB_STAGE_OPENSSL)
#include <openssl/sha.h>
#include <dlfcn.h>
#if OPENSSL_VERSION_MAJOR == 3
static __typeof__(&SHA256) system_sha;
#else
#undef CB_STAGE_OPENSSL
#endif
#endif

#ifndef CB_STAGE_BUILD
#define CB_STAGE_BUILD ""
#endif

static int directory = -1;
static char loaded_pipeline[65];
static int backend_id;
static unsigned char device_id[512];
static size_t device_bytes;
static const char version[] = "cb-stage-1/" CB_VERSION "/" CB_STAGE_BUILD;

/* Match cb_sha_add exactly, including each part's uint64_t length.
 * Several passes over large inputs and outputs can otherwise dominate
 * a hit. The system library and the portable path share all records. */
typedef struct { const void *data; size_t bytes; } Part;

#if defined(CB_STAGE_COMMONCRYPTO) || defined(CB_STAGE_OPENSSL)
static int accelerated(const Part *parts, int count, unsigned char bytes[32]) {
#ifdef CB_STAGE_OPENSSL
    if (!system_sha) return 0;
#endif
    /* One bounded source, stage or driver payload and its header. */
    size_t n = 0;
    for (int i = 0; i < count; i++) n += sizeof(uint64_t) + parts[i].bytes;
    unsigned char *data = malloc(n), *p = data;
    if (!data) return 0;
    for (int i = 0; i < count; i++) {
        uint64_t len = parts[i].bytes;
        memcpy(p,&len,sizeof len); p += sizeof len;
        memcpy(p,parts[i].data,len); p += len;
    }
#ifdef CB_STAGE_COMMONCRYPTO
    int ok = CC_SHA256(data,(CC_LONG)n,bytes) == bytes;
#else
    int ok = system_sha(data,n,bytes) == bytes;
#endif
    free(data);
    return ok;
}
#endif

static void digest(const Part *parts, int count, char hex[65]) {
#if defined(CB_STAGE_COMMONCRYPTO) || defined(CB_STAGE_OPENSSL)
    unsigned char bytes[32];
    if (accelerated(parts,count,bytes)) {
        static const char digits[] = "0123456789abcdef";
        for (int i = 0; i < 32; i++) {
            hex[2*i] = digits[bytes[i] >> 4];
            hex[2*i+1] = digits[bytes[i] & 15];
        }
        hex[64] = 0;
        return;
    }
#endif
    CbSha sha;
    cb_sha_begin(&sha);
    for (int i = 0; i < count; i++) cb_sha_add(&sha,parts[i].data,parts[i].bytes);
    cb_sha_end(&sha,hex);
}

static char problem[PATH_MAX + 100];
const char *cb_stage_problem(void) { return *problem ? problem : NULL; }

/* The directory is ours, with mode 700, which leaves an access list no rights
 * either. A record is read only if it is ours alone too. So whoever can write
 * to a directory above, as the group can by default on Ubuntu and Fedora, can
 * move ours away but never have us read theirs. Refuse symlinks, an ancestor
 * anyone can write to or another user's, and any path through the program.
 * Allow a sticky temporary parent but never use it as the private directory.
 * The @ in the actual file names also puts them outside cb_name_ok. */
static int private_dir(const char *program) {
    struct stat root, st;
    const char *own = getenv("CBANG_STAGE_CACHE"), *cc = getenv("CBANG_CACHE");
    const char *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    char path[PATH_MAX], whole[PATH_MAX];
    int n;
    *problem = 0;
    if (own && *own) n = snprintf(path,sizeof path,"%s",own);
    else if (cc && *cc) n = snprintf(path,sizeof path,"%s/stages",cc);
    else if (xdg && *xdg == '/') n = snprintf(path,sizeof path,"%s/cbang/stages",xdg);
    else if (home && *home == '/') n = snprintf(path,sizeof path,"%s/.cache/cbang/stages",home);
    else { strcpy(problem,"HOME is not set"); return -1; }
    if (!strcmp(path,"off") || !strcmp(path,"off/stages")) return -1;      /* as asked */
    if (n < 1 || (size_t)n >= sizeof path || path[0] != '/') {
        strcpy(problem,"its path is too long or does not start with /");
        return -1;
    }
    if (!program || stat(program, &root) || !S_ISDIR(root.st_mode) ||
        geteuid() != getuid() || getegid() != getgid()) {
        strcpy(problem,"the program's folder cannot be read, or it runs with another user's rights");
        return -1;
    }
    strcpy(whole,path);
    int fd = open("/",O_RDONLY|O_CLOEXEC|O_DIRECTORY);
    if (fd < 0) { strcpy(problem,"/ cannot be opened"); return -1; }
    char *next, *part = strtok_r(path,"/",&next);
    int shown = 1;                      /* how much of the path fd is */
    const char *why;
    for (;;) {
        if (fstat(fd,&st)) { why = "cannot be read"; break; }
        if (st.st_dev == root.st_dev && st.st_ino == root.st_ino) { why = "is the program's own folder"; break; }
        if (st.st_uid != geteuid() && (st.st_uid != 0 || !part)) { why = "belongs to another user"; break; }
        if ((st.st_mode & 002) && !(st.st_mode & S_ISVTX)) { why = "can be changed by any user"; break; }
        if (!part) {
            if (!(st.st_mode & 077)) return fd;
            why = "is not private (mode 700)";
            break;
        }
        shown = (int)(part - path + strlen(part));
        if (!strcmp(part,".") || !strcmp(part,"..")) { why = "is not a plain path"; break; }
        int flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
        int child = openat(fd,part,flags);
        if (child < 0 && errno == ENOENT && (!mkdirat(fd,part,0700) || errno == EEXIST))
            child = openat(fd,part,flags);
        if (child < 0) {
            why = errno == ELOOP || errno == ENOTDIR ? "is not a directory, or is a link" : strerror(errno);
            break;
        }
        close(fd);
        fd = child;
        part = strtok_r(NULL,"/",&next);
    }
    close(fd);
    snprintf(problem,sizeof problem,"%.*s: %s",shown,whole,why);
    return -1;
}

void cb_stage_open(const char *program, int backend, const void *device, size_t bytes) {
    if (sizeof(CB_STAGE_BUILD) != 65 || !device || !bytes || bytes > sizeof device_id || directory >= 0) return;
    directory = private_dir(program);
    if (directory < 0) return;
#ifdef CB_STAGE_OPENSSL
    static int tried;
    if (!tried) {
        tried = 1;
        void *so = dlopen("libcrypto.so.3",RTLD_NOW | RTLD_LOCAL);
        if (so && !(system_sha = dlsym(so,"SHA256"))) dlclose(so);
    }
#endif
    backend_id = backend;
    memcpy(device_id,device,bytes);
    device_bytes = bytes;
}

void cb_stage_close(void) {
    if (directory >= 0) close(directory);
    directory = -1;
    loaded_pipeline[0] = 0;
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
    const Part parts[] = { {r->key,sizeof r->key}, {r->info,sizeof r->info}, {data,n} };
    digest(parts,n ? 3 : 2,sum);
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
static int publish_record(const char *name, const void *header, size_t size, const void *data, size_t bytes) {
    int lock = openat(directory,"stage@lock",O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
    if (lock < 0) return 0;
    int published = 0;
    if (!flock(lock,LOCK_EX|LOCK_NB)) {
        const char *tmp = "stage@new";
        unlinkat(directory,tmp,0);
        int fd = openat(directory,tmp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
        if (fd >= 0) {
            int ok = write(fd,header,size) == (ssize_t)size &&
                     (!bytes || write(fd,data,bytes) == (ssize_t)bytes);
            if (close(fd) || !ok || renameat(directory,tmp,directory,name)) unlinkat(directory,tmp,0);
            else published = 1;
        }
    }
    close(lock);
    return published;
}

static void publish(const char *name, const char key[65], const CbShader *s) {
    if (!*name || (s && (!s->bytes || s->bytes > LIMIT))) return;
    Record r = {0};
    memcpy(r.key,key,sizeof r.key);
    if (s) memcpy(r.info,(const char *)s + offsetof(CbShader,bytes),sizeof r.info);
    checksum(&r,s ? s->data : NULL,s ? s->bytes : 0,r.sum);
    publish_record(name,&r,sizeof r,s ? s->data : NULL,s ? s->bytes : 0);
}

/* One bounded file. device_id includes the vendor, device, driver and
 * cache UUIDs as well as the enabled features. Never pass a partial or
 * mismatched record to the driver, even after a concurrent replacement. */
static const char pipe_name[] = "pipelines@1";
static void pipe_digest(const void *data, size_t bytes, char sum[65]) {
    const Part parts[] = { {pipe_name,sizeof pipe_name}, {device_id,device_bytes}, {data,bytes} };
    digest(parts,3,sum);
}

int cb_pipe_cache_enabled(void) { return directory >= 0 && backend_id == CB_SPV; }

void *cb_pipe_cache_read(size_t *bytes) {
    *bytes = 0;
    if (!cb_pipe_cache_enabled()) return NULL;
    int fd = openat(directory,pipe_name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat st;
    char sum[65], expected[65];
    void *data = NULL;
    if (!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 077) &&
        st.st_nlink == 1 && st.st_size > (off_t)sizeof sum &&
        st.st_size <= (off_t)(sizeof sum + CB_PIPE_CACHE_LIMIT) && read_all(fd,expected,sizeof expected)) {
        size_t n = st.st_size - sizeof sum;
        data = malloc(n);
        if (data && read_all(fd,data,n)) {
            pipe_digest(data,n,sum);
            if (!memcmp(sum,expected,sizeof sum)) {
                memcpy(loaded_pipeline,sum,sizeof sum);
                *bytes = n;
            }
        }
        if (!*bytes) { free(data); data = NULL; }
    }
    close(fd);
    return data;
}

void cb_pipe_cache_write(const void *data, size_t bytes) {
    if (!cb_pipe_cache_enabled() || !data || !bytes || bytes > CB_PIPE_CACHE_LIMIT) return;
    char sum[65];
    pipe_digest(data,bytes,sum);
    if (memcmp(sum,loaded_pipeline,sizeof sum) && publish_record(pipe_name,sum,sizeof sum,data,bytes))
        memcpy(loaded_pipeline,sum,sizeof sum);
}

static int checked(const void *text, size_t n, int target, int stage, CbShader *out, char *err, size_t cap) {
    char name[32] = "", key[65];
    if (directory >= 0 && text && n && n <= LIMIT) {
        const Part parts[] = {
            {version,sizeof version}, {&backend_id,sizeof backend_id}, {device_id,device_bytes},
            {&target,sizeof target}, {&stage,sizeof stage}, {text,n}
        };
        digest(parts,6,key);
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
