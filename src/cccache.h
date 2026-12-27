/* cccache.h: what the C compiler made, by the hash of all that decided it (cccache.c). */
#ifndef CCCACHE_H
#define CCCACHE_H
#include <stddef.h>
#include <stdint.h>

#ifdef CB_SHA_COMMONCRYPTO
#include <CommonCrypto/CommonDigest.h>
#elif defined(CB_SHA_OPENSSL)
#include <openssl/sha.h>
#if OPENSSL_VERSION_MAJOR != 3 || defined(OPENSSL_NO_DEPRECATED_3_0)
#undef CB_SHA_OPENSSL
#endif
#endif

/* A copy continues the same hash, so the compiler can hash the common
 * header once and fork off one key per piece. No pointers into the state. */
typedef union {
    struct { uint32_t h[8]; unsigned char part[64]; size_t n; uint64_t len; };
#ifdef CB_SHA_COMMONCRYPTO
    CC_SHA256_CTX ctx;
#elif defined(CB_SHA_OPENSSL)
    SHA256_CTX ctx;
#endif
} CbSha;
void cb_sha_begin(CbSha *s);
void cb_sha_add(CbSha *s, const void *data, size_t n);     /* one part of a key: ("ab", "c") is not ("a", "bc") */
void cb_sha_end(CbSha *s, char hex[65]);

/* Shell spelling keeps spaces and special characters in HOME intact. */
#define CB_USER_CC_PATH "/.config/cbang/cc"
#define CB_USER_CC "\"$HOME" CB_USER_CC_PATH "\""

/* What the compiler `cc` with these flags is: has to be a part of every key. NULL if it cannot be told: then keep nothing. */
const char *cb_cc_identity(const char *cc, const char *flags, const char *rt_path);

/* What `cc` has to be told so that it leaves loops that compute a CRC alone: "" or an option with a space before it. Goes into every key too. */
const char *cb_cc_no_crc(const char *cc);

int cb_cache_missing(const char *key);    /* a hint for precompiling rt.h, not a cache lookup */

/* key: from cb_sha_end. su_path may be NULL. */
char *cb_cache_get(const char *key, const char *o_path);     /* writes the object and returns its stack report, NULL on a miss */
void cb_cache_put(const char *key, const char *o_path, const char *su_path);
int cb_cache_lock(const char *key);         /* -1: another process is making it now */
void cb_cache_unlock(const char *key);
/* Share C compiler slots with other builds using this cache. */
int cb_cache_slot(void);   /* -1: full, 0: no limit, >0: return with cb_cache_release */
void cb_cache_release(int slot);
#endif
