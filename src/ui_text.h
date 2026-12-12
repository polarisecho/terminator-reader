#pragma once

#include "utf8font.h"
#include <string.h>

// A fitted UI label must account for bitmap overhang, not just pen advance.
inline int ui_glyph_width(uint32_t cp) {
    GlyphInfo glyph{};
    const bool found = utf8font_find_glyph(cp, &glyph);
    const int advance = get_glyph_adv_width(cp);
    const int ink = found ? glyph.glyph_offset_width + glyph.glyph_width : 0;
    return ink > advance ? ink : advance;
}

inline void ui_fit_text(const char* source, char* out, size_t capacity,
                        int width, bool footer = false) {
    if (!out || !capacity) return;
    out[0] = 0;
    if (!source || width <= 0) return;
    const int dots = footer ? utf8font_measure_footer_text("...") : utf8font_measure_text("...");
    size_t used = 0, ellipsis_at = 0;
    int pen = 0;
    const char* p = source;
    while (*p && *p != '\n') {
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (!len) { ++p; continue; }
        if (strlen(p) < len) break;
        const uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (footer && utf8font_is_line_break(cp)) break;
        const FooterGlyphMetrics glyph = footer ? utf8font_footer_glyph_metrics(cp) :
            FooterGlyphMetrics{get_glyph_adv_width(cp), ui_glyph_width(cp)};
        if (used + len >= capacity || pen + glyph.right > width) break;
        memcpy(out + used, p, len);
        used += len;
        pen += glyph.advance;
        if (pen + dots <= width && used + 3 < capacity) ellipsis_at = used;
        p += len;
    }
    if (*p && dots <= width && capacity >= 4) {
        used = ellipsis_at;
        memcpy(out + used, "...", 3);
        used += 3;
    }
    out[used] = 0;
}

// Explicit rectangle and final-line ellipsis for names inside covers/dialogs.
inline void ui_draw_wrapped_text(const char* text, int x, int y, int right,
                                 int bottom, int line_height, uint8_t* buf,
                                 int screen_w, int screen_h) {
    if (!text || right <= x || line_height <= 0) return;
    const FontIndexHeader* font = utf8font_header();
    const int font_h = font ? font->glyph_height : line_height;
    while (*text && y + font_h <= bottom) {
        char line[544] = {};
        if (y + line_height + font_h > bottom) {
            ui_fit_text(text, line, sizeof(line), right - x);
            utf8font_drawSingleLine_buf(line, x, y, right, line_height,
                                        buf, screen_w, screen_h);
            break;
        }
        size_t used = 0;
        int pen = 0;
        while (*text && *text != '\n') {
            const uint8_t len = utf8_char_length((uint8_t)*text);
            if (!len) { ++text; continue; }
            if (strlen(text) < len) return;
            const uint32_t cp = decode_utf8_to_codepoint(text, len);
            if (used + len >= sizeof(line) || pen + ui_glyph_width(cp) > right - x)
                break;
            memcpy(line + used, text, len);
            used += len;
            pen += get_glyph_adv_width(cp);
            text += len;
        }
        if (!used && *text && *text != '\n') return; // Even one glyph cannot fit.
        line[used] = 0;
        utf8font_drawSingleLine_buf(line, x, y, right, line_height,
                                    buf, screen_w, screen_h);
        if (*text == '\n') ++text;
        y += line_height;
    }
}
