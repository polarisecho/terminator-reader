#include "epub_zip.h"
#include "loading_ui.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp32s3/rom/miniz.h>
#include <string.h>

namespace {

constexpr uint32_t ZIP_LOCAL_SIG = 0x04034b50U;
constexpr uint32_t ZIP_CENTRAL_SIG = 0x02014b50U;
constexpr uint32_t ZIP_EOCD_SIG = 0x06054b50U;
constexpr size_t ZIP_EOCD_SEARCH = 65557U; // max comment + EOCD
constexpr size_t ZIP_IO_CHUNK = 16384U;

uint16_t read_u16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

uint32_t read_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void* epub_alloc(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}

} // namespace

EpubZipArchive::EpubZipArchive()
    : file_(nullptr), central_offset_(0), entry_count_(0) {}

EpubZipArchive::~EpubZipArchive() { close(); }

bool EpubZipArchive::open(const char* path) {
    close();
    file_ = fopen(path, "rb");
    if (!file_) return false;
    if (!locate_central_directory()) {
        close();
        return false;
    }
    return true;
}

void EpubZipArchive::close() {
    if (file_) fclose(file_);
    file_ = nullptr;
    central_offset_ = 0;
    entry_count_ = 0;
}

bool EpubZipArchive::is_open() const { return file_ != nullptr; }

bool EpubZipArchive::locate_central_directory() {
    if (fseek(file_, 0, SEEK_END) != 0) return false;
    const long file_size_long = ftell(file_);
    if (file_size_long < 22) return false;
    const size_t file_size = (size_t)file_size_long;
    const size_t search_size = file_size < ZIP_EOCD_SEARCH
        ? file_size : ZIP_EOCD_SEARCH;

    uint8_t* tail = (uint8_t*)epub_alloc(search_size);
    if (!tail) return false;
    if (fseek(file_, (long)(file_size - search_size), SEEK_SET) != 0 ||
        fread(tail, 1, search_size, file_) != search_size) {
        free(tail);
        return false;
    }

    bool found = false;
    for (size_t i = search_size - 22;; --i) {
        if (read_u32(tail + i) == ZIP_EOCD_SIG) {
            const uint16_t disk = read_u16(tail + i + 4);
            const uint16_t central_disk = read_u16(tail + i + 6);
            const uint16_t entries_disk = read_u16(tail + i + 8);
            const uint16_t entries = read_u16(tail + i + 10);
            const uint32_t central_size = read_u32(tail + i + 12);
            const uint32_t central_offset = read_u32(tail + i + 16);
            if (disk == 0 && central_disk == 0 && entries_disk == entries &&
                entries != 0 && central_offset != 0xffffffffU &&
                central_size != 0xffffffffU &&
                (uint64_t)central_offset + central_size <= file_size) {
                entry_count_ = entries;
                central_offset_ = central_offset;
                found = true;
            }
            break;
        }
        if (i == 0) break;
    }
    free(tail);
    return found;
}

bool EpubZipArchive::find(const char* name, EpubZipEntry* out_entry) {
    if (!file_ || !name || !out_entry) return false;
    if (fseek(file_, (long)central_offset_, SEEK_SET) != 0) return false;

    uint8_t hdr[46];
    char filename[512];
    for (uint16_t i = 0; i < entry_count_; ++i) {
        if ((i & 31U) == 0) loading_ui_poll();
        if (fread(hdr, 1, sizeof(hdr), file_) != sizeof(hdr) ||
            read_u32(hdr) != ZIP_CENTRAL_SIG) return false;

        const uint16_t name_len = read_u16(hdr + 28);
        const uint16_t extra_len = read_u16(hdr + 30);
        const uint16_t comment_len = read_u16(hdr + 32);
        const bool name_fits = name_len < sizeof(filename);
        if (name_fits) {
            if (fread(filename, 1, name_len, file_) != name_len) return false;
            filename[name_len] = 0;
        } else if (fseek(file_, name_len, SEEK_CUR) != 0) {
            return false;
        }

        if (fseek(file_, (long)extra_len + comment_len, SEEK_CUR) != 0)
            return false;

        const char* stored_name = filename;
        while (name_fits && stored_name[0] == '.' && stored_name[1] == '/')
            stored_name += 2;
        while (name_fits && *stored_name == '/') ++stored_name;
        const char* wanted_name = name;
        while (*wanted_name == '/') ++wanted_name;
        if (name_fits && strcasecmp(stored_name, wanted_name) == 0) {
            out_entry->flags = read_u16(hdr + 8);
            out_entry->compression_method = read_u16(hdr + 10);
            out_entry->compressed_size = read_u32(hdr + 20);
            out_entry->uncompressed_size = read_u32(hdr + 24);
            out_entry->local_header_offset = read_u32(hdr + 42);
            if (out_entry->compressed_size == 0xffffffffU ||
                out_entry->uncompressed_size == 0xffffffffU ||
                out_entry->local_header_offset == 0xffffffffU) {
                Serial.println("EPUB: ZIP64 entries are not supported");
                return false;
            }
            return true;
        }
    }
    return false;
}

bool EpubZipArchive::copy_entry(const EpubZipEntry& entry, FILE* output,
                                uint8_t* memory, size_t memory_size) {
    if (!file_ || (entry.flags & 1U)) return false; // encrypted
    if (entry.uncompressed_size > memory_size && !output) return false;

    if (fseek(file_, (long)entry.local_header_offset, SEEK_SET) != 0)
        return false;
    uint8_t local[30];
    if (fread(local, 1, sizeof(local), file_) != sizeof(local) ||
        read_u32(local) != ZIP_LOCAL_SIG) return false;
    const uint16_t name_len = read_u16(local + 26);
    const uint16_t extra_len = read_u16(local + 28);
    if (fseek(file_, (long)name_len + extra_len, SEEK_CUR) != 0) return false;

    if (entry.compression_method == 0) {
        uint8_t* io = memory;
        const bool own_io = output && !io;
        if (own_io) io = (uint8_t*)epub_alloc(ZIP_IO_CHUNK);
        if (!io) return false;
        uint32_t remaining = entry.compressed_size;
        size_t memory_pos = 0;
        bool ok = true;
        while (remaining) {
            loading_ui_poll();
            const size_t amount = remaining < ZIP_IO_CHUNK
                ? remaining : ZIP_IO_CHUNK;
            uint8_t* dst = output ? io : memory + memory_pos;
            if (fread(dst, 1, amount, file_) != amount ||
                (output && fwrite(dst, 1, amount, output) != amount)) {
                ok = false;
                break;
            }
            remaining -= amount;
            memory_pos += amount;
        }
        if (own_io) free(io);
        return ok && memory_pos == entry.uncompressed_size;
    }

    if (entry.compression_method != 8) {
        Serial.printf("EPUB: unsupported ZIP method %u\n",
                      (unsigned)entry.compression_method);
        return false;
    }

    uint8_t* in = (uint8_t*)epub_alloc(ZIP_IO_CHUNK);
    uint8_t* dictionary = (uint8_t*)epub_alloc(TINFL_LZ_DICT_SIZE);
    tinfl_decompressor* inflater =
        (tinfl_decompressor*)epub_alloc(sizeof(tinfl_decompressor));
    if (!in || !dictionary || !inflater) {
        free(in);
        free(dictionary);
        free(inflater);
        return false;
    }

    tinfl_init(inflater);
    bool ok = true;
    uint32_t compressed_left = entry.compressed_size;
    size_t input_size = 0;
    size_t input_pos = 0;
    size_t dictionary_pos = 0;
    size_t produced_total = 0;
    tinfl_status last_status = TINFL_STATUS_NEEDS_MORE_INPUT;
    while (ok) {
        loading_ui_poll();
        if (input_pos == input_size && compressed_left) {
            const size_t amount = compressed_left < ZIP_IO_CHUNK
                ? compressed_left : ZIP_IO_CHUNK;
            if (fread(in, 1, amount, file_) != amount) {
                ok = false;
                break;
            }
            compressed_left -= amount;
            input_size = amount;
            input_pos = 0;
        }

        size_t consumed = input_size - input_pos;
        size_t produced = TINFL_LZ_DICT_SIZE - dictionary_pos;
        mz_uint32 flags = compressed_left ? TINFL_FLAG_HAS_MORE_INPUT : 0;
        const tinfl_status status = tinfl_decompress(
            inflater, in + input_pos, &consumed, dictionary,
            dictionary + dictionary_pos, &produced, flags);
        last_status = status;
        input_pos += consumed;

        if (produced_total + produced > entry.uncompressed_size ||
            (!output && produced_total + produced > memory_size)) {
            ok = false;
            break;
        }
        if (produced) {
            if (output) {
                if (fwrite(dictionary + dictionary_pos, 1, produced, output) !=
                    produced) {
                    ok = false;
                    break;
                }
            } else {
                memcpy(memory + produced_total, dictionary + dictionary_pos,
                       produced);
            }
            produced_total += produced;
            dictionary_pos = (dictionary_pos + produced) &
                             (TINFL_LZ_DICT_SIZE - 1);
        }

        if (status == TINFL_STATUS_DONE) break;
        if (status < 0 ||
            (status == TINFL_STATUS_NEEDS_MORE_INPUT &&
             input_pos == input_size && compressed_left == 0) ||
            (consumed == 0 && produced == 0)) {
            ok = false;
            break;
        }
    }
    free(in);
    free(dictionary);
    free(inflater);
    if (!ok || produced_total != entry.uncompressed_size) {
        Serial.printf("EPUB: deflate failed status=%d in_left=%u out=%u/%u\n",
                      (int)last_status,
                      (unsigned)(compressed_left + input_size - input_pos),
                      (unsigned)produced_total,
                      (unsigned)entry.uncompressed_size);
    }
    return ok && produced_total == entry.uncompressed_size;
}

bool EpubZipArchive::extract_to_file(const char* name,
                                     const char* output_path) {
    EpubZipEntry entry = {};
    if (!find(name, &entry)) return false;
    FILE* output = fopen(output_path, "wb");
    if (!output) return false;
    const bool ok = copy_entry(entry, output, nullptr, 0);
    fclose(output);
    if (!ok) remove(output_path);
    return ok;
}

bool EpubZipArchive::read_text(const char* name, char** out_text,
                               size_t* out_size, size_t max_size) {
    if (!out_text || !out_size) return false;
    *out_text = nullptr;
    *out_size = 0;
    EpubZipEntry entry = {};
    if (!find(name, &entry)) {
        Serial.printf("EPUB: ZIP entry not found: %s\n", name);
        return false;
    }
    Serial.printf("EPUB: ZIP entry %s method=%u packed=%u size=%u\n", name,
                  (unsigned)entry.compression_method,
                  (unsigned)entry.compressed_size,
                  (unsigned)entry.uncompressed_size);
    if (entry.uncompressed_size > max_size) {
        Serial.printf("EPUB: ZIP entry too large: %s\n", name);
        return false;
    }
    char* text = (char*)epub_alloc((size_t)entry.uncompressed_size + 1);
    if (!text) {
        Serial.printf("EPUB: no memory for ZIP entry: %s\n", name);
        return false;
    }
    if (!copy_entry(entry, nullptr, (uint8_t*)text,
                    entry.uncompressed_size)) {
        Serial.printf("EPUB: cannot decompress ZIP entry: %s\n", name);
        free(text);
        return false;
    }
    text[entry.uncompressed_size] = 0;
    *out_text = text;
    *out_size = entry.uncompressed_size;
    return true;
}
