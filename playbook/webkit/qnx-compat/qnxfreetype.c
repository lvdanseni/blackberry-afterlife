/* qnxfreetype.c - FreeType fillers for the QNX 8.0 (BB10 target) stack.
 *
 * The SDK ships FreeType 2.4.9, which predates FT_Outline_EmboldenXY (2.5.2);
 * harfbuzz 8.3 calls it unguarded. Approximate it with the 2.4.9-era
 * FT_Outline_Embolden() at the larger of the two axis strengths: faux-bold
 * text keeps a visible stroke growth instead of failing the link.
 *
 * This file is a SEPARATE archive member of libqnxcompat.a (see qnxcompat.c):
 * the linker only pulls it when something references FT_Outline_EmboldenXY,
 * so FreeType-free consumers (libxkbcommon, ...) keep their dependency-free
 * link, while FreeType consumers must still list -lfreetype on their link
 * line (harfbuzz and WPE WebKit do). */

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H

FT_Error
FT_Outline_EmboldenXY(FT_Outline *outline, FT_Pos xStrength, FT_Pos yStrength)
{
    FT_Pos strength = xStrength > yStrength ? xStrength : yStrength;
    if (strength == 0)
        return 0;
    return FT_Outline_Embolden(outline, strength);
}