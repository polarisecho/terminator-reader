#include <string>
#include <iostream>
#include "utf8font.h"
#include "arduino.h"
#include "sd.h"
#include <stdio.h>
#include <stdlib.h>
#include "esp_heap_caps.h"

static uint8_t* g_font_index = nullptr;
static size_t g_font_index_size = 0;
static FILE* g_font_data = nullptr;
static void (*g_set_pixel)(int px, int py, uint8_t color) = nullptr;
static char g_font_path[128] = {0};

// 从 SD 读取 .fdx 索引到 PSRAM，后续所有查表都只用内存
static bool load_font_index_internal(const char* idx_path) {
    FILE* f = fopen(idx_path, "rb");
    if (!f) {
        Serial.printf("无法打开索引文件: %s\n", idx_path);
        return false;
    }

    fseek(f, 0, SEEK_END);     // 文件指针移到末尾
    size_t file_size = ftell(f); // 取当前位置 = 文件大小
    fseek(f, 0, SEEK_SET);     // 再回到文件开头，准备读取

    uint8_t* buffer = (uint8_t*)ps_malloc(file_size);
    if (!buffer) {
        Serial.println("PSRAM 分配失败！");
        fclose(f);
        return false;
    }

    size_t bytes_read = fread(buffer, 1, file_size, f);
    fclose(f);

    if (bytes_read != file_size) {
        Serial.println("索引文件读取不完整！");
        free(buffer);
        return false;
    }

    g_font_index = buffer;
    g_font_index_size = file_size;
    Serial.printf("字库索引已加载到 PSRAM，大小: %d 字节\n", file_size);
    return true;
}

// 初始化字库：加载索引(.fdx)到 PSRAM，并打开字形数据文件(.fnt)
bool utf8font_init(const char* idx_path, const char* fnt_path) {
    utf8font_deinit();
    if (!load_font_index_internal(idx_path)) {
        return false;
    }
    strncpy(g_font_path, fnt_path, sizeof(g_font_path) - 1);
    g_font_path[sizeof(g_font_path) - 1] = 0;
    g_font_data = fopen(g_font_path, "rb");
    if (!g_font_data) {
        Serial.printf("无法打开字形数据文件: %s\n", fnt_path);
        utf8font_deinit();
        return false;
    }
    const FontIndexHeader* hdr = utf8font_header();
    if (!hdr || hdr->version != 0x0100) {
        Serial.println("字库索引版本不匹配");
        utf8font_deinit();
        return false;
    }
    return true;
}

// 释放字库资源
void utf8font_deinit() {
    if (g_font_data) {
        fclose(g_font_data);
        g_font_data = nullptr;
    }
    if (g_font_index) {
        free(g_font_index);
        g_font_index = nullptr;
        g_font_index_size = 0;
    }
    g_font_path[0] = 0;
}


// 工具函数：根据 UTF-8 首字节，计算这个字符的总字节数
uint8_t utf8_char_length(uint8_t first_byte) {
    if (first_byte < 0x80) return 1;                // ASCII
    if (first_byte >= 0xC2 && first_byte <= 0xDF) return 2; // 2字节，排除 0xC0、0xC1
    if (first_byte >= 0xE0 && first_byte <= 0xEF) return 3; // 3字节
    if (first_byte >= 0xF0 && first_byte <= 0xF4) return 4; // 4字节，上限 0xF4
    return 0; // 非法首字节
}

/**
 * 将 UTF-8 多字节序列解码为 Unicode 码点。
 * @param s     指向 UTF-8 字符的第一个字节
 * @param len   该字符占用的字节数（可由 UTF-8 首字节计算得出）
 * @return      解码出的 Unicode 码点；如果序列无效，返回 0xFFFD（替换字符）
 */
uint16_t decode_utf8_to_codepoint(const char* s, uint8_t len) {
    const uint8_t* p = (const uint8_t*)s;
    uint32_t cp = 0;

    if (len == 1) {
        // ASCII
        return p[0];
    }

    // 检查首字节的合法前缀
    if ((len == 2 && (*p & 0xE0) != 0xC0) ||
        (len == 3 && (*p & 0xF0) != 0xE0) ||
        (len == 4 && (*p & 0xF8) != 0xF0)) {
        return 0xFFFD; // 无效首字节
    }

    // 提取首字节中的有效数据位
    if (len == 2) cp = *p & 0x1F;
    else if (len == 3) cp = *p & 0x0F;
    else if (len == 4) cp = *p & 0x07;

    // 依次提取后续字节的低 6 位
    for (uint8_t i = 1; i < len; ++i) {
        if ((p[i] & 0xC0) != 0x80) {
            return 0xFFFD; // 无效后续字节
        }
        cp = (cp << 6) | (p[i] & 0x3F);
    }

    // 检查码点是否超出 UTF-8 允许的范围（非必要，但可增加健壮性）
    if (cp > 0x10FFFF) return 0xFFFD;

    // 根据你的需求返回 uint16_t（码点超出 0xFFFF 时会被截断，请注意）
    return (uint16_t)cp;
}

// 获取索引头
const FontIndexHeader* utf8font_header() {
    if (!g_font_index || g_font_index_size < sizeof(FontIndexHeader)) {
        return nullptr;
    }
    return (const FontIndexHeader*)g_font_index;
}

// 在索引中查找指定码点的 GlyphInfo
const GlyphInfo* utf8font_find_glyph(uint16_t cp) {
    const FontIndexHeader* hdr = utf8font_header();
    if (!hdr) return nullptr;

    const size_t header_size = sizeof(FontIndexHeader);
    const size_t range_size = sizeof(RangeEntry);
    const size_t glyph_size = sizeof(GlyphInfo);
    if (g_font_index_size < header_size + hdr->range_count * range_size) {
        return nullptr;
    }

    const RangeEntry* ranges = (const RangeEntry*)(g_font_index + header_size);
    for (uint16_t i = 0; i < hdr->range_count; i++) {
        uint32_t start = ranges[i].start_codepoint;
        uint32_t count = ranges[i].count;
        if (cp >= start && cp < start + count) {
            uint32_t idx = cp - start;
            uint32_t offset = ranges[i].info_offset + idx * glyph_size;
            if (offset + glyph_size > g_font_index_size) {
                return nullptr;
            }
            return (const GlyphInfo*)(g_font_index + offset);
        }
    }
    return nullptr;
}

// 获取字形的 advance_width，用于排版
uint8_t get_glyph_adv_width(uint16_t cp) {
    const GlyphInfo* gi = utf8font_find_glyph(cp);
    if (!gi) return 0;
    return gi->advance_width;
}

// 从 .fnt 读取某个字形的 4bpp 位图数据
bool utf8font_read_glyph(uint16_t cp, uint8_t* out_buf, size_t buf_len, GlyphInfo* out_info) {
    const GlyphInfo* gi = utf8font_find_glyph(cp);
    if (!gi || gi->data_size == 0 || !g_font_data) return false;
    if (buf_len < gi->data_size) return false;

    if (out_info) {
        *out_info = *gi;
    }
    if (fseek(g_font_data, gi->data_offset, SEEK_SET) != 0) return false;
    size_t n = fread(out_buf, 1, gi->data_size, g_font_data);
    return n == gi->data_size;
}

// 设置像素回调，用于简化绘制入口
void utf8font_set_pixel_callback(void (*set_pixel)(int px, int py, uint8_t color)) {
    g_set_pixel = set_pixel;
}

// 通过回调绘制单个字形（4bpp 灰度值 0..15）
uint8_t utf8font_draw_glyph(uint16_t cp, int x, int y, void (*set_pixel)(int px, int py, uint8_t color)) {
    if (!set_pixel) return 0;
    const FontIndexHeader* hdr = utf8font_header();
    const GlyphInfo* gi = utf8font_find_glyph(cp);
    if (!hdr || !gi || gi->data_size == 0) return 0;

    uint8_t* buf = (uint8_t*)ps_malloc(gi->data_size);
    if (!buf) return 0;
    if (!utf8font_read_glyph(cp, buf, gi->data_size, nullptr)) {
        free(buf);
        return 0;
    }

    int w = gi->glyph_width;
    int h = hdr->glyph_height;
    int bytes_per_row = (w + 1) / 2;
    for (int row = 0; row < h; row++) {
        const uint8_t* p = buf + row * bytes_per_row;
        for (int col = 0; col < w; col++) {
            uint8_t v = p[col >> 1];
            uint8_t pix = (col & 1) ? (v & 0x0F) : (v >> 4);
            set_pixel(x + col + gi->glyph_offset_width,
                      y + row + gi->glyph_offset_height,
                      pix);
        }
    }

    free(buf);
    return gi->advance_width;
}

// 使用已注册的回调绘制单字
uint8_t utf8font_draw_glyph_at(uint16_t cp, int x, int y) {
    return utf8font_draw_glyph(cp, x, y, g_set_pixel);
}

// 将字形直接写入 4bpp 帧缓冲（2 像素/字节，高 nibble 为左像素）
uint8_t utf8font_draw_glyph_4bpp(uint16_t cp, int x, int y,
                                 uint8_t* buf, int buf_w, int buf_h) {
    if (!buf || buf_w <= 0 || buf_h <= 0) return 0;
    const FontIndexHeader* hdr = utf8font_header();
    const GlyphInfo* gi = utf8font_find_glyph(cp);
    if (!hdr || !gi || gi->data_size == 0) return 0;

    uint8_t* glyph_buf = (uint8_t*)ps_malloc(gi->data_size);
    if (!glyph_buf) return 0;
    if (!utf8font_read_glyph(cp, glyph_buf, gi->data_size, nullptr)) {
        free(glyph_buf);
        return 0;
    }

    int w = gi->glyph_width;
    int h = hdr->glyph_height;
    int src_pitch = (w + 1) / 2;
    int dst_pitch = (buf_w + 1) / 2;

    for (int row = 0; row < h; row++) {
        int py = y + row + gi->glyph_offset_height;
        if (py < 0 || py >= buf_h) continue;
        const uint8_t* s = glyph_buf + row * src_pitch;
        for (int col = 0; col < w; col++) {
            int px = x + col + gi->glyph_offset_width;
            if (px < 0 || px >= buf_w) continue;
            uint8_t v = s[col >> 1];
            uint8_t pix = (col & 1) ? (v & 0x0F) : (v >> 4);

            int di = (py * dst_pitch) + (px >> 1);
            uint8_t d = buf[di];
            if (px & 1) {
                d = (d & 0xF0) | (pix & 0x0F);
            } else {
                d = (d & 0x0F) | (pix << 4);
            }
            buf[di] = d;
        }
    }

    free(glyph_buf);
    return gi->advance_width;
}

void utf8font_drawSentance_4bpp(const char* str, int x, int y, int max_width, int line_height,
                                uint8_t* buf, int buf_w, int buf_h) {
    const char* p = str;
    int cur_x = x;
    int cur_y = y;
    while (*p) {
        if (*p == '\n') {
            cur_x = x;
            cur_y += line_height;
            p++;
            continue;
        }
        uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) {
            p++; // 跳过无效字节
            continue;
        }
        uint16_t cp = decode_utf8_to_codepoint(p, len);
        int adv = utf8font_draw_glyph_4bpp(cp, cur_x, cur_y, buf, buf_w, buf_h);
        if (adv > 0) {
            // 自动换行
            if (cur_x + adv > max_width && cur_x > x) {
                cur_x = x;
                cur_y += line_height;
                // 重绘当前字符在新位置
                adv = utf8font_draw_glyph_4bpp(cp, cur_x, cur_y, buf, buf_w, buf_h);
            }
            cur_x += adv;
        }
        p += len;
    }
}
