#include "page_screenshot.h"

#include "FastEPD.h"

#include <Arduino.h>
#include <esp32s3/rom/miniz.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

namespace {

constexpr char kScreenshotDir[] = "/sdcard/Screenshots";
constexpr size_t kPathSize = 640;

uint32_t g_crc_table[256];
bool g_crc_table_ready = false;

void init_crc_table() {
    if (g_crc_table_ready) return;
    for (uint32_t n = 0; n < 256; ++n) {
        uint32_t c = n;
        for (int k = 0; k < 8; ++k)
            c = (c & 1U) ? 0xedb88320U ^ (c >> 1) : c >> 1;
        g_crc_table[n] = c;
    }
    g_crc_table_ready = true;
}

uint32_t crc_update(uint32_t crc, const void* data, size_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    while (size--) crc = g_crc_table[(crc ^ *p++) & 0xffU] ^ (crc >> 8);
    return crc;
}

bool write_all(FILE* file, const void* data, size_t size) {
    return size == 0 || fwrite(data, 1, size, file) == size;
}

bool write_be32(FILE* file, uint32_t value) {
    const uint8_t bytes[4] = {
        static_cast<uint8_t>(value >> 24),
        static_cast<uint8_t>(value >> 16),
        static_cast<uint8_t>(value >> 8),
        static_cast<uint8_t>(value),
    };
    return write_all(file, bytes, sizeof(bytes));
}

bool write_chunk(FILE* file, const char type[4], const void* data,
                 uint32_t size) {
    uint32_t crc = 0xffffffffU;
    crc = crc_update(crc, type, 4);
    crc = crc_update(crc, data, size);
    return write_be32(file, size) && write_all(file, type, 4) &&
           write_all(file, data, size) && write_be32(file, crc ^ 0xffffffffU);
}

uint8_t logical_gray4(FASTEPD& disp, const uint8_t* buffer, int x, int y) {
    const int width = disp.width();
    const int height = disp.height();
    const int rotation = disp.getRotation();
    int native_x = x;
    int native_y = y;
    int native_width = width;

    switch (rotation) {
        case 90:
            native_x = y;
            native_y = width - 1 - x;
            native_width = height;
            break;
        case 180:
            native_x = width - 1 - x;
            native_y = height - 1 - y;
            break;
        case 270:
            native_x = height - 1 - y;
            native_y = x;
            native_width = height;
            break;
        default:
            break;
    }

    const int pitch = native_width / 2;
    const uint8_t packed = buffer[(size_t)native_y * pitch + native_x / 2];
    return (native_x & 1) ? (packed & 0x0fU) : (packed >> 4);
}

unsigned filter_cost(const uint8_t* row, size_t size) {
    unsigned cost = 0;
    for (size_t i = 1; i < size; ++i) {
        const unsigned value = row[i];
        cost += value < 128U ? value : 256U - value;
    }
    return cost;
}

void safe_stem(const char* source, char* out, size_t out_size) {
    if (!out || out_size == 0) return;
    if (!source || !source[0]) source = "page";
    size_t used = 0;
    for (const uint8_t* p = reinterpret_cast<const uint8_t*>(source);
         *p && used + 1 < out_size; ++p) {
        const uint8_t c = *p;
        const bool forbidden = c < 32 || c == '<' || c == '>' || c == ':' ||
            c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' ||
            c == '*';
        out[used++] = forbidden ? '_' : static_cast<char>(c);
    }
    while (used && (out[used - 1] == ' ' || out[used - 1] == '.')) --used;
    if (!used) {
        strncpy(out, "page", out_size - 1);
        used = strlen(out);
    }
    out[used] = 0;
}

bool choose_path(const char* document_name, int page_number,
                 char* path, size_t path_size) {
    struct stat st = {};
    if (stat(kScreenshotDir, &st) != 0 && mkdir(kScreenshotDir, 0755) != 0)
        return false;

    char stem[241];
    safe_stem(document_name, stem, sizeof(stem));
    for (unsigned suffix = 0; suffix < 10000; ++suffix) {
        const int count = suffix == 0
            ? snprintf(path, path_size, "%s/%s_p%04d.png", kScreenshotDir,
                       stem, page_number)
            : snprintf(path, path_size, "%s/%s_p%04d_%03u.png",
                       kScreenshotDir, stem, page_number, suffix);
        if (count <= 0 || static_cast<size_t>(count) >= path_size) return false;
        if (stat(path, &st) != 0) return true;
    }
    return false;
}

struct IdatWriter {
    FILE* file;
    uint32_t crc;
    uint32_t size;
    bool ok;
};

mz_bool idat_output(const void* data, int length, void* user) {
    IdatWriter* writer = static_cast<IdatWriter*>(user);
    if (!writer || !writer->ok || length < 0) return MZ_FALSE;
    if (static_cast<uint32_t>(length) > UINT32_MAX - writer->size ||
        !write_all(writer->file, data, static_cast<size_t>(length))) {
        writer->ok = false;
        return MZ_FALSE;
    }
    writer->crc = crc_update(writer->crc, data, static_cast<size_t>(length));
    writer->size += static_cast<uint32_t>(length);
    return MZ_TRUE;
}

bool encode_png4(FILE* file, FASTEPD& disp) {
    const int width = disp.width();
    const int height = disp.height();
    const uint8_t* framebuffer = disp.currentBuffer();
    if (!file || !framebuffer || width <= 0 || height <= 0 ||
        disp.getMode() != BB_MODE_4BPP) return false;

    init_crc_table();
    static const uint8_t signature[8] = {
        0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a,
    };
    uint8_t ihdr[13] = {
        static_cast<uint8_t>(width >> 24), static_cast<uint8_t>(width >> 16),
        static_cast<uint8_t>(width >> 8), static_cast<uint8_t>(width),
        static_cast<uint8_t>(height >> 24), static_cast<uint8_t>(height >> 16),
        static_cast<uint8_t>(height >> 8), static_cast<uint8_t>(height),
        4, 0, 0, 0, 0,
    };
    if (!write_all(file, signature, sizeof(signature)) ||
        !write_chunk(file, "IHDR", ihdr, sizeof(ihdr))) return false;

    const long length_offset = ftell(file);
    if (length_offset < 0 || !write_be32(file, 0) ||
        !write_all(file, "IDAT", 4)) return false;
    IdatWriter writer = {file, 0xffffffffU, 0, true};
    writer.crc = crc_update(writer.crc, "IDAT", 4);

    tdefl_compressor* compressor = static_cast<tdefl_compressor*>(
        ps_malloc(sizeof(tdefl_compressor)));
    const size_t row_bytes = (static_cast<size_t>(width) + 1U) / 2U;
    uint8_t* rows = static_cast<uint8_t*>(malloc(row_bytes * 4U));
    if (!compressor || !rows) {
        free(compressor);
        free(rows);
        return false;
    }
    uint8_t* raw = rows;
    uint8_t* previous = raw + row_bytes;
    uint8_t* sub = previous + row_bytes;
    uint8_t* up = sub + row_bytes;
    memset(previous, 0, row_bytes);

    // One dictionary probe with greedy parsing is the lightest useful LZ mode.
    // PNG row filters still make mostly-white text pages compress well.
    const int flags = 1 | TDEFL_WRITE_ZLIB_HEADER |
                      TDEFL_GREEDY_PARSING_FLAG;
    bool ok = tdefl_init(compressor, idat_output, &writer, flags) ==
              TDEFL_STATUS_OKAY;
    for (int y = 0; ok && y < height; ++y) {
        for (int x = 0; x < width; x += 2) {
            const uint8_t high = logical_gray4(disp, framebuffer, x, y);
            const uint8_t low = x + 1 < width
                ? logical_gray4(disp, framebuffer, x + 1, y) : 0x0fU;
            raw[x / 2] = static_cast<uint8_t>((high << 4) | low);
        }
        sub[0] = raw[0];
        for (size_t i = 1; i < row_bytes; ++i)
            sub[i] = static_cast<uint8_t>(raw[i] - raw[i - 1]);
        for (size_t i = 0; i < row_bytes; ++i)
            up[i] = static_cast<uint8_t>(raw[i] - previous[i]);

        const unsigned sub_cost = filter_cost(sub, row_bytes);
        const unsigned up_cost = filter_cost(up, row_bytes);
        const uint8_t filter = up_cost < sub_cost ? 2 : 1;
        const uint8_t* filtered = filter == 2 ? up : sub;
        ok = tdefl_compress_buffer(compressor, &filter, 1,
                                   TDEFL_NO_FLUSH) == TDEFL_STATUS_OKAY &&
             tdefl_compress_buffer(compressor, filtered, row_bytes,
                                   TDEFL_NO_FLUSH) == TDEFL_STATUS_OKAY;
        memcpy(previous, raw, row_bytes);
        if ((y & 31) == 0) yield();
    }
    if (ok) {
        const tdefl_status status = tdefl_compress_buffer(
            compressor, nullptr, 0, TDEFL_FINISH);
        ok = status == TDEFL_STATUS_DONE;
    }
    free(rows);
    free(compressor);
    if (!ok || !writer.ok || !write_be32(file, writer.crc ^ 0xffffffffU))
        return false;

    const long end_offset = ftell(file);
    if (end_offset < 0 || fseek(file, length_offset, SEEK_SET) != 0 ||
        !write_be32(file, writer.size) || fseek(file, end_offset, SEEK_SET) != 0)
        return false;
    return write_chunk(file, "IEND", nullptr, 0);
}

} // namespace

bool page_screenshot_save(FASTEPD& disp, const char* document_name,
                          int page_number, char* out_path,
                          unsigned out_path_size) {
    char path[kPathSize];
    if (!choose_path(document_name, page_number, path, sizeof(path))) {
        Serial.println("screenshot: cannot create output path");
        return false;
    }
    FILE* file = fopen(path, "wb");
    if (!file) {
        Serial.printf("screenshot: open failed %s\n", path);
        return false;
    }
    const uint32_t started = millis();
    const bool ok = encode_png4(file, disp) && fflush(file) == 0;
    const long final_size = ftell(file);
    fclose(file);
    if (!ok) {
        remove(path);
        Serial.printf("screenshot: encode failed %s\n", path);
        return false;
    }
    if (out_path && out_path_size) {
        strncpy(out_path, path, out_path_size - 1);
        out_path[out_path_size - 1] = 0;
    }
    Serial.printf("screenshot: saved %s bytes=%ld time=%lums\n", path,
                  final_size, (unsigned long)(millis() - started));
    return true;
}

