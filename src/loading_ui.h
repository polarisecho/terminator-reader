#pragma once

class FASTEPD;

enum LoadingUiKind {
    LOADING_UI_COVER_INDEX = 0,
    LOADING_UI_IMAGE_CACHE,
    LOADING_UI_BOOK_INDEX,
    LOADING_UI_INDEX_UPGRADE,
    LOADING_UI_GALLERY_INDEX,
};

// Loading operations may be nested (for example, a bookshelf cover build
// enters the image cache).  Only the outer operation owns the LED and the
// first promoted long-task page; nested operations never replace its text.
void loading_ui_init(FASTEPD& disp);
void loading_ui_set_default_name(const char* name);
void loading_ui_begin();
// Temporarily suppress only the indicator LED. Loading overlays and nested
// loading-state bookkeeping continue to work normally.
void loading_ui_suppress_led(bool suppressed);
void loading_ui_promote(LoadingUiKind kind, const char* name = nullptr);
void loading_ui_poll();
void loading_ui_end();
bool loading_ui_was_shown();
// Return whether a long overlay was shown since the outer load began, then
// consume that fact after the real content has replaced it.
bool loading_ui_take_shown();
