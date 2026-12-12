from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'src/cover_image.cpp').read_text(encoding='utf-8')
a=s.index('bool cover_image_draw(');b=s.index('\nbool boot_cover_download_assets',a)
body=s[a:b]
with tempfile.TemporaryDirectory() as temp:
 p=Path(temp)
 code=r'''#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <cassert>
#include "boot_cover_layer.h"
#include "cover_clock.h"
#include "image_pixels.h"
#include "table_image_enhancement.h"
struct FASTEPD {
 unsigned char pixels[16]={}, packed[8]={};
 int width(){return 4;} int height(){return 4;} int getRotation(){return 0;}
 unsigned char* currentBuffer(){for(int i=0;i<8;++i)packed[i]=(pixels[i*2]<<4)|pixels[i*2+1];return packed;}
 void drawPixel(int x,int y,int c){assert(x>=0&&y>=0&&x<4&&y<4);pixels[y*4+x]=c;}
 void fillRect(int x,int y,int w,int h,int c){for(int yy=y;yy<y+h;++yy)for(int xx=x;xx<x+w;++xx)drawPixel(xx,yy,c);}
};
void* ps_malloc(size_t n){return malloc(n);}
bool img_draw_cover(FASTEPD&,const char*,bool png,int,int,int,int,bool fs,bool linear,int,bool thin_lines){
 return png&&fs&&linear&&thin_lines;
}
bool cover_image_valid(const char*){return true;}
void path_for(const char*,char* out){strcpy(out,"pixels.g4");}
bool header(FILE* f,uint32_t& w,uint32_t& h){unsigned char b[12];if(fread(b,1,12,f)!=12)return false;memcpy(&w,b+4,4);memcpy(&h,b+8,4);return true;}
'''+body+r'''
int main(){
 FILE* f=fopen("pixels.g4","wb");uint32_t w=3,h=3;fwrite("RG04",1,4,f);fwrite(&w,4,1,f);fwrite(&h,4,1,f);unsigned char data[]={0x12,0x34,0x56,0x78,0x90};fwrite(data,1,5,f);fclose(f);
 FASTEPD d;CoverElement e={};e.width=3;e.height=3;assert(cover_image_draw(d,e));for(int y=0;y<3;y++)for(int x=0;x<3;x++)assert(d.pixels[y*4+x]==y*3+x+1);
 e.x=-1;e.y=-1;assert(cover_image_draw(d,e));assert(d.pixels[0]==5&&d.pixels[1]==6&&d.pixels[4]==8&&d.pixels[5]==9);
 e.x=0;e.y=0;e.width=6;e.height=6;assert(cover_image_draw(d,e));assert(d.pixels[0]==1&&d.pixels[1]==1&&d.pixels[2]==2&&d.pixels[8]==4);
 d.fillRect(0,0,4,4,6);e.width=e.height=3;e.image_mask=true;e.paint=-1;
 assert(cover_image_draw(d,e));assert(d.pixels[0]==9&&d.pixels[3]==6);
 d.fillRect(0,0,4,4,6);e.background=COVER_BLACK_BACKGROUND;e.paint=15;
 assert(cover_image_draw(d,e));assert(d.pixels[0]==14&&d.pixels[3]==6);
 f=fopen("pixels.g4","r+b");fseek(f,12,SEEK_SET);
 const unsigned char thin_line[]={0xf5,0xff,0x5f,0xf5,0xf0};
 fwrite(thin_line,1,sizeof(thin_line),f);fclose(f);
 e={};e.width=e.height=3;
 assert(cover_image_draw(d,e));assert(d.pixels[0]==15&&d.pixels[1]==5&&d.pixels[2]==15);
 e.thin_line_enhancement=true;
 assert(cover_image_draw(d,e));for(int y=0;y<3;++y)for(int x=0;x<3;++x)assert(d.pixels[y*4+x]==(x==1?0:5));
 e.x=-2;d.pixels[0]=15;
 assert(cover_image_draw(d,e));assert(d.pixels[0]==5);
 f=fopen("pixels.g4","wb");fputc(137,f);fclose(f);
 e.x=0;e.linear_gray=true;e.floyd_steinberg=true;
 assert(cover_image_draw(d,e));
 e.thin_line_enhancement=false;assert(!cover_image_draw(d,e));
 uint8_t native[]={0x66,0x66};const uint8_t source[]={0,15,8};
 ImageNativeWriter writer;
 writer.buffer=native;writer.clip_width=4;writer.clip_height=1;writer.pitch=2;
 writer.x0=1;writer.dx=1;writer.mask_paint=-1;writer.write(0,source,3,1);
 assert(native[0]==0x69&&native[1]==0x67);
 char text[64];cover_clock_text("07:05",false,text,sizeof(text));assert(!strcmp(text,"07:05"));cover_clock_text("23:59",true,text,sizeof(text));assert(!strcmp(text,"二三:五九"));
 puts("image: packed pixels, clipping, scaling, thin-line enhancement and device clock formatting passed");}
'''
 (p/'test.cpp').write_text(code,encoding='utf-8')
 subprocess.run(['g++','-std=c++17','-I'+str(root/'src'),str(p/'test.cpp'),'-o',str(p/'test.exe')],check=True)
 subprocess.run([str(p/'test.exe')],cwd=p,check=True)
