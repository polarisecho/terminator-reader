"""Render synthetic font styles using production C++ and locally generated font bitmaps."""
from pathlib import Path
import re
import subprocess
from PIL import Image, ImageDraw, ImageFont
ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'tool/ui_simulator/output/font-styles'
OUT.mkdir(parents=True, exist_ok=True)
source = (ROOT / 'src/utf8font.cpp').read_text(encoding='utf-8')
source = re.sub(r'^#include[^\n]*', '', source, flags=re.M)
prelude = (ROOT / 'test/glyph_cache/test.cpp').read_text(encoding='utf-8').split('static void fixture')[0]
(OUT / 'font_under_test.inc').write_text(source, encoding='utf-8')
main = r''' 
#include "host_flash_fonts.h"
static int mode = 3;
static int get_mode() { return mode; }
int main(int argc, char** argv) {
    assert(argc == 2);
    assert(load_host_flash_fonts("tmp/ui_assets.bin"));
    const int w=1300, h=1040;
    std::vector<uint8_t> pixels(w*h/2, 255);
    utf8font_set_display_rotation(0,w,h);
    utf8font_set_mode_callback(get_mode);
    for (int size : {60,80}) {
        std::string prefix="tool/SD_MIN/font/default_font_"+std::to_string(size);
        assert(utf8font_init((prefix+".fdx").c_str(),(prefix+".fnt").c_str()));
        const char* text=u8"春风又绿江南岸 Abc 123";
        for (int style=0; style<4; ++style) {
            int x=40, y=(size==60 ? 65:575)+style*110;
            const int start=x;
            for (const char* p=text; *p;) {
                uint8_t n=utf8_char_length((uint8_t)*p);
                uint16_t cp=decode_utf8_to_codepoint(p,n);
                assert(utf8font_find_glyph(cp) || cp==32);
                int advance=utf8font_draw_glyph_styled_buf(cp,x,y,pixels.data(),w,h,style);
                assert(advance==get_glyph_adv_width(cp));
                x+=advance; p+=n;
            }
            assert(x-start==utf8font_measure_text(text));
        }
        // Style state must not leak; styles only add ink, never erase neighbours.
        for (int m : {1,3}) {
            mode=m;
            for(int rotation : {0,90,180,270}) {
                utf8font_set_display_rotation(rotation,w,h);
                const int lw=(rotation==90 || rotation==270)?h:w;
                const int lh=(rotation==90 || rotation==270)?w:h;
                std::vector<uint8_t> before(w*h/2,255), after=before;
                utf8font_draw_glyph_buf(0x6625,20,20,before.data(),lw,lh);
                utf8font_draw_glyph_styled_buf(0x6625,-2,-2,after.data(),lw,lh,3);
                assert(!g_ink_only && g_synthetic_style==0);
                after.assign(after.size(),255);
                utf8font_draw_glyph_buf(0x6625,20,20,after.data(),lw,lh);
                assert(before==after);
                utf8font_draw_glyph_styled_buf(0x98ce,25,20,after.data(),lw,lh,3);
                for(size_t i=0;i<after.size();++i) {
                    if(m==1) assert((after[i] & before[i])==after[i]);
                    else { assert((after[i]&15)<=(before[i]&15)); assert((after[i]>>4)<=(before[i]>>4)); }
                }
            }
        }
        mode=3; utf8font_set_display_rotation(0,w,h);
    }
    FILE* out=fopen(argv[1],"wb"); assert(out);
    fprintf(out,"P5\n%d %d\n255\n",w,h);
    for(auto byte:pixels) { fputc((byte>>4)*17,out); fputc((byte&15)*17,out); }
    fclose(out); utf8font_deinit();
    puts("PASS: advances, style isolation, ink preservation, clipping and four rotations in 1/4bpp");
}
'''
cpp=OUT/'preview.cpp'; cpp.write_text(prelude+main, encoding='utf-8')
exe=OUT/'preview.exe'
subprocess.run(['g++','-std=c++11','-O2','-I'+str(ROOT/'src'),'-I'+str(ROOT/'tool'),'-I'+str(OUT),str(cpp),'-o',str(exe)],check=True)
pgm=OUT/'comparison.pgm'
subprocess.run([str(exe),str(pgm)],cwd=ROOT,check=True)
im=Image.open(pgm).convert('RGB'); draw=ImageDraw.Draw(im)
font=ImageFont.truetype(str(ROOT / 'tool/zh1.otf'),22)
for size,top in [(60,0),(80,510)]:
    draw.text((30,top+8),f'{size}px | 4bpp 原始灰度 | 右倾 12° | 加粗 +{(size+15)//30}px',font=font,fill='#333333')
    for style,label in enumerate(['普通','粗体','斜体','粗斜体']):
        draw.text((40,top+42+style*110),label,font=font,fill='#666666')
im.save(OUT/'comparison.png')
print(OUT/'comparison.png')
