#include "app_reader_epub.h"

#include "app_reader_txt.h"
#include "epub_zip.h"

#include <Arduino.h>
#include <ctype.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

namespace {

constexpr uint32_t EPUB_CACHE_MAGIC = 0x31435045U; // "EPC1"
constexpr uint16_t EPUB_CACHE_VERSION = 1;
constexpr size_t EPUB_CONTAINER_LIMIT = 128U * 1024U;
constexpr size_t EPUB_OPF_LIMIT = 2U * 1024U * 1024U;

struct EpubCacheMeta {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint64_t source_size;
    int64_t source_mtime;
};

struct ManifestItem {
    char id[96];
    char href[384];
    char media_type[96];
};

struct TextWriter {
    FILE* file;
    bool have_text;
    bool pending_space;
    uint8_t trailing_newlines;
};

char g_cache_text_path[512] = {};

void* epub_alloc(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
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
    const char* p = tag;
    while (p < tag_end) {
        p = strstr(p, name);
        if (!p || p >= tag_end) return false;
        const bool left_ok = p == tag || isspace((unsigned char)p[-1]) ||
                             p[-1] == '<';
        const char* q = p + name_len;
        while (q < tag_end && isspace((unsigned char)*q)) ++q;
        if (!left_ok || q >= tag_end || *q != '=') {
            p += name_len;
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

void writer_newline(TextWriter* writer) {
    writer->pending_space = false;
    if (!writer->have_text || writer->trailing_newlines >= 2) return;
    fputc('\n', writer->file);
    ++writer->trailing_newlines;
}

void writer_bytes(TextWriter* writer, const char* bytes, size_t size) {
    if (!size) return;
    if (writer->pending_space && writer->have_text &&
        writer->trailing_newlines == 0) {
        fputc(' ', writer->file);
    }
    writer->pending_space = false;
    fwrite(bytes, 1, size, writer->file);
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

bool append_xhtml_text(const char* input_path, FILE* output) {
    FILE* input = fopen(input_path, "rb");
    if (!input) return false;
    TextWriter writer = {output, false, false, 0};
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
    fclose(input);
    return ferror(output) == 0;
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

bool write_cache_meta(const char* meta_path, const struct stat& source) {
    EpubCacheMeta meta = {};
    meta.magic = EPUB_CACHE_MAGIC;
    meta.version = EPUB_CACHE_VERSION;
    meta.source_size = source.st_size;
    meta.source_mtime = source.st_mtime;
    FILE* file = fopen(meta_path, "wb");
    if (!file) return false;
    const bool ok = fwrite(&meta, 1, sizeof(meta), file) == sizeof(meta);
    fclose(file);
    return ok;
}

bool build_epub_text_cache(const char* epub_path, const char* cache_dir,
                           const char* text_path, const char* meta_path,
                           const struct stat& source) {
    char container_path[512], opf_path[512], chapter_temp[512], text_temp[512];
    snprintf(chapter_temp, sizeof(chapter_temp), "%s/chapter.tmp", cache_dir);
    snprintf(text_temp, sizeof(text_temp), "%s/book.tmp", cache_dir);

    EpubZipArchive zip;
    if (!zip.open(epub_path)) {
        Serial.println("EPUB: invalid ZIP container");
        return false;
    }

    char* container = nullptr;
    size_t container_size = 0;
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

    char* opf = nullptr;
    size_t opf_size = 0;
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

    FILE* output = fopen(text_temp, "wb");
    if (!output) {
        free(manifest);
        free(opf);
        return false;
    }

    int chapters = 0;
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
                Serial.printf("EPUB: chapter %s\n", opf_path);
                if (zip.extract_to_file(opf_path, chapter_temp) &&
                    append_xhtml_text(chapter_temp, output)) {
                    ++chapters;
                } else {
                    Serial.printf("EPUB: skipped unreadable chapter %s\n", opf_path);
                }
                remove(chapter_temp);
            }
        }
        p = end + 1;
    }
    fclose(output);
    free(manifest);
    free(opf);
    zip.close();

    if (chapters == 0) {
        remove(text_temp);
        Serial.println("EPUB: no readable spine chapters");
        return false;
    }

    remove(text_path);
    if (rename(text_temp, text_path) != 0 ||
        !write_cache_meta(meta_path, source)) {
        remove(text_temp);
        remove(text_path);
        remove(meta_path);
        return false;
    }
    Serial.printf("EPUB: cached %d chapters\n", chapters);
    return true;
}

} // namespace

void reader_epub_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    reader_txt_init(disp, x, y, max_w, line_h);
}

bool reader_epub_open(const char* epub_path) {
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
    snprintf(index_path, sizeof(index_path),
             "/sdcard/t2/index/t2/epub/%08lx/book.txt.idx",
             (unsigned long)hash);
    if (!mkdir_p(cache_dir)) return false;

    struct stat cached_text = {};
    const bool valid = cache_is_valid(meta_path, source) &&
                       stat(g_cache_text_path, &cached_text) == 0 &&
                       cached_text.st_size > 0;
    if (!valid) {
        // The TXT paginator has its own persistent index. Invalidate it whenever
        // the flattened EPUB text is rebuilt so stale byte offsets cannot leak.
        remove(index_path);
        if (stat(epub_path, &source) != 0 ||
            !build_epub_text_cache(epub_path, cache_dir, g_cache_text_path,
                                   meta_path, source)) {
            g_cache_text_path[0] = 0;
            return false;
        }
    } else {
        Serial.printf("EPUB: cache hit %s\n", g_cache_text_path);
    }
    return reader_txt_open(g_cache_text_path);
}

void reader_epub_close() {
    reader_txt_close();
    g_cache_text_path[0] = 0;
}

void reader_epub_next_page() { reader_txt_next_page(); }
void reader_epub_prev_page() { reader_txt_prev_page(); }
void reader_epub_move_pages(int delta) { reader_txt_move_pages(delta); }
void reader_epub_render() { reader_txt_render(); }
void reader_epub_show_current() { reader_txt_show_current(); }
void reader_epub_pre_render() { reader_txt_pre_render(); }
void reader_epub_save_progress() { reader_txt_save_page(); }
int reader_epub_current_page() { return reader_txt_current_page(); }
int reader_epub_total_pages() { return reader_txt_total_pages(); }
uint32_t reader_epub_reading_time_sec() {
    return reader_txt_reading_time_sec();
}
int reader_epub_bookmark_page(int slot) {
    return reader_txt_bookmark_page(slot);
}
bool reader_epub_bookmark_set_current(int slot) {
    return reader_txt_bookmark_set_current(slot);
}
bool reader_epub_bookmark_jump(int slot) {
    return reader_txt_bookmark_jump(slot);
}
