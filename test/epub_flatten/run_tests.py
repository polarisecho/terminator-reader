"""Exercise production note/CSS/XHTML flattening on the two-chapter regression EPUB."""
from pathlib import Path
import re,subprocess,zipfile,tempfile,sys
R=Path(__file__).resolve().parents[2]
work=tempfile.TemporaryDirectory(prefix='epub-flatten-'); O=Path(work.name)
BOOK=Path(sys.argv[1]) if len(sys.argv)>1 else R/'tool/epub_font_test/output/字体与排版综合测试-v2.epub'
ns={'__file__':str(R/'test/epub_notes/run_tests.py')}
src=(R/'test/epub_notes/run_tests.py').read_text(encoding='utf-8');exec(src[:src.index("with tempfile.TemporaryDirectory")],ns)
s=ns['source']; fn=ns['function']; code=ns['prelude'].replace('using std::min;','using std::min; using std::max;').replace('const char* strcasestr(const char* text, const char* wanted)', 'char* strcasestr(const char* text, const char* wanted)').replace('return text;', 'return const_cast<char*>(text);')
code+='#include "app_reader_txt.h"\n'
for name in ['TextWriter','CssRule','BlockContext','DecorationContext']:
 code+=re.search(r'struct '+name+r' \{.*?\n\};',s,re.S)[0]+'\n'
code+=ns['state']
code+=re.search(r'enum : uint16_t \{\s*CSS_TEXT_INDENT.*?\n\};',s,re.S)[0]
code+=r'''
constexpr size_t EPUB_CAPTION_TEXT_LIMIT=2048; constexpr int UTF8FONT_HEADING=1;
static uint32_t millis(){return 0;} static void loading_ui_poll(){}
struct Display{int width(){return 1404;}}; Display* g_epub_disp=nullptr;
CssRule* g_css_rules=nullptr; int g_css_rule_count=0,g_css_rule_capacity=0;
uint32_t g_parsing_stylesheet_hash=1; uint32_t g_active_stylesheet_hashes[16]={1}; int g_active_stylesheet_count=1;
BlockContext blocks[64]; BlockContext* g_block_stack=blocks; int g_block_depth=0,g_block_capacity=64;
DecorationContext g_decoration_stack[64]; int g_decoration_depth=0;
ReaderTextDecorationSpan* g_build_decorations=nullptr; int g_build_decoration_count=0,g_build_decoration_capacity=0;
ReaderTextStyleSpan* g_build_styles=nullptr; int g_build_style_count=0,g_build_style_capacity=0;
uint32_t g_heading_start=UINT32_MAX,g_style_output_base=0; char g_build_cover_resource[512]={};
static void map_toc_anchor(const TextWriter*,const char*){}
static void select_xhtml_stylesheets(const char*){}
'''
functions=list(ns['functions'])+['cross_note_page','css_path_hash','css_stylesheet_active','css_length_px','css_shorthand_left','parse_css_declarations','css_specificity','add_css_rule','parse_css_text','class_has','simple_selector_matches','css_selector_matches','compute_block_context','append_decoration_span','append_heading_span','decoration_flags_for_element','open_decoration','close_decoration','writer_flush','writer_raw_bytes','writer_layout','writer_newline','cjk_text_codepoint','no_space_before_codepoint','writer_text_bytes','writer_character','writer_codepoint','writer_note','find_note','emit_entity','is_block_tag','writer_position','writer_caption','attribute_pixels','image_class_is_inline','image_is_explicitly_inline','attribute_has_text','writer_attribute_text','writer_image','handle_tag','append_xhtml_text']
bodies=[fn(n) for n in dict.fromkeys(functions)]
code+='\n'.join(b[:b.index('{')]+';' for b in bodies)+'\n'+'\n'.join(b.replace('bool plain_text = false','bool plain_text') for b in bodies)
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
print('PASS: neither chapter folded; both large-image records, both captions, following paragraphs and note lead-ins retained')
work.cleanup()
