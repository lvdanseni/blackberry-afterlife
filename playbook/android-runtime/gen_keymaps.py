#!/usr/bin/env python3
"""Generate PlayBook QNX-Screen-to-Android keylayout (BlackBerry.kl) and key character map (BlackBerry.kcm).

On PlayBook, keyboard-imf delivers virtual keyboard presses directly to BB10's
android.framebuffer window as SCREEN_EVENT_KEYBOARD events. BB10's libinput.so
EventHub sets RawEvent.code = SCREEN_PROPERTY_KEY_SYM (ASCII / QNX KEYCODE_*)
and looks it up in /system/usr/keylayout/BlackBerry.kl + BlackBerry.kcm.
BB10's stock BlackBerry.kl only maps 6 control keys and its BlackBerry.kcm is
an empty placeholder (on BB10, letters came from BB10's imf service instead).
"""
import os

HERE = os.path.dirname(os.path.abspath(__file__))
OUT_DIR = os.path.join(HERE, "out", "keymaps")
os.makedirs(OUT_DIR, exist_ok=True)


def build_kl():
    lines = [
        "# Clean-room PlayBook virtual keyboard layout for BB10 Android 4.3 EventHub.",
        "# Scan codes are QNX SCREEN_PROPERTY_KEY_SYM values passed through RawEvent.code.",
        "",
        "# Control and navigation keys (QNX <sys/keycodes.h>)",
        "key 61448 DEL",
        "key 61449 TAB",
        "key 61453 ENTER",
        "key 61467 ESCAPE",
        "key 61521 DPAD_LEFT",
        "key 61522 DPAD_UP",
        "key 61523 DPAD_RIGHT",
        "key 61524 DPAD_DOWN",
        "key 61543 MENU",
        "key 61581 ENTER",
        "key 61665 SHIFT_LEFT",
        "key 61666 SHIFT_RIGHT",
        "key 61667 CTRL_LEFT",
        "key 61668 CTRL_RIGHT",
        "key 61673 ALT_LEFT",
        "key 61674 ALT_RIGHT",
        "key 61695 FORWARD_DEL",
        "key 8     DEL",
        "key 9     TAB",
        "key 10    ENTER",
        "key 13    ENTER",
        "key 27    ESCAPE",
        "key 32    SPACE",
        "",
        "# Digits 0-9 (ASCII 48-57)",
    ]
    for d in range(10):
        lines.append(f"key {48 + d:<5d} {d}")

    lines.append("")
    lines.append("# Lowercase letters a-z (ASCII 97-122)")
    for i in range(26):
        ch = chr(ord("A") + i)
        lines.append(f"key {97 + i:<5d} {ch}")

    lines.append("")
    lines.append("# Uppercase letters A-Z (ASCII 65-90) -> mapped to A-Z (Shift/Caps handled in KCM or via F-keys)")
    for i in range(26):
        ch = chr(ord("A") + i)
        lines.append(f"key {65 + i:<5d} {ch}")

    lines += [
        "",
        "# Standard ASCII punctuation (unshifted directly from PlayBook keyboard-imf)",
        "key 39    APOSTROPHE",
        "key 40    NUMPAD_LEFT_PAREN",
        "key 41    NUMPAD_RIGHT_PAREN",
        "key 42    STAR",
        "key 43    PLUS",
        "key 44    COMMA",
        "key 45    MINUS",
        "key 46    PERIOD",
        "key 47    SLASH",
        "key 59    SEMICOLON",
        "key 61    EQUALS",
        "key 64    AT",
        "key 91    LEFT_BRACKET",
        "key 92    BACKSLASH",
        "key 93    RIGHT_BRACKET",
        "key 96    GRAVE",
        "key 35    POUND",
        "",
        "# Shifted ASCII symbols sent directly by PlayBook 123/sym keyboard without Shift modifier",
        "key 58    F1",   # ':'
        "key 63    F2",   # '?'
        "key 33    F3",   # '!'
        "key 36    F4",   # '$'
        "key 37    F5",   # '%'
        "key 94    F6",   # '^'
        "key 38    F7",   # '&'
        "key 95    F8",   # '_'
        "key 34    F9",   # '"'
        "key 126   F10",  # '~'
        "key 60    F11",  # '<'
        "key 62    F12",  # '>'
        "key 123   BUTTON_1",  # '{'
        "key 125   BUTTON_2",  # '}'
        "key 124   BUTTON_3",  # '|'
        "",
    ]
    return "\n".join(lines)


def build_kcm():
    lines = [
        "# Clean-room PlayBook key character map for BB10 Android 4.3.",
        "",
        "type FULL",
        "",
    ]
    # Letters A-Z
    for i in range(26):
        up = chr(ord("A") + i)
        lo = chr(ord("a") + i)
        lines += [
            f"key {up} {{",
            f"    label:           '{up}'",
            f"    base:            '{lo}'",
            f"    shift, capslock: '{up}'",
            "}",
            "",
        ]

    # Digits 0-9
    digit_shift = {
        "0": ")", "1": "!", "2": "@", "3": "#", "4": "$",
        "5": "%", "6": "^", "7": "&", "8": "*", "9": "(",
    }
    for d in "0123456789":
        s = digit_shift[d]
        lines += [
            f"key {d} {{",
            f"    label: '{d}'",
            f"    number: '{d}'",
            f"    base:  '{d}'",
            f"    shift: '{s}'",
            "}",
            "",
        ]

    # Direct punctuation
    punct = [
        ("SPACE", " ", " ", " "),
        ("ENTER", "\\n", "\\n", "\\n"),
        ("TAB", "\\t", "\\t", "\\t"),
        ("PERIOD", ".", ".", ">"),
        ("COMMA", ",", ",", "<"),
        ("SLASH", "/", "/", "?"),
        ("MINUS", "-", "-", "_"),
        ("EQUALS", "=", "=", "+"),
        ("SEMICOLON", ";", ";", ":"),
        ("APOSTROPHE", "\\'", "\\'", "\\\""),
        ("LEFT_BRACKET", "[", "[", "{"),
        ("RIGHT_BRACKET", "]", "]", "}"),
        ("BACKSLASH", "\\\\", "\\\\", "|"),
        ("GRAVE", "`", "`", "~"),
        ("AT", "@", "@", "@"),
        ("POUND", "#", "#", "#"),
        ("STAR", "*", "*", "*"),
        ("PLUS", "+", "+", "+"),
        ("NUMPAD_LEFT_PAREN", "(", "(", "("),
        ("NUMPAD_RIGHT_PAREN", ")", ")", ")"),
    ]
    for name, lbl, base, sh in punct:
        lines += [
            f"key {name} {{",
            f"    label: '{lbl}'",
            f"    base:  '{base}'",
            f"    shift: '{sh}'",
            "}",
            "",
        ]

    # Direct shifted symbols from PlayBook 123/sym keyboard
    sym_keys = [
        ("F1", ":"),
        ("F2", "?"),
        ("F3", "!"),
        ("F4", "$"),
        ("F5", "%"),
        ("F6", "^"),
        ("F7", "&"),
        ("F8", "_"),
        ("F9", "\\\""),
        ("F10", "~"),
        ("F11", "<"),
        ("F12", ">"),
        ("BUTTON_1", "{"),
        ("BUTTON_2", "}"),
        ("BUTTON_3", "|"),
    ]
    for name, ch in sym_keys:
        lines += [
            f"key {name} {{",
            f"    label: '{ch}'",
            f"    base:  '{ch}'",
            f"    shift: '{ch}'",
            "}",
            "",
        ]

    return "\n".join(lines)


def main():
    kl_path = os.path.join(OUT_DIR, "BlackBerry.kl")
    kcm_path = os.path.join(OUT_DIR, "BlackBerry.kcm")
    with open(kl_path, "w") as f:
        f.write(build_kl())
    with open(kcm_path, "w") as f:
        f.write(build_kcm())
    print(f"Wrote {kl_path} and {kcm_path}")


if __name__ == "__main__":
    main()
