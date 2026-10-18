#pragma once

class FASTEPD;

// Reserved footer slot; never borrows either complete page buffer. Erasure
// follows the old glyph strokes with a one-pixel halo. A full page can have
// painted SHIFT itself; previous_if_unknown identifies that initial label.
void reader_footer_overlay(FASTEPD& display, const char* text,
                            const char* previous_if_unknown = nullptr);
