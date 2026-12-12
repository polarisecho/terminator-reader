"""Exercise production note/CSS/XHTML flattening on the two-chapter regression EPUB."""
from pathlib import Path
import re,struct,subprocess,zipfile,tempfile,sys
R=Path(__file__).resolve().parents[2]
work=tempfile.TemporaryDirectory(prefix='epub-flatten-'); O=Path(work.name)
BOOK=Path(sys.argv[1]) if len(sys.argv)>1 else R/'tool/epub_font_test/output/字体与排版综合测试-v2.epub'
ns={'__file__':str(R/'test/epub_notes/run_tests.py')}
src=(R/'test/epub_notes/run_tests.py').read_text(encoding='utf-8');exec(src[:src.index("with tempfile.TemporaryDirectory")],ns)
s=ns['source']; fn=ns['function']; code=ns['prelude'].replace('using std::min;','using std::min; using std::max;').replace('const char* strcasestr(const char* text, const char* wanted)', 'char* strcasestr(const char* text, const char* wanted)').replace('return text;', 'return const_cast<char*>(text);')
code+='#include "app_reader_txt.h"\n#include "utf8font.h"\n#include "vectorfont.h"\n'
code=code.replace('int utf8_char_length(uint8_t c)', 'uint8_t utf8_char_length(uint8_t c)')
for name in ['TextWriter','CssRule','BlockContext','DecorationContext']:
 code+=re.search(r'struct '+name+r' \{.*?\n\};',s,re.S)[0]+'\n'
code+=ns['state']
code+=re.search(r'enum : uint16_t \{\s*CSS_TEXT_INDENT.*?\n\};',s,re.S)[0]
code+=r'''
constexpr size_t EPUB_CAPTION_TEXT_LIMIT=2048;
static uint32_t millis(){return 0;} static void loading_ui_poll(){}
struct Display{int width(){return 1404;}}; Display* g_epub_disp=nullptr;
CssRule* g_css_rules=nullptr; int g_css_rule_count=0,g_css_rule_capacity=0;
uint32_t g_parsing_stylesheet_hash=1; uint32_t g_active_stylesheet_hashes[16]={1}; int g_active_stylesheet_count=1;
BlockContext blocks[64]; BlockContext* g_block_stack=blocks; int g_block_depth=0,g_block_capacity=64;
DecorationContext g_decoration_stack[64]; int g_decoration_depth=0;
ReaderTextDecorationSpan* g_build_decorations=nullptr; int g_build_decoration_count=0,g_build_decoration_capacity=0;
ReaderTextStyleSpan* g_build_styles=nullptr; int g_build_style_count=0,g_build_style_capacity=0;
uint32_t g_size_run_start=0,g_style_output_base=0; float g_root_css_px=16,g_body_css_px=16;
char g_build_cover_resource[512]={};
uint32_t g_build_alt_font_signature=0;
static uint32_t alt_font_signature(){return 42;}
static uint8_t active_font=UTF8FONT_BODY;
uint8_t utf8font_current_font(){return active_font;}
bool utf8font_select_font(uint8_t font){active_font=font; return true;}
int utf8font_font_height(uint8_t font){return font==UTF8FONT_SMALL ? 72 : 80;}
bool utf8font_find_glyph(uint32_t cp, GlyphInfo*) {
 return (active_font==UTF8FONT_BODY && cp==0x3400) ||
        (active_font==UTF8FONT_SMALL && cp==0x3402);
}
const uint8_t* vectorfont_reader_glyph(uint32_t cp,int em) {
 static const uint8_t pixels[]={0};
 return cp==0x20bb7 && em==80 ? pixels : nullptr;
}
int vectorfont_glyph_advance(uint32_t cp,int em){return cp==0x3401 && em==160 ? em : -1;}
static void map_toc_anchor(const TextWriter*,const char*){}
static void select_xhtml_stylesheets(const char*){}
'''
functions=list(ns['functions'])+['cross_note_page','css_path_hash','css_stylesheet_active','css_length_px','css_shorthand_left','parse_css_declarations','css_specificity','add_css_rule','parse_css_text','class_has','simple_selector_matches','css_selector_matches','compute_block_context','append_decoration_span','append_font_span','finish_font_run','apply_element_font','decoration_flags_for_element','open_decoration','close_decoration','writer_flush','writer_raw_bytes','writer_layout','writer_newline','cjk_text_codepoint','no_space_before_codepoint','writer_text_bytes','writer_character','writer_codepoint','writer_note','find_note','emit_entity','is_block_tag','writer_position','writer_caption','attribute_pixels','image_class_is_inline','image_is_explicitly_inline','rare_ideograph_alt','alt_glyph_supported','writer_image','handle_tag','append_xhtml_text']
bodies=[fn(n) for n in dict.fromkeys(functions)]
code+='\n'.join(b[:b.index('{')]+';' for b in bodies)+'\n'+'\n'.join(b.replace('bool plain_text = false','bool plain_text') for b in bodies)
ns['source']=(R/'src/utf8font.cpp').read_text(encoding='utf-8')
code=re.sub(r'uint8_t utf8_char_length\(uint8_t c\) \{[^}]+\}', lambda _: fn('utf8_char_length'), code)
code+='\n'+fn('decode_utf8_to_codepoint')+'\n'
code+=r'''
#include <fstream>
#include <sstream>
static std::string read(const char* p){std::ifstream f(p,std::ios::binary);std::ostringstream s;s<<f.rdbuf();return s.str();}
int main(int argc,char** argv){
 auto css=read(argv[1]); parse_css_text(&css[0]);
 for(int i=2;i<argc;i++){auto html=read(argv[i]);const char* resource=i==2?"OEBPS/chapter1.xhtml":"OEBPS/chapter2.xhtml";collect_cross_notes_from_html(resource,html.c_str());collect_note_links(resource,html.c_str());}
 resolve_note_links();qsort(g_cross_notes,g_cross_note_count,sizeof(CrossNoteDef),compare_cross_notes);
 for(int i=2;i<argc;i++) {g_build_style_count=0;g_block_depth=0;strcpy(g_current_xhtml_path,i==2?"OEBPS/chapter1.xhtml":"OEBPS/chapter2.xhtml");
 assert(!cross_note_page(g_current_xhtml_path)); FILE* out=fopen((std::string(argv[i])+".flat").c_str(),"wb");assert(append_xhtml_text(argv[i],out));fclose(out); FILE* st=fopen((std::string(argv[i])+".flat.styles").c_str(),"wb"); fwrite(g_build_styles,sizeof(ReaderTextStyleSpan),g_build_style_count,st); fclose(st);printf("FLAT %s fold=%d\n",g_current_xhtml_path,cross_note_page(g_current_xhtml_path));}
}
'''
(O/'probe.cpp').write_text(code,encoding='utf-8')
subprocess.run(['g++','-std=c++11','-O0','-I'+str(R/'src'),str(O/'probe.cpp'),'-o',str(O/'probe.exe')],check=True)
with zipfile.ZipFile(BOOK) as z:
 for name in ['styles.css','chapter1.xhtml','chapter2.xhtml']:(O/name).write_bytes(z.read('OEBPS/'+name))
subprocess.run([str(O/'probe.exe'),str(O/'styles.css'),str(O/'chapter1.xhtml'),str(O/'chapter2.xhtml')],check=True)
first=(O/'chapter1.xhtml.flat').read_bytes(); second=(O/'chapter2.xhtml.flat').read_bytes()
assert '中文复杂文本'.encode() in first
assert first.count('双向锚点注释：正文注号与注释编号互相链接。'.encode()) == 1
for text in ['OEBPS/images/logo.png','OEBPS/images/dawn.png','logo_1e：星环、圆形与线条徽记的原始组合','晨昏线：星芒与波形的原始组合','七、复杂注释排版','短注紧接粗体','漫长的地平线']:
    assert text.encode() in second, text
assert second.count('大图之后的正文应正常恢复'.encode())==2
styles = list(struct.iter_unpack('<IIBBH', (O/'chapter2.xhtml.flat.styles').read_bytes()))
assert all(a[1] <= b[0] for a,b in zip(styles, styles[1:]))
for label, font, size in [('大字标题：', 0, 100), ('一段大字', 0, 120), ('一段小字', 8, 0)]:
    start = second.index(label.encode())
    assert any(a <= start < b and f == font and px == size for a,b,f,_,px in styles), label
print('PASS: neither chapter folded; both large-image records, both captions, following paragraphs and note lead-ins retained')
print('PASS: fixed small text, default and CSS-sized vector text, and ordered style spans')

chapter_css = O/'chapter-opener.css'
chapter_css.write_text('''
img { max-width:100%; vertical-align:sub; }
img.image { width:100%; }
img.raised { vertical-align:-.075em; }
p.opening { font-size:1em; }
p.opening::first-letter, p.opening:first-letter { font-size:3em; }
''', encoding='utf-8')
chapter_xhtml = O/'chapter-opener.xhtml'
chapter_xhtml.write_text('''
<html><body><div><h1><img class="image" alt="Chapter Three" src="images/ch3.jpg"/></h1></div>
<p class="opening">Opening paragraph at the normal body size.</p>
<p>Before <img class="gaiji" alt="𠮷" src="images/rare-literal.png"/> after
<img class="gaiji" alt=" &#x3400; " src="images/rare-bitmap.png"/>
<small><img class="gaiji" alt="&#13314;" src="images/rare-small.png"/>
<img class="gaiji" alt="&#x3400;" src="images/body-only.png"/></small>
<span style="font-size:2em"><img class="gaiji" alt="&#x3401;" src="images/rare-large.png"/>
<img class="gaiji" alt="&#x3400;" src="images/bitmap-only.png"/></span>
<img class="gaiji" alt="&#x3403;" src="images/unsupported-ext-a.png"/>
<img class="gaiji" alt="&#x30000;" src="images/unsupported-supplementary.png"/>
<img class="gaiji" alt="&#x1F600;" src="images/emoji.png"/>
<img class="gaiji" alt="汉" src="images/basic-han.png"/>
<img class="gaiji" alt="龿" src="images/basic-missing.png"/>
<img class="gaiji" alt="汉字" src="images/multiple-han.png"/>
<img class="gaiji" alt="&#x3400;&#x3400;" src="images/multiple-entities.png"/>
<img class="gaiji" alt="X" src="images/english-letter.png"/>
<img class="gaiji" alt="word" src="images/english-word.png"/>
<img class="raised" src="images/raised.png"/>.</p>
<div><img class="image" alt="𠮷" src="images/block.png"/></div></body></html>
''', encoding='utf-8')
subprocess.run([str(O/'probe.exe'), str(chapter_css), str(chapter_xhtml)], check=True)
opener = (O/'chapter-opener.xhtml.flat').read_bytes()
opener_styles = list(struct.iter_unpack('<IIBBH', (O/'chapter-opener.xhtml.flat.styles').read_bytes()))

def image_record_flags(path):
    index = opener.index(path.encode()) - 10
    marker, _, _, length, flags = struct.unpack_from('<3sHHHB', opener, index)
    assert marker == b'\x1bIM' and length == len(path)
    return flags

assert image_record_flags('OEBPS/images/ch3.jpg') == 0
assert b'Chapter Three' not in opener
assert image_record_flags('OEBPS/images/block.png') == 0
assert 'Before 𠮷 after'.encode() in opener
for text in ('㐀', '㐁', '㐂'):
    assert opener.count(text.encode()) == 1, text
for name in ('rare-literal', 'rare-bitmap', 'rare-small', 'rare-large'):
    assert f'images/{name}.png'.encode() not in opener, name
for name in ('body-only', 'bitmap-only', 'unsupported-ext-a', 'unsupported-supplementary',
             'emoji', 'basic-han', 'basic-missing', 'multiple-han', 'multiple-entities',
             'english-letter', 'english-word', 'raised'):
    assert image_record_flags(f'OEBPS/images/{name}.png') == 1, name
opening = b'Opening paragraph at the normal body size.'
start = opener.index(opening)
assert not any(a < start+len(opening) and b > start for a,b,_,_,_ in opener_styles)
print('PASS: chapter image retained; first-letter styles do not resize the paragraph')
print('PASS: only supported single extended Han ALT replaces an inline image at the active size')
work.cleanup()
