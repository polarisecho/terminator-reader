from pathlib import Path
import subprocess, tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'src/boot_cover.cpp').read_text(encoding='utf-8')
def section(first, last):
    a = source.index(first)
    return source[a:source.index(last, a)]
parts = section('uint32_t crc32(', 'void hash(')
parts += section('const cJSON* member(', 'bool decode(')
parts += section('const char* local_path(', 'void apply_local(')
parts += section('struct RasterHeader', 'void raster_key(')
parts += section('const char* raster_path(', '\n}\n\nbool boot_cover_accept')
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
 const char* json=R"({"binding_id":"device-a","checksum":"base-a","revision":1,"document_json":"{\"elements\":[{\"type\":\"image\",\"floyd_steinberg\":true,\"linear_gray\":false}]}"})";
 FILE* f=fopen(local_path(false),"wb");fwrite(json,1,strlen(json),f);fclose(f);
 cJSON* base=cJSON_Parse(json);assert(base);
 cJSON* doc=local_document(base,false);assert(doc);assert(cJSON_IsTrue(member(cJSON_GetArrayItem(member(doc,"elements"),0),"floyd_steinberg")));cJSON_Delete(doc);
 cJSON_SetNumberValue(cJSON_GetObjectItem(base,"revision"),2);assert(!local_document(base,false));
 cJSON_SetNumberValue(cJSON_GetObjectItem(base,"revision"),1);
 cJSON_ReplaceItemInObject(base,"binding_id",cJSON_CreateString("device-b"));assert(!local_document(base,false));cJSON_Delete(base);
 FASTEPD d;for(int i=0;i<12;++i)d.pixels[i]=i*13;
 unsigned char expected[12];memcpy(expected,d.pixels,12);char key[65]={};memset(key,'a',64);
 write_raster(d,key,false);memset(d.pixels,0,12);assert(read_raster(d,key,false));assert(!memcmp(expected,d.pixels,12));
 key[0]='b';assert(!read_raster(d,key,false));key[0]='a';
 d.angle=180;assert(!read_raster(d,key,false));d.angle=0;
 f=fopen(raster_path(false),"r+b");fseek(f,-1,SEEK_END);fputc(0,f);fclose(f);assert(!read_raster(d,key,false));
 assert(!read_raster(d,key,true));
 puts("PASS local JSON options: same version retained, new version and other binding ignored; raster roundtrip, key/rotation/purpose isolation, corruption rejected");
}
'''
json_path = Path('.platformio/packages/framework-espidf/components/json/cJSON')
with tempfile.TemporaryDirectory() as folder:
    p=Path(folder);(p/'test.cpp').write_text(code,encoding='utf-8')
    subprocess.run(['g++','-std=c++17','-I'+str(json_path),str(p/'test.cpp'),str(json_path/'cJSON.c'),'-o',str(p/'test.exe')],check=True)
    subprocess.run([str(p/'test.exe')],cwd=p,check=True)
