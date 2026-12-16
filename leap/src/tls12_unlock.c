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
 */
#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>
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
