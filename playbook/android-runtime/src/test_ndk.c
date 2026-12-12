#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

typedef void *(*smart_dlopen_fn)(const char *, int);
typedef void *(*smart_dlsym_fn)(void *, const char *);
typedef const char *(*smart_dlerror_fn)(void);
typedef const char *(*ver_fn)(void);

/*
 * Verify loading and executing an ARMv7 Android NDK .so through BB10's
 * libsmartdl.so + Bionic libc.so + libchost.so bridge on PlayBook hardware.
 */
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <android_arm_so> [symbol] [demangle_arg]\n", argv[0]);
        return 1;
    }
    void *sdl = dlopen("libsmartdl.so", RTLD_NOW | RTLD_GLOBAL);
    if (!sdl) {
        fprintf(stderr, "dlopen(libsmartdl.so) failed: %s\n", dlerror());
        return 2;
    }
    smart_dlopen_fn s_open = (smart_dlopen_fn)dlsym(sdl, "smart_dlopen");
    smart_dlsym_fn s_sym = (smart_dlsym_fn)dlsym(sdl, "smart_dlsym");
    smart_dlerror_fn s_err = (smart_dlerror_fn)dlsym(sdl, "smart_dlerror");
    if (!s_open || !s_sym) {
        fprintf(stderr, "missing smart_dl* symbols\n");
        return 3;
    }
    printf("Calling smart_dlopen(%s)...\n", argv[1]);
    fflush(stdout);
    void *h = s_open(argv[1], RTLD_NOW);
    if (!h) {
        fprintf(stderr, "smart_dlopen failed: %s\n", s_err ? s_err() : "unknown");
        return 4;
    }
    printf("SUCCESS! smart_dlopen returned handle=%p\n", h);
    if (argc >= 3) {
        void *fn = s_sym(h, argv[2]);
        printf("smart_dlsym(%s) = %p\n", argv[2], fn);
        if (fn && argc >= 4) {
            typedef char *(*demangle_fn)(const char *, char *, size_t *, int *);
            int status = -99;
            char *res = ((demangle_fn)fn)(argv[3], NULL, NULL, &status);
            printf("CALLED %s(\"%s\") -> \"%s\" (status=%d)\n",
                   argv[2], argv[3], res ? res : "(null)", status);
        } else if (fn) {
            const char *res = ((ver_fn)fn)();
            printf("CALLED %s() -> \"%s\"\n", argv[2], res ? res : "(null)");
        }
    }
    return 0;
}
