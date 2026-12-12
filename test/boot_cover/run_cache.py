from pathlib import Path
import os
import subprocess, tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'src/boot_cover.cpp').read_text(encoding='utf-8')
def section(first, last):
    a = source.index(first)
    return source[a:source.index(last, a)]
parts = section('uint32_t crc32(', 'void hash(')
parts += section('const cJSON* member(', 'bool text_fits(')
parts += section('const char* local_path(', 'void apply_local(')
parts += section('struct RasterHeader', 'void raster_key(')
parts += section('const char* raster_path(', '\nbool accept_cover(')
parts = parts.replace('/sdcard/t2/config/', '').replace('/sdcard/temp/cover/', '')
code = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <cassert>
#include <io.h>
#include "cJSON.h"
#include "boot_cover.h"
#include "boot_cover_format.h"
using std::isfinite;
#define mkdir(a,b) 0
#define fsync _commit
#define fileno _fileno
const size_t MAX_FILE=24576;
void* ps_malloc(size_t n){return malloc(n);}
struct FASTEPD {
 unsigned char pixels[12]={};int angle=0;
 int width(){return 4;}int height(){return 6;}int getRotation(){return angle;}
 unsigned char* currentBuffer(){return pixels;}
};
''' + parts + r'''
int main(){
 const char* json=R"({"binding_id":"device-a","checksum":"base-a","revision":1,"document_json":"{\"elements\":[{\"type\":\"image\",\"floyd_steinberg\":true,\"linear_gray\":false,\"thin_line_enhancement\":true}]}"})";
 FILE* f=fopen(local_path(false,false),"wb");fwrite(json,1,strlen(json),f);fclose(f);
 cJSON* base=cJSON_Parse(json);assert(base);
 cJSON* doc=local_document(base,false);assert(doc);
 const cJSON* saved_image=cJSON_GetArrayItem(member(doc,"elements"),0);
 assert(cJSON_IsTrue(member(saved_image,"floyd_steinberg")));
 assert(cJSON_IsTrue(member(saved_image,"thin_line_enhancement")));cJSON_Delete(doc);
 cJSON_SetNumberValue(cJSON_GetObjectItem(base,"revision"),2);assert(!local_document(base,false));
 cJSON_SetNumberValue(cJSON_GetObjectItem(base,"revision"),1);
 cJSON_ReplaceItemInObject(base,"binding_id",cJSON_CreateString("device-b"));assert(!local_document(base,false));cJSON_Delete(base);
 const char* design=R"({"schema_version":1,"width":100,"height":100,"enabled":true,"elements":[{"type":"image","x":0,"y":0,"width":100,"height":100,"asset":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}]})";
 BootCover parsed;
 assert(decode(design,parsed)&&!parsed.elements[0].thin_line_enhancement);
 doc=cJSON_Parse(design);
 cJSON* image=cJSON_GetArrayItem(member(doc,"elements"),0);
 assert(cJSON_AddBoolToObject(image,"thin_line_enhancement",true));
 char* text=cJSON_PrintUnformatted(doc);
 assert(decode(text,parsed)&&parsed.elements[0].thin_line_enhancement);
 cJSON_free(text);cJSON_Delete(doc);
 const char* dynamic=R"({"schema_version":1,"width":1404,"height":1872,"enabled":true,"elements":[{"type":"weather_now","x":0,"y":0,"width":520,"height":200},{"type":"time","x":0,"y":250,"font_size":100,"font":"auto","style":"digits"}]})";
 assert(decode(dynamic,parsed)&&parsed.count==2);
 assert(cover_is_weather(parsed.elements[0].kind)&&parsed.elements[1].time_style==1);
 const char* logo_design=R"({"schema_version":1,"width":1404,"height":1872,"enabled":true,"elements":[{"type":"logo","variant":"fantasy","x":651,"y":650,"scale":150,"stroke":4,"hidden":9}]})";
 assert(decode(logo_design,parsed)&&parsed.count==1);
 const auto& logo=parsed.elements[0];
 assert(logo.kind==COVER_LOGO&&logo.logo_scale==150&&logo.stroke==4&&logo.logo_hidden==9&&!cover_is_dynamic(logo));
 doc=cJSON_Parse(logo_design);
 cJSON* logo_row=cJSON_GetArrayItem(member(doc,"elements"),0);
 cJSON_SetNumberValue(cJSON_GetObjectItem(logo_row,"hidden"),16);
 text=cJSON_PrintUnformatted(doc);
 assert(!decode(text,parsed));cJSON_free(text);
 cJSON_SetNumberValue(cJSON_GetObjectItem(logo_row,"hidden"),0);
 cJSON_ReplaceItemInObject(logo_row,"variant",cJSON_CreateString("unknown"));
 text=cJSON_PrintUnformatted(doc);
 assert(!decode(text,parsed));cJSON_free(text);cJSON_Delete(doc);
 FASTEPD d;for(int i=0;i<12;++i)d.pixels[i]=i*13;
 unsigned char expected[12];memcpy(expected,d.pixels,12);char key[65]={};memset(key,'a',64);
 const auto boot=CoverPurpose::Boot, standby=CoverPurpose::Standby;
 write_raster(d,key,boot);memset(d.pixels,0,12);assert(read_raster(d,key,boot));assert(!memcmp(expected,d.pixels,12));
 assert(!read_raster(d,key,CoverPurpose::Alarm)&&!read_raster(d,key,standby));
 memset(d.pixels,0,12);write_raster(d,key,standby);
 assert(read_raster(d,key,boot)&&!memcmp(expected,d.pixels,12));
 assert(read_raster(d,key,standby)&&d.pixels[11]==0);
 key[0]='b';assert(!read_raster(d,key,boot));key[0]='a';
 d.angle=180;assert(!read_raster(d,key,boot));d.angle=0;
 f=fopen(raster_path(boot),"r+b");fseek(f,-1,SEEK_END);fputc(0,f);fclose(f);assert(!read_raster(d,key,boot));
 puts("PASS local JSON options: same version retained, new version and other binding ignored; raster roundtrip, key/rotation/purpose isolation, corruption rejected");
}
'''
json_path = Path(os.environ.get('PLATFORMIO_CORE_DIR', Path.home() / '.platformio')) / 'packages/framework-espidf/components/json/cJSON'
with tempfile.TemporaryDirectory() as folder:
    p=Path(folder);(p/'test.cpp').write_text(code,encoding='utf-8')
    subprocess.run(['g++','-std=c++17','-I'+str(json_path),'-I'+str(root/'src'),str(p/'test.cpp'),str(json_path/'cJSON.c'),'-o',str(p/'test.exe')],check=True)
    subprocess.run([str(p/'test.exe')],cwd=p,check=True)
