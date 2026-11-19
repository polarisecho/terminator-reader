#include "page_screenshot.h"

#include "FastEPD.h"
#include "sysmode.h"
#include "screenshot_timestamps.h"

#include <Arduino.h>
#include <dirent.h>
#include <esp32s3/rom/miniz.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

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

bool choose_path(const char* book_title, int page_number,
                 char* path, size_t path_size) {
    struct stat st = {};
    if (stat(kScreenshotDir, &st) != 0 && mkdir(kScreenshotDir, 0755) != 0)
        return false;

    char folder[241];
    safe_stem(book_title, folder, sizeof(folder));
    char book_dir[kPathSize];
    const int dir_count = snprintf(book_dir, sizeof(book_dir), "%s/%s",
                                   kScreenshotDir, folder);
    if (dir_count <= 0 || static_cast<size_t>(dir_count) >= sizeof(book_dir) ||
        (stat(book_dir, &st) != 0 && mkdir(book_dir, 0755) != 0)) return false;

    char stem[241];
    safe_stem(book_title, stem, sizeof(stem));
    for (unsigned suffix = 0; suffix < 10000; ++suffix) {
        const int count = suffix == 0
            ? snprintf(path, path_size, "%s/%s_p%04d.png", book_dir,
                       stem, page_number)
            : snprintf(path, path_size, "%s/%s_p%04d_%03u.png",
                       book_dir, stem, page_number, suffix);
        if (count <= 0 || static_cast<size_t>(count) >= path_size) return false;
        if (stat(path, &st) != 0) return true;
    }
    return false;
}

bool path_is_under(const char* path, const char* root) {
    const size_t length = strlen(root);
    return strncmp(path, root, length) == 0 &&
           (path[length] == '/' || path[length] == 0);
}

bool remove_tree(const char* path, const char* allowed_root) {
    if (!path_is_under(path, allowed_root) || strcmp(path, allowed_root) == 0)
        return false;
    struct stat st = {};
    if (stat(path, &st) != 0) return true;
    if (!S_ISDIR(st.st_mode)) return remove(path) == 0;
    DIR* dir = opendir(path);
    if (!dir) return false;
    bool ok = true;
    struct dirent* entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) continue;
        char child[kPathSize];
        const int count = snprintf(child, sizeof(child), "%s/%s", path,
                                   entry->d_name);
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(child) ||
            !remove_tree(child, allowed_root)) ok = false;
    }
    closedir(dir);
    return rmdir(path) == 0 && ok;
}

bool clear_children(const char* root) {
    DIR* dir = opendir(root);
    if (!dir) return true;
    bool ok = true;
    struct dirent* entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) continue;
        char child[kPathSize];
        const int count = snprintf(child, sizeof(child), "%s/%s", root,
                                   entry->d_name);
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(child) ||
            !remove_tree(child, root)) ok = false;
    }
    closedir(dir);
    return ok;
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

bool encode_png4(FILE* file, FASTEPD& disp, const uint8_t* framebuffer) {
    const int width = disp.width();
    const int height = disp.height();
    if (!file || !framebuffer || width <= 0 || height <= 0) return false;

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

bool page_screenshot_save(FASTEPD& disp, const uint8_t* framebuffer, const char* book_title,
                          int page_number, char* out_path,
                          unsigned out_path_size) {
    char path[kPathSize];
    if (!choose_path(book_title, page_number, path, sizeof(path))) {
        Serial.println("screenshot: cannot create output path");
        return false;
    }
    FILE* file = fopen(path, "wb");
    if (!file) {
        Serial.printf("screenshot: open failed %s\n", path);
        return false;
    }
    const uint32_t started = millis();
    bool ok = encode_png4(file, disp, framebuffer) && fflush(file) == 0;
    const long final_size = ftell(file);
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        remove(path);
        Serial.printf("screenshot: encode failed %s\n", path);
        return false;
    }
    const uint64_t saved_at = sysmode_rtc_timestamp();
    if (saved_at) {
        if (!screenshot_stamp_saved(path, static_cast<time_t>(saved_at)))
            Serial.printf("screenshot: file/directory timestamp failed %s\n", path);
    }
    if (out_path && out_path_size) {
        strncpy(out_path, path, out_path_size - 1);
        out_path[out_path_size - 1] = 0;
    }
    Serial.printf("screenshot: saved %s bytes=%ld time=%lums\n", path,
                  final_size, (unsigned long)(millis() - started));
    return true;
}

bool page_screenshot_clear_book(const char* book_title) {
    char folder[241];
    safe_stem(book_title, folder, sizeof(folder));
    char path[kPathSize];
    const int count = snprintf(path, sizeof(path), "%s/%s", kScreenshotDir,
                               folder);
    const bool ok = count > 0 && static_cast<size_t>(count) < sizeof(path) &&
                    remove_tree(path, kScreenshotDir);
    Serial.printf("screenshot: clear book status=%d path=%s\n", ok ? 1 : 0,
                  count > 0 ? path : "");
    return ok;
}

bool page_screenshot_clear_all() {
    const bool ok = clear_children(kScreenshotDir);
    Serial.printf("screenshot: clear all status=%d\n", ok ? 1 : 0);
    return ok;
}
