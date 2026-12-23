/* Force-included in every PlayBook (QNX 6.5) compile. */
#ifndef PLAYBOOK_QNX_COMPAT_H
#define PLAYBOOK_QNX_COMPAT_H
#ifndef __ASSEMBLER__
/* Ensure UINT32_C etc. are defined for QNX sys/part.h under -std=gnu99. */
#ifndef __STDC_CONSTANT_MACROS
#define __STDC_CONSTANT_MACROS 1
#endif
#include <stdint.h>
#ifndef UINT32_C
#define INT8_C(x)   x
#define INT16_C(x)  x
#define INT32_C(x)  x
#define UINT8_C(x)  x
#define UINT16_C(x) x
#define UINT32_C(x) x ## U
#define INT64_C(x)  x ## LL
#define UINT64_C(x) x ## ULL
#define INTMAX_C(x) x ## LL
#define UINTMAX_C(x) x ## ULL
#endif
/* sys/select.h declares memset only in std:: and sets __MEMSET_DEFINED, which
 * then hides the global declaration in string.h. Pull string.h in first. */
#include <string.h>
/* math.h adds Dinkumware C++ overloads (pow(double,int), ...) that clash with
 * libstdc++ <cmath>. */
#define _NO_CPP_INLINES 1
#define _HAS_GENERIC_TEMPLATES 0
/* QNX libc has strerror(); cross-config checks miss it (cannot run the test
 * binary), so pcre2grep.c falls into its "provide strerror()" path and
 * re-declares sys_nerr/sys_errlist, clashing with QNX errno.h's
 * "extern const int sys_nerr". Assert it here. */
#define HAVE_STRERROR 1
/* Same story for this POSIX/QNX-provided string function; projects whose
 * configure probes misfire under cross-compilation fall back to hand-rolled
 * versions that clash with QNX headers. */
#define HAVE_STRERROR_R 1
/* NOTE: no HAVE_STRDUP/HAVE_STRNDUP/HAVE_STRNLEN/HAVE_GETLINE defines here.
 * QNX 8.0's libc declares strdup() only (strndup/strnlen/getline symbols are
 * absent entirely), so every project must keep its own fallback for those. */
/* QNX 8.0 fcntl.h has no O_NOFOLLOW (symlink following is mandatory there).
 * glib 2.8x gio/gtrashportal.c passes it unconditionally. 0 keeps open()
 * semantics identical to QNX's only mode. */
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
/* QNX libm has no sincos()/sincosf() (GNU extension); harfbuzz's glyph
 * variation code calls sincosf() directly. Inline wrappers over sin/cos
 * (math.h included here to guarantee the declarations come first). */
#include <math.h>
static __inline__ void sincos(double x, double *s, double *c) {
    *s = sin(x); *c = cos(x);
}
static __inline__ void sincosf(float x, float *s, float *c) {
    *s = sinf(x); *c = cosf(x);
}
static __inline__ void sincosl(long double x, long double *s, long double *c) {
    *s = sinl(x); *c = cosl(x);
}
/* SDK FreeType is 2.4.9 and lacks FT_Outline_EmboldenXY (FreeType 2.5.2);
 * harfbuzz 8.3 calls it unguarded. Declare it only in translation units that
 * already see FreeType's headers (guarded by __has_include so we do not
 * force the freetype include dir onto every compile). The implementation
 * lives in qnx-compat/qnxcompat.c (sysroot/lib/libqnxcompat.a). */
#if defined(__has_include)
#if __has_include(<ft2build.h>) && __has_include(<freetype/config/ftheader.h>)
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#if defined(FREETYPE_MAJOR) && (FREETYPE_MAJOR * 1000 + FREETYPE_MINOR) < 2502
#ifdef __cplusplus
extern "C" {
#endif
FT_Error FT_Outline_EmboldenXY(FT_Outline *outline, FT_Pos xStrength, FT_Pos yStrength);
#ifdef __cplusplus
}
#endif
#endif
#endif
#endif
/* SDK FreeType is 2.4.9; cairo 1.16.0's ft backend references the 2.5 color
 * font additions. The color-glyph code paths are dead on a 2.4.9 runtime
 * (FT_Load_Glyph never returns BGRA bitmaps without FT_LOAD_COLOR support),
 * so literal values only need to satisfy the compiler. */
#ifndef FT_PIXEL_MODE_BGRA
#define FT_PIXEL_MODE_BGRA 7
#endif
#ifndef FT_LOAD_COLOR
#define FT_LOAD_COLOR 0x1000000L
#endif
/* QNX 8.0 dropped four GNU extensions from its default headers: strndup(),
 * strnlen(), getline()/getdelim() and asprintf()/vasprintf(). Several
 * upstreams (e.g. cairo's perf tools) call them unconditionally, so at least
 * declare them here. Implementations come from each project's own
 * cairo-missing-style replacement; if a final link ever reports one of these
 * as undefined, add it to leap/src/qnxcompat.c (built into the browser). */
#include <stdlib.h>
#include <stdio.h>
#include <sys/types.h>
#include <stdarg.h>
/* C++ translation units (WebKit and friends) also force-include this header,
 * so keep the libc placeholders C-linkaged; otherwise every C++ TU that calls
 * one of them gets a mangled undefined reference. */
#ifdef __cplusplus
extern "C" {
#endif
char *strndup(const char *s, size_t n);
size_t strnlen(const char *s, size_t maxlen);
ssize_t getline(char **lineptr, size_t *n, FILE *stream);
ssize_t getdelim(char **lineptr, size_t *n, int delim, FILE *stream);
int asprintf(char **strp, const char *fmt, ...);
int vasprintf(char **strp, const char *fmt, va_list ap);
char *mkdtemp(char *tmpl);
#ifdef __cplusplus
}
#endif
#endif /* __ASSEMBLER__ */
#endif /* PLAYBOOK_QNX_COMPAT_H */
