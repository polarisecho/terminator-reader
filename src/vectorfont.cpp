#include "vectorfont.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include FT_OUTLINE_H
#include FT_SYSTEM_H
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#if defined(ARDUINO_ARCH_ESP32)
#include "esp_heap_caps.h"
#endif

namespace {
constexpr int kMaxPixelSize = 4096;
constexpr size_t kReadCacheSize = 4096;
constexpr size_t kAllocationLimit = 2 * 1024 * 1024;
constexpr size_t kOutlineLimit = 32 * 1024;
constexpr int kMaxReaderEm = 128;
const char* const kFiles[] = {"fzyx.otf", "systb.otf", "zilla-slab.light.ttf"};
char g_directory[192] = "/sdcard/font";
FT_Library g_library = nullptr;
FT_Face g_face = nullptr;
int g_face_id = -1, g_pixel_size = 0;
VectorFontError g_error = VECTORFONT_OK;
VectorFontMemory g_memory = {};
size_t g_allocated_bytes = 0;

struct CachedOutline {
    FT_Outline outline;
    uint32_t cp, last_use;
    int size, advance;
    VectorFont font;
    size_t bytes;
};
CachedOutline g_outlines[24] = {};
size_t g_outline_bytes = 0;
uint32_t g_outline_clock = 0;

// Eight cells of at most 128 * 128 / 2 bytes each.
struct ReaderCell {
    uint8_t* pixels;
    uint32_t cp, last_use;
    int em;
};
ReaderCell g_cells[8] = {};
uint32_t g_cell_clock = 0;

struct ReaderRoute {
    uint32_t cp;
    FT_UInt index;
    int font;
};
ReaderRoute g_routes[128] = {};

// max_align_t keeps the payload suitably aligned for every FreeType object.
struct alignas(max_align_t) Allocation { size_t size; };

void* font_alloc(FT_Memory, long size) {
    if (size <= 0 || (size_t)size > SIZE_MAX - sizeof(Allocation)) return nullptr;
    const size_t total = sizeof(Allocation) + (size_t)size;
    if (total > kAllocationLimit - g_allocated_bytes) return nullptr;
    Allocation* allocation = nullptr;
#if defined(ARDUINO_ARCH_ESP32)
    allocation = (Allocation*)heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    allocation = (Allocation*)malloc(total);
#endif
    if (!allocation) return nullptr;
    allocation->size = (size_t)size;
    g_allocated_bytes += total;
    g_memory.current_bytes += (size_t)size;
    if (g_memory.current_bytes > g_memory.peak_bytes)
        g_memory.peak_bytes = g_memory.current_bytes;
    return allocation + 1;
}

void font_free(FT_Memory, void* block) {
    if (!block) return;
    Allocation* allocation = (Allocation*)block - 1;
    g_allocated_bytes -= allocation->size + sizeof(Allocation);
    g_memory.current_bytes -= allocation->size;
    free(allocation);
}

void* font_realloc(FT_Memory memory, long old_size, long new_size, void* block) {
    if (new_size <= 0) { font_free(memory, block); return nullptr; }
    void* replacement = font_alloc(memory, new_size);
    if (!replacement) return nullptr; // Preserve the original block on failure.
    if (block && old_size > 0)
        memcpy(replacement, block, (size_t)(old_size < new_size ? old_size : new_size));
    font_free(memory, block);
    return replacement;
}

FT_MemoryRec_ g_allocator = {nullptr, font_alloc, font_free, font_realloc};
struct FontStream {
    FT_StreamRec stream = {};
    FILE* file = nullptr;
    unsigned long cache_offset = 0;
    size_t cache_size = 0;
    uint8_t cache[kReadCacheSize];
} g_stream;

unsigned long stream_read(FT_Stream stream, unsigned long offset,
                          unsigned char* buffer, unsigned long count) {
    FontStream* source = (FontStream*)stream->descriptor.pointer;
    if (!source || !source->file || offset > stream->size) return count ? 0 : 1;
    if (!count) return 0;
    if (!buffer || count > stream->size - offset) return 0;
    if (source->cache_size && offset >= source->cache_offset &&
        offset - source->cache_offset <= source->cache_size &&
        count <= source->cache_size - (offset - source->cache_offset)) {
        memcpy(buffer, source->cache + offset - source->cache_offset, count);
        return count;
    }
    if (offset > (unsigned long)LONG_MAX || fseek(source->file, (long)offset, SEEK_SET)) return 0;
    if (count > kReadCacheSize) return (unsigned long)fread(buffer, 1, count, source->file);
    source->cache_offset = offset;
    source->cache_size = fread(source->cache, 1, kReadCacheSize, source->file);
    if (source->cache_size < count) return 0;
    memcpy(buffer, source->cache, count);
    return count;
}

void stream_close(FT_Stream stream) {
    FontStream* source = (FontStream*)stream->descriptor.pointer;
    if (source && source->file) fclose(source->file);
    if (source) { source->file = nullptr; source->cache_size = 0; }
}

bool failure(VectorFontError error) { g_error = error; return false; }
bool ft_failure(FT_Error error) {
    return failure(error == FT_Err_Out_Of_Memory
        ? VECTORFONT_OUT_OF_MEMORY : VECTORFONT_DECODE_ERROR);
}

void close_face() {
    if (g_face) FT_Done_Face(g_face);
    g_face = nullptr;
    // Also handles an FT_Open_Face failure before it takes stream ownership.
    if (g_stream.file) stream_close(&g_stream.stream);
    g_face_id = -1;
    g_pixel_size = 0;
}

bool open_face(int font_id, int size) {
    if (!g_library) {
        FT_Error error = FT_New_Library(&g_allocator, &g_library);
        if (error) return ft_failure(error);
        FT_Add_Default_Modules(g_library);
        // FreeType's default registration returns void and can leave a
        // partially initialized library on allocation failure.
        const char* const modules[] = {"truetype", "cff", "sfnt", "psaux",
                                      "psnames", "pshinter", "smooth"};
        for (const char* module : modules) {
            if (FT_Get_Module(g_library, module)) continue;
            FT_Done_Library(g_library);
            g_library = nullptr;
            return failure(VECTORFONT_OUT_OF_MEMORY);
        }
    }
    if (g_face_id != font_id) {
        close_face(); // At most one SD file and one face are held at a time.
        char path[256];
        const int length = snprintf(path, sizeof(path), "%s/%s", g_directory, kFiles[font_id]);
        if (length < 0 || (size_t)length >= sizeof(path)) return failure(VECTORFONT_INVALID_ARGUMENT);
        g_stream.file = fopen(path, "rb");
        if (!g_stream.file) return failure(VECTORFONT_FILE_ERROR);
        if (fseek(g_stream.file, 0, SEEK_END)) { close_face(); return failure(VECTORFONT_FILE_ERROR); }
        const long file_size = ftell(g_stream.file);
        if (file_size <= 0 || fseek(g_stream.file, 0, SEEK_SET)) {
            close_face(); return failure(VECTORFONT_FILE_ERROR);
        }
        g_stream.stream = FT_StreamRec{};
        g_stream.stream.size = (unsigned long)file_size;
        g_stream.stream.descriptor.pointer = &g_stream;
        g_stream.stream.read = stream_read;
        g_stream.stream.close = stream_close;
        FT_Open_Args args = {};
        args.flags = FT_OPEN_STREAM;
        args.stream = &g_stream.stream;
        FT_Error error = FT_Open_Face(g_library, &args, 0, &g_face);
        if (!error) error = FT_Select_Charmap(g_face, FT_ENCODING_UNICODE);
        if (error) { close_face(); return ft_failure(error); }
        if (!FT_IS_SCALABLE(g_face)) { close_face(); return failure(VECTORFONT_DECODE_ERROR); }
        g_face_id = font_id;
    }
    if (g_pixel_size != size) {
        FT_Error error = FT_Set_Pixel_Sizes(g_face, 0, (FT_UInt)size);
        if (error) return ft_failure(error);
        g_pixel_size = size;
    }
    return true;
}

// Decode one Unicode scalar without truncating supplementary CJK characters.
bool next_codepoint(const char*& text, uint32_t& cp) {
    const unsigned char* p = (const unsigned char*)text;
    const unsigned char first = *p++;
    if (first < 0x80) { cp = first; text = (const char*)p; return true; }
    int remaining;
    uint32_t minimum;
    if (first >= 0xc2 && first <= 0xdf) { remaining = 1; cp = first & 31; minimum = 0x80; }
    else if (first >= 0xe0 && first <= 0xef) { remaining = 2; cp = first & 15; minimum = 0x800; }
    else if (first >= 0xf0 && first <= 0xf4) { remaining = 3; cp = first & 7; minimum = 0x10000; }
    else return failure(VECTORFONT_INVALID_UTF8);
    for (int i = 0; i < remaining; ++i) {
        if ((*p & 0xc0) != 0x80) return failure(VECTORFONT_INVALID_UTF8);
        cp = (cp << 6) | (*p++ & 63);
    }
    if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
        return failure(VECTORFONT_INVALID_UTF8);
    text = (const char*)p;
    return true;
}

bool load_index(FT_UInt index) {
    const FT_Error error = FT_Load_Glyph(g_face, index,
        FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT | FT_LOAD_NO_BITMAP);
    if (error) return ft_failure(error);
    if (g_face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return failure(VECTORFONT_DECODE_ERROR);
    g_error = VECTORFONT_OK;
    return true;
}

bool load_glyph(VectorFont font, int size, uint32_t cp) {
    const int latin_first[] = {VECTORFONT_ENGLISH, VECTORFONT_CHINESE_1, VECTORFONT_CHINESE_2};
    const int chinese_first[] = {VECTORFONT_CHINESE_1, VECTORFONT_CHINESE_2, VECTORFONT_ENGLISH};
    const int explicit_font[] = {(int)font};
    const int* order = font == VECTORFONT_AUTO ? (cp <= 0x024f ? latin_first : chinese_first) : explicit_font;
    const int count = font == VECTORFONT_AUTO ? 3 : 1;
    bool opened = false;
    VectorFontError open_error = VECTORFONT_FILE_ERROR;
    for (int i = 0; i < count; ++i) {
        if (!open_face(order[i], size)) { open_error = g_error; continue; }
        opened = true;
        const FT_UInt index = FT_Get_Char_Index(g_face, cp);
        if (index) return load_index(index);
    }
    return failure(opened ? VECTORFONT_MISSING_GLYPH : open_error);
}

bool load_reader_glyph(int size, uint32_t cp) {
    ReaderRoute& route = g_routes[cp % (sizeof(g_routes) / sizeof(g_routes[0]))];
    if (route.cp == cp) {
        if (!route.index) return failure(VECTORFONT_MISSING_GLYPH);
        return open_face(route.font, size) && load_index(route.index);
    }

    // The bundled Chinese 2 font covers extensions A and B. Try it first
    // there to keep a single open face useful across pages of uncommon Han.
    const bool extended_han = (cp >= 0x3400 && cp <= 0x4dbf) || cp >= 0x20000;
    const int order[] = {extended_han ? VECTORFONT_CHINESE_2 : VECTORFONT_CHINESE_1,
                         extended_han ? VECTORFONT_CHINESE_1 : VECTORFONT_CHINESE_2,
                         VECTORFONT_ENGLISH};
    bool all_opened = true;
    VectorFontError open_error = VECTORFONT_FILE_ERROR;
    for (int font : order) {
        if (!open_face(font, size)) {
            all_opened = false;
            if (open_error != VECTORFONT_OUT_OF_MEMORY) open_error = g_error;
            continue;
        }
        const FT_UInt index = FT_Get_Char_Index(g_face, cp);
        if (index && load_index(index)) {
            if (all_opened) route = {cp, index, font};
            return true;
        }
        if (index) return false;
    }
    if (all_opened) route = {cp, 0, 0};
    return failure(all_opened ? VECTORFONT_MISSING_GLYPH : open_error);
}

void discard_outline(CachedOutline& entry) {
    if (!entry.bytes) return;
    FT_Outline_Done(g_library, &entry.outline);
    g_outline_bytes -= entry.bytes;
    entry = {};
}

CachedOutline& oldest_outline(bool use_empty) {
    CachedOutline* oldest = nullptr;
    for (CachedOutline& entry : g_outlines) {
        if (!entry.bytes) {
            if (use_empty) return entry;
        } else if (!oldest || entry.last_use < oldest->last_use) {
            oldest = &entry;
        }
    }
    return *oldest;
}

bool text_outline(VectorFont font, int size, uint32_t cp,
                  FT_Outline*& outline, int& advance) {
    for (CachedOutline& entry : g_outlines) {
        if (entry.bytes && entry.cp == cp && entry.font == font && entry.size == size) {
            entry.last_use = ++g_outline_clock;
            outline = &entry.outline;
            advance = entry.advance;
            return true;
        }
    }
    if (!load_glyph(font, size, cp)) return false;
    outline = &g_face->glyph->outline;
    const FT_Pos width = (g_face->glyph->advance.x + 32) >> 6;
    if (width < 0 || width > 1000000) return failure(VECTORFONT_INVALID_ARGUMENT);
    advance = (int)width;

    const size_t bytes = outline->n_points * (sizeof(FT_Vector) + sizeof(outline->tags[0])) +
        outline->n_contours * sizeof(outline->contours[0]) + 3 * sizeof(Allocation);
    if (bytes <= kOutlineLimit) {
        while (g_outline_bytes > kOutlineLimit - bytes) discard_outline(oldest_outline(false));
        CachedOutline& entry = oldest_outline(true);
        discard_outline(entry);
        if (!FT_Outline_New(g_library, outline->n_points, outline->n_contours, &entry.outline)) {
            if (!FT_Outline_Copy(outline, &entry.outline)) {
                entry.cp = cp;
                entry.font = font;
                entry.size = size;
                entry.advance = advance;
                entry.last_use = ++g_outline_clock;
                entry.bytes = bytes;
                g_outline_bytes += bytes;
                outline = &entry.outline;
            } else {
                FT_Outline_Done(g_library, &entry.outline);
            }
        }
    }
    return true;
}

struct DrawContext {
    const VectorFontSurface* surface;
};

void draw_spans(int y, int count, const FT_Span* spans, void* user) {
    const DrawContext& context = *(const DrawContext*)user;
    const VectorFontSurface& surface = *context.surface;
    const int py = surface.height - 1 - y;
    for (int i = 0; i < count; ++i) {
        const int coverage = spans[i].coverage;
        const uint8_t color = (uint8_t)((surface.foreground * coverage +
            surface.background * (255 - coverage) + 127) / 255);
        surface.span(surface.context, spans[i].x, py, spans[i].len, color);
    }
}

bool render_outline(FT_Outline& outline, int x, int baseline,
                    const VectorFontSurface& surface) {
    DrawContext context = {&surface};
    // Translate before clipping because FreeType spans use unsigned x.
    const FT_Pos dx = (FT_Pos)x * 64;
    const FT_Pos dy = (FT_Pos)(surface.height - baseline) * 64;
    FT_Outline_Translate(&outline, dx, dy);
    FT_Raster_Params params = {};
    params.flags = FT_RASTER_FLAG_AA | FT_RASTER_FLAG_DIRECT | FT_RASTER_FLAG_CLIP;
    params.gray_spans = draw_spans;
    params.user = &context;
    params.clip_box.xMax = surface.width;
    params.clip_box.yMax = surface.height;
    const FT_Error error = FT_Outline_Render(g_library, &outline, &params);
    FT_Outline_Translate(&outline, -dx, -dy);
    return !error || ft_failure(error);
}

void cell_span(void* user, int x, int y, int length, uint8_t color) {
    ReaderCell& cell = *(ReaderCell*)user;
    uint8_t* row = cell.pixels + y * ((cell.em + 1) / 2);
    for (int i = x; i < x + length; ++i) {
        uint8_t& byte = row[i >> 1];
        if (i & 1) byte = (uint8_t)((byte & 0xf0) | color);
        else byte = (uint8_t)((byte & 0x0f) | (color << 4));
    }
}

bool run_text(VectorFont font, int size, const char* text, int x, int baseline,
              const VectorFontSurface* surface, VectorFontMetrics& result) {
    result = VectorFontMetrics{};
    g_error = VECTORFONT_OK;
    if ((unsigned)font > VECTORFONT_AUTO || size < 1 || size > kMaxPixelSize || !text)
        return failure(VECTORFONT_INVALID_ARGUMENT);
    // Keep all raster clipping and coordinate arithmetic safely in int range.
    if (surface && (x < -1000000 || x > 1000000 || baseline < -1000000 || baseline > 1000000))
        return failure(VECTORFONT_INVALID_ARGUMENT);
    while (*text) {
        uint32_t cp;
        if (!next_codepoint(text, cp)) return false;
        if (cp < 0x20 || cp == 0x7f || cp == 0x2028 || cp == 0x2029)
            return failure(VECTORFONT_INVALID_ARGUMENT); // Single physical line.
        FT_Outline* outline;
        int advance;
        if (!text_outline(font, size, cp, outline, advance)) return false;
        FT_BBox bounds;
        FT_Outline_Get_CBox(outline, &bounds);
        const int left = result.advance + (int)(bounds.xMin >> 6);
        const int right = result.advance + (int)((bounds.xMax + 63) >> 6);
        const int top = -(int)((bounds.yMax + 63) >> 6);
        const int bottom = -(int)(bounds.yMin >> 6);
        if (outline->n_points && right > left && bottom > top) {
            if (!result.has_ink) {
                result.left = left; result.right = right;
                result.top = top; result.bottom = bottom;
                result.has_ink = true;
            } else {
                if (left < result.left) result.left = left;
                if (right > result.right) result.right = right;
                if (top < result.top) result.top = top;
                if (bottom > result.bottom) result.bottom = bottom;
            }
            if (surface && !render_outline(*outline, x + result.advance, baseline, *surface))
                return false;
        }
        if (result.advance > 1000000 - advance)
            return failure(VECTORFONT_INVALID_ARGUMENT);
        result.advance += advance;
    }
    return true;
}
} // namespace

bool vectorfont_set_directory(const char* directory) {
    if (!directory || !*directory || strlen(directory) >= sizeof(g_directory))
        return failure(VECTORFONT_INVALID_ARGUMENT);
    // Allow callers to pass a pointer into a previously configured path.
    char replacement[sizeof(g_directory)];
    strcpy(replacement, directory);
    size_t length = strlen(replacement);
    while (length > 1 && replacement[length - 1] == '/') replacement[--length] = '\0';
    vectorfont_close();
    strcpy(g_directory, replacement);
    return true;
}

const char* vectorfont_filename(VectorFont font) {
    return (unsigned)font < 3 ? kFiles[(unsigned)font] : nullptr;
}

void vectorfont_close() {
    for (CachedOutline& entry : g_outlines) discard_outline(entry);
    for (ReaderCell& cell : g_cells) {
        font_free(nullptr, cell.pixels);
        cell = {};
    }
    memset(g_routes, 0, sizeof(g_routes));
    g_cell_clock = g_outline_clock = 0;
    close_face();
    if (g_library) FT_Done_Library(g_library);
    g_library = nullptr;
    // All live allocations should have been returned through font_free.
    // Keep the counter honest so lifecycle tests can detect a real leak.
    g_memory.peak_bytes = g_memory.current_bytes;
    g_error = VECTORFONT_OK;
}

const uint8_t* vectorfont_reader_glyph(uint32_t cp, int em) {
    if (cp < 0x20 || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) ||
        em < 1 || em > kMaxReaderEm) return nullptr;
    ReaderCell* victim = g_cells;
    for (ReaderCell& cell : g_cells) {
        if (cell.pixels && cell.cp == cp && cell.em == em) {
            cell.last_use = ++g_cell_clock;
            g_error = VECTORFONT_OK;
            return cell.pixels;
        }
        if (!cell.pixels || cell.last_use < victim->last_use) victim = &cell;
    }
    if (!load_reader_glyph(em, cp)) return nullptr;
    FT_Outline& outline = g_face->glyph->outline;
    if (!outline.n_points) return nullptr;
    const size_t bytes = (size_t)em * ((em + 1) / 2);
    if (victim->em != em) {
        font_free(nullptr, victim->pixels);
        *victim = {};
        victim->pixels = (uint8_t*)font_alloc(nullptr, bytes);
        if (!victim->pixels) { failure(VECTORFONT_OUT_OF_MEMORY); return nullptr; }
        victim->em = em;
    }
    victim->cp = 0;
    memset(victim->pixels, 0xff, bytes);
    VectorFontSurface surface{};
    surface.context = victim;
    surface.width = surface.height = em;
    surface.span = cell_span;
    // The converter aligns the bitmap sources to fzyx (ascender 850/1000 em).
    const int baseline = (em * 85 + 99) / 100;
    FT_BBox box;
    FT_Outline_Get_CBox(&outline, &box);
    const int left = (int)(box.xMin >> 6);
    const int right = (int)((box.xMax + 63) >> 6);
    const int x = (em - (right - left)) / 2 - left;
    if (!render_outline(outline, x, baseline, surface)) return nullptr;
    victim->cp = cp;
    victim->last_use = ++g_cell_clock;
    return victim->pixels;
}

VectorFontMemory vectorfont_memory() { return g_memory; }
VectorFontError vectorfont_last_error() { return g_error; }
int vectorfont_glyph_advance(uint32_t cp, int em) {
    FT_Outline* outline;
    int advance;
    g_error = VECTORFONT_OK;
    if (em < 1 || em > kMaxPixelSize ||
        !text_outline(VECTORFONT_AUTO, em, cp, outline, advance)) return -1;
    return advance;
}

bool vectorfont_draw_glyph(uint32_t cp, int em, int x, int baseline,
                           const VectorFontSurface& surface) {
    FT_Outline* outline;
    int advance;
    g_error = VECTORFONT_OK;
    if (em < 1 || em > kMaxPixelSize ||
        !text_outline(VECTORFONT_AUTO, em, cp, outline, advance)) return false;
    return !outline->n_points || render_outline(*outline, x, baseline, surface);
}

const char* vectorfont_error_string(VectorFontError error) {
    const char* const messages[] = {"ok", "invalid argument", "invalid UTF-8", "out of memory",
        "font file unavailable", "font decode failed", "glyph unavailable"};
    return (unsigned)error < sizeof(messages) / sizeof(messages[0]) ? messages[error] : "unknown error";
}

bool vectorfont_measure_text(VectorFont font, int size, const char* text, VectorFontMetrics* metrics) {
    if (!metrics) return failure(VECTORFONT_INVALID_ARGUMENT);
    return run_text(font, size, text, 0, 0, nullptr, *metrics);
}

bool vectorfont_draw_text(VectorFont font, int size, const char* text, int x, int baseline,
                          const VectorFontSurface& surface, VectorFontMetrics* metrics) {
    if (!surface.span || surface.width < 1 || surface.height < 1 ||
        surface.width > 32767 || surface.height > 32767 ||
        surface.foreground > 15 || surface.background > 15)
        return failure(VECTORFONT_INVALID_ARGUMENT);
    VectorFontMetrics result;
    const bool ok = run_text(font, size, text, x, baseline, &surface, result);
    if (metrics) *metrics = result;
    return ok;
}
