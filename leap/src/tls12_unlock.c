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
