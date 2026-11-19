"""Run the actual EPUB note collectors on desktop fixtures and optional EPUBs.

Usage: python test/epub_notes/run_tests.py [book.epub ...]
All generated sources, binaries and extracted XHTML stay in a temporary folder.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

root = Path(__file__).resolve().parents[2]
source = (root / 'src/app_reader_epub.cpp').read_text(encoding='utf-8')


def function(name):
    match = re.search(r'^[^\s{};][^\n;{}]*\b' + name +
                      r'\([^;{}]*?\)\s*\{', source, re.M)
    if not match:
        raise ValueError(name)
    end = source.index('\n}', match.end()) + 2
    return source[match.start():end]


functions = [
    'epub_alloc', 'epub_strdup', 'extract_attribute', 'range_contains_ci', 'hex_value',
    'decode_path_escapes', 'resolve_resource_path', 'append_utf8',
    'decode_toc_title', 'free_note', 'clear_note_defs', 'value_has_token_ci',
    'note_semantic_token', 'tag_is_note_target', 'note_like_id', 'element_name',
    'note_text_after_backlink', 'leading_note_id', 'strip_note_text',
    'make_cross_note_key', 'find_cross_note', 'find_cross_note_id',
    'compare_cross_notes', 'cross_note_page', 'add_cross_note', 'note_collection_starts_near_body', 'collect_cross_notes_from_html',
    'clear_cross_notes', 'clear_note_links', 'numbered_note_label',
    'collect_note_links', 'compare_note_links', 'resolve_note_links',
    'collect_notes', 'compare_note_offsets', 'prepare_note_hide_offsets',
]
prelude = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <sys/stat.h>
#include <string>
#include <fstream>
#include <sstream>
using std::min;
constexpr int MALLOC_CAP_SPIRAM = 0, MALLOC_CAP_8BIT = 0;
void* heap_caps_malloc(size_t n, int) { return malloc(n); }
void* ps_realloc(void* p, size_t n) { return realloc(p, n); }
const char* strcasestr(const char* text, const char* wanted) {
    size_t n = strlen(wanted);
    for (; *text; ++text) if (strncasecmp(text, wanted, n) == 0) return text;
    return nullptr;
}
struct { template<class... T> void printf(const char*, T...) {} } Serial;
constexpr size_t EPUB_NOTE_TEXT_LIMIT = 4093;
bool numbered_note_label(const char* label);
int utf8_char_length(uint8_t c) {
    return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
}
'''
state = source[source.index('struct NoteDef {'):source.index('TocBuildEntry* g_build_toc')]
main = r'''
std::string read_file(const char* path) {
    std::ifstream file(path, std::ios::binary);
    assert(file.good());
    std::ostringstream data; data << file.rdbuf(); return data.str();
}
void scan(const char* resource, const char* html) {
    collect_cross_notes_from_html(resource, html);
    collect_note_links(resource, html);
}
void finish() {
    resolve_note_links();
    if (g_cross_note_count > 1)
        qsort(g_cross_notes, g_cross_note_count, sizeof(CrossNoteDef), compare_cross_notes);
}
void reset() { clear_note_links(); clear_cross_notes(); }
int main(int argc, char** argv) {
    // Fragment-only backlinks must not fold a mixed-content chapter.
    char resolved[512];
    assert(resolve_resource_path("OEBPS/chapter1.xhtml", "#ref-3", resolved, sizeof(resolved)));
    assert(strcmp(resolved, "OEBPS/chapter1.xhtml") == 0);
    assert(resolve_resource_path("OEBPS/chapter1.xhtml", "chapter2.xhtml#ref", resolved, sizeof(resolved)));
    assert(strcmp(resolved, "OEBPS/chapter2.xhtml") == 0);
    scan("OEBPS/chapter1.xhtml", R"(<h1>Body chapter</h1><p>Keep this text.</p>
<p>Reference<a id="ref-3" href="#fn-3"><sup>[3]</sup></a></p>
<p><a id="fn-3" href="#ref-3">[3]</a>Definition.</p>)");
    finish(); assert(g_cross_note_count == 1);
    assert(!cross_note_page("OEBPS/chapter1.xhtml"));
    strcpy(g_current_xhtml_path,"OEBPS/chapter1.xhtml");
    assert(prepare_note_hide_offsets() && g_note_hide_count == 1); reset();

    // Same-document fragments, arbitrary names, and inherited paragraph IDs.
    const char* local = R"(<p>Text<a name="source" href="#anything"><sup>[1]</sup></a>.</p>
<p id="anything"><a href="#source">[1]</a>Note &amp; explanation.</p>)";
    scan("text/ch.html", local); finish();
    assert(g_cross_note_count == 1);
    strcpy(g_current_xhtml_path, "text/ch.html");
    assert(find_cross_note("#anything"));
    assert(strcmp(g_cross_notes[0].note.text, "[1] Note & explanation.") == 0);
    assert(prepare_note_hide_offsets() && g_note_hide_count == 1);
    assert(g_note_hide_offsets[0] == strstr(local, "<p id=") - local);
    reset();

    // Separate-document pairs, old name targets, and circled source labels.
    scan("text/body.html", R"(<p>Text<sup id="x"><a href="notes.html#y">①</a></sup>.</p>)");
    scan("text/notes.html", R"(<p><a name="y" href="body.html#x">↩</a>Explanation.</p>)");
    finish(); assert(g_cross_note_count == 1);
    assert(strcmp(g_cross_notes[0].key, "text/notes.html#y") == 0);
    assert(strcmp(g_cross_notes[0].note.text, "Explanation.") == 0);
    assert(!g_cross_notes[0].fold_page); reset();

    scan("text/ch.html", R"(<p>Text<a id="x" href="#y"><sup>①</sup></a></p>
<p><a id="y" href="#x">①</a>Circled note</p>)");
    finish(); assert(g_cross_note_count == 1);
    assert(strcmp(g_cross_notes[0].note.text, "[①] Circled note") == 0); reset();

    // Ordinary links, TOCs, pure text, and broken pairs are not notes.
    scan("text/ch.html", R"(<p><a id="a" href="#b">Chapter 1</a></p>
<p><a id="b" href="#a">Back</a>Some text</p>
<p>Plain ①</p><p>① Plain explanation</p>
<p>Text<a id="c" href="#d"><sup>2</sup></a></p>
<p><a id="d" href="#missing">2</a>Wrong backlink</p>)");
    finish(); assert(g_cross_note_count == 0); reset();

    // Known classes keep their priority, and include the new publisher variant.
    scan("text/ch.html", R"(<p>Text<a id="r" href="ch.html#n"><sup>[1]</sup></a></p>
<p class="notecontent"><a id="n" href="ch.html#r">[1]</a>Known note</p>)");
    finish(); assert(g_cross_note_count == 1);
    assert(g_cross_notes[0].hide_offset == UINT32_MAX); reset();

    // A chapter can contain a footnotes collection after substantial body
    // text; it must not be mistaken for a standalone note page.
    std::string mixed = "<html><body><p>" + std::string(300, 'x') +
        "</p><div class='footnotes'><div><p><a id='footnote-1' href='#ref-1'>[1]</a>Note</p></div></div></body></html>";
    scan("text/mixed.html", mixed.c_str()); finish();
    assert(!cross_note_page("text/mixed.html")); reset();

    // Many links exercise table growth and sorted lookup rather than rescans.
    std::string many;
    for (int i = 0; i < 200; ++i) {
        auto n = std::to_string(i);
        many += "<p>Text<a id='r" + n + "' href='#n" + n + "'><sup>1</sup></a></p>";
        many += "<p><a id='n" + n + "' href='#r" + n + "'>1</a>Definition</p>";
    }
    scan("text/ch.html", many.c_str()); finish();
    assert(g_cross_note_count == 200); reset();
    puts("synthetic note tests passed");

    // Optional real-book regression: resource/path argument pairs.
    for (int i = 1; i + 1 < argc; i += 2) {
        auto html = read_file(argv[i + 1]); scan(argv[i], html.c_str());
    }
    finish();
    printf("definitions=%d\n", g_cross_note_count);
    for (int i = 1; i + 1 < argc; i += 2)
        if (cross_note_page(argv[i])) printf("folded=%s\n", argv[i]);
    int local_duplicates = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        snprintf(g_current_xhtml_path, sizeof(g_current_xhtml_path), "%s", argv[i]);
        assert(collect_notes(argv[i + 1]));
        local_duplicates += g_note_count;
        clear_note_defs(g_notes, g_note_count);
        g_notes = nullptr; g_note_count = 0;
    }
    printf("remaining local definitions=%d\n", local_duplicates);
    reset();
}
'''
with tempfile.TemporaryDirectory(prefix='epub-note-tests-') as temp_dir:
    temp = Path(temp_dir)
    cpp = temp / 'notes.cpp'
    cpp.write_text(prelude + state + '\n'.join(function(n) for n in functions) + main,
                   encoding='utf-8')
    exe = temp / 'notes.exe'
    subprocess.run(['g++', '-std=c++11', '-O2', '-Wall', '-Wextra', str(cpp),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    for book in sys.argv[1:]:
        args = []
        with zipfile.ZipFile(book) as archive:
            for i, name in enumerate(archive.namelist()):
                if Path(name).suffix.lower() not in ('.html', '.htm', '.xhtml'):
                    continue
                path = temp / f'chapter-{i}.html'
                path.write_bytes(archive.read(name))
                args.extend((name, str(path)))
        print(Path(book).name, flush=True)
        subprocess.run([str(exe), *args], check=True)
