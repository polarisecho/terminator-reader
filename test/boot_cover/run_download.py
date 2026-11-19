from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'src/cover_image.cpp').read_text(encoding='utf-8');a=s.index('struct DownloadWifiPower');b=s.index('\n}\n}\nbool cover_image_valid',a)
body=s[a:b]+'\n}'
code=r"""#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cerrno>
#include <cassert>
#include <io.h>
#define mkdir(a,b) 0
#define fsync _commit
#define fileno _fileno
const size_t MAX_BYTES=100;
const int ESP_OK=0,ESP_ERR_TIMEOUT=0x107,ESP_ERR_HTTP_EAGAIN=0x7007;
struct ImageConnectionError{int tls=0,code=0,flags=0;};
int image_event(void*){return 0;}int esp_crt_bundle_attach(void*){return 0;}
struct esp_http_client_config_t{const char* url;int timeout_ms;int buffer_size;int(*crt_bundle_attach)(void*);bool disable_auto_redirect;int(*event_handler)(void*);void* user_data;};
using wifi_ps_type_t=int;const int WIFI_PS_NONE=0;
int power_mode=1;int esp_wifi_get_ps(int* p){*p=power_mode;return ESP_OK;}int esp_wifi_set_ps(int p){power_mode=p;return ESP_OK;}
bool no_memory=false;void* ps_malloc(size_t n){return no_memory?nullptr:malloc(n);}
struct Log {template<class... T>void printf(const char*,T...) {}} Serial;
int status=200,read_calls=0,opening=0;int64_t length=6;bool invalid_hash=false,bad_path=false,stall=false,slow=false;unsigned ticks=0;
bool id_valid(const char*){return true;}bool cover_image_valid(const char*){return false;}
void path_for(const char*,char* p){strcpy(p,bad_path?"missing/cache.g4":"cache.g4");}
bool verify(const char* p,const char*){if(invalid_hash)return false;FILE* f=fopen(p,"rb");char b[7]={};bool ok=f&&fread(b,1,6,f)==6&&!strcmp(b,"pixels");if(f)fclose(f);return ok;}
void* esp_http_client_init(esp_http_client_config_t*){return (void*)1;}
void esp_http_client_set_header(void*,const char*,const char*){}
int esp_http_client_open(void*,int){return opening;}
int64_t esp_http_client_fetch_headers(void*){return length;}
int esp_http_client_get_status_code(void*){return status;}
int esp_http_client_read(void*,char* data,size_t){++read_calls;if(stall)return 0;if(slow){ticks+=25000;if(read_calls<=6){data[0]="pixels"[read_calls-1];return 1;}return 0;}if(read_calls==1)return -ESP_ERR_HTTP_EAGAIN;if(read_calls==2)return 0;if(read_calls==3){memcpy(data,"pixels",6);return 6;}return 0;}
bool esp_http_client_is_complete_data_received(void*){return !stall&&read_calls>=(slow?7:4);}
int esp_http_client_get_errno(void*){return 0;}
void esp_http_client_close(void*){}void esp_http_client_cleanup(void*){}
unsigned millis(){return ticks;}void delay(unsigned n){ticks+=n;}
"""+body+r"""
void reset(){status=200;read_calls=opening=0;length=6;assert(power_mode==1);invalid_hash=bad_path=stall=slow=no_memory=false;ticks=0;remove("cache.g4");remove("cache.g4.part");}
int main(){char error[256];
 reset();assert(download("id","https://fixture","test",error,sizeof(error)));assert(read_calls==4);
 reset();length=0;assert(download("id","https://fixture","test",error,sizeof(error)));
 reset();status=404;assert(!download("id","https://fixture","test",error,sizeof(error)));assert(strstr(error,"HTTP404"));
 reset();invalid_hash=true;assert(!download("id","https://fixture","test",error,sizeof(error)));assert(strstr(error,"哈希"));
 reset();bad_path=true;assert(!download("id","https://fixture","test",error,sizeof(error)));assert(strstr(error,"写入SD"));
 reset();stall=true;assert(!download("id","https://fixture","test",error,sizeof(error)));assert(ticks>30000&&strstr(error,"err107"));
 reset();slow=true;assert(download("id","https://fixture","test",error,sizeof(error)));assert(ticks>120000);
 reset();no_memory=true;assert(download("id","https://fixture","test",error,sizeof(error)));reset();
 puts("PASS image download: slow continuous transfer, allocation fallback, restored WiFi power,  fixed/chunked length, EAGAIN, temporary empty reads, HTTP rejection, hash/SD failure and timeout");}
"""
with tempfile.TemporaryDirectory() as folder:
 p=Path(folder);(p/'test.cpp').write_text(code,encoding='utf-8');subprocess.run(['g++','-std=c++17','-fexec-charset=UTF-8',str(p/'test.cpp'),'-o',str(p/'test.exe')],check=True);subprocess.run([str(p/'test.exe')],cwd=p,check=True)
