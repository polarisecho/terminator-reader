#pragma once

constexpr int READER_VISIBLE_FOOTER_PX = 112;
constexpr int READER_ALARM_FOOTER_PX = 102;
static_assert(READER_VISIBLE_FOOTER_PX >= READER_ALARM_FOOTER_PX,
              "Visible footer must cover the entire alarm overlay");

class FASTEPD;

// Reserved footer slot; never borrows either complete page buffer. Erasure
// follows the old glyph strokes with a one-pixel halo. A full page can have
// painted SHIFT itself; previous_if_unknown identifies that initial label.
void reader_footer_overlay(FASTEPD& display, const char* text,
                            const char* previous_if_unknown = nullptr);

bool reader_alarm_footer_overlay(FASTEPD& display, const char* battery,
                                 const char* alarm, const char* clock, bool shift);

// Restore the footer captured before the notice, or discard after a new page.
bool reader_alarm_footer_restore(FASTEPD& display);
void reader_alarm_footer_discard();
