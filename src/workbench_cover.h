#pragma once

#include <cstdio>
#include <climits>
#include "boot_cover_layer.h"
#include "utf8font.h"

inline int workbench_glyph(int size, uint32_t cp, int x, int baseline,
                            const VectorFontSurface* surface) {
    const int bitmap = utf8font_cover_bitmap(cp, size, x, baseline, surface);
    if (bitmap >= 0) return bitmap;
    const int advance = vectorfont_glyph_advance(cp, size);
    if (advance >= 0 && (!surface || vectorfont_draw_glyph(cp, size, x, baseline, *surface)))
        return advance;
    const int replacement = utf8font_cover_bitmap('?', size, x, baseline, surface);
    return replacement >= 0 ? replacement : size;
}

inline int workbench_text_run(int size, const char*& at, const char* end, int width,
                              int x = 0, int baseline = 0, const VectorFontSurface* surface = nullptr) {
    int advance = 0;
    while (at < end) {
        const uint8_t length = utf8_char_length(static_cast<uint8_t>(*at));
        const uint8_t bytes = length && length <= end - at ? length : 1;
        const uint32_t cp = decode_utf8_to_codepoint(at, bytes);
        const int glyph = workbench_glyph(size, cp, x + advance, baseline, surface);
        if (glyph > width - advance) break;
        advance += glyph;
        at += bytes;
    }
    return advance;
}

inline void workbench_cover_text(CoverMask& mask, int x, int baseline, int width,
                                 int size, const char* text, bool right_aligned = false) {
    if (width <= 0) return;
    const char* end = text + strlen(text);
    const char* prefix_end = text;
    int advance = workbench_text_run(size, prefix_end, end, width);
    const bool truncated = prefix_end != end;
    int ellipsis = 0;
    if (truncated) {
        ellipsis = workbench_glyph(size, 0x2026, 0, 0, nullptr);
        if (ellipsis > width) return;
        prefix_end = text;
        advance = workbench_text_run(size, prefix_end, end, width - ellipsis);
    }
    VectorFontSurface surface{};
    surface.context = &mask;
    surface.width = mask.width();
    surface.height = mask.height();
    surface.span = [](void* target, int left, int y, int length, uint8_t gray) {
        static_cast<CoverMask*>(target)->fillRect(left, y, length, 1, gray);
    };
    if (right_aligned) x += width - advance - ellipsis;
    const int drawn = workbench_text_run(size, text, prefix_end, INT_MAX, x, baseline, &surface);
    if (truncated) workbench_glyph(size, 0x2026, x + drawn, baseline, &surface);
}

template<class Display>
bool workbench_cover_draw(Display& display, const CoverElement& e,
                          const ReaderWorkbenchSnapshot* snapshot, void* (*allocate)(size_t)) {
    static const char* const labels[] = {"待办", "推荐", "打卡", "节点流"};
    const auto kind = e.workbench_kind;
    const auto* list = snapshot && (snapshot->available & (1U << kind)) ? &snapshot->lists[kind] : nullptr;
    const int size = e.font_size;
    const int row_height = reader_workbench_row_height(kind, size);
    const int padding = size / 4;
    const int left = e.x + padding, content_width = e.width - 2 * padding;
    const int first = e.y + size * 2 + padding;
    const CoverBounds bounds{e.x, e.y, e.x + e.width,
                             e.y + reader_workbench_height(kind, size, e.workbench_rows)};
    utf8font_prepare_cover_bitmap(size);
    return cover_draw_mask(display, e, bounds, [&](CoverMask& mask) {
        workbench_cover_text(mask, left, e.y + size, content_width, size, labels[kind]);
        if (!list || !list->count) {
            workbench_cover_text(mask, left, first, content_width, size,
                                 list ? "暂无条目" : "暂无数据");
            return true;
        }
        const bool progress = reader_workbench_has_progress(kind);
        for (int i = 0; i < e.workbench_rows && i < list->count; ++i) {
            const auto& row = list->rows[i];
            const int baseline = first + i * row_height;
            const int percent_width = progress ? size * 3 : 0;
            workbench_cover_text(mask, left, baseline, content_width - percent_width, size, row.title);
            if (!progress) continue;
            char percent[8] = "—";
            if (row.progress >= 0) snprintf(percent, sizeof(percent), "%d%%", row.progress);
            workbench_cover_text(mask, left + content_width - percent_width, baseline,
                                 percent_width, size, percent, true);
            const int bar_y = baseline + size / 5;
            const int bar_height = std::max(2, size / 6);
            mask.fillRect(left, bar_y, content_width, bar_height, 11);
            if (row.progress > 0)
                mask.fillRect(left, bar_y, content_width * row.progress / 100, bar_height, 0);
        }
        return true;
    }, allocate);
}
