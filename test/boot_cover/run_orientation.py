from pathlib import Path
import subprocess, tempfile

root=Path(__file__).resolve().parents[2]
s=(root/'src/img.cpp').read_text(encoding='utf-8')
def section(a,b):
    start=s.index(a)
    return s[start:s.index(b,start)]
code=r'''
#include <cstdint>
#include <cassert>
#include <cstdio>
bool g_cover_exact=true,g_target_rect_enabled=true,g_force_fullscreen=true;
int g_img_rotation=0,g_max_upscale=0;
int g_target_x=-1,g_target_y=2,g_target_w=3,g_target_h=2;
'''+section('struct RenderGeometry {','struct NativeRect {')+section('static bool compute_geometry(','static NativeRect logical_to_native_rect(')+section('static void native_point(','static void resize_emit(')+r'''
int main(){
 for(int angle: {0,90,180,270}){
  RenderGeometry g={};assert(compute_geometry(3,2,8,10,angle,&g));
  assert(g.img_rot==0&&g.dst_w==3&&g.dst_h==2&&g.dst_x==-1&&g.dst_y==2);
  // Asymmetric 3x2 source: every pixel must occupy its JSON logical position.
  for(int y=0;y<2;y++)for(int x=0;x<3;x++){
   int nx,ny;native_point(g,x,y,3,2,nx,ny);
   int lx=nx,ly=ny;
   if(angle==90){lx=7-ny;ly=nx;}
   if(angle==180){lx=7-nx;ly=9-ny;}
   if(angle==270){lx=ny;ly=9-nx;}
   assert(lx==x-1&&ly==y+2);
  }
 }
 g_cover_exact=false;RenderGeometry g={};assert(compute_geometry(3,2,8,10,90,&g));assert(g.img_rot==270);
 puts("PASS cover image orientation: four panel rotations, asymmetric source, negative origin, unchanged gallery policy");
}
'''
code='#include <initializer_list>\n'+code
with tempfile.TemporaryDirectory() as folder:
    p=Path(folder);(p/'test.cpp').write_text(code,encoding='utf-8')
    subprocess.run(['g++','-std=c++17',str(p/'test.cpp'),'-o',str(p/'test.exe')],check=True)
    subprocess.run([str(p/'test.exe')],check=True)
