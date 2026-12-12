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
#endif
#endif
