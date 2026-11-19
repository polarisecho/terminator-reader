# Reference-line continuation regression

Run from the repository root:

```powershell
python test/reader_note_lines/run_tests.py
```

Requires Python, g++, and the shipped 80/100 bitmap fonts. The harness compiles
production pagination, index save/load, position lookup and body/note rendering
with a host framebuffer, recording emitted glyphs instead of driving hardware.

Cases cover short notes, notes at the start of a line, multiple references on one
line, two long notes crossing read buffers, no remaining room for an annotation
line, mixed font sizes, and a tail wrapping onto later lines. It checks that body
and annotation text occur exactly once, reference labels stay on the body page,
and rendering in reverse order after reloading the index is identical.

Generated host files are under `tmp/note-line-test/`. This does not verify the
physical display or firmware flashing.
