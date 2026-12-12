#pragma once
#include <stdint.h>

class FASTEPD;

// ── 图片渲染旋转接口 ──
// 设置图片相对"正立"朝向的额外旋转（0/90/180/270）。
// 默认 0 = 图片按原始朝向显示（直接的样子）。在旋转面板上会自动做
// 坐标变换，保证图片始终正立。
void img_set_rotation(int rot);
int  img_get_rotation();

// Temporarily force the uniform gray>>4 mapping. Callers that enable this
// should disable it after rendering so normal image-path policy is preserved.
void img_set_force_linear_gray(bool enabled);

// Floyd-Steinberg runs after resizing continuous gray to the final dimensions.
// PNG uses scanlines; JPEG callbacks first assemble complete MCU-height strips.
void img_set_floyd_steinberg(bool enabled);

// Scale small images up as well as large images down, preserving aspect ratio.
void img_set_force_fullscreen(bool enabled);

// Limit enlargement after aspect fitting. 0 means unlimited, 1 means native
// size only, and N allows at most N destination pixels per source pixel.
void img_set_max_upscale(int factor);

// Read the source dimensions without decoding pixels. Supports the same JPEG
// and PNG inputs as the image renderer.
bool img_get_dimensions(const char* path, int* width, int* height);

// Restrict aspect-fit rendering to a logical screen rectangle. This is used
// by small 4bpp UI previews; clear it after drawing.
void img_set_target_rect(int x, int y, int width, int height);
void img_clear_target_rect();

// Optional cache namespace used by embedded previews. Gallery small/large
// thumbnails use distinct namespaces so their fixed-size payloads never
// invalidate each other. Pass nullptr/empty for normal full-page images.
void img_set_cache_variant(const char* variant);
// Cheap readiness probe for loading UI decisions. A valid-looking cache file
// or a source-matched negative marker counts as ready; normal decode still
// performs the full header validation.
bool img_cache_ready(const char* img_path);
// Remove the normal full-image and image-settings preview caches. Gallery
// thumbnail variants are also removed unless include_gallery_thumbnails=false.
bool img_clear_caches(const char* img_path,
                      bool include_gallery_thumbnails = true);
// Remove only this image's small/large gallery thumbnail caches.
bool img_clear_gallery_thumbnail_caches(const char* img_path);
// Remove the complete small/large gallery thumbnail cache trees.
bool img_clear_all_gallery_caches();

// Restore the last cached orientation for this image. The payload itself is
// still validated by img_show_*_cached() before display.
bool img_restore_cached_rotation(FASTEPD& disp, const char* img_path);

// 从 SD 解码 JPEG 并绘制到当前 4bpp 缓冲区。
// 按 img_get_rotation() 旋转；小图原尺寸、大图等比缩放到屏内并居中。
// 显示需处于 BB_MODE_4BPP 且有有效 framebuffer。
bool img_draw_jpeg_4bpp_from_sd(FASTEPD& disp, const char* path);

// 从 SD 解码 PNG 并绘制到当前 4bpp 缓冲区（同 JPG 规则：旋转+缩放居中）。
bool img_draw_png_4bpp_from_sd(FASTEPD& disp, const char* path);

// ── JPG 缓存显示 ──
// 1. 先查 /sdcard/temp/<原路径结构>/<文件名>.jpg.tmp
// 2. 命中则直接恢复；未命中则渲染 JPG（旋转+缩放居中）后存缓存，下次秒开
// Book callers can opt in to automatic contrast on high-confidence white documents.
bool img_show_jpg_cached(FASTEPD& disp, const char* jpg_path,
                         bool auto_white_document = false);

// ── PNG 缓存显示（同 JPG 规则） ──
bool img_show_png_cached(FASTEPD& disp, const char* png_path,
                         bool auto_white_document = false);

// Error from the most recent image decode, including a cached failure. JPEG
// values are JPEGDEC codes; PNG values are PNGdec codes.
int img_get_last_error();

// Draw a full-page fallback containing ERR=<code> and the source basename.
// The caller remains responsible for issuing the panel update.
void img_draw_error_placeholder(FASTEPD& disp, const char* img_path,
                                int error);

// Group page composition: snapshot cache misses now, persist after the caller's
// physical update. Always pair begin/end, including error exits. Nested batches
// flush only at the outer end; allocation failure/budget overflow writes
// synchronously. Optional stable_framebuffer lends the single-image reader's
// buffer without a snapshot: it MUST remain alive and unmodified until end,
// including through any nested batch. Only the outer begin sets this option.
void img_cache_batch_begin(const uint8_t* stable_framebuffer = nullptr);
void img_cache_batch_end();

bool img_draw_cover(FASTEPD& disp,const char* path,bool png,int x,int y,int width,int height,
                    bool fs,bool linear,int mask_paint,bool thin_lines);
