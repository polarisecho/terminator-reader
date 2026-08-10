#include "app_reader_epub.h"

#include "app_reader_txt.h"
#include "epub_zip.h"
#include "img.h"
#include "FastEPD.h"

#include <Arduino.h>
#include <ctype.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

namespace {

constexpr uint32_t EPUB_CACHE_MAGIC = 0x31435045U; // "EPC1"
constexpr uint16_t EPUB_CACHE_VERSION = 9;
constexpr uint32_t EPUB_CHAPTER_MAGIC = 0x31504843U; // "CHP1"
constexpr size_t EPUB_CONTAINER_LIMIT = 128U * 1024U;
constexpr size_t EPUB_OPF_LIMIT = 2U * 1024U * 1024U;
constexpr size_t EPUB_XHTML_LIMIT = 4U * 1024U * 1024U;
// The TXT reader uses a 4096-byte streaming buffer; reserve three bytes for
// the inline-note record header so a complete record always fits at once.
constexpr size_t EPUB_NOTE_TEXT_LIMIT = 4093;

struct EpubCacheMeta {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint64_t source_size;
    int64_t source_mtime;
    uint32_t note_defs;
    uint32_t note_refs;
    uint32_t note_matches;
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

struct TextWriter {
    FILE* file;
    bool have_text;
    bool pending_space;
    uint8_t trailing_newlines;
    uint8_t* buffer;
    size_t buffer_used;
    size_t buffer_capacity;
    bool write_failed;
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
};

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

const NoteDef* find_cross_note(const char* href);
const NoteDef* find_cross_note_id(const char* resource_path, const char* id);
bool tag_is_note_target(const char* tag, const char* tag_end);
const char* note_text_after_backlink(const char* begin, const char* end);

char g_cache_text_path[512] = {};
char g_chapter_path[512] = {};
char g_cover_path[512] = {};
char g_position_path[512] = {};
uint32_t* g_chapter_offsets = nullptr;
int* g_chapter_pages = nullptr;
int g_chapter_count = 0;
bool g_on_cover = false;
FASTEPD* g_epub_disp = nullptr;

void* epub_alloc(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}

char* epub_strdup(const char* text) {
    if (!text) return nullptr;
    const size_t size = strlen(text) + 1;
    char* copy = (char*)epub_alloc(size);
    if (copy) memcpy(copy, text, size);
    return copy;
}

uint32_t fnv1a(const char* text) {
    uint32_t hash = 2166136261U;
    while (text && *text) {
        hash ^= (uint8_t)*text++;
        hash *= 16777619U;
    }
    return hash;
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
    const int base_len = slash ? (int)(slash - opf_path + 1) : 0;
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

void writer_newline(TextWriter* writer) {
    writer->pending_space = false;
    if (!writer->have_text || writer->trailing_newlines >= 1) return;
    writer_raw_bytes(writer, "\n", 1);
    ++writer->trailing_newlines;
}

void writer_bytes(TextWriter* writer, const char* bytes, size_t size) {
    if (!size) return;
    if (writer->pending_space && writer->have_text &&
        writer->trailing_newlines == 0) {
        writer_raw_bytes(writer, " ", 1);
    }
    writer->pending_space = false;
    writer_raw_bytes(writer, bytes, size);
    writer->have_text = true;
    writer->trailing_newlines = 0;
}

void writer_character(TextWriter* writer, char c) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        writer->pending_space = writer->have_text &&
                                writer->trailing_newlines == 0;
        return;
    }
    writer_bytes(writer, &c, 1);
}

void writer_codepoint(TextWriter* writer, uint32_t cp) {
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
    writer_bytes(writer, utf8, size);
}

void writer_note(TextWriter* writer, const NoteDef* note) {
    if (!note || note->length == 0) return;
    writer->pending_space = false;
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
    else if (strcmp(entity, "nbsp") == 0) writer->pending_space = true;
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
           strcmp(name, "section") == 0 || strcmp(name, "article") == 0 ||
           strcmp(name, "li") == 0 || strcmp(name, "blockquote") == 0 ||
           strcmp(name, "pre") == 0 || strcmp(name, "tr") == 0 ||
           strcmp(name, "hr") == 0 || strcmp(name, "br") == 0 ||
           (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' &&
            name[2] == 0);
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
    if (g_footnote_depth > 0) {
        if (closing) --g_footnote_depth;
        else if (!self_closing) ++g_footnote_depth;
        return;
    }
    bool known_note_target = false;
    char element_href[8] = {};
    const bool has_href = !closing && extract_attribute(
        tag, tag_end, "href", element_href, sizeof(element_href));
    if (!closing) {
        char element_id[96] = {};
        if (extract_attribute(tag, tag_end, "id", element_id,
                              sizeof(element_id))) {
            for (int i = 0; i < g_note_count; ++i) {
                if (strcmp(g_notes[i].id, element_id) == 0) {
                    known_note_target = true;
                    break;
                }
            }
            if (!known_note_target &&
                find_cross_note_id(g_current_xhtml_path, element_id))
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
    if (*skip_depth == 0 && is_block_tag(name)) writer_newline(writer);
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
        if (useful) snprintf(prefix, sizeof(prefix), "[%s] ", first);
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
                if (c) { text[used++] = c; p = semi; continue; }
            }
        }
        if (isspace((unsigned char)*p)) { space = used > 0; continue; }
        if (space && used < capacity) text[used++] = ' ';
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
    if (!resolve_resource_path(base_path, href, resolved, sizeof(resolved)))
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
                    bool fold_page) {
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
        CrossNoteDef* grown = g_cross_notes
            ? (CrossNoteDef*)ps_realloc(
                  g_cross_notes, next_capacity * sizeof(CrossNoteDef))
            : (CrossNoteDef*)epub_alloc(
                  next_capacity * sizeof(CrossNoteDef));
        if (!grown) return false;
        g_cross_notes = grown;
        g_cross_note_capacity = next_capacity;
    }
    CrossNoteDef& item = g_cross_notes[g_cross_note_count];
    memset(&item, 0, sizeof(item));
    item.key = epub_strdup(key);
    if (!item.key) return false;
    strncpy(item.note.id, id, sizeof(item.note.id) - 1);
    if (!strip_note_text(text_begin, text_end, &item.note)) {
        free(item.key);
        item.key = nullptr;
        return true;
    }
    item.fold_page = fold_page;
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
           strcasestr(cls, "note-body") || strcasestr(cls, "notebody");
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
                                   semantic_collection);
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
        add_cross_note(resource_path, id, tag_end + 1, paragraph_end, true);
        p = paragraph_end + 3;
    }
}

void clear_cross_notes() {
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

void collect_cross_file_notes(EpubZipArchive& zip, const char* opf,
                              const ManifestItem* manifest,
                              int manifest_count,
                              const char* package_path) {
    (void)opf;
    clear_cross_notes();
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
                free(html);
                ++files;
            }
        }
    }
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

bool append_xhtml_text(const char* input_path, FILE* output) {
    g_last_note_defs = 0;
    g_last_note_refs = 0;
    g_last_note_matches = 0;
    g_last_note_scan_ms = 0;
    g_last_xhtml_stream_ms = 0;
    const uint32_t note_start = millis();
    collect_notes(input_path);
    g_last_note_scan_ms = millis() - note_start;
    g_last_note_defs = g_note_count;
    g_footnote_depth = 0;
    const uint32_t stream_start = millis();
    FILE* input = fopen(input_path, "rb");
    if (!input) {
        clear_note_defs(g_notes, g_note_count);
        g_notes = nullptr;
        g_note_count = 0;
        return false;
    }
    TextWriter writer = {output, false, false, 0, nullptr, 0, 0, false};
    writer.buffer_capacity = 4096;
    writer.buffer = (uint8_t*)epub_alloc(writer.buffer_capacity);
    if (!writer.buffer) writer.buffer_capacity = 0;
    bool in_tag = false;
    bool in_entity = false;
    int skip_depth = 0;
    char tag[256];
    size_t tag_len = 0;
    char entity[32];
    size_t entity_len = 0;
    uint8_t buffer[4096];

    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), input)) != 0) {
        for (size_t i = 0; i < count; ++i) {
            const char c = (char)buffer[i];
            if (in_tag) {
                if (c == '>') {
                    tag[tag_len] = 0;
                    handle_tag(&writer, tag, &skip_depth);
                    tag_len = 0;
                    in_tag = false;
                } else if (tag_len + 1 < sizeof(tag)) {
                    tag[tag_len++] = c;
                }
                continue;
            }
            if (c == '<') {
                in_tag = true;
                tag_len = 0;
                continue;
            }
            if (skip_depth > 0) continue;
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
    }
    writer_newline(&writer);
    writer_newline(&writer);
    writer_flush(&writer);
    free(writer.buffer);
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
        if (fwrite(buffer, 1, count, output) != count) { ok = false; break; }
    }
    if (ferror(input)) ok = false;
    fclose(input);
    return ok;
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
                   const char* cache_dir) {
    char jpg[512], png[512], resource[512];
    snprintf(jpg, sizeof(jpg), "%s/cover.jpg", cache_dir);
    snprintf(png, sizeof(png), "%s/cover.png", cache_dir);
    remove(jpg);
    remove(png);
    const ManifestItem* cover = find_cover_item(opf, manifest, count);
    if (!cover || !resolve_resource_path(opf_path, cover->href, resource,
                                        sizeof(resource))) return;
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
    img_set_rotation(90);
    img_set_force_linear_gray(true);
    g_epub_disp->setMode(BB_MODE_4BPP);
    g_epub_disp->fillScreen(0x0F);
    const char* ext = strrchr(g_cover_path, '.');
    const bool ok = ext && strcasecmp(ext, ".png") == 0
        ? img_show_png_cached(*g_epub_disp, g_cover_path)
        : img_show_jpg_cached(*g_epub_disp, g_cover_path);
    img_set_force_linear_gray(false);
    return ok;
}

void show_cover() {
    if (!g_epub_disp) return;
    g_epub_disp->clearWhite(false);
    if (!draw_cover()) return;
    g_epub_disp->fullUpdate(CLEAR_NONE, false);
    g_epub_disp->backupPlane();
}

void write_epub_position() {
    if (!g_position_path[0]) return;
    FILE* file = fopen(g_position_path, "wb");
    if (!file) return;
    const uint8_t on_cover = g_on_cover ? 1 : 0;
    fwrite(&on_cover, 1, 1, file);
    fclose(file);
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
           meta.source_mtime == (int64_t)source.st_mtime;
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
                           const char* chapter_path,
                           const struct stat& source) {
    const uint32_t build_start = millis();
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

    phase_start = millis();
    extract_cover(zip, container_path, opf, manifest, manifest_count, cache_dir);
    Serial.printf("EPUB: timing cover-extract=%lums\n",
                  (unsigned long)(millis() - phase_start));

    collect_cross_file_notes(zip, opf, manifest, manifest_count,
                             container_path);

    FILE* output = fopen(text_temp, "wb");
    if (!output) {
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
    if (!chapter_offsets) {
        fclose(output); free(output_io_buffer); free(chapter_io_buffer);
        clear_cross_notes();
        free(manifest); free(opf); remove(text_temp); return false;
    }
    const char* p = opf;
    while ((p = strstr(p, "<itemref")) != nullptr) {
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
                const bool extracted = zip.extract_to_file(opf_path, chapter_temp);
                const uint32_t extract_ms = millis() - step_start;

                bool flattened = false;
                struct stat flat_stat = {};
                step_start = millis();
                if (extracted) {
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
                        if (appended) ++chapters;
                    }
                }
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
    clear_cross_notes();

    if (chapters == 0) {
        remove(text_temp);
        free(chapter_offsets);
        Serial.println("EPUB: no readable spine chapters");
        return false;
    }

    phase_start = millis();
    remove(text_path);
    if (rename(text_temp, text_path) != 0 ||
        !write_chapters(chapter_path, chapter_offsets, chapters) ||
        !write_cache_meta(meta_path, source, note_defs_total, note_refs_total,
                          note_matches_total)) {
        remove(text_temp);
        remove(text_path);
        remove(meta_path);
        remove(chapter_path);
        free(chapter_offsets);
        return false;
    }
    free(chapter_offsets);
    Serial.printf("EPUB: timing cache-finalize=%lums\n",
                  (unsigned long)(millis() - phase_start));
    Serial.printf("EPUB: notes total defs=%d refs=%d matched=%d missing=%d\n",
                  note_defs_total, note_refs_total, note_matches_total,
                  note_refs_total - note_matches_total);
    Serial.printf("EPUB: cached %d chapters\n", chapters);
    Serial.printf("EPUB: timing build-total=%lums\n",
                  (unsigned long)(millis() - build_start));
    return true;
}

} // namespace

void reader_epub_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_epub_disp = &disp;
    reader_txt_init(disp, x, y, max_w, line_h);
}

bool reader_epub_open(const char* epub_path) {
    const uint32_t open_start = millis();
    reader_epub_close();
    struct stat source = {};
    if (!epub_path || stat(epub_path, &source) != 0) return false;

    const uint32_t hash = fnv1a(epub_path);
    char cache_dir[512], meta_path[512], index_path[512];
    snprintf(cache_dir, sizeof(cache_dir), "/sdcard/t2/epub/%08lx",
             (unsigned long)hash);
    snprintf(g_cache_text_path, sizeof(g_cache_text_path), "%s/book.txt",
             cache_dir);
    snprintf(meta_path, sizeof(meta_path), "%s/source.meta", cache_dir);
    snprintf(g_chapter_path, sizeof(g_chapter_path), "%s/chapters.bin", cache_dir);
    snprintf(g_position_path, sizeof(g_position_path), "%s/position.bin", cache_dir);
    snprintf(index_path, sizeof(index_path),
             "/sdcard/t2/index/t2/epub/%08lx/book.txt.idx",
             (unsigned long)hash);
    if (!mkdir_p(cache_dir)) return false;

    struct stat cached_text = {};
    const uint32_t cache_check_start = millis();
    const bool valid = cache_is_valid(meta_path, source) &&
                       stat(g_cache_text_path, &cached_text) == 0 &&
                       cached_text.st_size > 0 &&
                       stat(g_chapter_path, &cached_text) == 0;
    Serial.printf("EPUB: timing cache-check=%lums valid=%d\n",
                  (unsigned long)(millis() - cache_check_start), valid ? 1 : 0);
    if (!valid) {
        // The TXT paginator has its own persistent index. Invalidate it whenever
        // the flattened EPUB text is rebuilt so stale byte offsets cannot leak.
        remove(index_path);
        remove(g_position_path);
        if (stat(epub_path, &source) != 0 ||
            !build_epub_text_cache(epub_path, cache_dir, g_cache_text_path,
                                   meta_path, g_chapter_path, source)) {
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
    if (!load_chapters(g_chapter_path) || !reader_txt_open(g_cache_text_path)) {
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

    g_on_cover = false;
    if (g_cover_path[0] && reader_txt_current_page() == 0) {
        FILE* position = fopen(g_position_path, "rb");
        uint8_t saved = 1;
        if (position) {
            if (fread(&saved, 1, 1, position) != 1) saved = 1;
            fclose(position);
        }
        g_on_cover = saved != 0;
    }
    Serial.printf("EPUB: mapped %d chapters, cover=%s\n", g_chapter_count,
                  g_cover_path[0] ? "yes" : "no");
    Serial.printf("EPUB: timing open-total-before-render=%lums\n",
                  (unsigned long)(millis() - open_start));
    return true;
}

void reader_epub_close() {
    reader_txt_close();
    free(g_chapter_offsets);
    free(g_chapter_pages);
    g_chapter_offsets = nullptr;
    g_chapter_pages = nullptr;
    g_chapter_count = 0;
    g_on_cover = false;
    g_cache_text_path[0] = 0;
    g_chapter_path[0] = 0;
    g_cover_path[0] = 0;
    g_position_path[0] = 0;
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
void reader_epub_render() { if (!g_on_cover) reader_txt_render(); else draw_cover(); }
void reader_epub_show_current() { if (g_on_cover) show_cover(); else reader_txt_show_current(); }
void reader_epub_pre_render() { if (!g_on_cover) reader_txt_pre_render(); }
void reader_epub_save_progress() { reader_txt_save_page(); write_epub_position(); }
int reader_epub_current_page() {
    return g_on_cover ? 0 : reader_txt_current_page() + (g_cover_path[0] ? 1 : 0);
}
int reader_epub_total_pages() {
    return reader_txt_total_pages() + (g_cover_path[0] ? 1 : 0);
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

int reader_epub_chapter_count() { return g_chapter_count; }

int reader_epub_current_chapter() {
    if (g_on_cover || !g_chapter_pages || g_chapter_count == 0) return -1;
    const int page = reader_txt_current_page();
    int current = 0;
    for (int i = 1; i < g_chapter_count; ++i) {
        if (g_chapter_pages[i] > page) break;
        current = i;
    }
    return current;
}

bool reader_epub_move_chapters(int delta) {
    if (!g_chapter_pages || g_chapter_count == 0 || delta == 0) return false;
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
    return reader_txt_jump_page(g_chapter_pages[target]);
}
