from pathlib import Path
import re, subprocess
R=Path(__file__).resolve().parents[2]; O=R/'tmp/note-line-test'; O.mkdir(exist_ok=True)
s=(R/'src/app_reader_txt.cpp').read_text(encoding='utf-8')
font=(R/'src/utf8font.cpp').read_text(encoding='utf-8'); font=re.sub(r'^#include[^\n]*','',font,flags=re.M)
pre=(R/'test/glyph_cache/test.cpp').read_text(encoding='utf-8').split('static void fixture')[0]
(O/'font_under_test.inc').write_text(font,encoding='utf-8')
# Give the real renderer a host framebuffer; draw calls record body coverage.
pre=pre.replace('class FASTEPD { public:', 'class FASTEPD { public: std::vector<uint8_t> data=std::vector<uint8_t>(2070*2760/2,255); int width(){return 2070;} int panel_height=2760; int height(){return panel_height;} void setMode(int){} uint8_t* currentBuffer(){return data.data();} void drawRect(int,int,int,int,int){} void drawLine(int,int,int,int,int){} void fillRect(int,int,int,int,int){}')
globals=r'''
#include "app_reader_txt.h"
#include "vectorfont.h"
#include <sys/stat.h>
static char g_idx_path[512]="tmp/note-line-test/pages.idx";
static void reset_bookmarks(){}
static void mkdir_p(const char*){}
static uint32_t index_layout_signature(){return 42;}
#define PAGE_FLAG_INDENT 0x80000000
#define BB_MODE_4BPP 3
#define BBEP_BLACK 0
static FASTEPD display; static FASTEPD* g_disp=&display;
static int g_x=120,g_y=120,g_max_w=1830,g_line_h=80,g_cur_page=0;
static uint32_t *g_page_offsets=nullptr,g_total_pages=0;
static uint16_t* g_page_note_offsets=nullptr;
static uint32_t* g_page_forward_ends=nullptr;
static char g_txt_path[512]; static FILE* g_txt_file=nullptr;
static ReaderTxtInlineImageRenderFn g_inline_image_render=nullptr;
static ReaderTxtInlineImageSizeFn g_inline_image_size=nullptr;
static const ReaderTextStyleSpan* g_style_spans=nullptr; static int g_style_span_count=0;
static const ReaderTextStyleSpan* g_active_style=nullptr;
static const ReaderTextDecorationSpan* g_decoration_spans=nullptr; static int g_decoration_span_count=0;
static bool g_in_pre_render=false,g_screenshot_render=false;
static bool g_footer_alternate_phase=false;
static bool pre_render_should_abort(){return false;}
static void t2_btn_capture_poll(){}
static void loading_ui_poll(){}
static unsigned body_glyphs=0;
static std::vector<std::string> body_pages, note_pages;
static std::vector<int> drawn_sizes;
int vectorfont_glyph_advance(uint32_t,int size){return size/2;}
VectorFontError vectorfont_last_error(){return VECTORFONT_OK;}
bool reader_document_release_current_frame(){return false;}
bool vectorfont_draw_glyph(FASTEPD&,uint32_t cp,int size,int,int,uint8_t){
    drawn_sizes.push_back(size);
    if(cp<128)body_pages[g_cur_page]+=(char)cp;
    return true;
}
static uint8_t trace_glyph(uint16_t cp,int x,int y,uint8_t* b,int w,int h,uint8_t st,bool blend=false){++body_glyphs; drawn_sizes.push_back(utf8font_font_height(utf8font_current_font())); if(cp<128)body_pages[g_cur_page]+=(char)cp; return get_glyph_adv_width(cp);}
#define utf8font_draw_glyph_styled_buf trace_glyph
static uint8_t trace_note(uint16_t cp,int,int,uint8_t*,int,int){if(cp<128)note_pages[g_cur_page]+=(char)cp; return get_glyph_adv_width(cp);}
#define utf8font_draw_glyph_buf trace_note
'''
body=s[s.index('static bool is_line_start_forbidden'):s.index('void reader_txt_init(')]
render=s[s.index('static void draw_large_reader_glyph('):s.index('    char pn[32];',s.index('void reader_txt_render() {'))]+'\n}\n'
index=s[s.index('#define IDX_FILE_VER'):s.index('static const uint32_t BOOKMARK_EMPTY')]
index+=s[s.index('static bool load_index()'):s.index('// ═══════════════════════════════════',s.index('static bool save_index()'))]
lookup=s[s.index('int reader_txt_page_for_offset('):s.index('uint32_t reader_txt_current_offset()')]
main=(Path(__file__).parent/'test.cpp').read_text(encoding='utf-8')
(O/'probe.cpp').write_text(pre+globals+index+body+render+lookup+main,encoding='utf-8')
subprocess.run(['g++','-std=c++11','-O0','-I'+str(R/'src'),'-I'+str(R),'-I'+str(O),str(O/'probe.cpp'),'-o',str(O/'probe.exe')],check=True)
subprocess.run([str(O/'probe.exe')],cwd=R,check=True,timeout=60)
