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

bool value_has_token(const char* value, const char* token) {
    if (!value || !token) return false;
    const size_t wanted = strlen(token);
    const char* p = value;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) ++p;
        const char* begin = p;
        while (*p && !isspace((unsigned char)*p)) ++p;
        if ((size_t)(p - begin) == wanted &&
            strncasecmp(begin, token, wanted) == 0) return true;
    }
    return false;
}

bool cover_manifest_item(const char* opf, char* href, size_t href_size,
                         char* media, size_t media_size) {
    char legacy_id[128] = {};
    for (const char* p = opf; p && (p = strcasestr(p, "<meta")) != nullptr;) {
        const char* end = strchr(p, '>');
        if (!end) break;
        char name[64] = {};
        if (extract_attribute(p, end, "name", name, sizeof(name)) &&
            strcasecmp(name, "cover") == 0)
            extract_attribute(p, end, "content", legacy_id,
                              sizeof(legacy_id));
        p = end + 1;
    }

    char fallback_href[384] = {}, fallback_media[96] = {};
    for (const char* p = opf; p && (p = strcasestr(p, "<item")) != nullptr;) {
        const unsigned char boundary = (unsigned char)p[5];
        if (!(boundary == '>' || boundary == '/' || isspace(boundary))) {
            p += 5;
            continue;
        }
        const char* end = strchr(p, '>');
        if (!end) break;
        char id[128] = {}, item_href[384] = {}, item_media[96] = {};
        char properties[160] = {};
        extract_attribute(p, end, "id", id, sizeof(id));
        extract_attribute(p, end, "href", item_href, sizeof(item_href));
        extract_attribute(p, end, "media-type", item_media,
                          sizeof(item_media));
        extract_attribute(p, end, "properties", properties,
                          sizeof(properties));
        const bool image = strcasestr(item_media, "jpeg") ||
                           strcasestr(item_media, "jpg") ||
                           strcasestr(item_media, "png") ||
                           strcasestr(item_href, ".jpg") ||
                           strcasestr(item_href, ".jpeg") ||
                           strcasestr(item_href, ".png");
        if (image && (value_has_token(properties, "cover-image") ||
                      (legacy_id[0] && strcmp(id, legacy_id) == 0))) {
            strncpy(href, item_href, href_size - 1);
            href[href_size - 1] = 0;
            strncpy(media, item_media, media_size - 1);
            media[media_size - 1] = 0;
            return href[0] != 0;
        }
        if (image && !fallback_href[0] &&
            (strcasestr(id, "cover") || strcasestr(item_href, "cover"))) {
            strncpy(fallback_href, item_href, sizeof(fallback_href) - 1);
            strncpy(fallback_media, item_media, sizeof(fallback_media) - 1);
        }
        p = end + 1;
    }
    if (!fallback_href[0]) return false;
    strncpy(href, fallback_href, href_size - 1);
    href[href_size - 1] = 0;
    strncpy(media, fallback_media, media_size - 1);
    media[media_size - 1] = 0;
    return true;
}

void decode_cover_path(const char* source, char* out, size_t out_size) {
    size_t used = 0;
    while (source && *source && used + 1 < out_size) {
        if (*source == '%' && isxdigit((unsigned char)source[1]) &&
            isxdigit((unsigned char)source[2])) {
            char hex[3] = {source[1], source[2], 0};
            out[used++] = (char)strtoul(hex, nullptr, 16);
            source += 3;
        } else if (strncmp(source, "&amp;", 5) == 0) {
            out[used++] = '&';
            source += 5;
        } else {
            out[used++] = *source == '\\' ? '/' : *source;
            ++source;
        }
    }
    out[used] = 0;
}

bool resolve_opf_resource(const char* opf_path, const char* href,
                          char* out, size_t out_size) {
    if (!opf_path || !href || !out || out_size == 0 || href[0] == '/')
        return false;
    char combined[768];
    const char* slash = strrchr(opf_path, '/');
    const int base_len = slash ? (int)(slash - opf_path + 1) : 0;
    const int n = snprintf(combined, sizeof(combined), "%.*s%s", base_len,
                           opf_path, href);
    if (n <= 0 || (size_t)n >= sizeof(combined)) return false;
    char* suffix = strpbrk(combined, "#?");
    if (suffix) *suffix = 0;

    char decoded[768];
    decode_cover_path(combined, decoded, sizeof(decoded));
    char* segments[64];
    int count = 0;
    char* save = nullptr;
    for (char* part = strtok_r(decoded, "/", &save); part;
         part = strtok_r(nullptr, "/", &save)) {
        if (!part[0] || strcmp(part, ".") == 0) continue;
        if (strcmp(part, "..") == 0) {
            if (count > 0) --count;
            continue;
        }
        if (count >= (int)(sizeof(segments) / sizeof(segments[0]))) return false;
        segments[count++] = part;
    }
    size_t used = 0;
    out[0] = 0;
    for (int i = 0; i < count; ++i) {
        const size_t len = strlen(segments[i]);
        if (used + len + (i ? 1 : 0) + 1 > out_size) return false;
        if (i) out[used++] = '/';
        memcpy(out + used, segments[i], len);
        used += len;
        out[used] = 0;
    }
    return used != 0;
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

bool epub_cover_extract(const char* epub_path, const char* output_stem,
                        char* out_path, size_t out_size) {
    if (!epub_path || !output_stem || !out_path || out_size == 0) return false;
    out_path[0] = 0;
    EpubZipArchive zip;
    if (!zip.open(epub_path)) {
        Serial.println("EPUB-THUMB: fail stage=zip-open");
        return false;
    }
    char* container = nullptr;
    size_t container_size = 0;
    if (!zip.read_text("META-INF/container.xml", &container, &container_size,
                       CONTAINER_LIMIT)) {
        Serial.println("EPUB-THUMB: fail stage=container-read");
        return false;
    }
    char opf_path[512] = {};
    const bool have_path = container_path(container, opf_path, sizeof(opf_path));
    free(container);
    if (!have_path) {
        Serial.println("EPUB-THUMB: fail stage=container-full-path");
        return false;
    }
    char* opf = nullptr;
    size_t opf_size = 0;
    if (!zip.read_text(opf_path, &opf, &opf_size, OPF_LIMIT)) {
        Serial.println("EPUB-THUMB: fail stage=opf-read");
        return false;
    }
    char href[384] = {}, media[96] = {}, resource[512] = {};
    const bool found = cover_manifest_item(opf, href, sizeof(href),
                                            media, sizeof(media)) &&
                       resolve_opf_resource(opf_path, href, resource,
                                            sizeof(resource));
    free(opf);
    if (!found) {
        Serial.println("EPUB-THUMB: fail stage=cover-manifest");
        return false;
    }
    const bool png = strcasestr(media, "png") || strcasestr(href, ".png");
    const char* extension = png ? ".png" : ".jpg";
    const int output_n = snprintf(out_path, out_size, "%s%s", output_stem,
                                  extension);
    if (output_n <= 0 || (size_t)output_n >= out_size) {
        out_path[0] = 0;
        return false;
    }
    const bool ok = zip.extract_to_file(resource, out_path);
    Serial.printf("EPUB-THUMB: cover %s -> %s status=%s\n", resource,
                  out_path, ok ? "ok" : "fail");
    if (!ok) out_path[0] = 0;
    return ok;
}
