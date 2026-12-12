#include "reader_storage.h"
#include "app_reader_epub.h"

#include "app_reader_txt.h"
#include "app_reader.h"
#include "epub_zip.h"
#include "img.h"
#include "app_image_set.h"
#include "app_settings.h"
#include "loading_ui.h"
#include "FastEPD.h"
#include "utf8font.h"
#include "vectorfont.h"

#include <Arduino.h>
#include <ctype.h>
#include <errno.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

namespace {

constexpr uint32_t EPUB_CACHE_MAGIC = 0x31435045U; // "EPC1"
constexpr uint16_t EPUB_CACHE_VERSION = 23;
constexpr uint32_t EPUB_CHAPTER_MAGIC = 0x31504843U; // "CHP1"
constexpr uint32_t EPUB_TOC_MAGIC = 0x31434f54U; // "TOC1"
constexpr uint32_t EPUB_IMAGE_MAGIC = 0x31474d49U; // "IMG1"
constexpr size_t EPUB_CONTAINER_LIMIT = 128U * 1024U;
constexpr size_t EPUB_OPF_LIMIT = 2U * 1024U * 1024U;
constexpr size_t EPUB_XHTML_LIMIT = 4U * 1024U * 1024U;
// The TXT reader uses a 4096-byte streaming buffer; reserve three bytes for
// the inline-note record header so a complete record always fits at once.
constexpr size_t EPUB_NOTE_TEXT_LIMIT = 4093;
constexpr size_t EPUB_CAPTION_TEXT_LIMIT = 4091;

struct EpubCacheMeta {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint64_t source_size;
    int64_t source_mtime;
    uint32_t note_defs;
    uint32_t note_refs;
    uint32_t note_matches;
    uint32_t alt_font_signature;
};

struct ManifestItem {
    char id[96];
    char href[384];
    char media_type[96];
    char properties[128];
};

struct ChapterFileHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint32_t count;
};

struct TocFileHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint32_t count;
};

struct TocEntry {
    uint32_t text_offset;
    uint16_t depth;
    uint16_t reserved;
    char title[192];
};

struct ImagePageEntry {
    uint32_t text_offset;
    char path[384];
};

struct StyleFileHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint32_t count;
    uint32_t decoration_count;
};

struct TocBuildEntry {
    TocEntry entry;
    char* resource;
    char* fragment;
    uint32_t local_offset;
    bool map_to_next_content;
};

struct TextWriter {
    FILE* file;
    bool have_text;
    bool pending_space;
    bool pending_segment_break;
    uint8_t trailing_newlines;
    uint8_t* buffer;
    size_t buffer_used;
    size_t buffer_capacity;
    bool write_failed;
    uint32_t last_codepoint;
    uint32_t utf8_codepoint;
    uint8_t utf8_remaining;
    char* caption;
    size_t caption_used;
    size_t caption_capacity;
    int caption_depth;
    bool caption_pending_space;
    uint32_t caption_last_codepoint;
};

struct CssRule {
    enum SizeUnit : uint8_t { INHERIT, PX, EM, REM };
    char selector[128];
    int16_t text_indent;
    int16_t margin_left;
    int16_t padding_left;
    uint8_t decoration_line;
    uint8_t decoration_style;
    uint16_t specificity;
    uint16_t order;
    uint16_t properties;
    uint8_t font_mask;
    uint8_t font_flags;
    uint8_t font_inherit;
    uint8_t font_important;
    float size_value;
    uint8_t size_unit, size_important;
    uint8_t script_align, script_important;
    uint32_t stylesheet_hash;
};

struct BlockContext {
    char tag[20];
    char classes[160];
    char id[96];
    int first_indent;
    int left_indent;
};

struct DecorationContext {
    char tag[20];
    uint32_t start_offset;
    uint8_t flags;
    uint8_t font_mask;
    float css_font_px;
    uint16_t vector_px;
    uint8_t size_flags, font_id;
};

struct NoteDef {
    char id[96];
    char* text;
    uint16_t length;
};

struct CrossNoteDef {
    char* key;
    NoteDef note;
    bool fold_page;
    uint32_t hide_offset;
};

// Only used while building a cache. All strings and tables live in PSRAM.
struct NoteLinkCandidate {
    char* key;
    char* target;
    NoteDef body;
    uint32_t block_offset;
    bool reference;
};
NoteLinkCandidate* g_note_links = nullptr;
int g_note_link_count = 0;
int g_note_link_capacity = 0;
uint32_t* g_note_hide_offsets = nullptr;
int g_note_hide_count = 0;

NoteDef* g_notes = nullptr;
int g_note_count = 0;
int g_footnote_depth = 0;
int g_last_note_defs = 0;
int g_last_note_refs = 0;
int g_last_note_matches = 0;
uint32_t g_last_note_scan_ms = 0;
uint32_t g_last_xhtml_stream_ms = 0;
CrossNoteDef* g_cross_notes = nullptr;
int g_cross_note_count = 0;
int g_cross_note_capacity = 0;
char g_current_xhtml_path[512] = {};
TocBuildEntry* g_build_toc = nullptr;
int g_build_toc_count = 0;
int g_build_toc_capacity = 0;

const NoteDef* find_cross_note(const char* href);
const NoteDef* find_cross_note_id(const char* resource_path, const char* id);
bool tag_is_note_target(const char* tag, const char* tag_end);
const char* note_text_after_backlink(const char* begin, const char* end);
bool value_has_token_ci(const char* value, const char* token);
bool numbered_note_label(const char* label);
void writer_caption(TextWriter* writer);
void writer_image(TextWriter* writer, const char* tag,
                  const char* tag_end);

char g_cache_text_path[512] = {};
char g_chapter_path[512] = {};
char g_toc_path[512] = {};
char g_image_path[512] = {};
char g_style_path[512] = {};
char g_cover_path[512] = {};
char g_epub_source_path[512] = {};
char g_build_cover_resource[512] = {};
uint32_t g_build_alt_font_signature = 0;
char g_inline_cache_dir[512] = {};
char g_inline_slot_resource[16][512] = {};
bool g_force_cache_rebuild = false;
char g_storage_id[17] = {};
uint32_t* g_chapter_offsets = nullptr;
int* g_chapter_pages = nullptr;
int g_chapter_count = 0;
TocEntry* g_toc_entries = nullptr;
int* g_toc_pages = nullptr;
int g_toc_count = 0;
ImagePageEntry* g_image_entries = nullptr;
int* g_image_pages = nullptr;
int g_image_count = 0;
ReaderTextStyleSpan* g_style_entries = nullptr;
int g_style_count = 0;
ReaderTextDecorationSpan* g_decoration_entries = nullptr;
int g_decoration_count = 0;

ReaderTextStyleSpan* g_build_styles = nullptr;
int g_build_style_count = 0;
int g_build_style_capacity = 0;
ReaderTextDecorationSpan* g_build_decorations = nullptr;
int g_build_decoration_count = 0;
int g_build_decoration_capacity = 0;
DecorationContext g_decoration_stack[64] = {};
int g_decoration_depth = 0;
uint32_t g_style_output_base = 0;
uint32_t g_size_run_start = 0;
float g_root_css_px = 16.0f, g_body_css_px = 16.0f;
bool g_on_cover = false;
FASTEPD* g_epub_disp = nullptr;
CssRule* g_css_rules = nullptr;
int g_css_rule_count = 0;
int g_css_rule_capacity = 0;
uint32_t g_parsing_stylesheet_hash = 0;
uint32_t g_active_stylesheet_hashes[16] = {};
int g_active_stylesheet_count = 0;
BlockContext* g_block_stack = nullptr;
int g_block_capacity = 0;
int g_block_depth = 0;

void* epub_alloc(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}

constexpr uint32_t EPUB_STYLE_MAGIC = 0x31595453U; // "STY1"

void clear_build_styles() {
    free(g_build_styles);
    g_build_styles = nullptr;
    g_build_style_count = 0;
    g_build_style_capacity = 0;
    free(g_build_decorations);
    g_build_decorations = nullptr;
    g_build_decoration_count = 0;
    g_build_decoration_capacity = 0;
    g_decoration_depth = 0;
}

bool append_decoration_span(uint32_t start, uint32_t end, uint8_t flags,
                            uint8_t font_mask, uint8_t depth) {
    if (end <= start || (!flags && !font_mask)) return true;
    if (g_build_decoration_count == g_build_decoration_capacity) {
        const int next = g_build_decoration_capacity
            ? g_build_decoration_capacity * 2 : 64;
        ReaderTextDecorationSpan* grown = g_build_decorations
            ? (ReaderTextDecorationSpan*)ps_realloc(
                  g_build_decorations,
                  next * sizeof(ReaderTextDecorationSpan))
            : (ReaderTextDecorationSpan*)epub_alloc(
                  next * sizeof(ReaderTextDecorationSpan));
        if (!grown) return false;
        g_build_decorations = grown;
        g_build_decoration_capacity = next;
    }
    ReaderTextDecorationSpan& span =
        g_build_decorations[g_build_decoration_count++];
    span.start_offset = start;
    span.end_offset = end;
    span.flags = flags;
    span.font_mask = font_mask;
    span.depth = depth;
    span.reserved = 0;
    return true;
}

bool append_font_span(uint32_t start, uint32_t end, const DecorationContext& style) {
    if (end <= start || (!style.vector_px && !style.size_flags &&
        style.font_id == UTF8FONT_BODY)) return true;
    if (g_build_style_count) {
        ReaderTextStyleSpan& last = g_build_styles[g_build_style_count - 1];
        if (last.end_offset == start && last.font_id == style.font_id &&
            last.flags == style.size_flags && last.vector_px == style.vector_px) {
            last.end_offset = end;
            return true;
        }
    }
    if (g_build_style_count == g_build_style_capacity) {
        const int next = g_build_style_capacity ? g_build_style_capacity * 2 : 64;
        ReaderTextStyleSpan* grown = g_build_styles
            ? (ReaderTextStyleSpan*)ps_realloc(
                  g_build_styles, next * sizeof(ReaderTextStyleSpan))
            : (ReaderTextStyleSpan*)epub_alloc(
                  next * sizeof(ReaderTextStyleSpan));
        if (!grown) return false;
        g_build_styles = grown;
        g_build_style_capacity = next;
    }
    ReaderTextStyleSpan& span = g_build_styles[g_build_style_count++];
    span.start_offset = start;
    span.end_offset = end;
    span.font_id = style.font_id;
    span.flags = style.size_flags;
    span.vector_px = style.vector_px;
    return true;
}

char* epub_strdup(const char* text) {
    if (!text) return nullptr;
    const size_t size = strlen(text) + 1;
    char* copy = (char*)epub_alloc(size);
    if (copy) memcpy(copy, text, size);
    return copy;
}

bool mkdir_p(const char* path) {
    char temp[512];
    if (!path || strlen(path) >= sizeof(temp)) return false;
    strcpy(temp, path);
    for (char* p = temp + 8; *p; ++p) {
        if (*p != '/') continue;
        *p = 0;
        struct stat st = {};
        if (stat(temp, &st) != 0 && mkdir(temp, 0755) != 0) return false;
        *p = '/';
    }
    struct stat st = {};
    return stat(temp, &st) == 0 || mkdir(temp, 0755) == 0;
}

bool extract_attribute(const char* tag, const char* tag_end,
                       const char* name, char* out, size_t out_size) {
    if (!tag || !tag_end || !name || !out || out_size == 0) return false;
    const size_t name_len = strlen(name);
    for (const char* p = tag; p + name_len <= tag_end; ++p) {
        if (strncasecmp(p, name, name_len) != 0) continue;
        const bool left_ok = p == tag || isspace((unsigned char)p[-1]) ||
                             p[-1] == '<';
        const char* q = p + name_len;
        while (q < tag_end && isspace((unsigned char)*q)) ++q;
        if (!left_ok || q >= tag_end || *q != '=') {
            continue;
        }
        ++q;
        while (q < tag_end && isspace((unsigned char)*q)) ++q;
        if (q >= tag_end || (*q != '"' && *q != '\'')) return false;
        const char quote = *q++;
        const char* value = q;
        while (q < tag_end && *q != quote) ++q;
        if (q >= tag_end) return false;
        size_t len = (size_t)(q - value);
        if (len >= out_size) len = out_size - 1;
        memcpy(out, value, len);
        out[len] = 0;
        return true;
    }
    return false;
}

bool range_contains_ci(const char* begin, const char* end,
                       const char* needle) {
    if (!begin || !end || !needle || begin >= end) return false;
    const size_t n = strlen(needle);
    if (n == 0 || (size_t)(end - begin) < n) return false;
    for (const char* p = begin; p + n <= end; ++p) {
        if (strncasecmp(p, needle, n) == 0) return true;
    }
    return false;
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void decode_path_escapes(const char* input, char* output, size_t output_size) {
    size_t w = 0;
    for (size_t r = 0; input[r] && w + 1 < output_size; ++r) {
        if (input[r] == '%' && input[r + 1] && input[r + 2]) {
            const int hi = hex_value(input[r + 1]);
            const int lo = hex_value(input[r + 2]);
            if (hi >= 0 && lo >= 0) {
                output[w++] = (char)((hi << 4) | lo);
                r += 2;
                continue;
            }
        }
        if (strncmp(input + r, "&amp;", 5) == 0) {
            output[w++] = '&';
            r += 4;
            continue;
        }
        output[w++] = input[r] == '\\' ? '/' : input[r];
    }
    output[w] = 0;
}

bool resolve_resource_path(const char* opf_path, const char* href,
                           char* output, size_t output_size) {
    char combined[768];
    const char* slash = strrchr(opf_path, '/');
    // Fragment/query-only references retain the current document, not its folder.
    const int base_len = !href[0] || href[0] == '#' || href[0] == '?'
        ? (int)strlen(opf_path)
        : (slash ? (int)(slash - opf_path + 1) : 0);
    if (snprintf(combined, sizeof(combined), "%.*s%s", base_len, opf_path,
                 href) >= (int)sizeof(combined)) return false;
    char* fragment = strpbrk(combined, "#?");
    if (fragment) *fragment = 0;

    char decoded[768];
    decode_path_escapes(combined, decoded, sizeof(decoded));
    char* segments[64];
    int count = 0;
    char* save = nullptr;
    for (char* part = strtok_r(decoded, "/", &save); part;
         part = strtok_r(nullptr, "/", &save)) {
        if (strcmp(part, ".") == 0 || !part[0]) continue;
        if (strcmp(part, "..") == 0) {
            if (count > 0) --count;
            continue;
        }
        if (count >= (int)(sizeof(segments) / sizeof(segments[0]))) return false;
        segments[count++] = part;
    }

    size_t used = 0;
    output[0] = 0;
    for (int i = 0; i < count; ++i) {
        const size_t len = strlen(segments[i]);
        if (used + len + (i ? 1 : 0) + 1 > output_size) return false;
        if (i) output[used++] = '/';
        memcpy(output + used, segments[i], len);
        used += len;
        output[used] = 0;
    }
    return used != 0;
}

enum : uint16_t {
    CSS_TEXT_INDENT = 1,
    CSS_MARGIN_LEFT = 2,
    CSS_PADDING_LEFT = 4,
    CSS_DECORATION_LINE = 8,
    CSS_DECORATION_STYLE = 16,
    CSS_IMAGE_INLINE = 32,
    CSS_IMAGE_BLOCK = 64,
    CSS_FONT = 128,
    CSS_SIZE = 256,
    CSS_SCRIPT_ALIGN = 512,
};

void clear_css_rules() {
    free(g_css_rules);
    g_css_rules = nullptr;
    g_css_rule_count = g_css_rule_capacity = 0;
    g_parsing_stylesheet_hash = 0;
    g_active_stylesheet_count = 0;
    free(g_block_stack);
    g_block_stack = nullptr;
    g_block_capacity = 0;
    g_block_depth = 0;
}

uint32_t css_path_hash(const char* path) {
    uint32_t hash = 2166136261U;
    for (const unsigned char* p = (const unsigned char*)path; p && *p; ++p) {
        const unsigned char ch = (unsigned char)tolower(*p);
        hash = (hash ^ ch) * 16777619U;
    }
    return hash ? hash : 1U;
}

bool css_stylesheet_active(uint32_t hash) {
    for (int i = 0; i < g_active_stylesheet_count; ++i)
        if (g_active_stylesheet_hashes[i] == hash) return true;
    return false;
}

int css_length_px(const char* value, bool* ok) {
    if (ok) *ok = false;
    if (!value) return 0;
    while (isspace((unsigned char)*value)) ++value;
    char* end = nullptr;
    const float number = strtof(value, &end);
    if (end == value) return 0;
    while (isspace((unsigned char)*end)) ++end;
    float pixels = number;
    if (strncasecmp(end, "em", 2) == 0 ||
        strncasecmp(end, "rem", 3) == 0)
        pixels = number * 80.0f;
    else if (strncasecmp(end, "pt", 2) == 0)
        pixels = number * 96.0f / 72.0f;
    else if (*end == '%')
        pixels = number * (float)(g_epub_disp
            ? max(1, g_epub_disp->width() - 240) : 1800) / 100.0f;
    else if (*end && strncasecmp(end, "px", 2) != 0)
        return 0;
    if (pixels > 1500.0f) pixels = 1500.0f;
    if (pixels < -1500.0f) pixels = -1500.0f;
    if (ok) *ok = true;
    return (int)(pixels >= 0 ? pixels + 0.5f : pixels - 0.5f);
}

int css_shorthand_left(char* value, bool* ok) {
    char* tokens[4] = {};
    int count = 0;
    char* save = nullptr;
    for (char* token = strtok_r(value, " \t\r\n", &save);
         token && count < 4;
         token = strtok_r(nullptr, " \t\r\n", &save))
        tokens[count++] = token;
    if (!count) { if (ok) *ok = false; return 0; }
    const int left_index = count == 1 ? 0 : (count == 4 ? 3 : 1);
    return css_length_px(tokens[left_index], ok);
}

void parse_css_declarations(const char* begin, const char* end,
                            CssRule* rule) {
    const char* p = begin;
    while (p < end) {
        while (p < end && (isspace((unsigned char)*p) || *p == ';')) ++p;
        const char* colon = p;
        while (colon < end && *colon != ':' && *colon != ';') ++colon;
        if (colon >= end || *colon != ':') { p = colon + (colon < end); continue; }
        const char* value = colon + 1;
        const char* value_end = value;
        while (value_end < end && *value_end != ';') ++value_end;
        char property[40] = {};
        size_t pn = min((size_t)(colon - p), sizeof(property) - 1);
        memcpy(property, p, pn);
        while (pn && isspace((unsigned char)property[pn - 1])) --pn;
        property[pn] = 0;
        for (size_t i = 0; i < pn; ++i)
            property[i] = (char)tolower((unsigned char)property[i]);
        char text[80] = {};
        size_t vn = min((size_t)(value_end - value), sizeof(text) - 1);
        memcpy(text, value, vn);
        text[vn] = 0;
        char* important = strcasestr(text, "!important");
        if (important) *important = 0;
        if (strcmp(property, "font-size") == 0) {
            char* token = text;
            while (isspace((unsigned char)*token)) ++token;
            size_t len = strlen(token);
            while (len && isspace((unsigned char)token[len - 1])) token[--len] = 0;
            char* unit = nullptr;
            float value = strtof(token, &unit);
            uint8_t kind = CssRule::INHERIT;
            bool valid = true;
            if (unit != token && value > 0 && value <= 10000) {
                if (!strcasecmp(unit, "px")) kind = CssRule::PX;
                else if (!strcasecmp(unit, "pt")) { kind = CssRule::PX; value *= 4.0f / 3; }
                else if (!strcasecmp(unit, "em")) kind = CssRule::EM;
                else if (!strcasecmp(unit, "rem")) kind = CssRule::REM;
                else if (!strcmp(unit, "%")) { kind = CssRule::EM; value /= 100; }
                else valid = false;
            } else if (!strcasecmp(token, "small") || !strcasecmp(token, "x-small") ||
                       !strcasecmp(token, "xx-small") || !strcasecmp(token, "smaller")) {
                kind = CssRule::EM;
                value = 0.83f;
            } else if (!strcasecmp(token, "large") || !strcasecmp(token, "larger") ||
                       !strcasecmp(token, "x-large") || !strcasecmp(token, "xx-large")) {
                kind = CssRule::EM;
                value = !strcasecmp(token, "xx-large") ? 2.0f :
                    (!strcasecmp(token, "x-large") ? 1.5f : 1.2f);
            } else if (!strcasecmp(token, "medium") || !strcasecmp(token, "initial")) {
                kind = CssRule::PX;
                value = 16;
            } else {
                valid = !strcasecmp(token, "inherit") || !strcasecmp(token, "unset");
            }
            if (valid && (important || !rule->size_important)) {
                rule->properties |= CSS_SIZE;
                rule->size_unit = kind;
                rule->size_value = value;
                rule->size_important = important != nullptr;
            }
            p = value_end + (value_end < end);
            continue;
        }
        if (strcmp(property, "font-weight") == 0 ||
            strcmp(property, "font-style") == 0) {
            char* token = text;
            while (isspace((unsigned char)*token)) ++token;
            size_t n = strlen(token);
            while (n && isspace((unsigned char)token[n-1])) token[--n] = 0;
            for (char* q = token; *q; ++q) *q = (char)tolower((unsigned char)*q);
            const uint8_t bit = strcmp(property, "font-weight") == 0
                ? READER_DECORATION_BOLD : READER_DECORATION_ITALIC;
            bool valid = true, enabled = false, inherit = false;
            if (!strcmp(token, "inherit") || !strcmp(token, "unset")) inherit = true;
            else if (!strcmp(token, "normal") || !strcmp(token, "initial")) {}
            else if (bit == READER_DECORATION_BOLD) {
                if (!strcmp(token, "bold")) enabled = true;
                else {
                    char* stop = nullptr;
                    const long weight = strtol(token, &stop, 10);
                    valid = stop != token && !*stop && weight >= 1 && weight <= 1000;
                    enabled = weight >= 600;
                }
            } else if (!strcmp(token, "italic") || !strcmp(token, "oblique")) enabled = true;
            else valid = false;
            if (valid && (important || !(rule->font_important & bit))) {
                rule->properties |= CSS_FONT;
                rule->font_mask |= bit;
                rule->font_flags = (rule->font_flags & ~bit) | (enabled ? bit : 0);
                rule->font_inherit = (rule->font_inherit & ~bit) | (inherit ? bit : 0);
                rule->font_important = (rule->font_important & ~bit) | (important ? bit : 0);
            }
            p = value_end + (value_end < end);
            continue;
        }
        const bool decoration_shorthand =
            strcmp(property, "text-decoration") == 0;
        if (decoration_shorthand ||
            strcmp(property, "text-decoration-line") == 0) {
            rule->decoration_line = 0;
            if (strcasestr(text, "underline"))
                rule->decoration_line |= READER_DECORATION_UNDERLINE;
            if (strcasestr(text, "line-through"))
                rule->decoration_line |= READER_DECORATION_STRIKE;
            if (strcasestr(text, "overline"))
                rule->decoration_line |= READER_DECORATION_OVERLINE;
            rule->properties |= CSS_DECORATION_LINE;
            if (decoration_shorthand &&
                (strcasestr(text, "dashed") ||
                 strcasestr(text, "dotted") || strcasestr(text, "solid"))) {
                rule->decoration_style = strcasestr(text, "dotted")
                    ? READER_DECORATION_DOTTED
                    : (strcasestr(text, "dashed")
                           ? READER_DECORATION_DASHED : 0);
                rule->properties |= CSS_DECORATION_STYLE;
            }
            p = value_end + (value_end < end);
            continue;
        }
        if (strcmp(property, "text-decoration-style") == 0) {
            rule->decoration_style = strcasestr(text, "dotted")
                ? READER_DECORATION_DOTTED
                : (strcasestr(text, "dashed")
                       ? READER_DECORATION_DASHED : 0);
            rule->properties |= CSS_DECORATION_STYLE;
            p = value_end + (value_end < end);
            continue;
        }
        if (strcmp(property, "display") == 0) {
            if (strcasestr(text, "inline"))
                rule->properties |= CSS_IMAGE_INLINE;
            else if (strcasestr(text, "block") ||
                     strcasestr(text, "flex") ||
                     strcasestr(text, "grid"))
                rule->properties |= CSS_IMAGE_BLOCK;
            p = value_end + (value_end < end);
            continue;
        }
        if (strcmp(property, "vertical-align") == 0) {
            char* token = text;
            while (isspace((unsigned char)*token)) ++token;
            size_t len = strlen(token);
            while (len && isspace((unsigned char)token[len - 1])) token[--len] = 0;
            // A baseline keyword can be set for every image, including
            // full-width illustrations. Keep font-relative offsets as a hint
            // for glyph images.
            char* unit = nullptr;
            strtof(token, &unit);
            if (unit != token && (!strcasecmp(unit, "em") || !strcasecmp(unit, "rem")))
                rule->properties |= CSS_IMAGE_INLINE;
            if ((important || !rule->script_important) &&
                (!strcasecmp(token, "super") || !strcasecmp(token, "sub") ||
                 !strcasecmp(token, "baseline"))) {
                rule->properties |= CSS_SCRIPT_ALIGN;
                rule->script_align = !strcasecmp(token, "super") ? READER_SIZE_SUPER :
                    (!strcasecmp(token, "sub") ? READER_SIZE_SUB : 0);
                rule->script_important = important != nullptr;
            }
            p = value_end + (value_end < end);
            continue;
        }
        if (strcmp(property, "height") == 0 ||
            strcmp(property, "max-height") == 0) {
            char* unit = nullptr;
            const float amount = strtof(text, &unit);
            while (unit && isspace((unsigned char)*unit)) ++unit;
            if (unit && amount > 0.0f && amount <= 2.0f &&
                (strncasecmp(unit, "em", 2) == 0 ||
                 strncasecmp(unit, "rem", 3) == 0))
                rule->properties |= CSS_IMAGE_INLINE;
        }
        bool ok = false;
        const bool shorthand = strcmp(property, "margin") == 0 ||
                               strcmp(property, "padding") == 0;
        const int px = shorthand ? css_shorthand_left(text, &ok)
                                 : css_length_px(text, &ok);
        if (ok && strcmp(property, "text-indent") == 0) {
            rule->text_indent = (int16_t)px;
            rule->properties |= CSS_TEXT_INDENT;
        } else if (ok && strcmp(property, "margin-left") == 0) {
            rule->margin_left = (int16_t)px;
            rule->properties |= CSS_MARGIN_LEFT;
        } else if (ok && strcmp(property, "padding-left") == 0) {
            rule->padding_left = (int16_t)px;
            rule->properties |= CSS_PADDING_LEFT;
        } else if (ok && strcmp(property, "margin") == 0) {
            rule->margin_left = (int16_t)px;
            rule->properties |= CSS_MARGIN_LEFT;
        } else if (ok && strcmp(property, "padding") == 0) {
            rule->padding_left = (int16_t)px;
            rule->properties |= CSS_PADDING_LEFT;
        }
        p = value_end + (value_end < end);
    }
}

uint16_t css_specificity(const char* selector) {
    uint16_t value = 0;
    bool in_name = false;
    for (const char* p = selector; *p; ++p) {
        if (*p == '#') { value += 100; in_name = false; }
        else if (*p == '.' || *p == '[' || *p == ':') {
            value += 10; in_name = false;
        } else if (isalpha((unsigned char)*p) && !in_name) {
            value += 1; in_name = true;
        } else if (isspace((unsigned char)*p) || *p == '>') in_name = false;
    }
    return value;
}

void add_css_rule(const char* selector_begin, const char* selector_end,
                  const char* declarations, const char* declarations_end) {
    // Drop leading @charset/@import statements that precede the first real
    // selector in a stylesheet.
    const char* after_statement = selector_begin;
    for (const char* p = selector_begin; p < selector_end; ++p)
        if (*p == ';') after_statement = p + 1;
    selector_begin = after_statement;
    while (selector_begin < selector_end &&
           isspace((unsigned char)*selector_begin)) ++selector_begin;
    while (selector_end > selector_begin &&
           isspace((unsigned char)selector_end[-1])) --selector_end;
    if (selector_begin == selector_end) return;
    if (g_css_rule_count == g_css_rule_capacity) {
        const int next = g_css_rule_capacity ? g_css_rule_capacity * 2 : 64;
        CssRule* grown = g_css_rules
            ? (CssRule*)ps_realloc(g_css_rules, next * sizeof(CssRule))
            : (CssRule*)epub_alloc(next * sizeof(CssRule));
        if (!grown) return;
        g_css_rules = grown;
        g_css_rule_capacity = next;
    }
    CssRule rule = {};
    const size_t n = min((size_t)(selector_end - selector_begin),
                         sizeof(rule.selector) - 1);
    memcpy(rule.selector, selector_begin, n);
    rule.selector[n] = 0;
    rule.specificity = css_specificity(rule.selector);
    rule.order = (uint16_t)min(g_css_rule_count, 65535);
    rule.stylesheet_hash = g_parsing_stylesheet_hash;
    parse_css_declarations(declarations, declarations_end, &rule);
    if (rule.properties) g_css_rules[g_css_rule_count++] = rule;
}

void parse_css_text(char* css) {
    if (!css) return;
    // Remove comments in place before finding rule braces.
    for (char* p = strstr(css, "/*"); p;) {
        char* end = strstr(p + 2, "*/");
        if (!end) { *p = 0; break; }
        memset(p, ' ', (size_t)(end + 2 - p));
        p = strstr(end + 2, "/*");
    }
    char* p = css;
    while ((p = strchr(p, '{')) != nullptr) {
        char* close = strchr(p + 1, '}');
        if (!close) break;
        char* selector = p;
        while (selector > css && selector[-1] != '}') --selector;
        for (char* part = selector; part < p;) {
            char* comma = part;
            while (comma < p && *comma != ',') ++comma;
            add_css_rule(part, comma, p + 1, close);
            part = comma < p ? comma + 1 : p;
        }
        p = close + 1;
    }
}

bool class_has(const char* classes, const char* wanted, size_t length) {
    for (const char* p = classes; p && *p;) {
        while (isspace((unsigned char)*p)) ++p;
        const char* end = p;
        while (*end && !isspace((unsigned char)*end)) ++end;
        if ((size_t)(end - p) == length &&
            strncasecmp(p, wanted, length) == 0) return true;
        p = end;
    }
    return false;
}

bool simple_selector_matches(const char* selector, const char* end,
                              const char* tag, const char* classes,
                              const char* id) {
    // Attribute and pseudo selectors require context beyond these element
    // fields. Stripping ::first-letter would apply its style to the whole block.
    const size_t selector_length = (size_t)(end - selector);
    if (memchr(selector, '[', selector_length) || memchr(selector, ':', selector_length))
        return false;
    const char* p = selector;
    if (p < end && *p != '.' && *p != '#' && *p != '*') {
        const char* name_end = p;
        while (name_end < end && *name_end != '.' && *name_end != '#') ++name_end;
        if (strlen(tag) != (size_t)(name_end - p) ||
            strncasecmp(tag, p, name_end - p) != 0) return false;
        p = name_end;
    } else if (p < end && *p == '*') ++p;
    while (p < end) {
        const char kind = *p++;
        const char* value = p;
        while (p < end && *p != '.' && *p != '#') ++p;
        const size_t n = p - value;
        if (kind == '.' && !class_has(classes, value, n)) return false;
        if (kind == '#' &&
            (strlen(id) != n || strncasecmp(id, value, n) != 0)) return false;
    }
    return true;
}

bool css_selector_matches(const char* selector, const char* tag,
                          const char* classes, const char* id) {
    char copy[128];
    strncpy(copy, selector, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = 0;
    for (char* p = copy; *p; ++p) if (*p == '>') *p = ' ';
    char* tokens[12];
    int count = 0;
    char* save = nullptr;
    for (char* token = strtok_r(copy, " \t\r\n", &save); token && count < 12;
         token = strtok_r(nullptr, " \t\r\n", &save))
        tokens[count++] = token;
    if (!count || !simple_selector_matches(tokens[count - 1],
                                            tokens[count - 1] + strlen(tokens[count - 1]),
                                            tag, classes, id)) return false;
    int ancestor = g_block_depth - 1;
    for (int token = count - 2; token >= 0; --token) {
        bool found = false;
        while (ancestor >= 0) {
            const BlockContext& block = g_block_stack[ancestor--];
            if (simple_selector_matches(tokens[token],
                                        tokens[token] + strlen(tokens[token]),
                                        block.tag, block.classes, block.id)) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

bool parse_container_path(const char* xml, char* output, size_t output_size) {
    char encoded[512];
    // Some generators use <ocf:rootfile> instead of an unprefixed rootfile.
    // full-path is the normative value we need, so accept it anywhere in the
    // small container document rather than depending on a tag prefix.
    const char* end = xml + strlen(xml);
    if (!extract_attribute(xml, end, "full-path", encoded, sizeof(encoded)))
        return false;
    decode_path_escapes(encoded, output, output_size);
    while (output[0] == '/') memmove(output, output + 1, strlen(output));
    return output[0] != 0;
}

ManifestItem* parse_manifest(const char* opf, int* out_count) {
    int capacity = 64;
    int count = 0;
    ManifestItem* items = (ManifestItem*)epub_alloc(
        sizeof(ManifestItem) * capacity);
    if (!items) return nullptr;

    const char* p = opf;
    while ((p = strstr(p, "<item")) != nullptr) {
        const char after = p[5];
        if (!(isspace((unsigned char)after) || after == '>')) {
            p += 5;
            continue; // itemref
        }
        const char* end = strchr(p, '>');
        if (!end) break;
        ManifestItem item = {};
        if (extract_attribute(p, end, "id", item.id, sizeof(item.id)) &&
            extract_attribute(p, end, "href", item.href, sizeof(item.href))) {
            extract_attribute(p, end, "media-type", item.media_type,
                              sizeof(item.media_type));
            extract_attribute(p, end, "properties", item.properties,
                              sizeof(item.properties));
            if (count == capacity) {
                const int new_capacity = capacity * 2;
                ManifestItem* grown = (ManifestItem*)ps_realloc(
                    items, sizeof(ManifestItem) * new_capacity);
                if (!grown) {
                    free(items);
                    return nullptr;
                }
                items = grown;
                capacity = new_capacity;
            }
            items[count++] = item;
        }
        p = end + 1;
    }
    *out_count = count;
    return items;
}

const ManifestItem* find_manifest_item(const ManifestItem* items, int count,
                                       const char* id) {
    for (int i = 0; i < count; ++i) {
        if (strcmp(items[i].id, id) == 0) return &items[i];
    }
    return nullptr;
}

void collect_stylesheets(EpubZipArchive& zip, const char* opf_path,
                         const ManifestItem* items, int count) {
    clear_css_rules();
    g_block_capacity = 32;
    g_block_stack = (BlockContext*)epub_alloc(
        g_block_capacity * sizeof(BlockContext));
    if (!g_block_stack) g_block_capacity = 0;
    for (int i = 0; i < count; ++i) {
        const bool css = strcasestr(items[i].media_type, "text/css") != nullptr ||
                         strcasestr(items[i].href, ".css") != nullptr;
        if (!css) continue;
        char path[512] = {};
        char* text = nullptr;
        size_t size = 0;
        if (resolve_resource_path(opf_path, items[i].href, path,
                                  sizeof(path)) &&
            zip.read_text(path, &text, &size, 1024U * 1024U)) {
            g_parsing_stylesheet_hash = css_path_hash(path);
            parse_css_text(text);
            free(text);
        }
        loading_ui_poll();
    }
    Serial.printf("EPUB: CSS rules=%d\n", g_css_rule_count);
}

void select_xhtml_stylesheets(const char* input_path) {
    g_active_stylesheet_count = 0;
    FILE* file = fopen(input_path, "rb");
    if (!file) return;
    char* head = (char*)epub_alloc(64U * 1024U + 1);
    if (!head) {
        fclose(file);
        return;
    }
    const size_t size = fread(head, 1, 64U * 1024U, file);
    fclose(file);
    head[size] = 0;

    const char* p = head;
    while (g_active_stylesheet_count < 16 &&
           (p = strcasestr(p, "<link")) != nullptr) {
        const char* tag_end = strchr(p, '>');
        if (!tag_end) break;
        char href[384] = {};
        if (extract_attribute(p, tag_end, "href", href, sizeof(href))) {
            char path[512] = {};
            if (resolve_resource_path(g_current_xhtml_path, href, path,
                                      sizeof(path))) {
                const uint32_t hash = css_path_hash(path);
                bool duplicate = false;
                for (int i = 0; i < g_active_stylesheet_count; ++i)
                    if (g_active_stylesheet_hashes[i] == hash) {
                        duplicate = true;
                        break;
                    }
                if (!duplicate)
                    g_active_stylesheet_hashes[g_active_stylesheet_count++] = hash;
            }
        }
        p = tag_end + 1;
    }
    free(head);
}

void free_build_toc_entries(TocBuildEntry* entries, int count) {
    for (int i = 0; i < count; ++i) {
        free(entries[i].resource);
        free(entries[i].fragment);
    }
    free(entries);
}

void clear_build_toc() {
    free_build_toc_entries(g_build_toc, g_build_toc_count);
    g_build_toc = nullptr;
    g_build_toc_count = 0;
    g_build_toc_capacity = 0;
}

size_t append_utf8(char* out, size_t used, size_t capacity, uint32_t cp) {
    if (cp <= 0x7f) {
        if (used + 1 < capacity) out[used++] = (char)cp;
    } else if (cp <= 0x7ff) {
        if (used + 2 < capacity) {
            out[used++] = (char)(0xc0 | (cp >> 6));
            out[used++] = (char)(0x80 | (cp & 0x3f));
        }
    } else if (cp <= 0xffff) {
        if (used + 3 < capacity) {
            out[used++] = (char)(0xe0 | (cp >> 12));
            out[used++] = (char)(0x80 | ((cp >> 6) & 0x3f));
            out[used++] = (char)(0x80 | (cp & 0x3f));
        }
    } else if (cp <= 0x10ffff && used + 4 < capacity) {
        out[used++] = (char)(0xf0 | (cp >> 18));
        out[used++] = (char)(0x80 | ((cp >> 12) & 0x3f));
        out[used++] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[used++] = (char)(0x80 | (cp & 0x3f));
    }
    return used;
}

bool decode_toc_title(const char* begin, const char* end,
                      char* out, size_t out_size) {
    if (!begin || !end || begin >= end || !out || out_size < 2) return false;
    size_t used = 0;
    bool in_tag = false;
    bool pending_space = false;
    for (const char* p = begin; p < end && used + 1 < out_size; ++p) {
        if (*p == '<') { in_tag = true; continue; }
        if (in_tag) { if (*p == '>') in_tag = false; continue; }
        if (*p == '&') {
            const char* semi = (const char*)memchr(p, ';', (size_t)(end - p));
            if (semi && semi - p < 16) {
                char entity[16] = {};
                memcpy(entity, p + 1, (size_t)(semi - p - 1));
                uint32_t cp = 0;
                if (strcmp(entity, "amp") == 0) cp = '&';
                else if (strcmp(entity, "lt") == 0) cp = '<';
                else if (strcmp(entity, "gt") == 0) cp = '>';
                else if (strcmp(entity, "quot") == 0) cp = '"';
                else if (strcmp(entity, "apos") == 0) cp = '\'';
                else if (strcmp(entity, "nbsp") == 0) cp = ' ';
                else if (entity[0] == '#') {
                    const int base = entity[1] == 'x' || entity[1] == 'X' ? 16 : 10;
                    cp = (uint32_t)strtoul(entity + (base == 16 ? 2 : 1), nullptr, base);
                }
                if (cp == ' ') pending_space = used > 0;
                else if (cp) {
                    if (pending_space && used + 1 < out_size) out[used++] = ' ';
                    pending_space = false;
                    used = append_utf8(out, used, out_size, cp);
                }
                p = semi;
                continue;
            }
        }
        if (isspace((unsigned char)*p)) { pending_space = used > 0; continue; }
        if (pending_space && used + 1 < out_size) out[used++] = ' ';
        pending_space = false;
        const uint8_t utf8_len = utf8_char_length((uint8_t)*p);
        if (utf8_len > 1 && p + utf8_len <= end) {
            if (used + utf8_len >= out_size) break;
            memcpy(out + used, p, utf8_len);
            used += utf8_len;
            p += utf8_len - 1;
        } else {
            if (used + 1 >= out_size) break;
            out[used++] = *p;
        }
    }
    while (used > 0 && out[used - 1] == ' ') --used;
    out[used] = 0;
    return used > 0;
}

bool add_toc_entry(const char* base_path, const char* href,
                   const char* title_begin, const char* title_end, int depth) {
    if (!base_path || !href || !href[0] || g_build_toc_count >= 4096) return false;
    char resource[512] = {};
    if (!resolve_resource_path(base_path, href, resource, sizeof(resource)))
        return false;
    char fragment[96] = {};
    const char* hash = strrchr(href, '#');
    if (hash && hash[1]) decode_path_escapes(hash + 1, fragment, sizeof(fragment));
    char title[192] = {};
    if (!decode_toc_title(title_begin, title_end, title, sizeof(title))) return false;

    if (g_build_toc_count == g_build_toc_capacity) {
        const int next = g_build_toc_capacity ? g_build_toc_capacity * 2 : 64;
        TocBuildEntry* grown = (TocBuildEntry*)epub_alloc(
            next * sizeof(TocBuildEntry));
        if (!grown) return false;
        if (g_build_toc) {
            memcpy(grown, g_build_toc,
                   g_build_toc_count * sizeof(TocBuildEntry));
            free(g_build_toc);
        }
        g_build_toc = grown;
        g_build_toc_capacity = next;
    }
    TocBuildEntry& item = g_build_toc[g_build_toc_count++];
    memset(&item, 0, sizeof(item));
    item.resource = epub_strdup(resource);
    item.fragment = epub_strdup(fragment);
    if (!item.resource || !item.fragment) {
        free(item.resource);
        free(item.fragment);
        memset(&item, 0, sizeof(item));
        --g_build_toc_count;
        return false;
    }
    strncpy(item.entry.title, title, sizeof(item.entry.title) - 1);
    item.entry.depth = (uint16_t)(depth < 0 ? 0 : (depth > 15 ? 15 : depth));
    item.entry.text_offset = UINT32_MAX;
    item.local_offset = UINT32_MAX;
    return true;
}

bool parse_epub3_nav(EpubZipArchive& zip, const char* opf_path,
                     const ManifestItem* manifest, int manifest_count) {
    const ManifestItem* nav_item = nullptr;
    for (int i = 0; i < manifest_count; ++i) {
        if (value_has_token_ci(manifest[i].properties, "nav")) {
            nav_item = &manifest[i]; break;
        }
    }
    if (!nav_item) return false;
    char nav_path[512] = {};
    if (!resolve_resource_path(opf_path, nav_item->href, nav_path, sizeof(nav_path)))
        return false;
    char* html = nullptr;
    size_t size = 0;
    if (!zip.read_text(nav_path, &html, &size, EPUB_XHTML_LIMIT)) return false;
    const char* nav = html;
    const char* nav_end = nullptr;
    while ((nav = strcasestr(nav, "<nav")) != nullptr) {
        const char* tag_end = strchr(nav, '>');
        if (!tag_end) break;
        if (range_contains_ci(nav, tag_end, "toc")) {
            nav_end = strcasestr(tag_end + 1, "</nav");
            break;
        }
        nav = tag_end + 1;
    }
    if (!nav_end) { free(html); return false; }
    int ol_depth = 0;
    const char* p = strchr(nav, '>');
    while (p && p < nav_end && (p = strchr(p, '<')) != nullptr && p < nav_end) {
        const char* tag_end = strchr(p, '>');
        if (!tag_end || tag_end > nav_end) break;
        if (strncasecmp(p, "<ol", 3) == 0) ++ol_depth;
        else if (strncasecmp(p, "</ol", 4) == 0 && ol_depth > 0) --ol_depth;
        else if (strncasecmp(p, "<a", 2) == 0 &&
                 (isspace((unsigned char)p[2]) || p[2] == '>')) {
            char href[512] = {};
            const char* close = strcasestr(tag_end + 1, "</a");
            if (close && close < nav_end &&
                extract_attribute(p, tag_end, "href", href, sizeof(href)))
                add_toc_entry(nav_path, href, tag_end + 1, close,
                              ol_depth > 0 ? ol_depth - 1 : 0);
            if (close) { p = close + 4; continue; }
        }
        p = tag_end + 1;
    }
    free(html);
    return g_build_toc_count > 0;
}

bool parse_epub2_ncx(EpubZipArchive& zip, const char* opf_path, const char* opf,
                     const ManifestItem* manifest, int manifest_count) {
    const ManifestItem* ncx_item = nullptr;
    char toc_id[96] = {};
    const char* spine = strcasestr(opf, "<spine");
    if (spine) {
        const char* end = strchr(spine, '>');
        if (end) extract_attribute(spine, end, "toc", toc_id, sizeof(toc_id));
    }
    if (toc_id[0]) ncx_item = find_manifest_item(manifest, manifest_count, toc_id);
    if (!ncx_item) {
        for (int i = 0; i < manifest_count; ++i)
            if (strcasestr(manifest[i].media_type, "ncx")) {
                ncx_item = &manifest[i]; break;
            }
    }
    if (!ncx_item) return false;
    char ncx_path[512] = {};
    if (!resolve_resource_path(opf_path, ncx_item->href, ncx_path, sizeof(ncx_path)))
        return false;
    char* xml = nullptr;
    size_t size = 0;
    if (!zip.read_text(ncx_path, &xml, &size, EPUB_XHTML_LIMIT)) return false;
    int depth = 0;
    const char* p = xml;
    while ((p = strchr(p, '<')) != nullptr) {
        const char* tag_end = strchr(p, '>');
        if (!tag_end) break;
        if (strncasecmp(p, "</navPoint", 10) == 0) {
            if (depth > 0) --depth;
        } else if (strncasecmp(p, "<navPoint", 9) == 0) {
            const char* next_point = strcasestr(tag_end + 1, "<navPoint");
            const char* close_point = strcasestr(tag_end + 1, "</navPoint");
            const char* limit = close_point;
            if (next_point && (!limit || next_point < limit)) limit = next_point;
            const char* label = strcasestr(tag_end + 1, "<text");
            const char* content = strcasestr(tag_end + 1, "<content");
            if (label && content && limit && label < limit && content < limit) {
                const char* label_end = strchr(label, '>');
                const char* label_close = label_end ? strcasestr(label_end + 1, "</text") : nullptr;
                const char* content_end = strchr(content, '>');
                char src[512] = {};
                if (label_end && label_close && label_close < limit && content_end &&
                    content_end < limit &&
                    extract_attribute(content, content_end, "src", src, sizeof(src)))
                    add_toc_entry(ncx_path, src, label_end + 1, label_close, depth);
            }
            ++depth;
        }
        p = tag_end + 1;
    }
    free(xml);
    return g_build_toc_count > 0;
}

bool has_visible_toc_marker(const char* html) {
    const char* nav = html;
    while (nav && (nav = strcasestr(nav, "<nav")) != nullptr) {
        const char* tag_end = strchr(nav, '>');
        if (!tag_end) break;
        char type[96] = {};
        char role[96] = {};
        char id[96] = {};
        const bool toc =
            (extract_attribute(nav, tag_end, "epub:type", type,
                               sizeof(type)) && value_has_token_ci(type, "toc")) ||
            (extract_attribute(nav, tag_end, "role", role, sizeof(role)) &&
             value_has_token_ci(role, "doc-toc")) ||
            (extract_attribute(nav, tag_end, "id", id, sizeof(id)) &&
             strcasecmp(id, "toc") == 0);
        if (toc) return true;
        nav = tag_end + 1;
    }
    return false;
}

bool spine_has_resource(const char* opf, const char* opf_path,
                        const ManifestItem* manifest, int manifest_count,
                        const char* resource) {
    const char* spine = strcasestr(opf, "<spine");
    const char* spine_end = spine ? strcasestr(spine, "</spine") : nullptr;
    if (!spine || !spine_end) return false;
    const char* p = spine;
    while ((p = strcasestr(p, "<itemref")) != nullptr && p < spine_end) {
        const char* tag_end = strchr(p, '>');
        if (!tag_end || tag_end > spine_end) break;
        char idref[96] = {};
        if (!extract_attribute(p, tag_end, "idref", idref, sizeof(idref))) {
            p = tag_end + 1;
            continue;
        }
        const ManifestItem* item = find_manifest_item(manifest, manifest_count,
                                                       idref);
        if (!item) {
            p = tag_end + 1;
            continue;
        }
        char path[512] = {};
        if (resolve_resource_path(opf_path, item->href, path,
                                  sizeof(path)) &&
            strcmp(path, resource) == 0)
            return true;
        p = tag_end + 1;
    }
    return false;
}

int parse_visible_toc_links(const char* html, const char* document_path,
                            const char* opf, const char* opf_path,
                            const ManifestItem* manifest, int manifest_count) {
    const int before = g_build_toc_count;
    const char* p = html;
    while ((p = strcasestr(p, "<a")) != nullptr) {
        if (!isspace((unsigned char)p[2]) && p[2] != '>') {
            p += 2;
            continue;
        }
        const char* tag_end = strchr(p, '>');
        if (!tag_end) break;
        const char* close = strcasestr(tag_end + 1, "</a");
        if (!close) break;
        char href[512] = {};
        char resource[512] = {};
        if (extract_attribute(p, tag_end, "href", href, sizeof(href)) &&
            resolve_resource_path(document_path, href, resource,
                                  sizeof(resource)) &&
            spine_has_resource(opf, opf_path, manifest, manifest_count,
                               resource))
            add_toc_entry(document_path, href, tag_end + 1, close, 0);
        p = close + 4;
    }
    return g_build_toc_count - before;
}

bool replace_degenerate_toc_with_visible(EpubZipArchive& zip,
                                         const char* opf_path,
                                         const char* opf,
                                         const ManifestItem* manifest,
                                         int manifest_count) {
    if (g_build_toc_count > 1) return false;

    TocBuildEntry* saved_entries = g_build_toc;
    const int saved_count = g_build_toc_count;
    const int saved_capacity = g_build_toc_capacity;
    g_build_toc = nullptr;
    g_build_toc_count = 0;
    g_build_toc_capacity = 0;
    const int minimum = saved_count + 1 > 2 ? saved_count + 1 : 3;

    for (int i = 0; i < manifest_count; ++i) {
        const bool xhtml = strstr(manifest[i].media_type, "html") != nullptr ||
                           strstr(manifest[i].href, ".htm") != nullptr ||
                           strstr(manifest[i].href, ".xhtml") != nullptr;
        if (!xhtml) continue;
        char path[512] = {};
        if (!resolve_resource_path(opf_path, manifest[i].href, path,
                                   sizeof(path)))
            continue;
        char* html = nullptr;
        size_t size = 0;
        if (!zip.read_text(path, &html, &size, EPUB_XHTML_LIMIT)) continue;
        const bool marked = has_visible_toc_marker(html);
        if (marked) {
            clear_build_toc();
            const int links = parse_visible_toc_links(
                html, path, opf, opf_path, manifest, manifest_count);
            if (links >= minimum) {
                free(html);
                free_build_toc_entries(saved_entries, saved_count);
                Serial.printf("EPUB: visible TOC fallback %s entries=%d\n",
                              path, links);
                return true;
            }
        }
        free(html);
    }

    clear_build_toc();
    g_build_toc = saved_entries;
    g_build_toc_count = saved_count;
    g_build_toc_capacity = saved_capacity;
    return false;
}

void collect_toc(EpubZipArchive& zip, const char* opf_path, const char* opf,
                 const ManifestItem* manifest, int manifest_count) {
    clear_build_toc();
    const bool nav = parse_epub3_nav(zip, opf_path, manifest, manifest_count);
    if (!nav) parse_epub2_ncx(zip, opf_path, opf, manifest, manifest_count);
    const bool visible = replace_degenerate_toc_with_visible(
        zip, opf_path, opf, manifest, manifest_count);
    Serial.printf("EPUB: TOC source=%s entries=%d\n",
                  visible ? "visible XHTML" :
                  (nav ? "nav.xhtml" :
                   (g_build_toc_count ? "toc.ncx" : "none")),
                  g_build_toc_count);
}

bool writer_flush(TextWriter* writer) {
    if (!writer || writer->write_failed) return false;
    if (writer->buffer_used == 0) return true;
    if (fwrite(writer->buffer, 1, writer->buffer_used, writer->file) !=
        writer->buffer_used) {
        writer->write_failed = true;
        return false;
    }
    writer->buffer_used = 0;
    return true;
}

void writer_raw_bytes(TextWriter* writer, const char* bytes, size_t size) {
    if (!writer || !bytes || !size || writer->write_failed) return;
    if (!writer->buffer || writer->buffer_capacity == 0) {
        if (fwrite(bytes, 1, size, writer->file) != size)
            writer->write_failed = true;
        return;
    }
    while (size) {
        if (writer->buffer_used == writer->buffer_capacity &&
            !writer_flush(writer)) return;
        const size_t available = writer->buffer_capacity - writer->buffer_used;
        const size_t chunk = size < available ? size : available;
        memcpy(writer->buffer + writer->buffer_used, bytes, chunk);
        writer->buffer_used += chunk;
        bytes += chunk;
        size -= chunk;
    }
}

void writer_layout(TextWriter* writer, int first_indent, int left_indent) {
    first_indent = max(-1500, min(1500, first_indent));
    left_indent = max(0, min(1500, left_indent));
    const int16_t first = (int16_t)first_indent;
    const int16_t left = (int16_t)left_indent;
    const uint8_t record[7] = {
        0x1c, 'I', 'N',
        (uint8_t)(first & 0xff), (uint8_t)((uint16_t)first >> 8),
        (uint8_t)(left & 0xff), (uint8_t)((uint16_t)left >> 8)};
    writer->pending_space = false;
    writer->pending_segment_break = false;
    writer_raw_bytes(writer, (const char*)record, sizeof(record));
}

BlockContext compute_block_context(const char* tag, const char* classes,
                                   const char* id, const char* inline_style) {
    BlockContext block = {};
    strncpy(block.tag, tag ? tag : "", sizeof(block.tag) - 1);
    strncpy(block.classes, classes ? classes : "", sizeof(block.classes) - 1);
    strncpy(block.id, id ? id : "", sizeof(block.id) - 1);
    const BlockContext* parent = g_block_depth > 0
        ? &g_block_stack[g_block_depth - 1] : nullptr;
    block.first_indent = parent ? parent->first_indent : READER_INDENT;
    block.left_indent = parent ? parent->left_indent : 0;

    int values[3] = {};
    int best_specificity[3] = {-1, -1, -1};
    int best_order[3] = {-1, -1, -1};
    const uint8_t properties[3] = {
        CSS_TEXT_INDENT, CSS_MARGIN_LEFT, CSS_PADDING_LEFT};
    for (int i = 0; i < g_css_rule_count; ++i) {
        const CssRule& rule = g_css_rules[i];
        if (!css_stylesheet_active(rule.stylesheet_hash)) continue;
        if (!css_selector_matches(rule.selector, block.tag, block.classes,
                                  block.id)) continue;
        const int candidates[3] = {
            rule.text_indent, rule.margin_left, rule.padding_left};
        for (int p = 0; p < 3; ++p) {
            if (!(rule.properties & properties[p])) continue;
            if ((int)rule.specificity > best_specificity[p] ||
                ((int)rule.specificity == best_specificity[p] &&
                 (int)rule.order >= best_order[p])) {
                values[p] = candidates[p];
                best_specificity[p] = rule.specificity;
                best_order[p] = rule.order;
            }
        }
    }
    bool inline_has_text_indent = false;
    if (inline_style && inline_style[0]) {
        CssRule inline_rule = {};
        parse_css_declarations(inline_style,
                               inline_style + strlen(inline_style),
                               &inline_rule);
        if (inline_rule.properties & CSS_TEXT_INDENT) {
            inline_has_text_indent = true;
            values[0] = inline_rule.text_indent;
            best_specificity[0] = 1000;
        }
        if (inline_rule.properties & CSS_MARGIN_LEFT) {
            values[1] = inline_rule.margin_left;
            best_specificity[1] = 1000;
        }
        if (inline_rule.properties & CSS_PADDING_LEFT) {
            values[2] = inline_rule.padding_left;
            best_specificity[2] = 1000;
        }
    }
    if (best_specificity[0] >= 0) block.first_indent = values[0];
    else if ((tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6') ||
             strcmp(tag, "pre") == 0)
        block.first_indent = 0;
    // Preserve the useful intent of common *[style="text-align: center"]
    // stylesheet rules without allowing their unsupported attribute selector
    // to match unrelated elements.
    if (inline_style && strcasestr(inline_style, "text-align") &&
        strcasestr(inline_style, "center") &&
        !inline_has_text_indent)
        block.first_indent = 0;
    block.left_indent = max(0, block.left_indent +
                                (best_specificity[1] >= 0 ? values[1] : 0) +
                                (best_specificity[2] >= 0 ? values[2] : 0));
    return block;
}

void writer_newline(TextWriter* writer) {
    if (writer->caption_depth > 0) {
        writer->caption_pending_space = writer->caption_used > 0;
        return;
    }
    writer->pending_space = false;
    writer->pending_segment_break = false;
    if (!writer->have_text || writer->trailing_newlines >= 1) return;
    writer_raw_bytes(writer, "\n", 1);
    ++writer->trailing_newlines;
}

bool cjk_text_codepoint(uint32_t cp) {
    return (cp >= 0x2e80 && cp <= 0x30ff) ||
           (cp >= 0x3400 && cp <= 0x9fff) ||
           (cp >= 0xf900 && cp <= 0xfaff) ||
           (cp >= 0xff00 && cp <= 0xffef);
}

bool no_space_before_codepoint(uint32_t cp) {
    if (cp == ',' || cp == '.' || cp == ';' || cp == ':' || cp == '!' ||
        cp == '?' || cp == ')' || cp == ']' || cp == '}') return true;
    return (cp >= 0x3001 && cp <= 0x3002) ||
           (cp >= 0x3009 && cp <= 0x301f) ||
           cp == 0xff01 || cp == 0xff09 || cp == 0xff0c || cp == 0xff0e ||
           cp == 0xff1a || cp == 0xff1b || cp == 0xff1f;
}

void writer_text_bytes(TextWriter* writer, const char* bytes, size_t size,
                       uint32_t codepoint) {
    if (!size) return;
    if (writer->caption_depth > 0) {
        if (writer->caption_pending_space && writer->caption_used > 0 &&
            writer->caption_used + 1 < writer->caption_capacity)
            writer->caption[writer->caption_used++] = ' ';
        writer->caption_pending_space = false;
        const size_t available = writer->caption_capacity > writer->caption_used
            ? writer->caption_capacity - writer->caption_used - 1 : 0;
        const size_t copy = min(size, available);
        if (copy) {
            memcpy(writer->caption + writer->caption_used, bytes, copy);
            writer->caption_used += copy;
            writer->caption[writer->caption_used] = 0;
        }
        writer->caption_last_codepoint = codepoint;
        return;
    }
    if (writer->pending_space && writer->have_text &&
        writer->trailing_newlines == 0) {
        const bool formatting_gap = writer->pending_segment_break &&
            ((cjk_text_codepoint(writer->last_codepoint) &&
              cjk_text_codepoint(codepoint)) ||
             no_space_before_codepoint(codepoint));
        if (!formatting_gap) writer_raw_bytes(writer, " ", 1);
    }
    writer->pending_space = false;
    writer->pending_segment_break = false;
    writer_raw_bytes(writer, bytes, size);
    writer->have_text = true;
    writer->trailing_newlines = 0;
    writer->last_codepoint = codepoint;
}

void writer_codepoint(TextWriter* writer, uint32_t cp);

void writer_character(TextWriter* writer, char c) {
    const uint8_t byte = (uint8_t)c;
    if (byte < 0x80 && (c == ' ' || c == '\t' || c == '\r' || c == '\n')) {
        if (writer->caption_depth > 0) {
            writer->caption_pending_space = writer->caption_used > 0;
            return;
        }
        writer->pending_space = writer->have_text &&
                                 writer->trailing_newlines == 0;
        if (c == '\r' || c == '\n') writer->pending_segment_break = true;
        return;
    }
    if (byte < 0x80) {
        writer->utf8_remaining = 0;
        writer_codepoint(writer, byte);
        return;
    }
    if (writer->utf8_remaining == 0) {
        if ((byte & 0xe0) == 0xc0) {
            writer->utf8_codepoint = byte & 0x1f;
            writer->utf8_remaining = 1;
        } else if ((byte & 0xf0) == 0xe0) {
            writer->utf8_codepoint = byte & 0x0f;
            writer->utf8_remaining = 2;
        } else if ((byte & 0xf8) == 0xf0) {
            writer->utf8_codepoint = byte & 0x07;
            writer->utf8_remaining = 3;
        } else {
            writer_codepoint(writer, 0xfffd);
        }
        return;
    }
    if ((byte & 0xc0) != 0x80) {
        writer->utf8_remaining = 0;
        writer_codepoint(writer, 0xfffd);
        writer_character(writer, c);
        return;
    }
    writer->utf8_codepoint = (writer->utf8_codepoint << 6) | (byte & 0x3f);
    if (--writer->utf8_remaining == 0)
        writer_codepoint(writer, writer->utf8_codepoint);
}

void writer_codepoint(TextWriter* writer, uint32_t cp) {
    // Normalize Unicode layout controls while flattening XHTML.  This keeps
    // them out of the bitmap-font fallback path and also covers numeric HTML
    // entities that decode to the same code points.
    if (cp == 0x0085 || cp == 0x2028 || cp == 0x2029) {
        writer_newline(writer);
        return;
    }
    if (cp == 0x00AD || cp == 0x061C || cp == 0x180E ||
        (cp >= 0x200B && cp <= 0x200F) ||
        (cp >= 0x202A && cp <= 0x202E) ||
        (cp >= 0x2060 && cp <= 0x2064) ||
        (cp >= 0x2066 && cp <= 0x206F) || cp == 0xFEFF)
        return;
    char utf8[4];
    size_t size = 0;
    if (cp <= 0x7f) {
        utf8[size++] = (char)cp;
    } else if (cp <= 0x7ff) {
        utf8[size++] = (char)(0xc0 | (cp >> 6));
        utf8[size++] = (char)(0x80 | (cp & 0x3f));
    } else if (cp <= 0xffff) {
        utf8[size++] = (char)(0xe0 | (cp >> 12));
        utf8[size++] = (char)(0x80 | ((cp >> 6) & 0x3f));
        utf8[size++] = (char)(0x80 | (cp & 0x3f));
    } else if (cp <= 0x10ffff) {
        utf8[size++] = (char)(0xf0 | (cp >> 18));
        utf8[size++] = (char)(0x80 | ((cp >> 12) & 0x3f));
        utf8[size++] = (char)(0x80 | ((cp >> 6) & 0x3f));
        utf8[size++] = (char)(0x80 | (cp & 0x3f));
    }
    writer_text_bytes(writer, utf8, size, cp);
}

void writer_note(TextWriter* writer, const NoteDef* note) {
    if (!note || note->length == 0) return;
    writer->pending_space = false;
    writer->pending_segment_break = false;
    const uint8_t header[3] = {0x1d, (uint8_t)(note->length & 0xff),
                              (uint8_t)(note->length >> 8)};
    writer_raw_bytes(writer, (const char*)header, sizeof(header));
    writer_raw_bytes(writer, note->text, note->length);
}

const NoteDef* find_note(const char* href) {
    if (!href) return nullptr;
    const char* id = strrchr(href, '#');
    if (!id || !id[1]) return nullptr;
    ++id;
    for (int i = 0; i < g_note_count; ++i)
        if (strcmp(g_notes[i].id, id) == 0) return &g_notes[i];
    return nullptr;
}

void emit_entity(TextWriter* writer, const char* entity) {
    if (strcmp(entity, "amp") == 0) writer_character(writer, '&');
    else if (strcmp(entity, "lt") == 0) writer_character(writer, '<');
    else if (strcmp(entity, "gt") == 0) writer_character(writer, '>');
    else if (strcmp(entity, "quot") == 0) writer_character(writer, '"');
    else if (strcmp(entity, "apos") == 0) writer_character(writer, '\'');
    else if (strcmp(entity, "nbsp") == 0 ||
             strcmp(entity, "NonBreakingSpace") == 0)
        writer_codepoint(writer, 0x00A0);
    else if (strcmp(entity, "ensp") == 0) writer_codepoint(writer, 0x2002);
    else if (strcmp(entity, "emsp") == 0) writer_codepoint(writer, 0x2003);
    else if (strcmp(entity, "emsp13") == 0) writer_codepoint(writer, 0x2004);
    else if (strcmp(entity, "emsp14") == 0) writer_codepoint(writer, 0x2005);
    else if (strcmp(entity, "numsp") == 0) writer_codepoint(writer, 0x2007);
    else if (strcmp(entity, "puncsp") == 0) writer_codepoint(writer, 0x2008);
    else if (strcmp(entity, "thinsp") == 0 ||
             strcmp(entity, "ThinSpace") == 0)
        writer_codepoint(writer, 0x2009);
    else if (strcmp(entity, "hairsp") == 0 ||
             strcmp(entity, "VeryThinSpace") == 0)
        writer_codepoint(writer, 0x200A);
    else if (strcmp(entity, "MediumSpace") == 0 ||
             strcmp(entity, "ThickSpace") == 0)
        writer_codepoint(writer, 0x205F);
    else if (strcmp(entity, "Tab") == 0) writer_character(writer, '\t');
    else if (strcmp(entity, "NewLine") == 0) writer_newline(writer);
    else if (strcmp(entity, "zwnj") == 0 ||
             strcmp(entity, "zwj") == 0 ||
             strcmp(entity, "lrm") == 0 ||
             strcmp(entity, "rlm") == 0 ||
             strcmp(entity, "NoBreak") == 0 ||
             strcmp(entity, "ZeroWidthSpace") == 0 ||
             strncmp(entity, "Negative", 8) == 0) {
        // These are intentional zero-width formatting controls.
    }
    else if (entity[0] == '#') {
        char* end = nullptr;
        const int base = (entity[1] == 'x' || entity[1] == 'X') ? 16 : 10;
        const char* digits = base == 16 ? entity + 2 : entity + 1;
        const unsigned long cp = strtoul(digits, &end, base);
        if (end && *end == 0 && cp <= 0x10ffffUL)
            writer_codepoint(writer, (uint32_t)cp);
    }
}

bool is_block_tag(const char* name) {
    return strcmp(name, "p") == 0 || strcmp(name, "div") == 0 ||
           strcmp(name, "body") == 0 || strcmp(name, "main") == 0 ||
           strcmp(name, "section") == 0 || strcmp(name, "article") == 0 ||
           strcmp(name, "li") == 0 || strcmp(name, "blockquote") == 0 ||
           strcmp(name, "ul") == 0 || strcmp(name, "ol") == 0 ||
           strcmp(name, "dl") == 0 || strcmp(name, "dt") == 0 ||
           strcmp(name, "dd") == 0 || strcmp(name, "figure") == 0 ||
           strcmp(name, "figcaption") == 0 ||
           strcmp(name, "pre") == 0 || strcmp(name, "tr") == 0 ||
           strcmp(name, "hr") == 0 || strcmp(name, "br") == 0 ||
           (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' &&
            name[2] == 0);
}

uint32_t writer_position(const TextWriter* writer) {
    if (!writer || !writer->file) return 0;
    const long base = ftell(writer->file);
    return (uint32_t)(base < 0 ? 0 : base) + (uint32_t)writer->buffer_used;
}

void map_toc_anchor(const TextWriter* writer, const char* id) {
    if (!id || !id[0] || !g_current_xhtml_path[0]) return;
    for (int i = 0; i < g_build_toc_count; ++i) {
        TocBuildEntry& item = g_build_toc[i];
        if (item.local_offset == UINT32_MAX && item.fragment[0] &&
            strcmp(item.resource, g_current_xhtml_path) == 0 &&
            strcmp(item.fragment, id) == 0)
            item.local_offset = writer_position(writer);
    }
}

uint8_t decoration_flags_for_element(const char* name, const char* tag,
                                     const char* tag_end, uint8_t* font_mask) {
    uint8_t flags = 0;
    if (strcmp(name, "u") == 0 || strcmp(name, "ins") == 0)
        flags |= READER_DECORATION_UNDERLINE;
    else if (strcmp(name, "s") == 0 || strcmp(name, "strike") == 0 ||
             strcmp(name, "del") == 0)
        flags |= READER_DECORATION_STRIKE;
    if (strcmp(name, "b") == 0 || strcmp(name, "strong") == 0)
        flags |= READER_DECORATION_BOLD;
    if (strcmp(name, "i") == 0 || strcmp(name, "em") == 0)
        flags |= READER_DECORATION_ITALIC;
    if (strcmp(name, "mark") == 0)
        flags |= READER_DECORATION_HIGHLIGHT;

    *font_mask = flags & (READER_DECORATION_BOLD | READER_DECORATION_ITALIC);
    int font_priority[2] = {-1, -1};
    auto apply_font = [&](const CssRule& rule, int specificity) {
        const uint8_t bits[] = {READER_DECORATION_BOLD, READER_DECORATION_ITALIC};
        for (int k = 0; k < 2; ++k) {
            const uint8_t bit = bits[k];
            if (!(rule.font_mask & bit)) continue;
            const int priority = ((rule.font_important & bit) ? 1000000 : 0) + specificity;
            if (priority < font_priority[k]) continue;
            font_priority[k] = priority;
            flags = (flags & ~bit) | (rule.font_flags & bit);
            *font_mask = (*font_mask & ~bit) | ((rule.font_inherit & bit) ? 0 : bit);
        }
    };

    char classes[160] = {};
    char element_id[96] = {};
    char inline_style[256] = {};
    extract_attribute(tag, tag_end, "class", classes, sizeof(classes));
    extract_attribute(tag, tag_end, "id", element_id, sizeof(element_id));
    extract_attribute(tag, tag_end, "style", inline_style,
                      sizeof(inline_style));

    int best_line_specificity = -1;
    int best_line_order = -1;
    int best_style_specificity = -1;
    int best_style_order = -1;
    uint8_t line = flags & (READER_DECORATION_UNDERLINE |
                            READER_DECORATION_STRIKE |
                            READER_DECORATION_OVERLINE);
    uint8_t style = 0;
    for (int i = 0; i < g_css_rule_count; ++i) {
        const CssRule& rule = g_css_rules[i];
        if (!css_stylesheet_active(rule.stylesheet_hash) ||
            !css_selector_matches(rule.selector, name, classes, element_id))
            continue;
        apply_font(rule, rule.specificity);
        if ((rule.properties & CSS_DECORATION_LINE) &&
            ((int)rule.specificity > best_line_specificity ||
             ((int)rule.specificity == best_line_specificity &&
              (int)rule.order >= best_line_order))) {
            line = rule.decoration_line;
            best_line_specificity = rule.specificity;
            best_line_order = rule.order;
        }
        if ((rule.properties & CSS_DECORATION_STYLE) &&
            ((int)rule.specificity > best_style_specificity ||
             ((int)rule.specificity == best_style_specificity &&
              (int)rule.order >= best_style_order))) {
            style = rule.decoration_style;
            best_style_specificity = rule.specificity;
            best_style_order = rule.order;
        }
    }
    if (inline_style[0]) {
        CssRule inline_rule = {};
        parse_css_declarations(inline_style,
                               inline_style + strlen(inline_style),
                               &inline_rule);
        apply_font(inline_rule, 100000);
        if (inline_rule.properties & CSS_DECORATION_LINE)
            line = inline_rule.decoration_line;
        if (inline_rule.properties & CSS_DECORATION_STYLE)
            style = inline_rule.decoration_style;
    }
    flags &= READER_DECORATION_HIGHLIGHT | READER_DECORATION_BOLD |
             READER_DECORATION_ITALIC;
    flags |= line;
    if (line & READER_DECORATION_UNDERLINE) flags |= style;
    return flags;
}

void open_decoration(const TextWriter* writer, const char* name,
                     uint8_t flags, uint8_t font_mask) {
    // Keep undecorated elements too, so nested equal-name tags (for example
    // a normal span inside a highlighted span) close the correct range.
    if (!writer || g_decoration_depth >= 64) return;
    DecorationContext& item = g_decoration_stack[g_decoration_depth++];
    memset(&item, 0, sizeof(item));
    strncpy(item.tag, name, sizeof(item.tag) - 1);
    item.start_offset = g_style_output_base + writer_position(writer);
    item.flags = flags;
    item.font_mask = font_mask;
}

void close_decoration(const TextWriter* writer, const char* name) {
    if (!writer || !name) return;
    for (int i = g_decoration_depth - 1; i >= 0; --i) {
        DecorationContext& item = g_decoration_stack[i];
        if (strcmp(item.tag, name) != 0) continue;
        append_decoration_span(
            item.start_offset,
            g_style_output_base + writer_position(writer), item.flags,
            item.font_mask, (uint8_t)(i + 1));
        memmove(&g_decoration_stack[i], &g_decoration_stack[i + 1],
                (size_t)(g_decoration_depth - i - 1) *
                    sizeof(DecorationContext));
        --g_decoration_depth;
        return;
    }
}

void finish_font_run(const TextWriter& writer) {
    const uint32_t position = g_style_output_base + writer_position(&writer);
    if (g_decoration_depth)
        append_font_span(g_size_run_start, position, g_decoration_stack[g_decoration_depth - 1]);
    g_size_run_start = position;
}

void apply_element_font(DecorationContext& style, const DecorationContext* parent,
                        const char* name, const char* tag, const char* tag_end) {
    char classes[160] = {}, id[96] = {}, inline_style[256] = {};
    extract_attribute(tag, tag_end, "class", classes, sizeof(classes));
    extract_attribute(tag, tag_end, "id", id, sizeof(id));
    extract_attribute(tag, tag_end, "style", inline_style, sizeof(inline_style));
    const CssRule* size = nullptr;
    const CssRule* align = nullptr;
    int size_priority = -1, align_priority = -1;
    auto consider = [&](const CssRule& rule, int specificity) {
        const int sp = specificity + (rule.size_important ? 1000000 : 0);
        const int ap = specificity + (rule.script_important ? 1000000 : 0);
        if ((rule.properties & CSS_SIZE) && sp >= size_priority) {
            size = &rule;
            size_priority = sp;
        }
        if ((rule.properties & CSS_SCRIPT_ALIGN) && ap >= align_priority) {
            align = &rule;
            align_priority = ap;
        }
    };
    for (int i = 0; i < g_css_rule_count; ++i) {
        const CssRule& rule = g_css_rules[i];
        if ((rule.properties & (CSS_SIZE | CSS_SCRIPT_ALIGN)) &&
            css_stylesheet_active(rule.stylesheet_hash) &&
            css_selector_matches(rule.selector, name, classes, id))
            consider(rule, rule.specificity);
    }
    CssRule local = {};
    if (inline_style[0]) {
        parse_css_declarations(inline_style, inline_style + strlen(inline_style), &local);
        consider(local, 100000);
    }

    const float parent_px = parent ? parent->css_font_px : g_root_css_px;
    const bool heading = name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2];
    const bool superscript = strcmp(name, "sup") == 0;
    const bool subscript = strcmp(name, "sub") == 0;
    float px = parent_px;
    if (size) {
        if (size->size_unit == CssRule::PX) px = size->size_value;
        else if (size->size_unit == CssRule::EM) px *= size->size_value;
        else if (size->size_unit == CssRule::REM) px = g_root_css_px * size->size_value;
    } else if (heading) {
        px = g_body_css_px * READER_TITLE_FONT_PX / READER_BODY_FONT_PX;
    } else if (superscript || subscript || strcmp(name, "small") == 0) {
        px *= 0.83f;
    } else if (strcmp(name, "big") == 0) {
        px *= 1.2f;
    }
    px = max(1.0f, min(px, 10000.0f));
    if (strcmp(name, "html") == 0) g_root_css_px = g_body_css_px = px;
    if (strcmp(name, "body") == 0) g_body_css_px = px;
    if (heading) px = max(px, g_body_css_px * READER_TITLE_FONT_PX / READER_BODY_FONT_PX);
    style.css_font_px = px;
    style.size_flags = parent ? parent->size_flags : 0;
    if (heading) style.size_flags |= READER_SIZE_HEADING;
    if (align || superscript || subscript) {
        style.size_flags &= ~(READER_SIZE_SUPER | READER_SIZE_SUB);
        style.size_flags |= align ? align->script_align :
            (superscript ? READER_SIZE_SUPER : READER_SIZE_SUB);
    }
    const float ratio = px / g_body_css_px;
    style.font_id = ratio < 0.96f ? UTF8FONT_SMALL : UTF8FONT_BODY;
    style.vector_px = ratio > 1.09f ?
        min(READER_MAX_VECTOR_FONT_PX, (int)(READER_BODY_FONT_PX * ratio + 0.5f)) : 0;
}

void handle_tag(TextWriter* writer, char* tag, int* skip_depth) {
    char* p = tag;
    while (isspace((unsigned char)*p)) ++p;
    if (*p == '!' || *p == '?') return;
    bool closing = false;
    if (*p == '/') {
        closing = true;
        ++p;
    }
    while (isspace((unsigned char)*p)) ++p;
    char name[20];
    size_t n = 0;
    while (*p && !isspace((unsigned char)*p) && *p != '/' && n + 1 < sizeof(name))
        name[n++] = (char)tolower((unsigned char)*p++);
    name[n] = 0;

    const char* tag_end = tag + strlen(tag);
    const bool self_closing = tag_end > tag && tag_end[-1] == '/';
    if (writer->caption_depth > 0) {
        if (closing) {
            if (--writer->caption_depth == 0) writer_caption(writer);
        } else if (!self_closing) {
            ++writer->caption_depth;
        }
        return;
    }
    if (!closing && *skip_depth == 0) {
        char classes[160] = {};
        extract_attribute(tag, tag_end, "class", classes, sizeof(classes));
        const char* classes_end = classes + strlen(classes);
        const bool caption = strcmp(name, "figcaption") == 0 ||
            range_contains_ci(classes, classes_end, "imgtitle") ||
            range_contains_ci(classes, classes_end, "caption");
        if (caption && !self_closing) {
            writer_newline(writer);
            writer->caption_used = 0;
            if (writer->caption) writer->caption[0] = 0;
            writer->caption_pending_space = false;
            writer->caption_depth = 1;
            return;
        }
    }
    if (g_footnote_depth > 0) {
        if (closing) --g_footnote_depth;
        else if (!self_closing) ++g_footnote_depth;
        return;
    }
    if (!closing && *skip_depth == 0 &&
        (strcmp(name, "img") == 0 || strcmp(name, "image") == 0))
        writer_image(writer, tag, tag_end);
    if (!closing && *skip_depth == 0) {
        static char attribute_note[EPUB_NOTE_TEXT_LIMIT + 1];
        if (extract_attribute(tag, tag_end, "data-wr-footernote",
                              attribute_note, sizeof(attribute_note)) &&
            attribute_note[0]) {
            static const char prefix[] = "[注] ";
            const size_t prefix_size = sizeof(prefix) - 1;
            size_t length = strlen(attribute_note);
            length = min(length, EPUB_NOTE_TEXT_LIMIT - prefix_size);
            memmove(attribute_note + prefix_size, attribute_note, length);
            memcpy(attribute_note, prefix, prefix_size);
            length += prefix_size;
            attribute_note[length] = 0;
            const NoteDef note = {{0}, attribute_note, (uint16_t)length};
            ++g_last_note_refs;
            ++g_last_note_matches;
            writer_note(writer, &note);
        }
    }
    bool known_note_target = false;
    char element_href[8] = {};
    char toc_anchor[96] = {};
    const bool has_href = !closing && extract_attribute(
        tag, tag_end, "href", element_href, sizeof(element_href));
    if (!closing) {
        bool has_id = extract_attribute(tag, tag_end, "id", toc_anchor,
                                        sizeof(toc_anchor));
        if (!has_id && strcmp(name, "a") == 0)
            has_id = extract_attribute(tag, tag_end, "name", toc_anchor,
                                       sizeof(toc_anchor));
        if (has_id) {
            for (int i = 0; i < g_note_count; ++i) {
                if (strcmp(g_notes[i].id, toc_anchor) == 0) {
                    known_note_target = true;
                    break;
                }
            }
            if (!known_note_target &&
                find_cross_note_id(g_current_xhtml_path, toc_anchor))
                known_note_target = true;
        }
    }
    const bool footnote = !closing && !has_href &&
        !range_contains_ci(tag, tag_end, "noteref") &&
        (known_note_target || tag_is_note_target(tag, tag_end));
    if (footnote) {
        if (!self_closing) g_footnote_depth = 1;
        return;
    }
    if (!closing && strcmp(name, "a") == 0) {
        char href[384] = {};
        if (extract_attribute(tag, tag_end, "href", href, sizeof(href))) {
            const NoteDef* note = find_note(href);
            if (!note) note = find_cross_note(href);
            const bool declared_noteref =
                range_contains_ci(tag, tag_end, "noteref") ||
                range_contains_ci(tag, tag_end, "annoref") ||
                range_contains_ci(tag, tag_end, "footnote") ||
                range_contains_ci(tag, tag_end, "endnote") ||
                range_contains_ci(tag, tag_end, "rearnote") ||
                range_contains_ci(tag, tag_end, "doc-noteref");
            if (declared_noteref || note) {
                ++g_last_note_refs;
                if (note) ++g_last_note_matches;
                writer_note(writer, note);
            }
        }
    }

    const bool skip_tag = strcmp(name, "head") == 0 ||
                          strcmp(name, "style") == 0 ||
                          strcmp(name, "script") == 0;
    if (skip_tag) {
        if (closing) {
            if (*skip_depth > 0) --*skip_depth;
        } else {
            ++*skip_depth;
        }
        return;
    }
    if (*skip_depth == 0) {
        if (closing) {
            finish_font_run(*writer);
            close_decoration(writer, name);
        } else if (!self_closing && strcmp(name, "br") && strcmp(name, "hr") &&
                   strcmp(name, "img") && strcmp(name, "image") && strcmp(name, "meta") &&
                   strcmp(name, "link") && strcmp(name, "input") && strcmp(name, "wbr")) {
            finish_font_run(*writer);
            uint8_t font_mask = 0;
            const uint8_t flags = decoration_flags_for_element(name, tag, tag_end, &font_mask);
            const int depth = g_decoration_depth;
            open_decoration(writer, name, flags, font_mask);
            if (g_decoration_depth > depth)
                apply_element_font(g_decoration_stack[depth],
                    depth ? &g_decoration_stack[depth - 1] : nullptr, name, tag, tag_end);
        }
    }
    if (*skip_depth == 0 && is_block_tag(name)) {
        writer_newline(writer);
        if (!closing && (strcmp(name, "br") == 0 ||
                         strcmp(name, "hr") == 0)) {
            const int left = g_block_depth > 0
                ? g_block_stack[g_block_depth - 1].left_indent : 0;
            writer_layout(writer, 0, left);
        } else if (!closing && !self_closing) {
            char classes[160] = {};
            char element_id[96] = {};
            char inline_style[256] = {};
            extract_attribute(tag, tag_end, "class", classes,
                              sizeof(classes));
            extract_attribute(tag, tag_end, "id", element_id,
                              sizeof(element_id));
            extract_attribute(tag, tag_end, "style", inline_style,
                              sizeof(inline_style));
            const BlockContext block = compute_block_context(
                name, classes, element_id, inline_style);
            if (g_block_stack && g_block_depth < g_block_capacity) {
                g_block_stack[g_block_depth++] = block;
                writer_layout(writer, block.first_indent,
                              block.left_indent);
            }
        } else if (closing && g_block_depth > 0) {
            int match = g_block_depth - 1;
            while (match >= 0 && strcmp(g_block_stack[match].tag, name) != 0)
                --match;
            if (match >= 0) g_block_depth = match;
        }
    }
    if (!closing && *skip_depth == 0 && toc_anchor[0])
        map_toc_anchor(writer, toc_anchor);
}

void free_note(NoteDef* note) {
    if (!note) return;
    free(note->text);
    note->text = nullptr;
    note->length = 0;
}

void clear_note_defs(NoteDef* notes, int count) {
    if (!notes) return;
    for (int i = 0; i < count; ++i) free_note(&notes[i]);
    free(notes);
}

bool strip_note_text(const char* begin, const char* end, NoteDef* note) {
    if (!begin || !end || !note || begin >= end) return false;
    const char* body_begin = note_text_after_backlink(begin, end);
    char prefix_raw[20] = {};
    size_t prefix_used = 0;
    if (body_begin > begin) {
        bool in_tag = false;
        for (const char* p = begin; p < body_begin &&
             prefix_used + 1 < sizeof(prefix_raw); ++p) {
            if (*p == '<') { in_tag = true; continue; }
            if (in_tag) { if (*p == '>') in_tag = false; continue; }
            if (!isspace((unsigned char)*p)) prefix_raw[prefix_used++] = *p;
        }
        prefix_raw[prefix_used] = 0;
    }
    char prefix[24] = {};
    if (prefix_used > 0) {
        char* first = prefix_raw;
        while (*first == '[' || *first == '(') ++first;
        char* last = first + strlen(first);
        while (last > first && (last[-1] == ']' || last[-1] == ')')) --last;
        *last = 0;
        bool useful = false;
        for (const char* p = first; *p; ++p)
            if (isalnum((unsigned char)*p) || *p == '*') { useful = true; break; }
        if (useful || numbered_note_label(first))
            snprintf(prefix, sizeof(prefix), "[%s] ", first);
    }
    const size_t capacity = min((size_t)(end - body_begin) + strlen(prefix),
                                EPUB_NOTE_TEXT_LIMIT);
    char* text = (char*)epub_alloc(capacity + 1);
    if (!text) return false;
    bool in_tag = false;
    bool space = false;
    size_t used = strlen(prefix);
    if (used > capacity) used = capacity;
    memcpy(text, prefix, used);
    for (const char* p = body_begin; p < end && used < capacity; ++p) {
        if (*p == '<') { in_tag = true; space = used > 0; continue; }
        if (in_tag) { if (*p == '>') in_tag = false; continue; }
        if (*p == '&') {
            const char* semi = (const char*)memchr(p, ';', (size_t)(end - p));
            if (semi && semi - p < 12) {
                char c = 0;
                if (strncmp(p, "&nbsp;", 6) == 0) c = ' ';
                else if (strncmp(p, "&amp;", 5) == 0) c = '&';
                else if (strncmp(p, "&lt;", 4) == 0) c = '<';
                else if (strncmp(p, "&gt;", 4) == 0) c = '>';
                if (c) {
                    if (c == ' ') space = used > 0;
                    else {
                        if (space && used && text[used - 1] != ' ' && used < capacity)
                            text[used++] = ' ';
                        if (used < capacity) text[used++] = c;
                        space = false;
                    }
                    p = semi;
                    continue;
                }
            }
        }
        if (isspace((unsigned char)*p)) { space = used > 0; continue; }
        if (space && used && text[used - 1] != ' ' && used < capacity)
            text[used++] = ' ';
        space = false;
        if (used < capacity) text[used++] = *p;
    }
    while (used && text[used - 1] == ' ') --used;
    text[used] = 0;
    if (used == 0) {
        free(text);
        return false;
    }
    note->text = text;
    note->length = (uint16_t)used;
    return true;
}

bool make_cross_note_key(const char* base_path, const char* href,
                         char* key, size_t key_size) {
    if (!base_path || !href || !key || key_size == 0) return false;
    const char* fragment = strrchr(href, '#');
    if (!fragment || !fragment[1]) return false;
    char resolved[384];
    if (href[0] == '#') {
        if (strlen(base_path) >= sizeof(resolved)) return false;
        strcpy(resolved, base_path);
    } else if (!resolve_resource_path(base_path, href, resolved, sizeof(resolved)))
        return false;
    return snprintf(key, key_size, "%s#%s", resolved, fragment + 1) <
           (int)key_size;
}

const NoteDef* find_cross_note(const char* href) {
    char key[480];
    if (!make_cross_note_key(g_current_xhtml_path, href, key, sizeof(key)))
        return nullptr;
    int low = 0, high = g_cross_note_count - 1;
    while (low <= high) {
        const int middle = low + (high - low) / 2;
        const int order = strcasecmp(g_cross_notes[middle].key, key);
        if (order == 0) return &g_cross_notes[middle].note;
        if (order < 0) low = middle + 1;
        else high = middle - 1;
    }
    return nullptr;
}

const NoteDef* find_cross_note_id(const char* resource_path, const char* id) {
    if (!resource_path || !resource_path[0] || !id || !id[0]) return nullptr;
    char key[480];
    if (snprintf(key, sizeof(key), "%s#%s", resource_path, id) >=
        (int)sizeof(key)) return nullptr;
    int low = 0, high = g_cross_note_count - 1;
    while (low <= high) {
        const int middle = low + (high - low) / 2;
        const int order = strcasecmp(g_cross_notes[middle].key, key);
        if (order == 0) return &g_cross_notes[middle].note;
        if (order < 0) low = middle + 1;
        else high = middle - 1;
    }
    return nullptr;
}

int compare_cross_notes(const void* left, const void* right) {
    const CrossNoteDef* a = (const CrossNoteDef*)left;
    const CrossNoteDef* b = (const CrossNoteDef*)right;
    return strcasecmp(a->key, b->key);
}

bool cross_note_page(const char* resource_path) {
    const size_t n = strlen(resource_path);
    for (int i = 0; i < g_cross_note_count; ++i) {
        if (g_cross_notes[i].fold_page && g_cross_notes[i].key &&
            strlen(g_cross_notes[i].key) > n &&
            strncasecmp(g_cross_notes[i].key, resource_path, n) == 0 &&
            g_cross_notes[i].key[n] == '#') return true;
    }
    return false;
}

bool add_cross_note(const char* resource_path, const char* id,
                    const char* text_begin, const char* text_end,
                    bool fold_page, bool plain_text = false) {
    char key[480];
    if (snprintf(key, sizeof(key), "%s#%s", resource_path, id) >=
        (int)sizeof(key)) return false;
    for (int i = 0; i < g_cross_note_count; ++i)
        if (g_cross_notes[i].key &&
            strcasecmp(g_cross_notes[i].key, key) == 0) {
            g_cross_notes[i].fold_page |= fold_page;
            return true;
        }
    if (g_cross_note_count == g_cross_note_capacity) {
        const int next_capacity = g_cross_note_capacity ?
            g_cross_note_capacity * 2 : 64;
        // This table contains owning pointers.  Grow it by allocating and
        // copying instead of reallocating the PSRAM block in place. This
        // keeps the old table valid on allocation failure.
        CrossNoteDef* grown = (CrossNoteDef*)epub_alloc(
            next_capacity * sizeof(CrossNoteDef));
        if (!grown) return false;
        if (g_cross_notes) {
            memcpy(grown, g_cross_notes,
                   g_cross_note_count * sizeof(CrossNoteDef));
            free(g_cross_notes);
        }
        g_cross_notes = grown;
        g_cross_note_capacity = next_capacity;
    }
    CrossNoteDef& item = g_cross_notes[g_cross_note_count];
    memset(&item, 0, sizeof(item));
    item.key = epub_strdup(key);
    if (!item.key) return false;
    strncpy(item.note.id, id, sizeof(item.note.id) - 1);
    bool have_text = false;
    if (plain_text) {
        const size_t length = (size_t)(text_end - text_begin);
        item.note.text = (char*)epub_alloc(length + 1);
        if (item.note.text) {
            memcpy(item.note.text, text_begin, length);
            item.note.text[length] = 0;
            item.note.length = (uint16_t)length;
            have_text = length > 0;
        }
    } else have_text = strip_note_text(text_begin, text_end, &item.note);
    if (!have_text) {
        free_note(&item.note);
        free(item.key);
        item.key = nullptr;
        return true;
    }
    item.fold_page = fold_page;
    item.hide_offset = UINT32_MAX;
    ++g_cross_note_count;
    return true;
}

bool value_has_token_ci(const char* value, const char* token) {
    if (!value || !token) return false;
    const size_t wanted = strlen(token);
    for (const char* p = value; *p;) {
        while (*p && isspace((unsigned char)*p)) ++p;
        const char* end = p;
        while (*end && !isspace((unsigned char)*end)) ++end;
        if ((size_t)(end - p) == wanted &&
            strncasecmp(p, token, wanted) == 0) return true;
        p = end;
    }
    return false;
}

bool looks_like_navigation_document(const char* input_path) {
    struct stat st = {};
    if (!input_path || stat(input_path, &st) != 0 || st.st_size <= 0 ||
        st.st_size > (long)EPUB_XHTML_LIMIT) return false;

    FILE* file = fopen(input_path, "rb");
    if (!file) return false;
    const size_t size = (size_t)st.st_size;
    char* html = (char*)epub_alloc(size + 1);
    if (!html) {
        fclose(file);
        return false;
    }
    const size_t read = fread(html, 1, size, file);
    fclose(file);
    html[read] = 0;

    bool semantic_toc = false;
    const char* nav = html;
    while ((nav = strcasestr(nav, "<nav")) != nullptr) {
        const char* tag_end = strchr(nav, '>');
        if (!tag_end) break;
        char type[128] = {}, role[128] = {};
        if ((extract_attribute(nav, tag_end, "epub:type", type,
                               sizeof(type)) && value_has_token_ci(type, "toc")) ||
            (extract_attribute(nav, tag_end, "role", role, sizeof(role)) &&
             value_has_token_ci(role, "doc-toc"))) {
            semantic_toc = true;
            break;
        }
        nav = tag_end + 1;
    }

    int links = 0;
    const char* p = html;
    while ((p = strcasestr(p, "<a")) != nullptr) {
        const char after = p[2];
        if (!(isspace((unsigned char)after) || after == '>')) {
            p += 2;
            continue;
        }
        const char* tag_end = strchr(p, '>');
        if (!tag_end) break;
        char href[384] = {};
        if (extract_attribute(p, tag_end, "href", href, sizeof(href)) &&
            href[0] && href[0] != '#') ++links;
        p = tag_end + 1;
    }

    const char* body = strcasestr(html, "<body");
    const char* lead = body ? strchr(body, '>') : html;
    if (lead) ++lead;
    else lead = html;
    const char* lead_end = lead + min((size_t)4096, strlen(lead));
    const bool labelled_toc = range_contains_ci(lead, lead_end,
                                                 "table of contents") ||
        range_contains_ci(lead, lead_end, "contents") ||
        range_contains_ci(lead, lead_end, u8"目录");
    const bool result = semantic_toc || (labelled_toc && links >= 6);
    free(html);
    return result;
}

bool note_semantic_token(const char* value) {
    static const char* const tokens[] = {
        "footnote", "endnote", "rearnote", "note", "annotation",
        "marginalia", "doc-footnote", "doc-endnote"
    };
    for (const char* token : tokens)
        if (value_has_token_ci(value, token)) return true;
    return false;
}

bool tag_is_note_target(const char* tag, const char* tag_end) {
    char type[128] = {}, role[128] = {}, cls[160] = {};
    if (extract_attribute(tag, tag_end, "epub:type", type, sizeof(type)) &&
        note_semantic_token(type)) return true;
    if (extract_attribute(tag, tag_end, "role", role, sizeof(role)) &&
        note_semantic_token(role)) return true;
    if (!extract_attribute(tag, tag_end, "class", cls, sizeof(cls)))
        return false;
    // Class names are only a fallback for EPUB2 and publisher-specific books.
    return value_has_token_ci(cls, "note") ||
           value_has_token_ci(cls, "notes") ||
           value_has_token_ci(cls, "fn") ||
           strcasestr(cls, "footnote") || strcasestr(cls, "foot-note") ||
           strcasestr(cls, "endnote") || strcasestr(cls, "end-note") ||
           strcasestr(cls, "rearnote") || strcasestr(cls, "annotation") ||
           strcasestr(cls, "note-body") || strcasestr(cls, "notebody") ||
           strcasestr(cls, "fncontent") ||
           strcasestr(cls, "notecontent") || strcasestr(cls, "note-content");
}

bool note_like_id(const char* id) {
    if (!id) return false;
    static const char* const prefixes[] = {
        "fn", "en", "note", "footnote", "endnote", "rearnote"
    };
    for (const char* prefix : prefixes) {
        const size_t n = strlen(prefix);
        if (strncasecmp(id, prefix, n) != 0) continue;
        const unsigned char next = (unsigned char)id[n];
        if (!next || isdigit(next) || next == '_' || next == '-' ||
            next == '.') return true;
    }
    return false;
}

bool element_name(const char* tag, const char* tag_end,
                  char* name, size_t name_size) {
    const char* p = tag + 1;
    while (p < tag_end && isspace((unsigned char)*p)) ++p;
    if (p < tag_end && *p == '/') ++p;
    size_t used = 0;
    while (p < tag_end && !isspace((unsigned char)*p) && *p != '/' &&
           *p != '>' && used + 1 < name_size)
        name[used++] = (char)tolower((unsigned char)*p++);
    name[used] = 0;
    return used != 0;
}

const char* note_text_after_backlink(const char* begin, const char* end) {
    // Note bodies commonly start with a return link such as [1]. Exclude it
    // when it clearly points to a noteref/source anchor.
    const char* search = begin;
    while (search < end) {
        const char* anchor = strcasestr(search, "<a");
        if (!anchor || anchor >= end || anchor - begin > 256) return begin;
        const char* tag_end = strchr(anchor, '>');
        if (!tag_end || tag_end >= end) return begin;
        bool visible_before = false;
        bool in_tag = false;
        for (const char* q = begin; q < anchor; ++q) {
            if (*q == '<') { in_tag = true; continue; }
            if (in_tag) { if (*q == '>') in_tag = false; continue; }
            if (!isspace((unsigned char)*q)) { visible_before = true; break; }
        }
        if (visible_before) return begin;
        char href[384] = {};
        if (extract_attribute(anchor, tag_end, "href", href, sizeof(href))) {
            const char* fragment = strrchr(href, '#');
            if (fragment && fragment[1]) {
                const char* close = strcasestr(tag_end + 1, "</a");
                if (!close || close >= end) return begin;
                close = strchr(close, '>');
                return close && close < end ? close + 1 : begin;
            }
        }
        search = tag_end + 1;
    }
    return begin;
}

bool leading_note_id(const char* begin, const char* end,
                     char* id, size_t id_size) {
    const char* p = begin;
    while ((p = strchr(p, '<')) != nullptr && p < end && p - begin <= 192) {
        const char* tag_end = strchr(p, '>');
        if (!tag_end || tag_end >= end) break;
        if (extract_attribute(p, tag_end, "id", id, id_size)) return true;
        p = tag_end + 1;
    }
    return false;
}

bool note_collection_starts_near_body(const char* html, const char* target) {
    const char* body = strcasestr(html, "<body");
    const char* p = body ? strchr(body, '>') : html;
    if (!p || p >= target) return false;
    if (body) ++p;
    size_t visible = 0;
    bool in_tag = false;
    for (; p < target; ++p) {
        if (*p == '<') in_tag = true;
        else if (*p == '>') in_tag = false;
        else if (!in_tag && !isspace((unsigned char)*p) && ++visible > 200)
            return false;
    }
    return true;
}

void collect_cross_notes_from_html(const char* resource_path,
                                   const char* html) {
    // First collect EPUB 3/ARIA semantic targets. This covers same-file and
    // cross-file footnotes, endnotes, and the deprecated rearnote vocabulary.
    const bool semantic_collection =
        strcasestr(html, "footnotes") || strcasestr(html, "endnotes") ||
        strcasestr(html, "rearnotes") || strcasestr(html, "doc-footnotes") ||
        strcasestr(html, "doc-endnotes");
    const char* p = html;
    while ((p = strchr(p, '<')) != nullptr) {
        const char* tag_end = strchr(p, '>');
        if (!tag_end) break;
        char id[96] = {}, name[24] = {}, href[384] = {};
        bool has_id = extract_attribute(p, tag_end, "id", id, sizeof(id));
        const bool has_href = extract_attribute(p, tag_end, "href", href,
                                                sizeof(href));
        const bool semantic_target = tag_is_note_target(p, tag_end);
        const bool named_element = element_name(p, tag_end, name, sizeof(name));

        // Older Calibre/KF8 conversions can put every endnote in one large
        // paragraph.  Each definition starts with a target such as
        //   <br id="filepos359245"><a href="chapter.html#filepos1472">[1]</a>
        // and runs until the next identified <br>.  Recognize this while
        // walking the tags already in memory so it adds no extra file pass.
        const bool legacy_filepos_target = has_id && !has_href &&
            named_element && strcmp(name, "br") == 0 &&
            strncasecmp(id, "filepos", 7) == 0 &&
            isdigit((unsigned char)id[7]);
        if (legacy_filepos_target) {
            const char* anchor = tag_end + 1;
            while (*anchor && isspace((unsigned char)*anchor)) ++anchor;
            const char* anchor_tag_end = *anchor == '<' ? strchr(anchor, '>')
                                                       : nullptr;
            char anchor_name[24] = {};
            char backlink[384] = {};
            if (anchor_tag_end &&
                element_name(anchor, anchor_tag_end, anchor_name,
                             sizeof(anchor_name)) &&
                strcmp(anchor_name, "a") == 0 &&
                extract_attribute(anchor, anchor_tag_end, "href", backlink,
                                  sizeof(backlink))) {
                const char* anchor_close = strcasestr(anchor_tag_end + 1,
                                                       "</a");
                const char* anchor_close_end = anchor_close
                    ? strchr(anchor_close, '>') : nullptr;
                bool numbered_backlink = false;
                if (anchor_close) {
                    for (const char* q = anchor_tag_end + 1;
                         q < anchor_close; ++q) {
                        if (isdigit((unsigned char)*q)) {
                            numbered_backlink = true;
                            break;
                        }
                    }
                }

                char backlink_resource[512] = {};
                const bool resolved_backlink = resolve_resource_path(
                    resource_path, backlink, backlink_resource,
                    sizeof(backlink_resource));
                const bool separate_note_page = resolved_backlink &&
                    strcasecmp(backlink_resource, resource_path) != 0;
                if (anchor_close_end && numbered_backlink &&
                    resolved_backlink) {
                    const char* note_end = nullptr;
                    const char* scan = anchor_close_end + 1;
                    while ((scan = strchr(scan, '<')) != nullptr) {
                        const char* scan_end = strchr(scan, '>');
                        if (!scan_end) break;
                        const char* marker = scan + 1;
                        while (marker < scan_end &&
                               isspace((unsigned char)*marker)) ++marker;
                        const bool scan_closing = marker < scan_end &&
                                                  *marker == '/';
                        char scan_name[24] = {};
                        if (element_name(scan, scan_end, scan_name,
                                         sizeof(scan_name))) {
                            if (scan_closing && strcmp(scan_name, "p") == 0) {
                                note_end = scan;
                                break;
                            }
                            char next_id[96] = {};
                            if (!scan_closing &&
                                strcmp(scan_name, "br") == 0 &&
                                extract_attribute(scan, scan_end, "id",
                                                  next_id,
                                                  sizeof(next_id)) &&
                                strncasecmp(next_id, "filepos", 7) == 0 &&
                                isdigit((unsigned char)next_id[7])) {
                                note_end = scan;
                                break;
                            }
                        }
                        scan = scan_end + 1;
                    }
                    if (note_end && note_end > anchor_close_end + 1) {
                        // Include the backlink anchor in the extraction range.
                        // strip_note_text() removes the link itself but keeps
                        // its visible number as a normalized leading label,
                        // e.g. "[21] 恩格斯在1884年版上……".
                        add_cross_note(resource_path, id,
                                       anchor, note_end,
                                       separate_note_page);
                        p = note_end;
                        continue;
                    }
                }
            }
        }

        const bool collection_item = semantic_collection && has_id &&
            (strcmp(name, "li") == 0 || strcmp(name, "aside") == 0);
        const bool possible_target = !has_href && named_element &&
            (semantic_target || collection_item ||
             (has_id && note_like_id(id))) &&
            (semantic_target || strcmp(name, "li") == 0 ||
             strcmp(name, "aside") == 0 || strcmp(name, "p") == 0 ||
             strcmp(name, "div") == 0);
        if (possible_target) {
            char closing[32];
            snprintf(closing, sizeof(closing), "</%s", name);
            const char* close = strcasestr(tag_end + 1, closing);
            if (close) {
                if (!has_id)
                    has_id = leading_note_id(tag_end + 1, close, id,
                                             sizeof(id));
                if (has_id)
                    add_cross_note(resource_path, id, tag_end + 1, close,
                                   semantic_collection &&
                                   note_collection_starts_near_body(html, p));
                p = close + strlen(closing);
                continue;
            }
        }

        // EPUB2 and publisher-specific fallback: a definition-side anchor
        // links back to a source/ref anchor (for example f1 -> s1).
        const char* back = has_href ? strrchr(href, '#') : nullptr;
        const bool likely_definition = has_id && has_href && back &&
            (strcasestr(back + 1, "noteref") ||
             strcasestr(back + 1, "ref") || back[1] == 's' || back[1] == 'S');
        if (!likely_definition) {
            p = tag_end + 1;
            continue;
        }
        const char* paragraph_end = strcasestr(tag_end + 1, "</p");
        if (!paragraph_end) { p = tag_end + 1; continue; }
        char backlink_resource[512] = {};
        const bool resolved_backlink = resolve_resource_path(
            resource_path, href, backlink_resource, sizeof(backlink_resource));
        const bool separate_note_page = resolved_backlink &&
            strcasecmp(backlink_resource, resource_path) != 0;
        // A same-document ffN -> ssN backlink is an inline note embedded at
        // the end of a normal body chapter. Keep the definition, but do not
        // fold the entire XHTML. Cross-document fN -> sN backlinks identify
        // the dedicated note files used by this publisher.
        add_cross_note(resource_path, id, tag_end + 1, paragraph_end,
                       separate_note_page);
        p = paragraph_end + 3;
    }
}

void clear_cross_notes() {
    free(g_note_hide_offsets);
    g_note_hide_offsets = nullptr;
    g_note_hide_count = 0;
    for (int i = 0; i < g_cross_note_count; ++i) {
        free(g_cross_notes[i].key);
        free_note(&g_cross_notes[i].note);
    }
    free(g_cross_notes);
    g_cross_notes = nullptr;
    g_cross_note_count = 0;
    g_cross_note_capacity = 0;
    g_current_xhtml_path[0] = 0;
}

void clear_note_links() {
    for (int i = 0; i < g_note_link_count; ++i) {
        free(g_note_links[i].key);
        free(g_note_links[i].target);
        free_note(&g_note_links[i].body);
    }
    free(g_note_links);
    g_note_links = nullptr;
    g_note_link_count = g_note_link_capacity = 0;
}

bool numbered_note_label(const char* label) {
    bool number = false;
    for (const unsigned char* p = (const unsigned char*)label; *p;) {
        if (isdigit(*p) || *p == '*') { number = true; ++p; continue; }
        if (isspace(*p) || strchr("[]().", *p)) { ++p; continue; }
        // Circled digits 1..20 and the usual dagger/double dagger labels.
        if (p[0] == 0xe2 && p[1] && p[2] &&
            ((p[1] == 0x91 && p[2] >= 0xa0 && p[2] <= 0xb3) ||
             (p[1] == 0x80 && (p[2] == 0xa0 || p[2] == 0xa1)))) {
            number = true; p += 3; continue;
        }
        return false;
    }
    return number;
}

// Collect short fragment links in one pass; resolve reciprocal pairs after all
// documents have been read, so separate-file notes need no second ZIP pass.
// Deliberately restrict unmarked note bodies to a single paragraph.
__attribute__((noinline)) void collect_note_links(const char* resource,
                                                 const char* html) {
    const char* paragraph = nullptr;
    const char* paragraph_body = nullptr;
    const char* paragraph_end = nullptr;
    char paragraph_id[96] = {};
    char superscript_id[96] = {};
    bool in_superscript = false;
    const char* p = html;
    while ((p = strchr(p, '<')) != nullptr) {
        const char* end = strchr(p, '>');
        if (!end) break;
        char name[24] = {};
        element_name(p, end, name, sizeof(name));
        const bool closing = p[1] == '/';
        if (strcmp(name, "p") == 0) {
            paragraph = closing ? nullptr : p;
            paragraph_body = closing ? nullptr : end + 1;
            paragraph_end = closing ? nullptr : strcasestr(end + 1, "</p");
            paragraph_id[0] = 0;
            if (!closing)
                extract_attribute(p, end, "id", paragraph_id,
                                  sizeof(paragraph_id));
            // Explicit targets were handled by the existing collector. Do
            // not allocate another copy of their text for the fallback.
            if (!closing && paragraph_end && tag_is_note_target(p, end)) {
                const char* paragraph_close_end = strchr(paragraph_end, '>');
                if (!paragraph_close_end) break;
                paragraph = paragraph_body = paragraph_end = nullptr;
                p = paragraph_close_end + 1;
                continue;
            }
        }
        if (strcmp(name, "sup") == 0) {
            in_superscript = !closing;
            superscript_id[0] = 0;
            if (!closing)
                extract_attribute(p, end, "id", superscript_id,
                                  sizeof(superscript_id));
        }
        if (closing || strcmp(name, "a") != 0) { p = end + 1; continue; }
        const char* close = strcasestr(end + 1, "</a");
        if (!close || close - end > 256) { p = end + 1; continue; }
        const char* close_end = strchr(close, '>');
        if (!close_end) break;
        char label[32] = {}, href[384] = {}, id[96] = {};
        if (!decode_toc_title(end + 1, close, label, sizeof(label)) ||
            (!numbered_note_label(label) && strcmp(label, u8"↩") != 0 &&
             strcmp(label, u8"↵") != 0) ||
            !extract_attribute(p, end, "href", href, sizeof(href))) {
            p = close_end + 1; continue;
        }
        const bool leading = paragraph && paragraph_end && close < paragraph_end &&
            note_text_after_backlink(paragraph_body, paragraph_end) == close_end + 1;
        if (!extract_attribute(p, end, "id", id, sizeof(id)) &&
            !extract_attribute(p, end, "name", id, sizeof(id))) {
            const char* inherited = leading && paragraph_id[0]
                ? paragraph_id : superscript_id;
            strncpy(id, inherited, sizeof(id) - 1);
        }
        char key[480] = {}, target[480] = {};
        if (!id[0] || !make_cross_note_key(resource, href, target, sizeof(target)) ||
            snprintf(key, sizeof(key), "%s#%s", resource, id) >= (int)sizeof(key) ||
            g_note_link_count >= 8192) {
            p = close_end + 1; continue;
        }
        if (g_note_link_count == g_note_link_capacity) {
            const int next = g_note_link_capacity ? g_note_link_capacity * 2 : 64;
            NoteLinkCandidate* grown = (NoteLinkCandidate*)epub_alloc(
                next * sizeof(NoteLinkCandidate));
            if (!grown) break;
            if (g_note_links) memcpy(grown, g_note_links,
                                    g_note_link_count * sizeof(NoteLinkCandidate));
            free(g_note_links);
            g_note_links = grown;
            g_note_link_capacity = next;
        }
        NoteLinkCandidate item = {};
        item.key = epub_strdup(key);
        item.target = epub_strdup(target);
        if (!item.key || !item.target) {
            free(item.key); free(item.target); break;
        }
        item.reference = numbered_note_label(label);
        if (leading && !in_superscript &&
            !range_contains_ci(end + 1, close, "<sup")) {
            strncpy(item.body.id, id, sizeof(item.body.id) - 1);
            strip_note_text(paragraph_body, paragraph_end, &item.body);
            // A label-only paragraph is a reference, never a note body.
            char remainder[8] = {};
            if (!decode_toc_title(close_end + 1, paragraph_end,
                                  remainder, sizeof(remainder))) free_note(&item.body);
            item.block_offset = (uint32_t)(paragraph - html);
        }
        g_note_links[g_note_link_count++] = item;
        p = close_end + 1;
    }
}

int compare_note_links(const void* a, const void* b) {
    return strcasecmp(((const NoteLinkCandidate*)a)->key,
                      ((const NoteLinkCandidate*)b)->key);
}

void resolve_note_links() {
    if (g_note_link_count > 1)
        qsort(g_note_links, g_note_link_count, sizeof(NoteLinkCandidate), compare_note_links);
    int added = 0;
    for (int i = 0; i < g_note_link_count; ++i) {
        NoteLinkCandidate& body = g_note_links[i];
        if (!body.body.text) continue;
        int low = 0, high = g_note_link_count - 1;
        while (low <= high) {
            const int mid = low + (high - low) / 2;
            const int order = strcasecmp(g_note_links[mid].key, body.target);
            if (order < 0) low = mid + 1;
            else if (order > 0) high = mid - 1;
            else {
                const NoteLinkCandidate& ref = g_note_links[mid];
                if (ref.reference && !ref.body.text &&
                    strcasecmp(ref.target, body.key) == 0) {
                    char resource[480];
                    strncpy(resource, body.key, sizeof(resource) - 1);
                    resource[sizeof(resource) - 1] = 0;
                    char* hash = strrchr(resource, '#');
                    if (!hash) break;
                    *hash = 0;
                    const int before = g_cross_note_count;
                    if (add_cross_note(resource, body.body.id, body.body.text,
                                       body.body.text + body.body.length, false, true)) {
                        // The semantic/publisher collector may already own this
                        // note. A verified reciprocal pair must still hide its
                        // original paragraph after inserting the inline record.
                        for (int n = 0; n < g_cross_note_count; ++n) {
                            if (strcasecmp(g_cross_notes[n].key, body.key) == 0) {
                                g_cross_notes[n].hide_offset = body.block_offset;
                                break;
                            }
                        }
                        if (g_cross_note_count > before) ++added;
                    }
                }
                break;
            }
        }
    }
    Serial.printf("EPUB: reciprocal note fallback added=%d\n", added);
    clear_note_links();
}

void collect_cross_file_notes(EpubZipArchive& zip, const char* opf,
                              const ManifestItem* manifest,
                              int manifest_count,
                              const char* package_path) {
    (void)opf;
    clear_cross_notes();
    clear_note_links();
    const uint32_t start = millis();
    int files = 0;
    for (int i = 0; i < manifest_count; ++i) {
        const ManifestItem& item = manifest[i];
        const bool xhtml = strstr(item.media_type, "html") != nullptr ||
            strcasestr(item.href, ".htm") != nullptr ||
            strcasestr(item.href, ".xhtml") != nullptr;
        char resource[512];
        if (xhtml && resolve_resource_path(package_path, item.href,
                                           resource, sizeof(resource))) {
            char* html = nullptr;
            size_t html_size = 0;
            if (zip.read_text(resource, &html, &html_size,
                              EPUB_XHTML_LIMIT)) {
                collect_cross_notes_from_html(resource, html);
                collect_note_links(resource, html);
                free(html);
                ++files;
            }
        }
    }
    resolve_note_links();
    if (g_cross_note_count > 1)
        qsort(g_cross_notes, g_cross_note_count, sizeof(CrossNoteDef),
              compare_cross_notes);
    int pages = 0;
    char previous[384] = {};
    for (int i = 0; i < g_cross_note_count; ++i) {
        char page[384];
        strncpy(page, g_cross_notes[i].key, sizeof(page) - 1);
        page[sizeof(page) - 1] = 0;
        char* hash = strrchr(page, '#');
        if (hash) *hash = 0;
        if (strcmp(page, previous) != 0) {
            ++pages;
            strncpy(previous, page, sizeof(previous) - 1);
            previous[sizeof(previous) - 1] = 0;
        }
    }
    Serial.printf(
        "EPUB: cross-notes files=%d note-pages=%d defs=%d scan=%lums\n",
        files, pages, g_cross_note_count,
        (unsigned long)(millis() - start));
}

bool collect_notes(const char* input_path) {
    g_notes = nullptr;
    g_note_count = 0;
    struct stat st = {};
    if (stat(input_path, &st) != 0 || st.st_size <= 0 || st.st_size > 4 * 1024 * 1024)
        return true;
    FILE* file = fopen(input_path, "rb");
    if (!file) return false;
    char* html = (char*)epub_alloc((size_t)st.st_size + 1);
    if (!html) { fclose(file); return true; }
    const size_t size = fread(html, 1, (size_t)st.st_size, file);
    fclose(file);
    html[size] = 0;

    int capacity = 16;
    NoteDef* notes = (NoteDef*)epub_alloc(capacity * sizeof(NoteDef));
    if (!notes) { free(html); return true; }
    const char* p = html;
    while ((p = strchr(p, '<')) != nullptr) {
        const char* tag_end = strchr(p, '>');
        if (!tag_end) break;
        const bool noteref_word = range_contains_ci(p, tag_end, "noteref");
        if (!tag_is_note_target(p, tag_end) || noteref_word) {
            p = tag_end + 1; continue;
        }
        char id[96] = {};
        bool has_id = extract_attribute(p, tag_end, "id", id, sizeof(id));
        char link_href[16] = {};
        if (extract_attribute(p, tag_end, "href", link_href,
                              sizeof(link_href))) {
            p = tag_end + 1; continue;
        }
        const char* name_start = p + 1;
        while (name_start < tag_end && isspace((unsigned char)*name_start)) ++name_start;
        char name[24] = {};
        size_t name_len = 0;
        while (name_start + name_len < tag_end &&
               !isspace((unsigned char)name_start[name_len]) &&
               name_start[name_len] != '>' && name_len + 1 < sizeof(name)) {
            name[name_len] = name_start[name_len]; ++name_len;
        }
        char closing[32];
        snprintf(closing, sizeof(closing), "</%s", name);
        const char* close = strcasestr(tag_end + 1, closing);
        if (!close) { p = tag_end + 1; continue; }
        if (!has_id)
            has_id = leading_note_id(tag_end + 1, close, id, sizeof(id));
        if (!has_id) { p = close + strlen(closing); continue; }
        // The sorted book-wide table already owns this definition. Avoid
        // allocating and stripping the same note again for each chapter.
        if (find_cross_note_id(g_current_xhtml_path, id)) {
            p = close + strlen(closing);
            continue;
        }
        if (g_note_count == capacity) {
            capacity *= 2;
            NoteDef* grown = (NoteDef*)ps_realloc(notes, capacity * sizeof(NoteDef));
            if (!grown) break;
            notes = grown;
        }
        NoteDef& note = notes[g_note_count];
        memset(&note, 0, sizeof(note));
        strncpy(note.id, id, sizeof(note.id) - 1);
        if (strip_note_text(tag_end + 1, close, &note)) ++g_note_count;
        p = close + strlen(closing);
    }

    // Older EPUBs often mark only the link (for example class="footnote")
    // while the target is a plain <li id="...">. Resolve those targets too.
    p = html;
    while ((p = strchr(p, '<')) != nullptr) {
        const char* tag_end = strchr(p, '>');
        if (!tag_end) break;
        const bool footnote_word = range_contains_ci(p, tag_end, "footnote");
        const bool endnote_word = range_contains_ci(p, tag_end, "endnote");
        const bool rearnote_word = range_contains_ci(p, tag_end, "rearnote");
        const bool noteref_word = range_contains_ci(p, tag_end, "noteref");
        const bool declared_link =
            footnote_word || endnote_word || rearnote_word || noteref_word ||
            range_contains_ci(p, tag_end, "doc-noteref");
        char href[384] = {};
        if (!extract_attribute(p, tag_end, "href", href, sizeof(href))) {
            p = tag_end + 1;
            continue;
        }
        if (find_cross_note(href)) {
            p = tag_end + 1;
            continue;
        }
        const char* fragment = strrchr(href, '#');
        if (!fragment || !fragment[1]) { p = tag_end + 1; continue; }
        const char* wanted = fragment + 1;
        const bool note_like_id = strcasestr(wanted, "note") != nullptr ||
                                  strcasestr(wanted, "foot") != nullptr ||
                                  strncasecmp(wanted, "fn", 2) == 0;
        if (!declared_link && !note_like_id) {
            p = tag_end + 1;
            continue;
        }
        bool duplicate = false;
        for (int i = 0; i < g_note_count; ++i) {
            if (strcmp(notes[i].id, wanted) == 0) { duplicate = true; break; }
        }
        if (duplicate) { p = tag_end + 1; continue; }

        const char* target = html;
        const char* target_end = nullptr;
        while ((target = strchr(target, '<')) != nullptr) {
            target_end = strchr(target, '>');
            if (!target_end) break;
            char target_id[96] = {};
            if (extract_attribute(target, target_end, "id", target_id,
                                  sizeof(target_id)) &&
                strcmp(target_id, wanted) == 0) break;
            target = target_end + 1;
            target_end = nullptr;
        }
        if (!target || !target_end) { p = tag_end + 1; continue; }
        const char* name_start = target + 1;
        while (name_start < target_end && isspace((unsigned char)*name_start))
            ++name_start;
        char name[24] = {};
        size_t name_len = 0;
        while (name_start + name_len < target_end &&
               !isspace((unsigned char)name_start[name_len]) &&
               name_start[name_len] != '>' && name_len + 1 < sizeof(name)) {
            name[name_len] = name_start[name_len];
            ++name_len;
        }
        const char* target_footnote = strcasestr(target, "footnote");
        const char* target_endnote = strcasestr(target, "endnote");
        const char* target_rearnote = strcasestr(target, "rearnote");
        const bool marked_target =
            (target_footnote && target_footnote < target_end) ||
            (target_endnote && target_endnote < target_end) ||
            (target_rearnote && target_rearnote < target_end) ||
            tag_is_note_target(target, target_end);
        if (!declared_link && strcasecmp(name, "li") != 0 && !marked_target) {
            p = tag_end + 1;
            continue;
        }
        char closing[32];
        snprintf(closing, sizeof(closing), "</%s", name);
        const char* close = strcasestr(target_end + 1, closing);
        if (!close) { p = tag_end + 1; continue; }
        if (g_note_count == capacity) {
            capacity *= 2;
            NoteDef* grown = (NoteDef*)ps_realloc(
                notes, capacity * sizeof(NoteDef));
            if (!grown) break;
            notes = grown;
        }
        NoteDef& note = notes[g_note_count];
        memset(&note, 0, sizeof(note));
        strncpy(note.id, wanted, sizeof(note.id) - 1);
        if (strip_note_text(target_end + 1, close, &note)) ++g_note_count;
        p = tag_end + 1;
    }
    free(html);
    if (g_note_count == 0) { free(notes); return true; }
    g_notes = notes;
    return true;
}

int compare_note_offsets(const void* a, const void* b) {
    const uint32_t left = *(const uint32_t*)a, right = *(const uint32_t*)b;
    return left < right ? -1 : left > right ? 1 : 0;
}

bool prepare_note_hide_offsets() {
    free(g_note_hide_offsets);
    g_note_hide_offsets = nullptr;
    g_note_hide_count = 0;
    const size_t n = strlen(g_current_xhtml_path);
    for (int i = 0; i < g_cross_note_count; ++i) {
        const CrossNoteDef& note = g_cross_notes[i];
        if (note.hide_offset != UINT32_MAX && strlen(note.key) > n &&
            strncasecmp(note.key, g_current_xhtml_path, n) == 0 && note.key[n] == '#')
            ++g_note_hide_count;
    }
    if (!g_note_hide_count) return true;
    g_note_hide_offsets = (uint32_t*)epub_alloc(g_note_hide_count * sizeof(uint32_t));
    if (!g_note_hide_offsets) { g_note_hide_count = 0; return false; }
    int count = 0;
    for (int i = 0; i < g_cross_note_count; ++i) {
        const CrossNoteDef& note = g_cross_notes[i];
        if (note.hide_offset != UINT32_MAX && strlen(note.key) > n &&
            strncasecmp(note.key, g_current_xhtml_path, n) == 0 && note.key[n] == '#')
            g_note_hide_offsets[count++] = note.hide_offset;
    }
    qsort(g_note_hide_offsets, count, sizeof(uint32_t), compare_note_offsets);
    return true;
}

bool append_xhtml_text(const char* input_path, FILE* output) {
    g_last_note_defs = 0;
    g_last_note_refs = 0;
    g_last_note_matches = 0;
    g_last_note_scan_ms = 0;
    g_last_xhtml_stream_ms = 0;
    select_xhtml_stylesheets(input_path);
    const uint32_t note_start = millis();
    collect_notes(input_path);
    g_last_note_scan_ms = millis() - note_start;
    g_last_note_defs = g_note_count;
    g_footnote_depth = 0;
    g_size_run_start = g_style_output_base;
    g_root_css_px = g_body_css_px = 16.0f;
    g_decoration_depth = 0;
    const uint32_t stream_start = millis();
    FILE* input = fopen(input_path, "rb");
    if (!input) {
        clear_note_defs(g_notes, g_note_count);
        g_notes = nullptr;
        g_note_count = 0;
        return false;
    }
    TextWriter writer = {};
    writer.file = output;
    writer.buffer_capacity = 4096;
    writer.buffer = (uint8_t*)epub_alloc(writer.buffer_capacity);
    if (!writer.buffer) writer.buffer_capacity = 0;
    writer.caption_capacity = EPUB_CAPTION_TEXT_LIMIT + 1;
    writer.caption = (char*)epub_alloc(writer.caption_capacity);
    if (!writer.caption) writer.caption_capacity = 0;
    constexpr size_t input_buffer_size = 4096;
    uint8_t* input_buffer = (uint8_t*)epub_alloc(input_buffer_size);
    if (!input_buffer || !prepare_note_hide_offsets()) {
        free(input_buffer);
        free(writer.buffer);
        free(writer.caption);
        fclose(input);
        clear_note_defs(g_notes, g_note_count);
        g_notes = nullptr;
        g_note_count = 0;
        return false;
    }
    bool in_tag = false;
    bool in_entity = false;
    int skip_depth = 0;
    static char tag[4096];
    size_t tag_len = 0;
    char entity[32];
    size_t entity_len = 0;
    uint32_t input_position = 0;
    uint32_t tag_offset = 0;
    int hide_index = 0;

    size_t count;
    while ((count = fread(input_buffer, 1, input_buffer_size, input)) != 0) {
        loading_ui_poll();
        for (size_t i = 0; i < count; ++i) {
            const char c = (char)input_buffer[i];
            if (in_tag) {
                if (c == '>') {
                    tag[tag_len] = 0;
                    while (hide_index < g_note_hide_count &&
                           g_note_hide_offsets[hide_index] < tag_offset) ++hide_index;
                    if (hide_index < g_note_hide_count &&
                        g_note_hide_offsets[hide_index] == tag_offset &&
                        g_footnote_depth == 0 && skip_depth == 0) {
                        g_footnote_depth = 1;
                        ++hide_index;
                    } else handle_tag(&writer, tag, &skip_depth);
                    tag_len = 0;
                    in_tag = false;
                } else if (tag_len + 1 < sizeof(tag)) {
                    tag[tag_len++] = c;
                }
                continue;
            }
            if (c == '<') {
                tag_offset = input_position + (uint32_t)i;
                in_tag = true;
                tag_len = 0;
                continue;
            }
            if (skip_depth > 0 || g_footnote_depth > 0) continue;
            if (in_entity) {
                if (c == ';') {
                    entity[entity_len] = 0;
                    emit_entity(&writer, entity);
                    entity_len = 0;
                    in_entity = false;
                } else if (entity_len + 1 < sizeof(entity) &&
                           !isspace((unsigned char)c)) {
                    entity[entity_len++] = c;
                } else {
                    writer_character(&writer, '&');
                    for (size_t j = 0; j < entity_len; ++j)
                        writer_character(&writer, entity[j]);
                    writer_character(&writer, c);
                    entity_len = 0;
                    in_entity = false;
                }
                continue;
            }
            if (c == '&') {
                in_entity = true;
                entity_len = 0;
            } else {
                writer_character(&writer, c);
            }
        }
        input_position += (uint32_t)count;
    }
    if (writer.caption_depth > 0) {
        writer.caption_depth = 0;
        writer_caption(&writer);
    }
    writer_newline(&writer);
    writer_newline(&writer);
    writer_flush(&writer);
    const uint32_t document_end =
        g_style_output_base + writer_position(&writer);
    finish_font_run(writer);
    for (int i = 0; i < g_decoration_depth; ++i) {
        if (g_decoration_stack[i].flags || g_decoration_stack[i].font_mask)
            append_decoration_span(g_decoration_stack[i].start_offset,
                                   document_end,
                                   g_decoration_stack[i].flags,
                                   g_decoration_stack[i].font_mask, (uint8_t)(i + 1));
    }
    g_decoration_depth = 0;
    free(input_buffer);
    free(writer.buffer);
    free(writer.caption);
    fclose(input);
    clear_note_defs(g_notes, g_note_count);
    g_notes = nullptr;
    g_note_count = 0;
    g_last_xhtml_stream_ms = millis() - stream_start;
    return !writer.write_failed && ferror(output) == 0;
}

bool copy_file_to_stream(const char* path, FILE* output) {
    FILE* input = fopen(path, "rb");
    if (!input) return false;
    uint8_t buffer[4096];
    bool ok = true;
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), input)) != 0) {
        loading_ui_poll();
        if (fwrite(buffer, 1, count, output) != count) { ok = false; break; }
    }
    if (ferror(input)) ok = false;
    fclose(input);
    return ok;
}

bool first_chapter_image(const char* xhtml_path, const char* resource_path,
                         char* image_resource, size_t resource_size) {
    struct stat st = {};
    if (stat(xhtml_path, &st) != 0 || st.st_size <= 0 ||
        st.st_size > (off_t)EPUB_XHTML_LIMIT) return false;
    FILE* file = fopen(xhtml_path, "rb");
    if (!file) return false;
    char* html = (char*)epub_alloc((size_t)st.st_size + 1);
    if (!html) { fclose(file); return false; }
    const size_t got = fread(html, 1, (size_t)st.st_size, file);
    fclose(file);
    html[got] = 0;

    char href[512] = {};
    const char* tag = strcasestr(html, "<img");
    if (tag) {
        const char* end = strchr(tag, '>');
        if (end) extract_attribute(tag, end, "src", href, sizeof(href));
    }
    if (!href[0]) {
        tag = strcasestr(html, "<image");
        if (tag) {
            const char* end = strchr(tag, '>');
            if (end && !extract_attribute(tag, end, "xlink:href", href,
                                           sizeof(href)))
                extract_attribute(tag, end, "href", href, sizeof(href));
        }
    }
    free(html);
    return href[0] && resolve_resource_path(resource_path, href,
                                             image_resource, resource_size);
}

bool write_chapters(const char* path, const uint32_t* offsets, int count) {
    FILE* file = fopen(path, "wb");
    if (!file) return false;
    const ChapterFileHeader header = {
        EPUB_CHAPTER_MAGIC, EPUB_CACHE_VERSION, 0, (uint32_t)count};
    const bool ok = fwrite(&header, 1, sizeof(header), file) == sizeof(header) &&
        (count == 0 || fwrite(offsets, sizeof(uint32_t), count, file) ==
                           (size_t)count);
    fclose(file);
    return ok;
}

bool load_chapters(const char* path) {
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    ChapterFileHeader header = {};
    bool ok = fread(&header, 1, sizeof(header), file) == sizeof(header) &&
              header.magic == EPUB_CHAPTER_MAGIC &&
              header.version == EPUB_CACHE_VERSION && header.count > 0 &&
              header.count <= 4096;
    uint32_t* offsets = nullptr;
    if (ok) {
        offsets = (uint32_t*)epub_alloc(header.count * sizeof(uint32_t));
        ok = offsets && fread(offsets, sizeof(uint32_t), header.count, file) ==
                            header.count;
    }
    fclose(file);
    if (!ok) { free(offsets); return false; }
    g_chapter_offsets = offsets;
    g_chapter_count = (int)header.count;
    return true;
}

bool write_images(const char* path, const ImagePageEntry* entries, int count) {
    FILE* file = fopen(path, "wb");
    if (!file) return false;
    const ChapterFileHeader header = {
        EPUB_IMAGE_MAGIC, EPUB_CACHE_VERSION, 0, (uint32_t)count};
    const bool ok = fwrite(&header, 1, sizeof(header), file) == sizeof(header) &&
        (count == 0 || fwrite(entries, sizeof(ImagePageEntry), count, file) ==
                           (size_t)count);
    fclose(file);
    return ok;
}

bool load_images(const char* path) {
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    ChapterFileHeader header = {};
    bool ok = fread(&header, 1, sizeof(header), file) == sizeof(header) &&
              header.magic == EPUB_IMAGE_MAGIC &&
              header.version == EPUB_CACHE_VERSION && header.count <= 4096;
    ImagePageEntry* entries = nullptr;
    if (ok && header.count) {
        entries = (ImagePageEntry*)epub_alloc(
            header.count * sizeof(ImagePageEntry));
        ok = entries && fread(entries, sizeof(ImagePageEntry), header.count,
                              file) == header.count;
    }
    fclose(file);
    if (!ok) { free(entries); return false; }
    g_image_entries = entries;
    g_image_count = (int)header.count;
    return true;
}

bool write_styles(const char* path) {
    FILE* file = fopen(path, "wb");
    if (!file) return false;
    const StyleFileHeader header = {
        EPUB_STYLE_MAGIC, EPUB_CACHE_VERSION, 0,
        (uint32_t)g_build_style_count,
        (uint32_t)g_build_decoration_count};
    const bool ok = fwrite(&header, 1, sizeof(header), file) == sizeof(header) &&
        (g_build_style_count == 0 ||
         fwrite(g_build_styles, sizeof(ReaderTextStyleSpan),
                g_build_style_count, file) == (size_t)g_build_style_count) &&
        (g_build_decoration_count == 0 ||
         fwrite(g_build_decorations, sizeof(ReaderTextDecorationSpan),
                g_build_decoration_count, file) ==
             (size_t)g_build_decoration_count);
    fclose(file);
    return ok;
}

bool load_styles(const char* path) {
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    StyleFileHeader header = {};
    bool ok = fread(&header, 1, sizeof(header), file) == sizeof(header) &&
              header.magic == EPUB_STYLE_MAGIC &&
              header.version == EPUB_CACHE_VERSION && header.count <= 16384 &&
              header.decoration_count <= 32768;
    ReaderTextStyleSpan* entries = nullptr;
    ReaderTextDecorationSpan* decorations = nullptr;
    if (ok && header.count) {
        entries = (ReaderTextStyleSpan*)epub_alloc(
            header.count * sizeof(ReaderTextStyleSpan));
        ok = entries &&
             fread(entries, sizeof(ReaderTextStyleSpan), header.count, file) ==
                 header.count;
    }
    if (ok && header.decoration_count) {
        decorations = (ReaderTextDecorationSpan*)epub_alloc(
            header.decoration_count * sizeof(ReaderTextDecorationSpan));
        ok = decorations &&
             fread(decorations, sizeof(ReaderTextDecorationSpan),
                   header.decoration_count, file) == header.decoration_count;
    }
    fclose(file);
    if (!ok) {
        free(entries);
        free(decorations);
        return false;
    }
    g_style_entries = entries;
    g_style_count = (int)header.count;
    g_decoration_entries = decorations;
    g_decoration_count = (int)header.decoration_count;
    return true;
}

bool write_toc(const char* path) {
    FILE* file = fopen(path, "wb");
    if (!file) return false;
    uint32_t mapped = 0;
    for (int i = 0; i < g_build_toc_count; ++i)
        if (g_build_toc[i].entry.text_offset != UINT32_MAX) ++mapped;
    const TocFileHeader header = {
        EPUB_TOC_MAGIC, EPUB_CACHE_VERSION, 0, mapped};
    bool ok = fwrite(&header, 1, sizeof(header), file) == sizeof(header);
    for (int i = 0; ok && i < g_build_toc_count; ++i) {
        if (g_build_toc[i].entry.text_offset == UINT32_MAX) continue;
        ok = fwrite(&g_build_toc[i].entry, 1, sizeof(TocEntry), file) ==
             sizeof(TocEntry);
    }
    fclose(file);
    Serial.printf("EPUB: TOC mapped=%u/%d\n", (unsigned)mapped,
                  g_build_toc_count);
    return ok;
}

bool load_toc(const char* path) {
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    TocFileHeader header = {};
    bool ok = fread(&header, 1, sizeof(header), file) == sizeof(header) &&
              header.magic == EPUB_TOC_MAGIC &&
              header.version == EPUB_CACHE_VERSION && header.count <= 4096;
    TocEntry* entries = nullptr;
    if (ok && header.count > 0) {
        entries = (TocEntry*)epub_alloc(header.count * sizeof(TocEntry));
        ok = entries && fread(entries, sizeof(TocEntry), header.count, file) ==
                         header.count;
    }
    fclose(file);
    if (!ok) { free(entries); return false; }
    g_toc_entries = entries;
    g_toc_count = (int)header.count;
    return true;
}

const ManifestItem* find_cover_item(const char* opf,
                                    const ManifestItem* manifest, int count) {
    for (int i = 0; i < count; ++i) {
        if (strstr(manifest[i].properties, "cover-image")) return &manifest[i];
    }
    const char* p = opf;
    while ((p = strstr(p, "<meta")) != nullptr) {
        const char* end = strchr(p, '>');
        if (!end) break;
        char name[64] = {}, content[96] = {};
        if (extract_attribute(p, end, "name", name, sizeof(name)) &&
            strcasecmp(name, "cover") == 0 &&
            extract_attribute(p, end, "content", content, sizeof(content)))
            return find_manifest_item(manifest, count, content);
        p = end + 1;
    }
    return nullptr;
}

void extract_cover(EpubZipArchive& zip, const char* opf_path, const char* opf,
                   const ManifestItem* manifest, int count,
                   const char* cache_dir, char* cover_resource,
                   size_t cover_resource_size) {
    char jpg[512], png[512], resource[512];
    snprintf(jpg, sizeof(jpg), "%s/cover.jpg", cache_dir);
    snprintf(png, sizeof(png), "%s/cover.png", cache_dir);
    remove(jpg);
    remove(png);
    const ManifestItem* cover = find_cover_item(opf, manifest, count);
    if (!cover || !resolve_resource_path(opf_path, cover->href, resource,
                                        sizeof(resource))) return;
    if (cover_resource && cover_resource_size) {
        strncpy(cover_resource, resource, cover_resource_size - 1);
        cover_resource[cover_resource_size - 1] = 0;
    }
    const bool is_png = strstr(cover->media_type, "png") != nullptr ||
                        strcasestr(cover->href, ".png") != nullptr;
    const bool is_jpeg = strstr(cover->media_type, "jpeg") != nullptr ||
                         strstr(cover->media_type, "jpg") != nullptr ||
                         strcasestr(cover->href, ".jpg") != nullptr ||
                         strcasestr(cover->href, ".jpeg") != nullptr;
    if (!is_png && !is_jpeg) return;
    const char* target = is_png ? png : jpg;
    if (zip.extract_to_file(resource, target))
        Serial.printf("EPUB: cover %s\n", resource);
}

bool draw_cover() {
    if (!g_epub_disp || !g_cover_path[0]) return false;
    image_set_apply(g_cover_path, 90,
                    app_settings_gallery_default_linear_gray(), true,
                    app_settings_gallery_floyd_steinberg());
    g_epub_disp->setMode(BB_MODE_4BPP);
    g_epub_disp->fillScreen(0x0F);
    const char* ext = strrchr(g_cover_path, '.');
    const bool ok = ext && strcasecmp(ext, ".png") == 0
        ? img_show_png_cached(*g_epub_disp, g_cover_path)
        : img_show_jpg_cached(*g_epub_disp, g_cover_path);
    if (!ok)
        img_draw_error_placeholder(*g_epub_disp, g_cover_path,
                                   img_get_last_error());
    img_set_force_linear_gray(false);
    img_set_floyd_steinberg(false);
    return true;
}

int image_index_for_page(int page) {
    for (int i = 0; i < g_image_count; ++i)
        if (g_image_pages && g_image_pages[i] == page) return i;
    return -1;
}

bool is_epub_image_page(int page) {
    return image_index_for_page(page) >= 0;
}

bool draw_epub_image_page(int page) {
    const int index = image_index_for_page(page);
    if (index < 0 || !g_epub_disp) return false;
    const char* path = g_image_entries[index].path;
    image_set_apply(path, 90, true, true);
    g_epub_disp->setMode(BB_MODE_4BPP);
    g_epub_disp->fillScreen(0x0F);
    const char* ext = strrchr(path, '.');
    const bool enhance = app_settings_reader_table_enhancement();
    const bool decoded = ext && strcasecmp(ext, ".png") == 0
        ? img_show_png_cached(*g_epub_disp, path, enhance)
        : img_show_jpg_cached(*g_epub_disp, path, enhance);
    if (!decoded) {
        const char* display_name = strrchr(path, '/');
        display_name = display_name ? display_name + 1 : path;
        // New caches retain the original EPUB resource basename after the
        // stable page-NNN- prefix. Old page-NNN.ext caches remain readable.
        if (strncmp(display_name, "page-", 5) == 0 &&
            display_name[5] >= '0' && display_name[5] <= '9' &&
            display_name[6] >= '0' && display_name[6] <= '9' &&
            display_name[7] >= '0' && display_name[7] <= '9' &&
            display_name[8] == '-')
            display_name += 9;
        img_draw_error_placeholder(*g_epub_disp, display_name,
                                   img_get_last_error());
    }
    img_set_force_linear_gray(false);
    Serial.printf("EPUB: render image page %d/%d %s status=%s\n",
                  index + 1, g_image_count, path,
                  decoded ? "ok" : "error-placeholder");
    return true;
}

void show_cover() {
    if (!g_epub_disp) return;
    loading_ui_begin();
    g_epub_disp->setMode(BB_MODE_4BPP);
    const bool restored = reader_document_restore_current_frame();
    img_cache_batch_begin();
    if (!restored) {
        g_epub_disp->fillScreen(0x0F);
        if (!draw_cover()) { img_cache_batch_end(); loading_ui_end(); return; }
    }
    loading_ui_take_shown();
    if (app_refresh_reading_page(*g_epub_disp, CLEAR_FAST) == BBEP_SUCCESS && !restored)
        reader_document_capture_current_frame();
    img_cache_batch_end();
    g_epub_disp->backupPlane();
    loading_ui_end();
}

void write_epub_position() {
    // The cover flag is persistent user state and is saved by reader_document.
}

uint32_t alt_font_signature() {
    uint32_t hash = 2166136261U;
    auto add_file = [&](const char* path) {
        struct stat file = {};
        const bool exists = stat(path, &file) == 0;
        hash = (hash ^ (uint32_t)exists) * 16777619U;
        hash = (hash ^ (uint32_t)file.st_size) * 16777619U;
        hash = (hash ^ (uint32_t)file.st_mtime) * 16777619U;
    };
    hash = (hash ^ (uint32_t)utf8font_font_height(UTF8FONT_BODY)) * 16777619U;
    hash = (hash ^ (uint32_t)utf8font_font_height(UTF8FONT_SMALL)) * 16777619U;
    add_file("/sdcard/font/default_font_80.fdx");
    add_file("/sdcard/font/default_font_72.fdx");
    const VectorFont vector_fonts[] = {
        VECTORFONT_CHINESE_1, VECTORFONT_CHINESE_2, VECTORFONT_ENGLISH};
    for (VectorFont font : vector_fonts) {
        char path[64];
        snprintf(path, sizeof(path), "/sdcard/font/%s", vectorfont_filename(font));
        add_file(path);
    }
    // Zero denotes an EPUB with no font-dependent ALT decisions.
    return hash ? hash : 1;
}

bool cache_is_valid(const char* meta_path, const struct stat& source) {
    FILE* file = fopen(meta_path, "rb");
    if (!file) return false;
    EpubCacheMeta meta = {};
    const bool read_ok = fread(&meta, 1, sizeof(meta), file) == sizeof(meta);
    fclose(file);
    return read_ok && meta.magic == EPUB_CACHE_MAGIC &&
           meta.version == EPUB_CACHE_VERSION &&
           meta.source_size == (uint64_t)source.st_size &&
           meta.source_mtime == (int64_t)source.st_mtime &&
           (!meta.alt_font_signature || meta.alt_font_signature == alt_font_signature());
}

bool write_cache_meta(const char* meta_path, const struct stat& source,
                      uint32_t note_defs, uint32_t note_refs,
                      uint32_t note_matches) {
    EpubCacheMeta meta = {};
    meta.magic = EPUB_CACHE_MAGIC;
    meta.version = EPUB_CACHE_VERSION;
    meta.source_size = source.st_size;
    meta.source_mtime = source.st_mtime;
    meta.note_defs = note_defs;
    meta.note_refs = note_refs;
    meta.note_matches = note_matches;
    meta.alt_font_signature = g_build_alt_font_signature;
    FILE* file = fopen(meta_path, "wb");
    if (!file) return false;
    const bool ok = fwrite(&meta, 1, sizeof(meta), file) == sizeof(meta);
    fclose(file);
    return ok;
}

void log_cached_note_summary(const char* meta_path) {
    FILE* file = fopen(meta_path, "rb");
    if (!file) return;
    EpubCacheMeta meta = {};
    const bool ok = fread(&meta, 1, sizeof(meta), file) == sizeof(meta);
    fclose(file);
    if (!ok || meta.magic != EPUB_CACHE_MAGIC ||
        meta.version != EPUB_CACHE_VERSION) return;
    Serial.printf(
        "EPUB: notes cached defs=%u refs=%u matched=%u missing=%u\n",
        (unsigned)meta.note_defs, (unsigned)meta.note_refs,
        (unsigned)meta.note_matches,
        (unsigned)(meta.note_refs - meta.note_matches));
}

bool build_epub_text_cache(const char* epub_path, const char* cache_dir,
                           const char* text_path, const char* meta_path,
                           const char* chapter_path, const char* toc_path,
                           const char* image_path, const char* style_path,
                           const struct stat& source) {
    const uint32_t build_start = millis();
    g_build_cover_resource[0] = 0;
    g_build_alt_font_signature = 0;
    clear_build_styles();
    clear_css_rules();
    char container_path[512], opf_path[512], chapter_temp[512], chapter_text[512], text_temp[512];
    snprintf(chapter_temp, sizeof(chapter_temp), "%s/chapter.tmp", cache_dir);
    snprintf(chapter_text, sizeof(chapter_text), "%s/chapter.txt.tmp", cache_dir);
    snprintf(text_temp, sizeof(text_temp), "%s/book.tmp", cache_dir);

    EpubZipArchive zip;
    uint32_t phase_start = millis();
    if (!zip.open(epub_path)) {
        Serial.println("EPUB: invalid ZIP container");
        return false;
    }
    Serial.printf("EPUB: timing zip-open=%lums\n",
                  (unsigned long)(millis() - phase_start));

    char* container = nullptr;
    size_t container_size = 0;
    phase_start = millis();
    if (!zip.read_text("META-INF/container.xml", &container, &container_size,
                       EPUB_CONTAINER_LIMIT)) {
        Serial.println("EPUB: cannot read META-INF/container.xml");
        return false;
    }
    if (!parse_container_path(container, container_path,
                              sizeof(container_path))) {
        Serial.printf("EPUB: container.xml has no full-path (%u bytes)\n",
                      (unsigned)container_size);
        free(container);
        return false;
    }
    Serial.printf("EPUB: package %s\n", container_path);
    free(container);
    Serial.printf("EPUB: timing container=%lums bytes=%u\n",
                  (unsigned long)(millis() - phase_start),
                  (unsigned)container_size);

    char* opf = nullptr;
    size_t opf_size = 0;
    phase_start = millis();
    if (!zip.read_text(container_path, &opf, &opf_size, EPUB_OPF_LIMIT)) {
        Serial.printf("EPUB: cannot read OPF %s\n", container_path);
        return false;
    }
    int manifest_count = 0;
    ManifestItem* manifest = parse_manifest(opf, &manifest_count);
    if (!manifest || manifest_count == 0) {
        Serial.println("EPUB: empty manifest");
        free(manifest);
        free(opf);
        return false;
    }
    Serial.printf("EPUB: timing opf-manifest=%lums bytes=%u items=%d\n",
                  (unsigned long)(millis() - phase_start),
                  (unsigned)opf_size, manifest_count);
    collect_stylesheets(zip, container_path, manifest, manifest_count);

    phase_start = millis();
    char cover_resource[512] = {};
    extract_cover(zip, container_path, opf, manifest, manifest_count, cache_dir,
                  cover_resource, sizeof(cover_resource));
    strncpy(g_build_cover_resource, cover_resource,
            sizeof(g_build_cover_resource) - 1);
    g_build_cover_resource[sizeof(g_build_cover_resource) - 1] = 0;
    Serial.printf("EPUB: timing cover-extract=%lums\n",
                  (unsigned long)(millis() - phase_start));

    collect_toc(zip, container_path, opf, manifest, manifest_count);

    collect_cross_file_notes(zip, opf, manifest, manifest_count,
                             container_path);

    FILE* output = fopen(text_temp, "wb");
    if (!output) {
        clear_build_toc();
        clear_cross_notes();
        free(manifest);
        free(opf);
        return false;
    }
    char* output_io_buffer = (char*)epub_alloc(64U * 1024U);
    char* chapter_io_buffer = (char*)epub_alloc(16U * 1024U);
    if (output_io_buffer)
        setvbuf(output, output_io_buffer, _IOFBF, 64U * 1024U);

    int chapters = 0;
    int note_defs_total = g_cross_note_count;
    int note_refs_total = 0;
    int note_matches_total = 0;
    int chapter_capacity = 64;
    uint32_t* chapter_offsets = (uint32_t*)epub_alloc(
        chapter_capacity * sizeof(uint32_t));
    ImagePageEntry* image_entries = (ImagePageEntry*)epub_alloc(
        manifest_count * sizeof(ImagePageEntry));
    int image_count = 0;
    if (!chapter_offsets || !image_entries) {
        free(chapter_offsets); free(image_entries);
        fclose(output); free(output_io_buffer); free(chapter_io_buffer);
        clear_build_toc();
        clear_cross_notes();
        free(manifest); free(opf); remove(text_temp); return false;
    }
    const char* p = opf;
    bool fatal_file_limit = false;
    while ((p = strstr(p, "<itemref")) != nullptr) {
        loading_ui_poll();
        const char* end = strchr(p, '>');
        if (!end) break;
        char idref[96];
        if (extract_attribute(p, end, "idref", idref, sizeof(idref))) {
            const ManifestItem* item = find_manifest_item(
                manifest, manifest_count, idref);
            const bool xhtml = item &&
                (strstr(item->media_type, "html") != nullptr ||
                 strstr(item->href, ".htm") != nullptr ||
                 strstr(item->href, ".xhtml") != nullptr);
            if (xhtml && resolve_resource_path(container_path, item->href,
                                               opf_path, sizeof(opf_path))) {
                if (value_has_token_ci(item->properties, "nav")) {
                    Serial.printf("EPUB: navigation chapter skipped %s\n",
                                  opf_path);
                    p = end + 1;
                    continue;
                }
                if (cross_note_page(opf_path)) {
                    Serial.printf("EPUB: note chapter folded %s\n", opf_path);
                    p = end + 1;
                    continue;
                }
                Serial.printf("EPUB: chapter %s\n", opf_path);
                const uint32_t chapter_start = millis();
                g_last_note_scan_ms = 0;
                g_last_xhtml_stream_ms = 0;
                uint32_t step_start = millis();
                errno = 0;
                const bool extracted = zip.extract_to_file(opf_path, chapter_temp);
                if (!extracted && (errno == EMFILE || errno == ENFILE)) {
                    Serial.printf(
                        "EPUB: fatal open-file limit while extracting %s; "
                        "aborting instead of skipping the remaining chapters\n",
                        opf_path);
                    fatal_file_limit = true;
                    break;
                }
                const uint32_t extract_ms = millis() - step_start;

                if (extracted && looks_like_navigation_document(chapter_temp)) {
                    Serial.printf("EPUB: visible TOC chapter skipped %s\n",
                                  opf_path);
                    remove(chapter_temp);
                    p = end + 1;
                    continue;
                }

                bool flattened = false;
                const int style_count_before = g_build_style_count;
                const long output_position = ftell(output);
                g_style_output_base = (uint32_t)max(0L, output_position) +
                                      (chapters > 0 ? 1U : 0U);
                struct stat flat_stat = {};
                step_start = millis();
                if (extracted) {
                    g_block_depth = 0;
                    FILE* flat = fopen(chapter_text, "wb");
                    if (flat) {
                        if (chapter_io_buffer)
                            setvbuf(flat, chapter_io_buffer, _IOFBF,
                                    16U * 1024U);
                        strncpy(g_current_xhtml_path, opf_path,
                                sizeof(g_current_xhtml_path) - 1);
                        g_current_xhtml_path[sizeof(g_current_xhtml_path) - 1] = 0;
                        flattened = append_xhtml_text(chapter_temp, flat);
                        fclose(flat);
                        flattened = flattened &&
                            stat(chapter_text, &flat_stat) == 0 &&
                            flat_stat.st_size > 0;
                    }
                    note_refs_total += g_last_note_refs;
                    note_matches_total += g_last_note_matches;
                    if (g_last_note_defs > 0 || g_last_note_refs > 0) {
                        Serial.printf(
                            "EPUB: notes %s defs=%d refs=%d matched=%d missing=%d\n",
                            opf_path, g_last_note_defs, g_last_note_refs,
                            g_last_note_matches,
                            g_last_note_refs - g_last_note_matches);
                    }
                }
                const uint32_t flatten_ms = millis() - step_start;

                bool appended = false;
                step_start = millis();
                if (flattened) {
                    if (chapters == chapter_capacity) {
                        const int new_capacity = chapter_capacity * 2;
                        uint32_t* grown = (uint32_t*)ps_realloc(
                            chapter_offsets, new_capacity * sizeof(uint32_t));
                        if (grown) {
                            chapter_offsets = grown;
                            chapter_capacity = new_capacity;
                        }
                        else flattened = false;
                    }
                    if (flattened) {
                        if (chapters > 0) fputc('\f', output);
                        chapter_offsets[chapters] = (uint32_t)ftell(output);
                        appended = copy_file_to_stream(chapter_text, output);
                        if (appended) {
                            const uint32_t base = chapter_offsets[chapters];
                            for (int toc = 0; toc < g_build_toc_count; ++toc) {
                                TocBuildEntry& item = g_build_toc[toc];
                                if (item.map_to_next_content &&
                                    item.entry.text_offset == UINT32_MAX) {
                                    item.entry.text_offset = base;
                                    item.map_to_next_content = false;
                                }
                                if (strcmp(item.resource, opf_path) != 0) continue;
                                if (!item.fragment[0]) item.local_offset = 0;
                                if (item.local_offset != UINT32_MAX)
                                    item.entry.text_offset = base + item.local_offset;
                            }
                            ++chapters;
                        }
                    }
                }
                if (!appended && extracted) {
                    char image_resource[512] = {};
                    const bool found_image = first_chapter_image(
                        chapter_temp, opf_path, image_resource,
                        sizeof(image_resource));
                    const char* image_ext = strrchr(image_resource, '.');
                    const bool is_png = image_ext &&
                        strcasecmp(image_ext, ".png") == 0;
                    const bool is_jpeg = image_ext &&
                        (strcasecmp(image_ext, ".jpg") == 0 ||
                         strcasecmp(image_ext, ".jpeg") == 0);
                    const bool is_cover = cover_resource[0] &&
                        strcmp(image_resource, cover_resource) == 0;
                    if (found_image && (is_png || is_jpeg) && !is_cover) {
                        char original_name[128] = {};
                        const char* resource_name = strrchr(image_resource, '/');
                        resource_name = resource_name ? resource_name + 1
                                                      : image_resource;
                        size_t name_used = 0;
                        for (const char* p = resource_name; *p &&
                             name_used + 1 < sizeof(original_name); ++p) {
                            const unsigned char ch = (unsigned char)*p;
                            const bool forbidden = ch < 0x20 || ch == '<' ||
                                ch == '>' || ch == ':' || ch == '"' ||
                                ch == '/' || ch == '\\' || ch == '|' ||
                                ch == '?' || ch == '*';
                            original_name[name_used++] = forbidden ? '_' : *p;
                        }
                        original_name[name_used] = 0;
                        if (!original_name[0])
                            snprintf(original_name, sizeof(original_name),
                                     "image.%s", is_png ? "png" : "jpg");
                        char cached_image[384];
                        snprintf(cached_image, sizeof(cached_image),
                                 "%s/page-%03d-%s", cache_dir, image_count,
                                 original_name);
                        if (zip.extract_to_file(image_resource, cached_image)) {
                            if (chapters == chapter_capacity) {
                                const int new_capacity = chapter_capacity * 2;
                                uint32_t* grown = (uint32_t*)ps_realloc(
                                    chapter_offsets,
                                    new_capacity * sizeof(uint32_t));
                                if (grown) {
                                    chapter_offsets = grown;
                                    chapter_capacity = new_capacity;
                                }
                            }
                            if (chapters < chapter_capacity &&
                                (chapters == 0 || fputc('\f', output) != EOF)) {
                                const uint32_t base = (uint32_t)ftell(output);
                                if (fputc(' ', output) != EOF) {
                                    chapter_offsets[chapters] = base;
                                    image_entries[image_count].text_offset = base;
                                    strncpy(image_entries[image_count].path,
                                            cached_image,
                                            sizeof(image_entries[image_count].path) - 1);
                                    image_entries[image_count].path[
                                        sizeof(image_entries[image_count].path) - 1] = 0;
                                    for (int toc = 0; toc < g_build_toc_count; ++toc) {
                                        TocBuildEntry& toc_item = g_build_toc[toc];
                                        if (toc_item.map_to_next_content &&
                                            toc_item.entry.text_offset == UINT32_MAX) {
                                            toc_item.entry.text_offset = base;
                                            toc_item.map_to_next_content = false;
                                        }
                                        if (strcmp(toc_item.resource, opf_path) == 0)
                                            toc_item.entry.text_offset = base;
                                    }
                                    ++image_count;
                                    ++chapters;
                                    appended = true;
                                    Serial.printf("EPUB: image page %s -> %s\n",
                                                  image_resource, cached_image);
                                }
                            }
                        }
                    }
                }
                if (!appended) g_build_style_count = style_count_before;
                const uint32_t append_ms = millis() - step_start;
                Serial.printf(
                    "EPUB: timing chapter extract=%lums flatten=%lums "
                    "note-scan=%lums stream=%lums append=%lums total=%lums "
                    "out=%lld status=%s %s\n",
                    (unsigned long)extract_ms, (unsigned long)flatten_ms,
                    (unsigned long)g_last_note_scan_ms,
                    (unsigned long)g_last_xhtml_stream_ms,
                    (unsigned long)append_ms,
                    (unsigned long)(millis() - chapter_start),
                    (long long)flat_stat.st_size,
                    appended ? "ok" : "skip", opf_path);
                if (!appended) {
                    Serial.printf("EPUB: skipped unreadable chapter %s\n", opf_path);
                    // Many EPUBs put a volume-title image in its own spine
                    // document and point the NCX entry at that image-only
                    // file. Until inline images are paginated, keep the TOC
                    // entry and send it to the next readable spine document.
                    for (int toc = 0; toc < g_build_toc_count; ++toc) {
                        TocBuildEntry& item = g_build_toc[toc];
                        if (item.entry.text_offset == UINT32_MAX &&
                            strcmp(item.resource, opf_path) == 0)
                            item.map_to_next_content = true;
                    }
                }
                remove(chapter_temp);
                remove(chapter_text);
            }
        }
        p = end + 1;
    }
    fclose(output);
    free(output_io_buffer);
    free(chapter_io_buffer);
    free(manifest);
    free(opf);
    zip.close();
    clear_css_rules();
    clear_cross_notes();

    if (fatal_file_limit || chapters == 0) {
        remove(text_temp);
        free(chapter_offsets);
        free(image_entries);
        clear_build_toc();
        clear_build_styles();
        Serial.println(fatal_file_limit
            ? "EPUB: cache build aborted by open-file limit"
            : "EPUB: no readable spine chapters");
        return false;
    }

    phase_start = millis();
    remove(text_path);
    if (rename(text_temp, text_path) != 0 ||
        !write_chapters(chapter_path, chapter_offsets, chapters) ||
        !write_toc(toc_path) ||
        !write_images(image_path, image_entries, image_count) ||
        !write_styles(style_path) ||
        !write_cache_meta(meta_path, source, note_defs_total, note_refs_total,
                          note_matches_total)) {
        remove(text_temp);
        remove(text_path);
        remove(meta_path);
        remove(chapter_path);
        remove(toc_path);
        remove(image_path);
        remove(style_path);
        free(chapter_offsets);
        free(image_entries);
        clear_build_toc();
        clear_build_styles();
        return false;
    }
    free(chapter_offsets);
    free(image_entries);
    clear_build_toc();
    Serial.printf("EPUB: cached heading spans=%d\n", g_build_style_count);
    clear_build_styles();
    Serial.printf("EPUB: timing cache-finalize=%lums\n",
                  (unsigned long)(millis() - phase_start));
    Serial.printf("EPUB: notes total defs=%d refs=%d matched=%d missing=%d\n",
                  note_defs_total, note_refs_total, note_matches_total,
                  note_refs_total - note_matches_total);
    Serial.printf("EPUB: cached %d chapters\n", chapters);
    Serial.printf("EPUB: cached %d image pages\n", image_count);
    Serial.printf("EPUB: timing build-total=%lums\n",
                  (unsigned long)(millis() - build_start));
    return true;
}

} // namespace

bool draw_epub_inline_image(const char* resource, int x, int y,
                            int width, int height);
bool size_epub_inline_image(const char* resource, int* width, int* height);

void reader_epub_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_epub_disp = &disp;
    reader_txt_init(disp, x, y, max_w, line_h);
}

void reader_epub_set_storage_id(const char* book_id) {
    if (!book_id) book_id = "";
    strncpy(g_storage_id, book_id, sizeof(g_storage_id) - 1);
    g_storage_id[sizeof(g_storage_id) - 1] = 0;
    reader_txt_set_storage_id(g_storage_id);
}

bool reader_epub_open(const char* epub_path) {
    const uint32_t open_start = millis();
    const bool force_cache_rebuild = g_force_cache_rebuild;
    g_force_cache_rebuild = false;
    reader_epub_close();
    struct stat source = {};
    if (!epub_path || stat(epub_path, &source) != 0) return false;

    if (!g_storage_id[0]) {
        Serial.println("EPUB: missing path-independent storage id");
        return false;
    }
    char cache_dir[512], meta_path[512], index_path[512];
    snprintf(cache_dir, sizeof(cache_dir), "%s/%s/epub", reader_storage_cache_root(),
             g_storage_id);
    strncpy(g_epub_source_path, epub_path, sizeof(g_epub_source_path) - 1);
    g_epub_source_path[sizeof(g_epub_source_path) - 1] = 0;
    strncpy(g_inline_cache_dir, cache_dir, sizeof(g_inline_cache_dir) - 1);
    g_inline_cache_dir[sizeof(g_inline_cache_dir) - 1] = 0;
    memset(g_inline_slot_resource, 0, sizeof(g_inline_slot_resource));
    snprintf(g_cache_text_path, sizeof(g_cache_text_path), "%s/book.txt",
             cache_dir);
    snprintf(meta_path, sizeof(meta_path), "%s/source.meta", cache_dir);
    snprintf(g_chapter_path, sizeof(g_chapter_path), "%s/chapters.bin", cache_dir);
    snprintf(g_toc_path, sizeof(g_toc_path), "%s/toc.bin", cache_dir);
    snprintf(g_image_path, sizeof(g_image_path), "%s/images.bin", cache_dir);
    snprintf(g_style_path, sizeof(g_style_path), "%s/styles.bin", cache_dir);
    snprintf(index_path, sizeof(index_path),
             "%s/%s/pages.idx", reader_storage_cache_root(), g_storage_id);
    if (!mkdir_p(cache_dir)) return false;

    struct stat cached_text = {};
    const uint32_t cache_check_start = millis();
    const bool valid = !force_cache_rebuild &&
                       cache_is_valid(meta_path, source) &&
                       stat(g_cache_text_path, &cached_text) == 0 &&
                       cached_text.st_size > 0 &&
                       stat(g_chapter_path, &cached_text) == 0 &&
                       stat(g_toc_path, &cached_text) == 0 &&
                       stat(g_image_path, &cached_text) == 0 &&
                       stat(g_style_path, &cached_text) == 0;
    Serial.printf("EPUB: timing cache-check=%lums valid=%d\n",
                  (unsigned long)(millis() - cache_check_start), valid ? 1 : 0);
    if (!valid) {
        // The TXT paginator has its own persistent index. Invalidate it whenever
        // the flattened EPUB text is rebuilt so stale byte offsets cannot leak.
        struct stat old_index = {};
        if (stat(index_path, &old_index) == 0 && S_ISREG(old_index.st_mode))
            loading_ui_promote(LOADING_UI_INDEX_UPGRADE, epub_path);
        remove(index_path);
        if (stat(epub_path, &source) != 0 ||
            !build_epub_text_cache(epub_path, cache_dir, g_cache_text_path,
                                   meta_path, g_chapter_path, g_toc_path,
                                   g_image_path, g_style_path,
                                   source)) {
            g_cache_text_path[0] = 0;
            return false;
        }
    } else {
        Serial.printf("EPUB: cache hit %s\n", g_cache_text_path);
        log_cached_note_summary(meta_path);
    }
    char cover_jpg[512], cover_png[512];
    snprintf(cover_jpg, sizeof(cover_jpg), "%s/cover.jpg", cache_dir);
    snprintf(cover_png, sizeof(cover_png), "%s/cover.png", cache_dir);
    struct stat cover_stat = {};
    const char* cover = stat(cover_jpg, &cover_stat) == 0 ? cover_jpg :
                        (stat(cover_png, &cover_stat) == 0 ? cover_png : nullptr);
    if (cover) {
        strncpy(g_cover_path, cover, sizeof(g_cover_path) - 1);
        g_cover_path[sizeof(g_cover_path) - 1] = 0;
    }
    reader_txt_set_page_number_offset(g_cover_path[0] ? 1 : 0);
    if (!load_chapters(g_chapter_path) || !load_toc(g_toc_path) ||
        !load_images(g_image_path) || !load_styles(g_style_path)) {
        reader_epub_close();
        return false;
    }
    reader_txt_set_style_spans(g_style_entries, g_style_count);
    reader_txt_set_decoration_spans(g_decoration_entries,
                                    g_decoration_count);
    // Pagination must see the same image dimensions as the drawing pass.
    reader_txt_set_inline_image_callbacks(draw_epub_inline_image,
                                          size_epub_inline_image);
    if (!reader_txt_open(g_cache_text_path)) {
        reader_epub_close();
        return false;
    }
    g_chapter_pages = (int*)epub_alloc(g_chapter_count * sizeof(int));
    if (!g_chapter_pages) {
        reader_epub_close();
        return false;
    }
    for (int i = 0; i < g_chapter_count; ++i)
        g_chapter_pages[i] = reader_txt_page_for_offset(g_chapter_offsets[i]);
    if (g_image_count > 0) {
        g_image_pages = (int*)epub_alloc(g_image_count * sizeof(int));
        if (!g_image_pages) {
            reader_epub_close();
            return false;
        }
        for (int i = 0; i < g_image_count; ++i)
            g_image_pages[i] = reader_txt_page_for_offset(
                g_image_entries[i].text_offset);
    }
    if (g_toc_count > 0) {
        g_toc_pages = (int*)epub_alloc(g_toc_count * sizeof(int));
        if (!g_toc_pages) {
            reader_epub_close();
            return false;
        }
        for (int i = 0; i < g_toc_count; ++i)
            g_toc_pages[i] = reader_txt_page_for_offset(
                g_toc_entries[i].text_offset);
    }
    reader_txt_set_external_page_callbacks(is_epub_image_page,
                                           draw_epub_image_page);


    // A new book opens on its cover. Persistent restoration happens in the
    // document layer after the disposable caches have been loaded.
    g_on_cover = g_cover_path[0] && reader_txt_current_page() == 0;
    Serial.printf("EPUB: mapped %d chapters, toc=%d, images=%d, cover=%s\n",
                  g_chapter_count, g_toc_count, g_image_count,
                  g_cover_path[0] ? "yes" : "no");
    Serial.printf("EPUB: timing open-total-before-render=%lums\n",
                  (unsigned long)(millis() - open_start));
    return true;
}

void reader_epub_close() {
    reader_txt_set_external_page_callbacks(nullptr, nullptr);
    reader_txt_set_inline_image_callbacks(nullptr, nullptr);
    reader_txt_set_style_spans(nullptr, 0);
    reader_txt_set_decoration_spans(nullptr, 0);
    reader_txt_close();
    free(g_chapter_offsets);
    free(g_chapter_pages);
    free(g_toc_entries);
    free(g_toc_pages);
    free(g_image_entries);
    free(g_image_pages);
    free(g_style_entries);
    free(g_decoration_entries);
    g_chapter_offsets = nullptr;
    g_chapter_pages = nullptr;
    g_chapter_count = 0;
    g_toc_entries = nullptr;
    g_toc_pages = nullptr;
    g_toc_count = 0;
    g_image_entries = nullptr;
    g_image_pages = nullptr;
    g_image_count = 0;
    g_style_entries = nullptr;
    g_style_count = 0;
    g_decoration_entries = nullptr;
    g_decoration_count = 0;
    g_on_cover = false;
    g_cache_text_path[0] = 0;
    g_chapter_path[0] = 0;
    g_toc_path[0] = 0;
    g_image_path[0] = 0;
    g_style_path[0] = 0;
    g_cover_path[0] = 0;
    g_epub_source_path[0] = 0;
    g_inline_cache_dir[0] = 0;
    memset(g_inline_slot_resource, 0, sizeof(g_inline_slot_resource));
}

bool reader_epub_rebuild_index() {
    if (!g_epub_source_path[0]) return false;
    const uint32_t offset = reader_epub_current_offset();
    const uint32_t flags = reader_epub_position_flags();
    char source_path[sizeof(g_epub_source_path)] = {};
    strncpy(source_path, g_epub_source_path, sizeof(source_path) - 1);

    g_force_cache_rebuild = true;
    reader_epub_close();
    if (!reader_epub_open(source_path)) {
        g_force_cache_rebuild = false;
        return false;
    }
    const bool restored = reader_epub_restore_location(offset, flags);
    Serial.printf("EPUB: rebuilt index offset=%u flags=%u page=%d restored=%d\n",
                  (unsigned)offset, (unsigned)flags,
                  reader_epub_current_page(), restored ? 1 : 0);
    return restored;
}

void reader_epub_next_page() {
    if (g_on_cover) {
        g_on_cover = false;
        write_epub_position();
        reader_txt_show_current();
    } else reader_txt_next_page();
}
void reader_epub_prev_page() {
    if (!g_on_cover && g_cover_path[0] && reader_txt_current_page() == 0) {
        g_on_cover = true;
        write_epub_position();
        show_cover();
    } else if (!g_on_cover) reader_txt_prev_page();
}
void reader_epub_move_pages(int delta) {
    if (delta == 0) return;
    const int cover_pages = g_cover_path[0] ? 1 : 0;
    int target = reader_epub_current_page() + delta;
    if (target < 0) target = 0;
    if (target >= reader_epub_total_pages()) target = reader_epub_total_pages() - 1;
    if (cover_pages && target == 0) {
        if (!g_on_cover) { g_on_cover = true; write_epub_position(); show_cover(); }
        return;
    }
    g_on_cover = false;
    write_epub_position();
    reader_txt_jump_page(target - cover_pages);
}
void reader_epub_render() {
    if (g_on_cover) draw_cover();
    else if (!draw_epub_image_page(reader_txt_current_page())) reader_txt_render();
}
void reader_epub_render_screenshot() {
    if (g_on_cover) draw_cover();
    else if (!draw_epub_image_page(reader_txt_current_page()))
        reader_txt_render_screenshot();
}
void reader_epub_show_current() { if (g_on_cover) show_cover(); else reader_txt_show_current(); }
void reader_epub_pre_render() { if (!g_on_cover) reader_txt_pre_render(); }
void reader_epub_save_progress() { reader_txt_save_page(); write_epub_position(); }
int reader_epub_current_page() {
    return g_on_cover ? 0 : reader_txt_current_page() + (g_cover_path[0] ? 1 : 0);
}
int reader_epub_total_pages() {
    return reader_txt_total_pages() + (g_cover_path[0] ? 1 : 0);
}
const char* reader_epub_current_image_path() {
    if (g_on_cover) return g_cover_path;
    const int index = image_index_for_page(reader_txt_current_page());
    return index >= 0 ? g_image_entries[index].path : "";
}
uint32_t reader_epub_reading_time_sec() {
    return reader_txt_reading_time_sec();
}
int reader_epub_bookmark_page(int slot) {
    const int page = reader_txt_bookmark_page(slot);
    return page < 0 ? -1 : page + (g_cover_path[0] ? 1 : 0);
}
bool reader_epub_bookmark_set_current(int slot) {
    if (g_on_cover) return false;
    return reader_txt_bookmark_set_current(slot);
}
bool reader_epub_bookmark_jump(int slot) {
    if (!reader_txt_bookmark_jump(slot)) return false;
    g_on_cover = false;
    write_epub_position();
    return true;
}

uint32_t reader_epub_current_offset() {
    return g_on_cover ? 0 : reader_txt_current_offset();
}

uint32_t reader_epub_position_flags() {
    return g_on_cover ? 1U
                      : ((uint32_t)reader_txt_current_note_offset() << 1);
}

bool prepare_epub_inline_image(const char* resource, char* path,
                               size_t path_size) {
    if (!resource || !resource[0] || !g_epub_disp ||
        !g_epub_source_path[0] || !g_inline_cache_dir[0] ||
        !path || path_size == 0) return false;
    const uint32_t hash = css_path_hash(resource);
    const int slot = (int)(hash % 16U);
    const char* ext = strrchr(resource, '.');
    const bool png = ext && strcasecmp(ext, ".png") == 0;
    snprintf(path, path_size, "%s/inline-%02d.%s",
             g_inline_cache_dir, slot, png ? "png" : "jpg");
    struct stat cached = {};
    if (strcmp(g_inline_slot_resource[slot], resource) != 0 ||
        stat(path, &cached) != 0 || !S_ISREG(cached.st_mode)) {
        img_clear_caches(path, false);
        remove(path);
        EpubZipArchive zip;
        if (!zip.open(g_epub_source_path) ||
            !zip.extract_to_file(resource, path)) return false;
        strncpy(g_inline_slot_resource[slot], resource,
                sizeof(g_inline_slot_resource[slot]) - 1);
        g_inline_slot_resource[slot]
            [sizeof(g_inline_slot_resource[slot]) - 1] = 0;
    }
    return true;
}

bool size_epub_inline_image(const char* resource, int* width, int* height) {
    char path[544] = {};
    return prepare_epub_inline_image(resource, path, sizeof(path)) &&
           img_get_dimensions(path, width, height);
}

bool draw_epub_inline_image(const char* resource, int x, int y,
                            int width, int height) {
    char path[544] = {};
    if (!prepare_epub_inline_image(resource, path, sizeof(path))) return false;
    const char* ext = strrchr(resource, '.');
    const bool png = ext && strcasecmp(ext, ".png") == 0;
    image_set_apply(path, 90,
                    app_settings_gallery_default_linear_gray(), true,
                    app_settings_gallery_floyd_steinberg());
    img_set_cache_variant("epub-inline");
    img_set_max_upscale(4);
    img_set_target_rect(x, y, width, height);
    const bool enhance = app_settings_reader_table_enhancement();
    const bool ok = png ? img_show_png_cached(*g_epub_disp, path, enhance)
                        : img_show_jpg_cached(*g_epub_disp, path, enhance);
    img_clear_target_rect();
    img_set_max_upscale(0);
    img_set_cache_variant(nullptr);
    img_set_force_linear_gray(false);
    img_set_floyd_steinberg(false);
    return ok;
}

namespace {

void writer_caption(TextWriter* writer) {
    if (!writer || !writer->caption || writer->caption_used == 0) return;
    const uint16_t length = (uint16_t)min(writer->caption_used,
                                         (size_t)EPUB_CAPTION_TEXT_LIMIT);
    const uint8_t header[5] = {0x1a, 'C', 'P',
        (uint8_t)(length & 0xff), (uint8_t)(length >> 8)};
    writer->pending_space = false;
    writer->pending_segment_break = false;
    writer_raw_bytes(writer, (const char*)header, sizeof(header));
    writer_raw_bytes(writer, writer->caption, length);
    writer->have_text = true;
    writer->trailing_newlines = 0;
    writer->caption_used = 0;
    writer->caption[0] = 0;
    writer->caption_pending_space = false;
}

int attribute_pixels(const char* value) {
    if (!value) return 0;
    while (*value && !isdigit((unsigned char)*value)) ++value;
    if (!*value) return 0;
    char* end = nullptr;
    const long pixels = strtol(value, &end, 10);
    while (end && isspace((unsigned char)*end)) ++end;
    if (end && *end && strncasecmp(end, "px", 2) != 0) return 0;
    return pixels > 0 && pixels <= 65535 ? (int)pixels : 0;
}

bool image_class_is_inline(const char* classes) {
    static const char* const names[] = {
        "pic-s", "gaiji", "gaiji-img", "gaiji-image", "glyph",
        "char", "character", "moji", "inline", "inline-img",
        "inline-image", "inlineimg", "emoji", "math-inline"};
    for (const char* name : names)
        if (class_has(classes, name, strlen(name))) return true;
    return false;
}

bool image_is_explicitly_inline(const char* tag, const char* tag_end,
                                const char* classes, const char* style,
                                const char* height_value) {
    CssRule inline_rule = {};
    if (style && style[0])
        parse_css_declarations(style, style + strlen(style), &inline_rule);
    if (height_value && height_value[0]) {
        char declaration[96] = {};
        snprintf(declaration, sizeof(declaration), "height:%s", height_value);
        parse_css_declarations(declaration,
                               declaration + strlen(declaration),
                               &inline_rule);
    }
    if (inline_rule.properties & CSS_IMAGE_BLOCK) return false;
    if (inline_rule.properties & CSS_IMAGE_INLINE) return true;

    int best_specificity = -1;
    int best_order = -1;
    bool result = false;
    for (int i = 0; i < g_css_rule_count; ++i) {
        const CssRule& rule = g_css_rules[i];
        if (!css_stylesheet_active(rule.stylesheet_hash) ||
            !(rule.properties & (CSS_IMAGE_INLINE | CSS_IMAGE_BLOCK)) ||
            !css_selector_matches(rule.selector, "img", classes, ""))
            continue;
        if ((int)rule.specificity > best_specificity ||
            ((int)rule.specificity == best_specificity &&
             (int)rule.order >= best_order)) {
            result = (rule.properties & CSS_IMAGE_BLOCK) == 0 &&
                     (rule.properties & CSS_IMAGE_INLINE) != 0;
            best_specificity = rule.specificity;
            best_order = rule.order;
        }
    }
    if (best_specificity >= 0) return result;

    char marker[24] = {};
    if ((extract_attribute(tag, tag_end, "data-inline", marker,
                           sizeof(marker)) ||
         extract_attribute(tag, tag_end, "data-wr-inline", marker,
                           sizeof(marker))) &&
        (!marker[0] || strcasecmp(marker, "false") != 0)) return true;
    return image_class_is_inline(classes);
}

uint32_t rare_ideograph_alt(const char* alt, size_t length) {
    const char* end = alt + length;
    while (alt < end && isspace((unsigned char)*alt)) ++alt;
    while (alt < end && isspace((unsigned char)end[-1])) --end;
    if (alt == end) return 0;

    uint32_t cp = 0;
    if (end - alt >= 4 && alt[0] == '&' && alt[1] == '#' && end[-1] == ';') {
        const bool hex = alt[2] == 'x' || alt[2] == 'X';
        for (const char* digit = alt + (hex ? 3 : 2); digit < end - 1; ++digit) {
            const int value = hex_value(*digit);
            if (value < 0 || (!hex && value >= 10)) return 0;
            cp = cp * (hex ? 16 : 10) + (uint32_t)value;
            if (cp > 0x10ffff) return 0;
        }
    } else {
        const uint8_t bytes = utf8_char_length((uint8_t)*alt);
        if (bytes != end - alt) return 0;
        cp = decode_utf8_to_codepoint(alt, bytes);
    }

    // Use the assigned CJK Unified Ideograph extensions (Unicode 17.0).
    return ((cp >= 0x3400 && cp <= 0x4dbf) ||
            (cp >= 0x20000 && cp <= 0x2a6df) ||
            (cp >= 0x2a700 && cp <= 0x2b81d) ||
            (cp >= 0x2b820 && cp <= 0x2cead) ||
            (cp >= 0x2ceb0 && cp <= 0x2ebe0) ||
            (cp >= 0x2ebf0 && cp <= 0x2ee5d) ||
            (cp >= 0x30000 && cp <= 0x3134a) ||
            (cp >= 0x31350 && cp <= 0x33479)) ? cp : 0;
}

bool alt_glyph_supported(uint32_t cp) {
    const DecorationContext* style = g_decoration_depth
        ? &g_decoration_stack[g_decoration_depth - 1] : nullptr;
    if (style && style->vector_px)
        return vectorfont_glyph_advance(cp, style->vector_px) > 0;

    const uint8_t previous_font = utf8font_current_font();
    if (!(style && utf8font_select_font(style->font_id)) &&
        !utf8font_select_font(UTF8FONT_BODY)) return false;
    const bool has_bitmap = utf8font_find_glyph(cp);
    const int height = utf8font_font_height(utf8font_current_font());
    utf8font_select_font(previous_font);
    return has_bitmap || (height > 0 && vectorfont_reader_glyph(cp, height));
}

void writer_image(TextWriter* writer, const char* tag,
                  const char* tag_end) {
    char href[512] = {};
    if (!extract_attribute(tag, tag_end, "src", href, sizeof(href)) &&
        !extract_attribute(tag, tag_end, "xlink:href", href, sizeof(href)))
        return;
    char resource[512] = {};
    if (!resolve_resource_path(g_current_xhtml_path, href, resource,
                               sizeof(resource))) return;
    // The reader already presents the package cover as its own leading page.
    // Suppress the common cover.xhtml spine wrapper so it is not shown twice.
    if (g_build_cover_resource[0] &&
        strcmp(resource, g_build_cover_resource) == 0) return;

    char width_value[64] = {}, height_value[64] = {}, ratio_value[64] = {};
    char style[256] = {};
    char classes[160] = {};
    char alt[512] = {};
    extract_attribute(tag, tag_end, "width", width_value,
                      sizeof(width_value));
    extract_attribute(tag, tag_end, "height", height_value,
                      sizeof(height_value));
    if (!width_value[0])
        extract_attribute(tag, tag_end, "data-w", width_value,
                          sizeof(width_value));
    extract_attribute(tag, tag_end, "data-ratio", ratio_value,
                      sizeof(ratio_value));
    extract_attribute(tag, tag_end, "style", style, sizeof(style));
    extract_attribute(tag, tag_end, "class", classes, sizeof(classes));
    const bool inline_image = image_is_explicitly_inline(
        tag, tag_end, classes, style, height_value);
    if (inline_image && extract_attribute(tag, tag_end, "alt", alt, sizeof(alt))) {
        const size_t length = strlen(alt);
        const uint32_t cp = length < sizeof(alt) - 1 ? rare_ideograph_alt(alt, length) : 0;
        if (cp) {
            if (!g_build_alt_font_signature) g_build_alt_font_signature = alt_font_signature();
            if (alt_glyph_supported(cp)) {
                writer_codepoint(writer, cp);
                return;
            }
        }
    }
    int source_w = attribute_pixels(width_value);
    int source_h = attribute_pixels(height_value);
    if (source_w <= 0 && style[0]) {
        const char* value = strcasestr(style, "width");
        if (value) source_w = attribute_pixels(value + 5);
    }
    if (source_h <= 0 && style[0]) {
        const char* value = strcasestr(style, "height");
        if (value) source_h = attribute_pixels(value + 6);
    }
    if (source_w > 0 && source_h <= 0 && ratio_value[0]) {
        const float ratio = strtof(ratio_value, nullptr);
        if (ratio > 0.0f) source_h = max(1, (int)(source_w * ratio + 0.5f));
    }
    source_w = min(65535, max(0, source_w));
    source_h = min(65535, max(0, source_h));
    const size_t path_size = min(strlen(resource), (size_t)65535);
    const uint8_t header[10] = {0x1b, 'I', 'M',
        (uint8_t)(source_w & 0xff), (uint8_t)(source_w >> 8),
        (uint8_t)(source_h & 0xff), (uint8_t)(source_h >> 8),
        (uint8_t)(path_size & 0xff), (uint8_t)(path_size >> 8),
        (uint8_t)(inline_image ? 1 : 0)};
    if (!inline_image) writer_newline(writer);
    writer->pending_space = false;
    writer->pending_segment_break = false;
    writer_raw_bytes(writer, (const char*)header, sizeof(header));
    writer_raw_bytes(writer, resource, path_size);
    writer->have_text = true;
    writer->trailing_newlines = 0;
    if (!inline_image) writer_newline(writer);
}

} // namespace

bool reader_epub_restore_location(uint32_t offset, uint32_t flags) {
    if ((flags & 1U) && g_cover_path[0]) {
        g_on_cover = true;
        return true;
    }
    g_on_cover = false;
    return reader_txt_restore_position(offset, (uint16_t)(flags >> 1));
}

bool reader_epub_jump_location(uint32_t offset, uint32_t flags) {
    if ((flags & 1U) && g_cover_path[0]) {
        const bool changed = !g_on_cover;
        g_on_cover = true;
        if (changed) show_cover();
        return true;
    }
    g_on_cover = false;
    return reader_txt_jump_position(offset, (uint16_t)(flags >> 1));
}

int reader_epub_page_for_location(uint32_t offset, uint32_t flags) {
    if ((flags & 1U) && g_cover_path[0]) return 0;
    const int page = reader_txt_page_for_position(
        offset, (uint16_t)(flags >> 1));
    return page < 0 ? -1 : page + (g_cover_path[0] ? 1 : 0);
}

static bool toc_is_leaf(int index) {
    if (!g_toc_entries || index < 0 || index >= g_toc_count) return false;
    return index + 1 >= g_toc_count ||
           g_toc_entries[index + 1].depth <= g_toc_entries[index].depth;
}

static int leaf_toc_count() {
    int count = 0;
    int previous_page = -1;
    for (int i = 0; i < g_toc_count; ++i) {
        if (!toc_is_leaf(i)) continue;
        const int page = g_toc_pages ? g_toc_pages[i] : -1;
        if (page < 0 || page == previous_page) continue;
        previous_page = page;
        ++count;
    }
    return count;
}

static int chapter_navigation_toc_count() {
    const int count = leaf_toc_count();
    // Some EPUBs contain only a book-title entry in toc.ncx even though the
    // spine has many separate content documents.  Such a degenerate TOC is
    // not useful for previous/next chapter navigation, so retain it for the
    // TOC panel but use the spine boundaries for chapter movement.
    return count == 1 && g_chapter_count > 1 ? 0 : count;
}

static bool use_spine_chapter_fallback() {
    return leaf_toc_count() == 1 && g_chapter_count > 1;
}

static int leaf_toc_index(int ordinal) {
    int previous_page = -1;
    for (int i = 0, current = 0; i < g_toc_count; ++i) {
        if (!toc_is_leaf(i)) continue;
        const int page = g_toc_pages ? g_toc_pages[i] : -1;
        if (page < 0 || page == previous_page) continue;
        previous_page = page;
        if (current++ == ordinal) return i;
    }
    return -1;
}

int reader_epub_chapter_count() {
    const int toc_chapters = chapter_navigation_toc_count();
    return toc_chapters > 0 ? toc_chapters : g_chapter_count;
}

int reader_epub_current_chapter() {
    if (g_on_cover) return -1;
    const int page = reader_txt_current_page();
    const int toc_chapters = chapter_navigation_toc_count();
    if (toc_chapters > 0 && g_toc_pages) {
        int current = -1;
        int ordinal = 0;
        int previous_page = -1;
        for (int i = 0; i < g_toc_count; ++i) {
            if (!toc_is_leaf(i)) continue;
            const int target_page = g_toc_pages[i];
            if (target_page < 0 || target_page == previous_page) continue;
            previous_page = target_page;
            if (g_toc_pages[i] > page) break;
            current = ordinal++;
        }
        return current;
    }
    if (!g_chapter_pages || g_chapter_count == 0) return -1;
    int current = 0;
    for (int i = 1; i < g_chapter_count; ++i) {
        if (g_chapter_pages[i] > page) break;
        current = i;
    }
    return current;
}

bool reader_epub_move_chapters(int delta) {
    if (delta == 0) return false;
    const int toc_chapters = chapter_navigation_toc_count();
    if (toc_chapters > 0 && g_toc_pages) {
        if (g_on_cover && delta < 0) return false;
        int current = reader_epub_current_chapter();
        if (current < 0) current = delta > 0 ? -1 : 0;
        int target = current + delta;
        if (target < 0) target = 0;
        if (target >= toc_chapters) target = toc_chapters - 1;
        if (!g_on_cover && target == current) return false;
        const int toc_index = leaf_toc_index(target);
        if (toc_index < 0) return false;
        g_on_cover = false;
        write_epub_position();
        Serial.printf(
            "EPUB: jump chapter %d/%d toc=%d page=%d title=%s\n",
            target + 1, toc_chapters, toc_index + 1,
            g_toc_pages[toc_index] + 1, g_toc_entries[toc_index].title);
        reader_txt_set_footer_chapter_once(g_toc_entries[toc_index].title);
        reader_txt_skip_pre_render_once();
        reader_txt_invalidate_pre_render();
        return reader_txt_jump_page(g_toc_pages[toc_index]);
    }

    if (!g_chapter_pages || g_chapter_count == 0) return false;
    if (g_on_cover && delta < 0) return false;
    int current = reader_epub_current_chapter();
    if (current < 0) current = delta > 0 ? -1 : 0;
    int target = current + delta;
    if (target < 0) target = 0;
    if (target >= g_chapter_count) target = g_chapter_count - 1;
    if (!g_on_cover && target == current) return false;
    g_on_cover = false;
    write_epub_position();
    Serial.printf("EPUB: jump chapter %d/%d page %d\n", target + 1,
                  g_chapter_count, g_chapter_pages[target] + 1);
    char chapter_label[48];
    snprintf(chapter_label, sizeof(chapter_label), "Chapter %d", target + 1);
    reader_txt_set_footer_chapter_once(chapter_label);
    reader_txt_skip_pre_render_once();
    reader_txt_invalidate_pre_render();
    return reader_txt_jump_page(g_chapter_pages[target]);
}

int reader_epub_toc_count() {
    return use_spine_chapter_fallback() ? g_chapter_count : g_toc_count;
}

const char* reader_epub_toc_title(int index) {
    if (use_spine_chapter_fallback()) {
        static char title[48];
        if (index < 0 || index >= g_chapter_count) return "";
        snprintf(title, sizeof(title), "Chapter %d", index + 1);
        return title;
    }
    return g_toc_entries && index >= 0 && index < g_toc_count
        ? g_toc_entries[index].title : "";
}

int reader_epub_toc_depth(int index) {
    if (use_spine_chapter_fallback()) return 0;
    return g_toc_entries && index >= 0 && index < g_toc_count
        ? g_toc_entries[index].depth : 0;
}

int reader_epub_toc_page(int index) {
    if (use_spine_chapter_fallback()) {
        return g_chapter_pages && index >= 0 && index < g_chapter_count
            ? g_chapter_pages[index] + (g_cover_path[0] ? 1 : 0) : -1;
    }
    return g_toc_pages && index >= 0 && index < g_toc_count
        ? g_toc_pages[index] + (g_cover_path[0] ? 1 : 0) : -1;
}

int reader_epub_current_toc() {
    if (use_spine_chapter_fallback()) {
        const int chapter = reader_epub_current_chapter();
        return chapter < 0 ? 0 : chapter;
    }
    if (g_on_cover || !g_toc_pages || g_toc_count == 0) return 0;
    const int page = reader_txt_current_page();
    int current = 0;
    for (int i = 1; i < g_toc_count; ++i) {
        if (g_toc_pages[i] > page) break;
        current = i;
    }
    return current;
}

bool reader_epub_toc_jump(int index) {
    if (use_spine_chapter_fallback()) {
        if (!g_chapter_pages || index < 0 || index >= g_chapter_count)
            return false;
        g_on_cover = false;
        write_epub_position();
        Serial.printf("EPUB: TOC spine jump %d/%d page=%d\n", index + 1,
                      g_chapter_count, g_chapter_pages[index] + 1);
        return reader_txt_jump_page(g_chapter_pages[index]);
    }
    if (!g_toc_pages || index < 0 || index >= g_toc_count) return false;
    g_on_cover = false;
    write_epub_position();
    Serial.printf("EPUB: TOC jump %d/%d depth=%d page=%d title=%s\n",
                  index + 1, g_toc_count, reader_epub_toc_depth(index),
                  reader_epub_toc_page(index) + 1,
                  reader_epub_toc_title(index));
    return reader_txt_jump_page(g_toc_pages[index]);
}
