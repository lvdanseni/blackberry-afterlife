/*
 * Clean-room LD_PRELOAD shim for BB10's Android 4.3 runtime (OpenSSL 1.0.1e).
 *
 * 1. Android 4.3's libssl.so supports TLS 1.1 and TLS 1.2, but Java OpenSSLSocketImpl
 *    and Chromium WebView (libchromium_net.so) disable them by default via
 *    SSL_OP_NO_TLSv1_1 (0x10000000) | SSL_OP_NO_TLSv1_2 (0x08000000).
 *    Interposing SSL_ctrl / SSL_CTX_ctrl clears those bits.
 *
 * 2. Android 4.3's Java NativeCrypto configures ciphers via Android's custom
 *    SSL_set_cipher_lists(SSL*, STACK_OF(SSL_CIPHER)*) using a 2013 cipher list
 *    that omits TLS 1.2 ECDHE+AES-GCM suites (even though OpenSSL 1.0.1e supports
 *    them). Interposing SSL_set_cipher_lists (plus SSL_set_cipher_list /
 *    SSL_CTX_set_cipher_list) prepends TLS 1.2 ECDHE AES-GCM suites using standard
 *    OpenSSL APIs while preserving all caller-requested ciphers as fallback.
 *
 * 3. Android 4.3's org.apache.harmony.security.pkcs7.AuthenticatedAttributes
 *    passes wire-encoded [0] IMPLICIT Attributes (leading tag 0xA0) verbatim to
 *    Signature.update() instead of replacing 0xA0 with EXPLICIT SET OF (0x31) as
 *    required by RFC 2315 s9.3 / RFC 5652 s5.4. OpenJDK 16+ jarsigner (JDK-8242068)
 *    emits authenticatedAttributes (including CMSAlgorithmProtection) in JAR
 *    signatures such as F-Droid's index-v1.jar, causing JarUtils.verifySignature
 *    to fail with "Incorrect signature". Interposing EVP_DigestUpdate fixes the
 *    0xA0 -> 0x31 tag strictly for complete DER [0] blobs containing both PKCS#9
 *    contentType and messageDigest OIDs.
 * 4. Modern ARMv7 Android NDK binaries (such as SmartTube's libj2v8.so) link
 *    against Android 5.0+ (API 21) Bionic exports like sigemptyset/sigfillset/
 *    sigaddset/sigdelset/sigismember, atof, and getauxval that were static
 *    inlines in Android 4.3 NDK headers and omitted from BB10's Bionic libc.so.
 *    Interposing linker_set_preload() registers a lazy preload library
 *    (libbb10_ndk_extra.so) via libandroidloader.so's linker_add_lazy_external()
 *    so those symbols resolve cleanly at dlopen() time.
 */
#include <dlfcn.h>
#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SSL_CTRL_OPTIONS       32
#define SSL_CTRL_CLEAR_OPTIONS 77
#define NO_TLS11_12_MASK       0x18000000L

static const char *TLS12_GCM_PREFIX =
    "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
    "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:";

typedef long (*ssl_ctrl_fn_t)(void *, int, long, void *);
typedef int (*ssl_cipher_fn_t)(void *, const char *);
typedef int (*ssl_ciphers_fn_t)(void *, void *);
typedef const char *(*ssl_get_cipher_fn_t)(const void *, int);

static void *get_android_libssl(void) {
    static void *h = NULL;
    if (!h) h = dlopen("/system/lib/libssl.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libssl.so", RTLD_LAZY | RTLD_LOCAL);
    return h;
}

static void *resolve_ssl_sym(const char *name) {
    void *fn = dlsym(RTLD_NEXT, name);
    if (!fn) {
        void *h = get_android_libssl();
        if (h) fn = dlsym(h, name);
    }
    return fn;
}

long SSL_ctrl(void *ssl, int cmd, long larg, void *parg) {
    static ssl_ctrl_fn_t real_fn = NULL;
    if (!real_fn) real_fn = (ssl_ctrl_fn_t)resolve_ssl_sym("SSL_ctrl");
    if (!real_fn) return 0;

    if (cmd == SSL_CTRL_OPTIONS) {
        larg &= ~NO_TLS11_12_MASK;
        real_fn(ssl, SSL_CTRL_CLEAR_OPTIONS, NO_TLS11_12_MASK, NULL);
    }
    return real_fn(ssl, cmd, larg, parg);
}

long SSL_CTX_ctrl(void *ctx, int cmd, long larg, void *parg) {
    static ssl_ctrl_fn_t real_fn = NULL;
    if (!real_fn) real_fn = (ssl_ctrl_fn_t)resolve_ssl_sym("SSL_CTX_ctrl");
    if (!real_fn) return 0;

    if (cmd == SSL_CTRL_OPTIONS) {
        larg &= ~NO_TLS11_12_MASK;
        real_fn(ctx, SSL_CTRL_CLEAR_OPTIONS, NO_TLS11_12_MASK, NULL);
    }
    return real_fn(ctx, cmd, larg, parg);
}

int SSL_set_cipher_list(void *ssl, const char *str) {
    static ssl_cipher_fn_t real_fn = NULL;
    if (!real_fn) real_fn = (ssl_cipher_fn_t)resolve_ssl_sym("SSL_set_cipher_list");
    if (!real_fn) return 0;

    if (str && !strstr(str, "GCM")) {
        char buf[2048];
        if (snprintf(buf, sizeof(buf), "%s%s", TLS12_GCM_PREFIX, str) < (int)sizeof(buf)) {
            int rc = real_fn(ssl, buf);
            if (rc) return rc;
        }
    }
    return real_fn(ssl, str);
}

int SSL_CTX_set_cipher_list(void *ctx, const char *str) {
    static ssl_cipher_fn_t real_fn = NULL;
    if (!real_fn) real_fn = (ssl_cipher_fn_t)resolve_ssl_sym("SSL_CTX_set_cipher_list");
    if (!real_fn) return 0;

    if (str && !strstr(str, "GCM")) {
        char buf[2048];
        if (snprintf(buf, sizeof(buf), "%s%s", TLS12_GCM_PREFIX, str) < (int)sizeof(buf)) {
            int rc = real_fn(ctx, buf);
            if (rc) return rc;
        }
    }
    return real_fn(ctx, str);
}

int SSL_set_cipher_lists(void *ssl, void *sk) {
    static ssl_ciphers_fn_t real_fn = NULL;
    static ssl_get_cipher_fn_t get_cipher = NULL;
    static ssl_cipher_fn_t set_cipher_list = NULL;

    if (!real_fn) real_fn = (ssl_ciphers_fn_t)resolve_ssl_sym("SSL_set_cipher_lists");
    if (!real_fn) return 0;

    int rc = real_fn(ssl, sk);
    if (!rc || !ssl) return rc;

    if (!get_cipher) get_cipher = (ssl_get_cipher_fn_t)resolve_ssl_sym("SSL_get_cipher_list");
    if (!set_cipher_list) set_cipher_list = (ssl_cipher_fn_t)resolve_ssl_sym("SSL_set_cipher_list");
    if (!get_cipher || !set_cipher_list) return rc;

    char buf[2048];
    size_t pos = (size_t)snprintf(buf, sizeof(buf), "%s", TLS12_GCM_PREFIX);
    int has_gcm = 0;
    int i;
    for (i = 0; i < 64; i++) {
        const char *c = get_cipher(ssl, i);
        if (!c) break;
        if (strstr(c, "GCM")) {
            has_gcm = 1;
            break;
        }
        size_t len = strlen(c);
        if (pos + len + 2 >= sizeof(buf)) break;
        if (i > 0) buf[pos++] = ':';
        memcpy(buf + pos, c, len);
        pos += len;
        buf[pos] = '\0';
    }

    if (!has_gcm && pos > strlen(TLS12_GCM_PREFIX)) {
        (void)set_cipher_list(ssl, buf);
    }
    return rc;
}

typedef int (*evp_digest_update_fn_t)(void *, const void *, size_t);

static void *get_android_libcrypto(void) {
    static void *h = NULL;
    if (!h) h = dlopen("/system/lib/libcrypto.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libcrypto.so", RTLD_LAZY | RTLD_LOCAL);
    return h;
}

static int contains_bytes(const unsigned char *hay, size_t hlen,
                          const unsigned char *nee, size_t nlen) {
    size_t i;
    if (nlen == 0 || hlen < nlen) return 0;
    for (i = 0; i <= hlen - nlen; i++) {
        if (hay[i] == nee[0] && memcmp(hay + i, nee, nlen) == 0) return 1;
    }
    return 0;
}

static int is_pkcs7_implicit_auth_attrs(const unsigned char *buf, size_t cnt) {
    /* PKCS#9 id-contentType (1.2.840.113549.1.9.3) and id-messageDigest (1.2.840.113549.1.9.4) */
    static const unsigned char OID_CONTENT_TYPE[] = {
        0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x03
    };
    static const unsigned char OID_MESSAGE_DIGEST[] = {
        0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x04
    };
    size_t hdr_len, body_len;

    if (!buf || cnt < 32 || cnt > 4096 || buf[0] != 0xA0) return 0;
    if (buf[1] < 0x80) {
        hdr_len = 2;
        body_len = buf[1];
    } else if (buf[1] == 0x81) {
        hdr_len = 3;
        body_len = buf[2];
    } else if (buf[1] == 0x82) {
        hdr_len = 4;
        body_len = ((size_t)buf[2] << 8) | buf[3];
    } else {
        return 0;
    }
    if (hdr_len + body_len != cnt) return 0;
    if (buf[hdr_len] != 0x30) return 0; /* first Attribute must be SEQUENCE */
    if (!contains_bytes(buf + hdr_len, body_len, OID_CONTENT_TYPE, sizeof(OID_CONTENT_TYPE))) {
        return 0;
    }
    if (!contains_bytes(buf + hdr_len, body_len, OID_MESSAGE_DIGEST, sizeof(OID_MESSAGE_DIGEST))) {
        return 0;
    }
    return 1;
}

int EVP_DigestUpdate(void *ctx, const void *data, size_t cnt) {
    static evp_digest_update_fn_t real_fn = NULL;
    if (!real_fn) {
        real_fn = (evp_digest_update_fn_t)dlsym(RTLD_NEXT, "EVP_DigestUpdate");
        if (!real_fn) {
            void *h = get_android_libcrypto();
            if (h) real_fn = (evp_digest_update_fn_t)dlsym(h, "EVP_DigestUpdate");
        }
    }
    if (!real_fn) return 0;

    if (is_pkcs7_implicit_auth_attrs((const unsigned char *)data, cnt)) {
        unsigned char fixed[4096];
        memcpy(fixed, data, cnt);
        fixed[0] = 0x31; /* RFC 5652 s5.4: IMPLICIT [0] -> EXPLICIT SET OF */
        return real_fn(ctx, fixed, cnt);
    }
    return real_fn(ctx, data, cnt);
}

/* --- Android 5.0+ (API 21) Bionic symbol preload for ARMv7 NDK libraries --- */
/*
 * Every function below is strictly ABI-safe across Bionic ARM32 and QNX ARM32:
 * pure scalar/pointer math, 32-bit Bionic sigset_t/fd_set bit ops, or self-contained
 * state. Never forward heap allocators or OS struct syscalls (stat/termios/statvfs)
 * across the Bionic/QNX boundary.
 */

static int bb10_bionic_sigemptyset(unsigned long *set) {
    if (!set) { errno = EINVAL; return -1; }
    *set = 0UL;
    return 0;
}

static int bb10_bionic_sigfillset(unsigned long *set) {
    if (!set) { errno = EINVAL; return -1; }
    *set = ~0UL;
    return 0;
}

static int bb10_bionic_sigaddset(unsigned long *set, int signum) {
    if (!set || signum < 1 || signum > 32) { errno = EINVAL; return -1; }
    *set |= (1UL << (signum - 1));
    return 0;
}

static int bb10_bionic_sigdelset(unsigned long *set, int signum) {
    if (!set || signum < 1 || signum > 32) { errno = EINVAL; return -1; }
    *set &= ~(1UL << (signum - 1));
    return 0;
}

static int bb10_bionic_sigismember(const unsigned long *set, int signum) {
    if (!set || signum < 1 || signum > 32) { errno = EINVAL; return -1; }
    return (int)((*set >> (signum - 1)) & 1UL);
}

static double bb10_bionic_atof(const char *s) {
    return strtod(s ? s : "0", NULL);
}

static float bb10_bionic_strtof(const char *s, char **endptr) {
    return strtof(s ? s : "", endptr);
}

static long double bb10_bionic_strtold(const char *s, char **endptr) {
    return (long double)strtod(s ? s : "", endptr);
}

static double bb10_bionic_strtod_l(const char *s, char **endptr, void *loc) {
    (void)loc;
    return strtod(s ? s : "", endptr);
}

static float bb10_bionic_strtof_l(const char *s, char **endptr, void *loc) {
    (void)loc;
    return strtof(s ? s : "", endptr);
}

static long double bb10_bionic_strtold_l(const char *s, char **endptr, void *loc) {
    (void)loc;
    return (long double)strtod(s ? s : "", endptr);
}

static long long bb10_bionic_strtoll_l(const char *s, char **endptr, int base, void *loc) {
    (void)loc;
    return strtoll(s ? s : "", endptr, base);
}

static unsigned long long bb10_bionic_strtoull_l(const char *s, char **endptr, int base, void *loc) {
    (void)loc;
    return strtoull(s ? s : "", endptr, base);
}

static int bb10_bionic_abs(int x) { return x < 0 ? -x : x; }
static long bb10_bionic_labs(long x) { return x < 0 ? -x : x; }
static long long bb10_bionic_llabs(long long x) { return x < 0 ? -x : x; }
static intmax_t bb10_bionic_imaxabs(intmax_t x) { return x < 0 ? -x : x; }

static imaxdiv_t bb10_bionic_imaxdiv(intmax_t numer, intmax_t denom) {
    imaxdiv_t r;
    r.quot = numer / denom;
    r.rem = numer % denom;
    return r;
}

static int bb10_bionic_isfinite(double x) {
    uint64_t bits;
    memcpy(&bits, &x, sizeof(bits));
    return ((bits >> 52) & 0x7ffULL) != 0x7ffULL ? 1 : 0;
}

static uint64_t g_bb10_rand_state = 1ULL;

static void bb10_bionic_srand(unsigned int seed) {
    g_bb10_rand_state = seed ? (uint64_t)seed : 1ULL;
}

static int bb10_bionic_rand(void) {
    uint64_t s = g_bb10_rand_state * 6364136223846793005ULL + 1ULL;
    g_bb10_rand_state = s;
    return (int)((s >> 33) & 0x7fffffffULL);
}

static void bb10_bionic_srandom(unsigned int seed) {
    bb10_bionic_srand(seed);
}

static long bb10_bionic_random(void) {
    return (long)bb10_bionic_rand();
}

static char *bb10_bionic_stpcpy(char *dst, const char *src) {
    while ((*dst = *src) != '\0') { dst++; src++; }
    return dst;
}

static char *bb10_bionic_stpncpy(char *dst, const char *src, size_t n) {
    while (n > 0 && *src != '\0') {
        *dst++ = *src++;
        n--;
    }
    char *ret = dst;
    while (n > 0) {
        *dst++ = '\0';
        n--;
    }
    return ret;
}

static void *bb10_bionic_mempcpy(void *dst, const void *src, size_t n) {
    memcpy(dst, src, n);
    return (unsigned char *)dst + n;
}

static char *bb10_bionic_strchrnul(const char *s, int c) {
    unsigned char ch = (unsigned char)c;
    while (*s && (unsigned char)*s != ch) s++;
    return (char *)s;
}

static void *bb10_bionic_rawmemchr(const void *s, int c) {
    const unsigned char *p = (const unsigned char *)s;
    unsigned char ch = (unsigned char)c;
    while (*p != ch) p++;
    return (void *)p;
}

static void bb10_bionic_explicit_bzero(void *buf, size_t n) {
    volatile unsigned char *p = (volatile unsigned char *)buf;
    while (n--) *p++ = 0;
}

static int bb10_bionic_fd_isset_chk(int fd, const void *set, size_t set_size) {
    if (!set || fd < 0 || (size_t)(fd / 8) >= set_size) return 0;
    const unsigned long *bits = (const unsigned long *)set;
    return (int)((bits[(unsigned int)fd / 32u] >> ((unsigned int)fd % 32u)) & 1UL);
}

static void bb10_bionic_fd_set_chk(int fd, void *set, size_t set_size) {
    if (!set || fd < 0 || (size_t)(fd / 8) >= set_size) return;
    unsigned long *bits = (unsigned long *)set;
    bits[(unsigned int)fd / 32u] |= (1UL << ((unsigned int)fd % 32u));
}

static void bb10_bionic_fd_clr_chk(int fd, void *set, size_t set_size) {
    if (!set || fd < 0 || (size_t)(fd / 8) >= set_size) return;
    unsigned long *bits = (unsigned long *)set;
    bits[(unsigned int)fd / 32u] &= ~(1UL << ((unsigned int)fd % 32u));
}

static unsigned long bb10_bionic_getauxval(unsigned long type) {
    /* AT_HWCAP (16): VFP | NEON | VFPv3 baseline across all BB10 ARMv7 devices */
    if (type == 16UL) return 0x3040UL;
    return 0UL;
}

static void *bb10_ndk_extra_lookup(void *userdata, const char *name) {
    static const struct { const char *name; void *fn; } syms[] = {
        { "sigemptyset",    (void *)&bb10_bionic_sigemptyset },
        { "sigfillset",     (void *)&bb10_bionic_sigfillset },
        { "sigaddset",      (void *)&bb10_bionic_sigaddset },
        { "sigdelset",      (void *)&bb10_bionic_sigdelset },
        { "sigismember",    (void *)&bb10_bionic_sigismember },
        { "atof",           (void *)&bb10_bionic_atof },
        { "strtof",         (void *)&bb10_bionic_strtof },
        { "strtold",        (void *)&bb10_bionic_strtold },
        { "strtod_l",       (void *)&bb10_bionic_strtod_l },
        { "strtof_l",       (void *)&bb10_bionic_strtof_l },
        { "strtold_l",      (void *)&bb10_bionic_strtold_l },
        { "strtoll_l",      (void *)&bb10_bionic_strtoll_l },
        { "strtoull_l",     (void *)&bb10_bionic_strtoull_l },
        { "abs",            (void *)&bb10_bionic_abs },
        { "labs",           (void *)&bb10_bionic_labs },
        { "llabs",          (void *)&bb10_bionic_llabs },
        { "imaxabs",        (void *)&bb10_bionic_imaxabs },
        { "imaxdiv",        (void *)&bb10_bionic_imaxdiv },
        { "isfinite",       (void *)&bb10_bionic_isfinite },
        { "rand",           (void *)&bb10_bionic_rand },
        { "srand",          (void *)&bb10_bionic_srand },
        { "random",         (void *)&bb10_bionic_random },
        { "srandom",        (void *)&bb10_bionic_srandom },
        { "stpcpy",         (void *)&bb10_bionic_stpcpy },
        { "stpncpy",        (void *)&bb10_bionic_stpncpy },
        { "mempcpy",        (void *)&bb10_bionic_mempcpy },
        { "strchrnul",      (void *)&bb10_bionic_strchrnul },
        { "rawmemchr",      (void *)&bb10_bionic_rawmemchr },
        { "explicit_bzero", (void *)&bb10_bionic_explicit_bzero },
        { "__FD_ISSET_chk", (void *)&bb10_bionic_fd_isset_chk },
        { "__FD_SET_chk",   (void *)&bb10_bionic_fd_set_chk },
        { "__FD_CLR_chk",   (void *)&bb10_bionic_fd_clr_chk },
        { "getauxval",      (void *)&bb10_bionic_getauxval },
    };
    (void)userdata;
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
        if (strcmp(name, syms[i].name) == 0) return syms[i].fn;
    }
    return NULL;
}

void linker_set_preload(const char *preloads) {
    typedef void (*set_preload_fn)(const char *);
    typedef int (*add_lazy_fn)(const char *, void *, void *(*)(void *, const char *));
    static set_preload_fn real_set = NULL;
    static add_lazy_fn real_add_lazy = NULL;
    static int added_extra = 0;

    void *h = dlopen("/system/lib/libandroidloader.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libandroidloader.so", RTLD_LAZY | RTLD_LOCAL);
    if (!real_set) {
        set_preload_fn f = (set_preload_fn)dlsym(RTLD_NEXT, "linker_set_preload");
        if (f && f != &linker_set_preload) real_set = f;
        else if (h) {
            f = (set_preload_fn)dlsym(h, "linker_set_preload");
            if (f && f != &linker_set_preload) real_set = f;
        }
    }
    if (!real_add_lazy && h) {
        real_add_lazy = (add_lazy_fn)dlsym(h, "linker_add_lazy_external");
    }
    if (!real_set) return;

    if (!added_extra && real_add_lazy) {
        added_extra = 1;
        real_add_lazy("libbb10_ndk_extra.so", NULL, &bb10_ndk_extra_lookup);
    }
    char buf[512];
    if (preloads && preloads[0] && strstr(preloads, "libbb10_ndk_extra.so") == NULL) {
        snprintf(buf, sizeof(buf), "%s:libbb10_ndk_extra.so", preloads);
        real_set(buf);
    } else if (!preloads || !preloads[0]) {
        real_set("libbb10_ndk_extra.so");
    } else {
        real_set(preloads);
    }
}
