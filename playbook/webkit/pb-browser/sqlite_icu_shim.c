/* Shim forwarding the 20 ICU 46 C symbols referenced by PlayBook SDK's
 * libsqlite3S.a to our GCC 9 ICU 71 shared libraries, eliminating the
 * libicui18n.so.46 -> libcpp-ne.so.4 dependency that collides with
 * GCC 9 libstdc++.so.6 on QNX 6.5.
 */
#include <stdint.h>
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/ucol.h>
#include <unicode/uregex.h>
#include <unicode/ustring.h>
#include <unicode/utypes.h>
#include <unicode/utf8.h>

const uint8_t utf8_countTrailBytes_46[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

UChar32 utf8_nextCharSafeBody_46(const uint8_t *s, int32_t *pi, int32_t length, UChar32 c, UBool strict)
{
    return utf8_nextCharSafeBody(s, pi, length, c, strict);
}

UBreakIterator *ubrk_open_46(UBreakIteratorType type, const char *locale, const UChar *text, int32_t textLength, UErrorCode *status)
{
    return ubrk_open(type, locale, text, textLength, status);
}

void ubrk_close_46(UBreakIterator *bi) { ubrk_close(bi); }
int32_t ubrk_current_46(const UBreakIterator *bi) { return ubrk_current(bi); }
int32_t ubrk_first_46(UBreakIterator *bi) { return ubrk_first(bi); }
int32_t ubrk_next_46(UBreakIterator *bi) { return ubrk_next(bi); }

UCollator *ucol_open_46(const char *loc, UErrorCode *status) { return ucol_open(loc, status); }
void ucol_close_46(UCollator *coll) { ucol_close(coll); }
UCollationResult ucol_strcoll_46(const UCollator *coll, const UChar *source, int32_t sourceLength, const UChar *target, int32_t targetLength)
{
    return ucol_strcoll(coll, source, sourceLength, target, targetLength);
}

const char *u_errorName_46(UErrorCode code) { return u_errorName(code); }
UChar32 u_foldCase_46(UChar32 c, uint32_t options) { return u_foldCase(c, options); }
UBool u_isspace_46(UChar32 c) { return u_isspace(c); }

URegularExpression *uregex_open_46(const UChar *pattern, int32_t patternLength, uint32_t flags, UParseError *pe, UErrorCode *status)
{
    return uregex_open(pattern, patternLength, flags, pe, status);
}

void uregex_close_46(URegularExpression *regexp) { uregex_close(regexp); }
void uregex_setText_46(URegularExpression *regexp, const UChar *text, int32_t textLength, UErrorCode *status)
{
    uregex_setText(regexp, text, textLength, status);
}
UBool uregex_matches_46(URegularExpression *regexp, int32_t startIndex, UErrorCode *status)
{
    return uregex_matches(regexp, startIndex, status);
}

int32_t u_strToLower_46(UChar *dest, int32_t destCapacity, const UChar *src, int32_t srcLength, const char *locale, UErrorCode *pErrorCode)
{
    return u_strToLower(dest, destCapacity, src, srcLength, locale, pErrorCode);
}
int32_t u_strToUpper_46(UChar *dest, int32_t destCapacity, const UChar *src, int32_t srcLength, const char *locale, UErrorCode *pErrorCode)
{
    return u_strToUpper(dest, destCapacity, src, srcLength, locale, pErrorCode);
}
char *u_strToUTF8_46(char *dest, int32_t destCapacity, int32_t *pDestLength, const UChar *src, int32_t srcLength, UErrorCode *pErrorCode)
{
    return u_strToUTF8(dest, destCapacity, pDestLength, src, srcLength, pErrorCode);
}
