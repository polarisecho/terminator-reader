"""Compile production CSS parsing/cascade and span resolution for host regressions."""
import ast
from pathlib import Path
import re
import subprocess
import tempfile
ROOT = Path(__file__).resolve().parents[2]
helper = (ROOT/'tool/ui_simulator/run.py').read_text(encoding='utf-8')
node = next(n for n in ast.parse(helper).body if isinstance(n, ast.FunctionDef) and n.name == 'function')
exec(ast.get_source_segment(helper, node))
epub = (ROOT/'src/app_reader_epub.cpp').read_text(encoding='utf-8')
txt = (ROOT/'src/app_reader_txt.cpp').read_text(encoding='utf-8')
code = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include "app_reader_txt.h"
using std::min; using std::max;
static char* strcasestr(const char* haystack,const char* needle) {
    for (const char* p=haystack; *p; ++p)
        if (!strncasecmp(p,needle,strlen(needle))) return const_cast<char*>(p);
    return nullptr;
}
struct Display { int width() { return 1404; } }; Display* g_epub_disp=nullptr;
static void* epub_alloc(size_t n) { return malloc(n); }
static void* ps_realloc(void* p,size_t n) { return realloc(p,n); }
struct TextWriter { uint32_t offset; };
static uint32_t writer_position(const TextWriter* w) { return w->offset; }
'''
for name in ('CssRule','BlockContext','DecorationContext'):
    code += re.search(r'struct '+name+r' \{.*?\n\};',epub,re.S)[0]+'\n'
code += re.search(r'enum : uint16_t \{\s*CSS_TEXT_INDENT.*?\n\};',epub,re.S)[0]
code += r'''
CssRule rules[20]={}; CssRule* g_css_rules=rules; int g_css_rule_count=0;
BlockContext* g_block_stack=nullptr; int g_block_depth=0;
uint32_t g_active_stylesheet_hashes[]={1}; int g_active_stylesheet_count=1;
ReaderTextDecorationSpan* g_build_decorations=nullptr;
int g_build_decoration_count=0, g_build_decoration_capacity=0;
DecorationContext g_decoration_stack[64]={}; int g_decoration_depth=0;
uint32_t g_style_output_base=0;
const ReaderTextDecorationSpan* g_decoration_spans=nullptr; int g_decoration_span_count=0;
'''
for name in ('extract_attribute','css_stylesheet_active','css_length_px','css_shorthand_left',
             'parse_css_declarations','class_has','simple_selector_matches','css_selector_matches',
             'decoration_flags_for_element','append_decoration_span','open_decoration','close_decoration'):
    code += function(epub,name)+'\n'
code += function(txt,'decorations_for_offset')
code += r'''
static void rule(const char* selector,const char* css,int specificity,uint32_t hash=1) {
    auto& r=rules[g_css_rule_count++]; r={}; strcpy(r.selector,selector);
    r.specificity=specificity; r.stylesheet_hash=hash;
    parse_css_declarations(css,css+strlen(css),&r);
}
static ReaderTextDecorationSpan style(const char* name,const char* tag,int depth) {
    ReaderTextDecorationSpan s={0,100,0,0,(uint8_t)depth,0};
    s.flags=decoration_flags_for_element(name,tag,tag+strlen(tag),&s.font_mask); return s;
}
int main() {
    static_assert(sizeof(ReaderTextDecorationSpan)==12,"cache record size");
    const int B=READER_DECORATION_BOLD,I=READER_DECORATION_ITALIC;
    rule(".heavy","font-weight:700; font-style:oblique",10);
    auto outer=style("span","<span class='heavy'>",1); assert(outer.flags==(B|I));
    auto inner=style("span","<span style='font-weight:normal'>",2);
    auto inherited=style("b","<b style='font-weight:inherit'>",3); assert(!(inherited.font_mask&B));
    ReaderTextDecorationSpan spans[]={inner,outer,inherited};
    inner.start_offset=10; inner.end_offset=20; spans[0]=inner;
    g_decoration_spans=spans; g_decoration_span_count=3; uint32_t next;
    assert(decorations_for_offset(5,&next)==(B|I) && next==10);
    assert(decorations_for_offset(15,&next)==I && next==20);
    assert(decorations_for_offset(25,&next)==(B|I));
    rule("span","font-weight:normal !important; font-weight:bold",1);
    assert(!(style("span","<span class='heavy' style='font-weight:900'>",1).flags&B));
    assert(style("span","<span style='font-weight:900 !important'>",1).flags&B);
    rule("span","font-style:normal",1);
    assert(style("span","<span class='heavy'>",1).flags&I); // class beats later tag
    rule(".heavy","font-style:normal",10);
    assert(!(style("span","<span class='heavy'>",1).flags&I)); // later equal specificity
    rule(".heavy","font-style:italic !important",10,2);
    assert(!(style("span","<span class='heavy'>",1).flags&I)); // inactive stylesheet
    g_css_rule_count=0;
    assert(style("em","<em>",1).flags&I);
    assert(!(style("em","<em style='font-style:normal'>",1).flags&I));
    assert(!(style("span","<span style='font-weight:599'>",1).flags&B));
    assert(style("span","<span style='font-weight:600'>",1).flags&B);
    assert(!(style("span","<span style='font-weight:700junk'>",1).font_mask&B));
    assert(style("span","<span style='font-style:ITALIC'>",1).flags&I);
    // Explicit normal must survive span creation/closure, including identical ranges.
    TextWriter writer={0};
    open_decoration(&writer,"b",B,B);
    open_decoration(&writer,"span",0,B);
    writer.offset=50; close_decoration(&writer,"span"); close_decoration(&writer,"b");
    assert(g_build_decoration_count==2);
    g_decoration_spans=g_build_decorations; g_decoration_span_count=2;
    assert(decorations_for_offset(10,&next)==0);
    free(g_build_decorations);
    puts("PASS: CSS values, tags, cascade, important, stylesheet isolation, nested resets, inheritance and cache spans");
}
'''
with tempfile.TemporaryDirectory(prefix='epub-font-css-') as folder:
    cpp=Path(folder)/'test.cpp'; exe=Path(folder)/'test.exe'
    cpp.write_text(code,encoding='utf-8')
    subprocess.run(['g++','-std=c++11','-O2','-I'+str(ROOT/'src'),str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
