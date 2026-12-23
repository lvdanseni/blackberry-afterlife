/* qnxcompat.c - runtime fillers for APIs that QNX 8.0 (BB10 target) lacks.
 *
 * QNX 8.0 removed four GNU libc extensions (strndup, strnlen, getline,
 * asprintf/vasprintf have no declarations *and* no libc symbols). The stack
 * build (harfbuzz 8.3, cairo perf tools, WPE WebKit, AL Browser, libxkbcommon)
 * references them unconditionally, so provide implementations here.
 *
 * NOTE: no FreeType code in this file. FT_Outline_EmboldenXY lives in the
 * sibling qnxfreetype.c: both objects land in libqnxcompat.a as separate
 * archive members, so a consumer that only needs strndup() never pulls the
 * FreeType shim (and never gains a dependency on libfreetype). */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <stdarg.h>
#include <time.h>
#include <sys/stat.h>
#include <errno.h>

size_t
strnlen(const char *s, size_t maxlen)
{
    size_t n = 0;
    while (n < maxlen && s[n] != '\0')
        n++;
    return n;
}

char *
strndup(const char *s, size_t n)
{
    size_t len = strnlen(s, n);
    char *p = (char *)malloc(len + 1);
    if (p != NULL) {
        memcpy(p, s, len);
        p[len] = '\0';
    }
    return p;
}

ssize_t
qnxcompat_getdelim(char **lineptr, size_t *n, int delim, FILE *stream)
{
    if (*lineptr == NULL || *n == 0) {
        *n = 128;
        *lineptr = (char *)malloc(*n);
        if (*lineptr == NULL)
            return -1;
    }
    size_t i = 0;
    int c = EOF;
    while ((c = getc(stream)) != EOF) {
        if (i + 2 > *n) {
            size_t nn = *n * 2;
            char *np = (char *)realloc(*lineptr, nn);
            if (np == NULL)
                return -1;
            *lineptr = np;
            *n = nn;
        }
        (*lineptr)[i++] = (char)c;
        if (c == delim)
            break;
    }
    if (c == EOF && i == 0)
        return -1;
    (*lineptr)[i] = '\0';
    return (ssize_t)i;
}

ssize_t
getline(char **lineptr, size_t *n, FILE *stream)
{
    return qnxcompat_getdelim(lineptr, n, '\n', stream);
}

ssize_t
getdelim(char **lineptr, size_t *n, int delim, FILE *stream)
{
    return qnxcompat_getdelim(lineptr, n, delim, stream);
}

int
vasprintf(char **strp, const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    if (n < 0) {
        va_end(ap2);
        *strp = NULL;
        return -1;
    }
    char *p = (char *)malloc((size_t)n + 1);
    if (p == NULL) {
        va_end(ap2);
        *strp = NULL;
        return -1;
    }
    vsnprintf(p, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    *strp = p;
    return n;
}

int
asprintf(char **strp, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vasprintf(strp, fmt, ap);
    va_end(ap);
    return n;
}

/* mkdtemp: QNX 8.0 lacks it (POSIX.1-2008 <stdlib.h> member). libxkbcommon's
 * test harness calls it unconditionally. Trial names are derived from a
 * counter mixed with the clock; collisions fall through to the next try. */
char *
mkdtemp(char *tmpl)
{
    static unsigned int counter;
    size_t len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return NULL;
    }
    for (unsigned int i = 0; i < 4096; i++) {
        unsigned int v = counter++ + (unsigned int)time(NULL) + i * 7919u;
        char suffix[7];
        for (int k = 0; k < 6; k++) {
            unsigned int c = v % 62;
            v /= 62;
            suffix[k] = (char)(c < 10 ? '0' + c : (c < 36 ? 'A' + c - 10 : 'a' + c - 36));
        }
        suffix[6] = '\0';
        memcpy(tmpl + len - 6, suffix, 6);
        struct stat st;
        if (stat(tmpl, &st) < 0) {
            if (errno != ENOENT)
                return NULL;
            if (mkdir(tmpl, 0700) == 0)
                return tmpl;
            if (errno != EEXIST)
                return NULL;
        }
    }
    errno = EEXIST;
    return NULL;
}