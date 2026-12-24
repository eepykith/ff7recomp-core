// FF7 text bytes to UTF-8, for the panels on the second screen and the save-state slot lists.
// 0x00..0x5E are ASCII shifted down by 0x20; 0x60..0xBF are the font's accented letters and
// symbols (the same table GameFont.java draws them from, #111: translations such as Spanish
// use them, "Poción"); 0xFF ends the text, other codes (control codes, names) are left out.
#pragma once

#include <string>
#include <cstddef>

namespace ff7text {

// 0x60.. as UTF-8; "" where the font has no glyph. Keep in step with GameFont.HIGH.
inline const char *high(unsigned char c) {
    static const char *const t[0x60] = {
        "Ä", "Á", "Ç", "É", "Ñ", "Ö", "Ü", "á", "à", "â", "ä", "ã", "å", "ç", "é", "è",   // 0x60
        "ê", "ë", "í", "ì", "î", "ï", "ñ", "ó", "ò", "ô", "ö", "õ", "ú", "ù", "û", "ü",   // 0x70
        "",  "°", "¢", "£", "Ù", "Û", "¶", "ß", "®", "©", "™", "´", "¨", "≠", "Æ", "Ø",   // 0x80
        "∞", "±", "≤", "≥", "¥", "µ", "∂", "Σ", "Π", "π", "",  "ª", "º", "Ω", "æ", "ø",   // 0x90
        "¿", "¡", "¬", "√", "ƒ", "≈", "∆", "«", "»", "…", "",  "À", "Ã", "Õ", "Œ", "œ",   // 0xA0
        "–", "—", "“", "”", "‘", "’", "÷", "◊", "ÿ", "Ÿ", "",  "",  "‹", "›", "",  "",    // 0xB0
    };
    return c >= 0x60 && c < 0xC0 ? t[c - 0x60] : "";
}

// Appends s (at most n bytes, up to 0xFF) as UTF-8. json drops '"' and '\\'.
inline void append(std::string &out, const char *s, size_t n, bool json) {
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0xFF) break;
        // An item icon in front of a name (#121): Enhanced Stock UI's names start with one of its
        // font's icon glyphs (0x77 items, 0x61.. weapons, 0x75 armor, 0x76 accessories, 0xB8 key
        // items), which are accented letters in the game's own font. An icon is followed by a capital
        // or a digit ("[icon]Potion"); a real accented capital by a small letter ("Éter") -- kept,
        // and so are the curly quotes, 0xB2..0xB5 (the All materia's help: "‘All’ effects on ...").
        if (i == 0 && c >= 0x60 && c < 0xC0 && !(c >= 0xB2 && c <= 0xB5) && n > 1) {
            const unsigned char d = (unsigned char)s[1];
            if (d >= 0x10 && d <= 0x3A) continue;   // '0'..'9', ':'..'@', 'A'..'Z' (text code = ASCII - 0x20)
        }
        if (c <= 0x5E) {
            char a = (char)(c + 0x20);
            if (json && (a == '"' || a == '\\')) continue;
            out += a;
        } else {
            out += high(c);
        }
    }
}

inline std::string to_utf8(const char *s, size_t n, bool json = true) {
    std::string out;
    append(out, s, n, json);
    return out;
}

}  // namespace ff7text
