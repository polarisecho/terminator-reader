#pragma once

#include <stdbool.h>
#include <stddef.h>

struct EpubMetadata {
    char title[256];
    char creator[256];
    char publisher[192];
    char date[64];
    char language[64];
    char identifier[256];
    char description[768];
};

// Reads only container.xml and the OPF package. It never scans or converts the
// spine, chapters, notes, navigation document or images.
bool epub_metadata_read(const char* epub_path, EpubMetadata* out);

// Extracts only the package-declared JPEG/PNG cover. output_stem is a full
// path without extension; out_path receives the actual .jpg/.png path.
bool epub_cover_extract(const char* epub_path, const char* output_stem,
                        char* out_path, size_t out_size);
