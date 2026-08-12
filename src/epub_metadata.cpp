#include "epub_metadata.h"

#include "epub_zip.h"

#include <Arduino.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr size_t CONTAINER_LIMIT = 128U * 1024U;
constexpr size_t OPF_LIMIT = 2U * 1024U * 1024U;

bool extract_attribute(const char* begin, const char* end, const char* name,
                       char* out, size_t out_size) {
    if (!begin || !end || !name || !out || out_size == 0) return false;
    const size_t name_len = strlen(name);
    for (const char* p = begin; p + name_len < end; ++p) {
        if (strncasecmp(p, name, name_len) != 0) continue;
        if (p > begin && (isalnum((unsigned char)p[-1]) || p[-1] == '-' ||
                          p[-1] == '_')) continue;
        const char* q = p + name_len;
        while (q < end && isspace((unsigned char)*q)) ++q;
        if (q >= end || *q != '=') continue;
        ++q;
        while (q < end && isspace((unsigned char)*q)) ++q;
        if (q >= end || (*q != '\'' && *q != '"')) continue;
        const char quote = *q++;
        const char* value = q;
        while (q < end && *q != quote) ++q;
        if (q >= end) return false;
        size_t n = (size_t)(q - value);
        if (n >= out_size) n = out_size - 1;
        memcpy(out, value, n);
        out[n] = 0;
        return true;
    }
    return false;
}

void append_utf8(char* out, size_t out_size, size_t* used, uint32_t cp) {
    uint8_t bytes[4];
    size_t count = 0;
    if (cp <= 0x7f) bytes[count++] = (uint8_t)cp;
    else if (cp <= 0x7ff) {
        bytes[count++] = 0xc0 | (cp >> 6);
        bytes[count++] = 0x80 | (cp & 0x3f);
    } else if (cp <= 0xffff) {
        bytes[count++] = 0xe0 | (cp >> 12);
        bytes[count++] = 0x80 | ((cp >> 6) & 0x3f);
        bytes[count++] = 0x80 | (cp & 0x3f);
    } else if (cp <= 0x10ffff) {
        bytes[count++] = 0xf0 | (cp >> 18);
        bytes[count++] = 0x80 | ((cp >> 12) & 0x3f);
        bytes[count++] = 0x80 | ((cp >> 6) & 0x3f);
        bytes[count++] = 0x80 | (cp & 0x3f);
    }
    if (*used + count >= out_size) return;
    memcpy(out + *used, bytes, count);
    *used += count;
}

void decode_text(const char* begin, const char* end, char* out,
                 size_t out_size) {
    if (!out || out_size == 0) return;
    size_t used = 0;
    bool in_tag = false;
    bool pending_space = false;
    for (const char* p = begin; p && p < end && *p;) {
        if (*p == '<') { in_tag = true; pending_space = used > 0; ++p; continue; }
        if (in_tag) {
            if (*p == '>') in_tag = false;
            ++p;
            continue;
        }
        if (isspace((unsigned char)*p)) { pending_space = used > 0; ++p; continue; }
        if (pending_space && used + 1 < out_size) out[used++] = ' ';
        pending_space = false;
        if (*p != '&') {
            if (used + 1 >= out_size) break;
            out[used++] = *p++;
            continue;
        }
        const char* semi = (const char*)memchr(p, ';', (size_t)(end - p));
        if (!semi || semi - p > 12) {
            if (used + 1 >= out_size) break;
            out[used++] = *p++;
            continue;
        }
        uint32_t cp = 0;
        if (strncmp(p, "&amp;", 5) == 0) cp = '&';
        else if (strncmp(p, "&lt;", 4) == 0) cp = '<';
        else if (strncmp(p, "&gt;", 4) == 0) cp = '>';
        else if (strncmp(p, "&quot;", 6) == 0) cp = '"';
        else if (strncmp(p, "&apos;", 6) == 0) cp = '\'';
        else if (p[1] == '#') {
            const bool hex = p[2] == 'x' || p[2] == 'X';
            char number[12] = {};
            const char* digits = p + (hex ? 3 : 2);
            size_t n = (size_t)(semi - digits);
            if (n < sizeof(number)) {
                memcpy(number, digits, n);
                cp = strtoul(number, nullptr, hex ? 16 : 10);
            }
        }
        if (cp) append_utf8(out, out_size, &used, cp);
        p = semi + 1;
    }
    while (used > 0 && out[used - 1] == ' ') --used;
    out[used] = 0;
}

bool extract_element(const char* xml, const char* local_name, char* out,
                     size_t out_size) {
    const size_t wanted = strlen(local_name);
    for (const char* p = xml; p && (p = strchr(p, '<')) != nullptr; ++p) {
        if (p[1] == '/' || p[1] == '!' || p[1] == '?') continue;
        const char* name = p + 1;
        const char* local = name;
        while (*local && *local != '>' && !isspace((unsigned char)*local)) {
            if (*local == ':') name = local + 1;
            ++local;
        }
        const char* name_end = name;
        while (name_end < local && *name_end != ':' &&
               !isspace((unsigned char)*name_end) && *name_end != '>') ++name_end;
        if ((size_t)(name_end - name) != wanted ||
            strncasecmp(name, local_name, wanted) != 0) continue;
        const char* open_end = strchr(local, '>');
        if (!open_end) return false;
        const char* close = open_end + 1;
        while ((close = strstr(close, "</")) != nullptr) {
            const char* close_name = close + 2;
            const char* close_local = close_name;
            while (*close_local && *close_local != '>' &&
                   !isspace((unsigned char)*close_local)) {
                if (*close_local == ':') close_name = close_local + 1;
                ++close_local;
            }
            if ((size_t)(close_local - close_name) == wanted &&
                strncasecmp(close_name, local_name, wanted) == 0) {
                decode_text(open_end + 1, close, out, out_size);
                return out[0] != 0;
            }
            close += 2;
        }
        return false;
    }
    return false;
}

bool container_path(const char* xml, char* out, size_t out_size) {
    const char* p = xml;
    constexpr size_t tag_len = 9; // strlen("<rootfile")
    while ((p = strcasestr(p, "<rootfile")) != nullptr) {
        // Do not confuse the plural container element <rootfiles> with the
        // actual <rootfile full-path="..."> record.
        const unsigned char next = (unsigned char)p[tag_len];
        if (next == '>' || next == '/' || isspace(next)) {
            const char* end = strchr(p, '>');
            if (!end) return false;
            if (extract_attribute(p, end, "full-path", out, out_size))
                return true;
        }
        p += tag_len;
    }
    return false;
}

bool extract_meta_property(const char* xml, const char* property, char* out,
                           size_t out_size) {
    for (const char* p = xml; p && (p = strcasestr(p, "<meta")) != nullptr;) {
        const char* end = strchr(p, '>');
        if (!end) return false;
        char value[128] = {};
        if (extract_attribute(p, end, "property", value, sizeof(value)) &&
            strcasecmp(value, property) == 0) {
            const char* close = strcasestr(end + 1, "</meta>");
            if (close) {
                decode_text(end + 1, close, out, out_size);
                return out[0] != 0;
            }
        }
        p = end + 1;
    }
    return false;
}

void extract_with_fallback(const char* opf, const char* local_name,
                           const char* property, char* out, size_t out_size) {
    if (!extract_element(opf, local_name, out, out_size) && property)
        extract_meta_property(opf, property, out, out_size);
}

} // namespace

bool epub_metadata_read(const char* epub_path, EpubMetadata* out) {
    if (!epub_path || !out) return false;
    memset(out, 0, sizeof(*out));
    Serial.printf("EPUB-META: open %s\n", epub_path);
    EpubZipArchive zip;
    if (!zip.open(epub_path)) {
        Serial.println("EPUB-META: fail stage=zip-open");
        return false;
    }

    char* container = nullptr;
    size_t container_size = 0;
    if (!zip.read_text("META-INF/container.xml", &container, &container_size,
                       CONTAINER_LIMIT)) {
        Serial.println("EPUB-META: fail stage=container-read");
        return false;
    }
    Serial.printf("EPUB-META: container bytes=%u\n",
                  (unsigned)container_size);
    char opf_path[512] = {};
    const bool have_path = container_path(container, opf_path, sizeof(opf_path));
    free(container);
    if (!have_path) {
        Serial.println("EPUB-META: fail stage=container-full-path");
        return false;
    }
    Serial.printf("EPUB-META: package %s\n", opf_path);

    char* opf = nullptr;
    size_t opf_size = 0;
    if (!zip.read_text(opf_path, &opf, &opf_size, OPF_LIMIT)) {
        Serial.println("EPUB-META: fail stage=opf-read");
        return false;
    }
    Serial.printf("EPUB-META: opf bytes=%u\n", (unsigned)opf_size);
    extract_with_fallback(opf, "title", "dcterms:title",
                          out->title, sizeof(out->title));
    extract_with_fallback(opf, "creator", "dcterms:creator",
                          out->creator, sizeof(out->creator));
    extract_with_fallback(opf, "publisher", "dcterms:publisher",
                          out->publisher, sizeof(out->publisher));
    extract_with_fallback(opf, "date", "dcterms:date",
                          out->date, sizeof(out->date));
    extract_with_fallback(opf, "language", "dcterms:language",
                          out->language, sizeof(out->language));
    extract_with_fallback(opf, "identifier", "dcterms:identifier",
                          out->identifier, sizeof(out->identifier));
    extract_with_fallback(opf, "description", "dcterms:description",
                          out->description, sizeof(out->description));
    free(opf);
    const bool ok = out->title[0] || out->creator[0] || out->identifier[0];
    Serial.printf(
        "EPUB-META: fields title=%d creator=%d publisher=%d date=%d "
        "language=%d identifier=%d description=%d status=%s\n",
        out->title[0] ? 1 : 0, out->creator[0] ? 1 : 0,
        out->publisher[0] ? 1 : 0, out->date[0] ? 1 : 0,
        out->language[0] ? 1 : 0, out->identifier[0] ? 1 : 0,
        out->description[0] ? 1 : 0, ok ? "ok" : "empty");
    return ok;
}
