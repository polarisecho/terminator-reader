#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct EpubZipEntry {
    uint32_t local_header_offset;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint16_t compression_method;
    uint16_t flags;
};

class EpubZipArchive {
public:
    EpubZipArchive();
    ~EpubZipArchive();

    bool open(const char* path);
    void close();
    bool is_open() const;

    bool find(const char* name, EpubZipEntry* out_entry);
    bool extract_to_file(const char* name, const char* output_path);

    // Allocates a NUL-terminated PSRAM buffer. The caller owns it and must use
    // free(). Intended for small XML files such as container.xml and OPF.
    bool read_text(const char* name, char** out_text, size_t* out_size,
                   size_t max_size);

private:
    bool locate_central_directory();
    bool copy_entry(const EpubZipEntry& entry, FILE* output,
                    uint8_t* memory, size_t memory_size);

    FILE* file_;
    uint32_t central_offset_;
    uint16_t entry_count_;
};
