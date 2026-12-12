#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "reader_document.h"

class FASTEPD;

// ── 阅读器布局宏 ──
#define READER_MARGIN_LEFT    120
#define READER_MARGIN_TOP     120
#define READER_MARGIN_RIGHT   120
#define READER_MARGIN_BOTTOM  140
#define READER_LINE_HEIGHT_NUMERATOR          3
#define READER_LINE_HEIGHT_DENOMINATOR        2
#define READER_PARAGRAPH_HEIGHT_NUMERATOR     5
#define READER_PARAGRAPH_HEIGHT_DENOMINATOR   2
#define READER_INDENT         100   // 段落首行缩进（像素）
// 定义此项则每次打开 txt 都重建索引（调试用，正式发布注释掉）
// #define READER_FORCE_REBUILD
// ── 文本阅读器（UTF-8 TXT） ──

// 初始化布局参数
void reader_txt_init(FASTEPD& disp, int x, int y, int max_w, int line_h);
void reader_txt_set_page_number_offset(int offset);
void reader_txt_set_storage_id(const char* book_id);

struct ReaderTextStyleSpan {
    uint32_t start_offset;
    uint32_t end_offset;
    uint8_t font_id;
    uint8_t flags;
    uint16_t vector_px;
};

enum : uint8_t {
    READER_SIZE_HEADING = 1,
    READER_SIZE_SUPER = 2,
    READER_SIZE_SUB = 4,
};

enum : uint8_t {
    READER_DECORATION_UNDERLINE = 1,
    READER_DECORATION_STRIKE = 2,
    READER_DECORATION_OVERLINE = 4,
    READER_DECORATION_HIGHLIGHT = 8,
    READER_DECORATION_DASHED = 16,
    READER_DECORATION_DOTTED = 32,
    READER_DECORATION_BOLD = 64,
    READER_DECORATION_ITALIC = 128,
};

struct ReaderTextDecorationSpan {
    uint32_t start_offset;
    uint32_t end_offset;
    uint8_t flags;
    uint8_t font_mask; // Explicit font properties, including normal resets.
    uint8_t depth;
    uint8_t reserved;
};

// Spans are owned by the document backend and must remain valid while the TXT
// paginator is open. Passing nullptr/0 restores body-only layout.
void reader_txt_set_style_spans(const ReaderTextStyleSpan* spans, int count);
bool reader_txt_has_vector_styles();
void reader_txt_set_decoration_spans(const ReaderTextDecorationSpan* spans,
                                     int count);
// Appends a chapter title to the footer of the next foreground render only.
// Pre-rendered pages do not consume this label.
void reader_txt_set_footer_chapter_once(const char* title);
// Suppresses the automatic next-page pre-render after the next foreground
// page turn. Used by chapter navigation before its 1bpp SHIFT overlay.
void reader_txt_skip_pre_render_once();

typedef bool (*ReaderTxtExternalPageFn)(int page);
typedef bool (*ReaderTxtExternalRenderFn)(int page);
typedef bool (*ReaderTxtInlineImageRenderFn)(const char* resource,
                                             int x, int y,
                                             int width, int height);
typedef bool (*ReaderTxtInlineImageSizeFn)(const char* resource,
                                           int* width, int* height);
void reader_txt_set_external_page_callbacks(ReaderTxtExternalPageFn is_external,
                                            ReaderTxtExternalRenderFn render);
void reader_txt_set_inline_image_callbacks(ReaderTxtInlineImageRenderFn render,
                                           ReaderTxtInlineImageSizeFn size);

// 打开文本文件（首次自动建立可删除的 /sdcard/temp/reader/<id>/pages.idx）
bool reader_txt_open(const char* txt_path);
void reader_txt_close();
bool reader_txt_rebuild_index();

// 翻页
void reader_txt_next_page();
void reader_txt_prev_page();
void reader_txt_move_pages(int delta);
bool reader_txt_jump_page(int page);
int reader_txt_page_for_offset(uint32_t offset);
int reader_txt_page_for_position(uint32_t offset, uint16_t note_offset);
uint32_t reader_txt_page_offset(int page);
uint32_t reader_txt_current_offset();
uint16_t reader_txt_current_note_offset();
bool reader_txt_restore_position(uint32_t offset, uint16_t note_offset);
bool reader_txt_restore_offset(uint32_t offset);
bool reader_txt_jump_position(uint32_t offset, uint16_t note_offset);
bool reader_txt_jump_offset(uint32_t offset);

// 渲染当前页（需主字体已初始化）
void reader_txt_render();
void reader_txt_render_screenshot();

// Restore the retained current page and refresh it; render only on cache miss.
void reader_txt_show_current();

// 查询
int reader_txt_current_page();
int reader_txt_total_pages();

// 当前累计阅读时间（秒）
uint32_t reader_txt_reading_time_sec();

// Five persistent bookmark slots stored in the existing .idx header.
// Pages are zero-based internally; an unset slot returns -1.
int  reader_txt_bookmark_page(int slot);
bool reader_txt_bookmark_set_current(int slot);
bool reader_txt_bookmark_jump(int slot);

// 触发下一页预渲染（初始显示后调用）
void reader_txt_pre_render();
void reader_txt_invalidate_pre_render();

// 保存当前页码到索引文件（退出阅读时调用）
void reader_txt_save_page();
