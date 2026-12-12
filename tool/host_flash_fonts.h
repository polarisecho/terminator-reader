#pragma once

#include "ui_assets.h"
#include "utf8font.h"
#include <cstdio>
#include <cstring>
#include <vector>

inline std::vector<uint8_t> host_ui_image;

inline uint32_t host_ui_u32(const uint8_t* p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

inline UiAsset ui_asset_find(const char* name) {
    const auto& image = host_ui_image;
    if (image.empty()) return {};
    const uint32_t count = host_ui_u32(image.data() + 12);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* entry = image.data() + 20 + i * 24;
        if (strncmp(name, reinterpret_cast<const char*>(entry), 16)) continue;
        const uint32_t offset = host_ui_u32(entry + 16);
        const uint32_t length = host_ui_u32(entry + 20);
        if (offset > image.size() || length > image.size() - offset) return {};
        return {image.data() + offset, length};
    }
    return {};
}

inline bool load_host_flash_fonts(const char* path) {
    std::vector<uint8_t> image;
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    const long size = ftell(file);
    if (size < 20 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    image.resize(size);
    const size_t read = fread(image.data(), 1, image.size(), file);
    fclose(file);
    if (read != image.size() || memcmp(image.data(), "TUIAS01", 8)) return false;
    const uint32_t count = host_ui_u32(image.data() + 12);
    if (!count || count > 64 || 20 + count * 24 > image.size()) return false;
    host_ui_image.swap(image);
    for (int id = UTF8FONT_ASCII_40; id <= UTF8FONT_ASCII_120; ++id) {
        const auto font = static_cast<Utf8FontId>(id);
        const int em = utf8font_flash_ascii_size(font);
        char name[16];
        snprintf(name, sizeof(name), "ascii%d.fdx", em);
        const UiAsset index = ui_asset_find(name);
        snprintf(name, sizeof(name), "ascii%d.fnt", em);
        const UiAsset pixels = ui_asset_find(name);
        if (!utf8font_register_flash_ascii(font, index.data, index.size, pixels.data, pixels.size))
            return false;
    }
    return true;
}
