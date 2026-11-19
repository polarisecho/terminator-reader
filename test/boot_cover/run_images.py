from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'src/cover_image.cpp').read_text(encoding='utf-8')
a=s.index('bool cover_image_draw(');b=s.index('\nbool boot_cover_download_assets',a)
body=s[a:b]
with tempfile.TemporaryDirectory() as temp:
 p=Path(temp)
 code=r'''#include <cstdio>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <cassert>
#include "boot_cover_format.h"
#include "cover_clock.h"
struct FASTEPD {unsigned char pixels[16]={};int width(){return 4;}int height(){return 4;}void drawPixel(int x,int y,int c){assert(x>=0&&y>=0&&x<4&&y<4);pixels[y*4+x]=c;}};
bool img_draw_cover(FASTEPD&,const char*,bool,int,int,int,int,bool,bool){return false;}
bool cover_image_valid(const char*){return true;}
void path_for(const char*,char* out){strcpy(out,"pixels.g4");}
bool header(FILE* f,uint32_t& w,uint32_t& h){unsigned char b[12];if(fread(b,1,12,f)!=12)return false;memcpy(&w,b+4,4);memcpy(&h,b+8,4);return true;}
'''+body+r'''
int main(){
 FILE* f=fopen("pixels.g4","wb");uint32_t w=3,h=3;fwrite("RG04",1,4,f);fwrite(&w,4,1,f);fwrite(&h,4,1,f);unsigned char data[]={0x12,0x34,0x56,0x78,0x90};fwrite(data,1,5,f);fclose(f);
 FASTEPD d;CoverElement e={};e.width=3;e.height=3;assert(cover_image_draw(d,e));for(int y=0;y<3;y++)for(int x=0;x<3;x++)assert(d.pixels[y*4+x]==y*3+x+1);
 e.x=-1;e.y=-1;assert(cover_image_draw(d,e));assert(d.pixels[0]==5&&d.pixels[1]==6&&d.pixels[4]==8&&d.pixels[5]==9);
 e.x=0;e.y=0;e.width=6;e.height=6;assert(cover_image_draw(d,e));assert(d.pixels[0]==1&&d.pixels[1]==1&&d.pixels[2]==2&&d.pixels[8]==4);
 char text[64];cover_clock_text("07:05",false,text,sizeof(text));assert(!strcmp(text,"07:05"));cover_clock_text("23:59",true,text,sizeof(text));assert(!strcmp(text,"二三:五九"));
 puts("image: odd-width packed pixels, clipping, scaling and device clock formatting passed");}
'''
 (p/'test.cpp').write_text(code,encoding='utf-8')
 subprocess.run(['g++','-std=c++17','-I'+str(root/'src'),str(p/'test.cpp'),'-o',str(p/'test.exe')],check=True)
 subprocess.run([str(p/'test.exe')],cwd=p,check=True)
