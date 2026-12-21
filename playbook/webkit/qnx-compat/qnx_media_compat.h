/* Force-included in Phase 3 media builds (GStreamer, FFmpeg, WPE WebKit media). */
#ifndef PLAYBOOK_QNX_MEDIA_COMPAT_H
#define PLAYBOOK_QNX_MEDIA_COMPAT_H
#include "qnx_compat.h"
#if !defined(__ASSEMBLER__) && !defined(__cplusplus)
/* QNX 6.5 defines _NULL as plain integer 0, which breaks GStreamer's
 * GST_ELEMENT_ERROR(..., NULL) macro and triggers GLib varargs sentinel bugs.
 * Defining NULL as ((void *)0) before <stddef.h> (which guards with #ifndef NULL)
 * fixes both cleanly. */
#undef NULL
#define NULL ((void *)0)
/* QNX 6.5 libc.so.3 does not export strnlen, though GCC treats it as a builtin. */
static inline size_t al_qnx_strnlen(const char *s, size_t maxlen)
{
    const char *p = (const char *)memchr(s, '\0', maxlen);
    return p ? (size_t)(p - s) : maxlen;
}
#define strnlen al_qnx_strnlen
#endif
#endif
