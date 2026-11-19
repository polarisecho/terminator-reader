#include "ui_assets.h"
#include <esp_partition.h>
#include <esp_rom_crc.h>
#include <string.h>

namespace {
constexpr char kMagic[8] = "TUIAS01";
constexpr auto kType = static_cast<esp_partition_type_t>(0x40);
constexpr auto kSubtype = static_cast<esp_partition_subtype_t>(0);
constexpr uint32_t kMaxEntries = 64;

struct Header {
    char magic[8];
    uint32_t size, count, crc;
};

struct Entry {
    char name[16];
    uint32_t offset, size;
};

static_assert(sizeof(Header) == 20 && sizeof(Entry) == 24, "UI asset image format");

const uint8_t* g_image = nullptr;
uint32_t g_count = 0;
}

bool ui_assets_init() {
    if (g_image) return true;
    const esp_partition_t* partition = esp_partition_find_first(kType, kSubtype, "ui_assets");
    Header header{};
    if (!partition || partition->size < sizeof(header) ||
        esp_partition_read(partition, 0, &header, sizeof(header)) != ESP_OK ||
        memcmp(header.magic, kMagic, sizeof(kMagic)) != 0 ||
        header.count == 0 || header.count > kMaxEntries ||
        header.size < sizeof(header) + header.count * sizeof(Entry) ||
        header.size > partition->size) return false;

    const void* mapping = nullptr;
    spi_flash_mmap_handle_t handle{};
    if (esp_partition_mmap(partition, 0, header.size, SPI_FLASH_MMAP_DATA,
                           &mapping, &handle) != ESP_OK) return false;
    const uint8_t* image = static_cast<const uint8_t*>(mapping);
    bool valid = esp_rom_crc32_le(0, image + sizeof(header), header.size - sizeof(header)) ==
        header.crc;
    uint32_t end = sizeof(header) + header.count * sizeof(Entry);
    const Entry* entries = reinterpret_cast<const Entry*>(image + sizeof(header));
    for (uint32_t i = 0; valid && i < header.count; ++i) {
        const Entry& entry = entries[i];
        valid = entry.name[0] && memchr(entry.name, 0, sizeof(entry.name)) &&
            entry.offset >= end && entry.offset % 4 == 0 && entry.offset <= header.size &&
            entry.size > 0 && entry.size <= header.size - entry.offset;
        if (valid) end = entry.offset + entry.size;
    }
    if (!valid) {
        spi_flash_munmap(handle);
        return false;
    }
    g_count = header.count;
    g_image = image;
    return true;
}

UiAsset ui_asset_find(const char* name) {
    if (!g_image || !name) return {};
    const Entry* entries = reinterpret_cast<const Entry*>(g_image + sizeof(Header));
    for (uint32_t i = 0; i < g_count; ++i) {
        if (strcmp(name, entries[i].name) == 0)
            return {g_image + entries[i].offset, entries[i].size};
    }
    return {};
}
