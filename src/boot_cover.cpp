#include "boot_cover.h"
#include "boot_cover_format.h"
#include "boot_cover_raster.h"
#include "boot_cover_text.h"
#include "boot_cover_layer.h"
#include "FastEPD.h"
#include "vectorfont.h"
#include "sysmode.h"
#include "cover_image.h"
#include "cover_clock.h"
#include "reader_firmware.h"
#include "reader_alarm.h"
#include "reader_weather.h"
#include "weather_cover.h"
#include "workbench_cover.h"
#include "reader_cloud.h"
#include <Arduino.h>
#include <Preferences.h>
#include <cJSON.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <math.h>

namespace {
constexpr size_t MAX_FILE=24576;
const char* alarm_paths[]={"/sdcard/t2/config/alarm-cover-0.bin","/sdcard/t2/config/alarm-cover-1.bin"};
const char* paths[]={"/sdcard/t2/config/boot-cover-0.bin","/sdcard/t2/config/boot-cover-1.bin"};
const char* local_alarm_paths[]={"/sdcard/t2/config/local-alarm-cover-0.bin","/sdcard/t2/config/local-alarm-cover-1.bin"};
const char* local_boot_paths[]={"/sdcard/t2/config/local-boot-cover-0.bin","/sdcard/t2/config/local-boot-cover-1.bin"};
const char* standby_paths[]={"/sdcard/t2/config/standby-cover-0.bin","/sdcard/t2/config/standby-cover-1.bin"};
CoverPurpose cover_purpose(bool alarm, unsigned cover_id = 0) {
    return alarm ? boot_cover_alarm_purpose(cover_id) : CoverPurpose::Boot;
}
const char* slot_path(int slot,CoverPurpose purpose,bool local,char (&named)[80]) {
    if (const unsigned id = boot_cover_alarm_id(purpose)) {
        snprintf(named, sizeof(named), "/sdcard/t2/config/%salarm-cover-%u-%d.bin",
                 local ? "local-" : "", id, slot);
        return named;
    }
    if (purpose == CoverPurpose::Standby) return standby_paths[slot];
    const bool alarm = purpose == CoverPurpose::Alarm;
    if(local) return (alarm?local_alarm_paths:local_boot_paths)[slot];
    return (alarm?alarm_paths:paths)[slot];
}
struct Header { uint32_t magic, length, crc; };
uint32_t crc32(const char* p,size_t n) {
    uint32_t crc=0xffffffffU;
    for(size_t i=0;i<n;++i) {crc^=(uint8_t)p[i];for(int b=0;b<8;++b)crc=(crc>>1)^(0xedb88320U&-(crc&1));}
    return ~crc;
}
void hash(const char* s,char out[65]) {
    unsigned char digest[32];mbedtls_sha256_ret((const unsigned char*)s,strlen(s),digest,0);
    for(int i=0;i<32;++i)snprintf(out+2*i,3,"%02x",digest[i]);
}
const cJSON* member(const cJSON* v,const char* key){return cJSON_GetObjectItemCaseSensitive(v,key);}
const char* str(const cJSON* v,const char* key){const cJSON* x=member(v,key);return cJSON_IsString(x)?x->valuestring:"";}
bool number(const cJSON* v,const char* key,int& out) {
    const cJSON* x=member(v,key);
    if(!cJSON_IsNumber(x)||!isfinite(x->valuedouble)||x->valuedouble < -16384||x->valuedouble>2147483647||floor(x->valuedouble)!=x->valuedouble)return false;
    out=(int)x->valuedouble;return true;
}
bool boolean(const cJSON* v,const char* key,bool& out){const cJSON* x=member(v,key);if(!cJSON_IsBool(x))return false;out=cJSON_IsTrue(x);return true;}
cJSON* parse(const char* text) {
    const char* end=nullptr;
    cJSON* value=cJSON_ParseWithOpts(text,&end,true);
    return value;
}
bool decode(const char* text,BootCover& out) {
    if(strlen(text)>8192)return false;
    cJSON* root=parse(text);if(!root)return false;
    memset(&out,0,sizeof(out));
    int schema=0;
    bool ok=number(root,"schema_version",schema)&&schema==1&&number(root,"width",out.width)&&
        number(root,"height",out.height)&&boolean(root,"enabled",out.enabled);
    const cJSON* rows=member(root,"elements");
    ok=ok&&cJSON_IsArray(rows)&&cJSON_GetArraySize(rows)<=32;
    if(ok)out.count=cJSON_GetArraySize(rows);
    for(int i=0;ok&&i<out.count;++i){
        const cJSON* row=cJSON_GetArrayItem(rows,i);CoverElement& e=out.elements[i];
        const char* kind=str(row,"type");
        ok=number(row,"x",e.x)&&number(row,"y",e.y);
        if(member(row,"color")){
            const char* color=str(row,"color");
            if(!strcmp(color,"invert"))e.paint=-1;
            else if(!strcmp(color,"white"))e.paint=15;
            else if(!strcmp(color,"gray"))ok=ok&&number(row,"gray",e.paint)&&e.paint>=0;
            else if(strcmp(color,"black"))ok=false;
        }
        if (member(row, "background")) {
            const char* background = str(row, "background");
            if (!strcmp(background, "black")) e.background = COVER_BLACK_BACKGROUND;
            else if (!strcmp(background, "white")) e.background = COVER_WHITE_BACKGROUND;
            else if (strcmp(background, "none")) ok = false;
        }
        if(!strcmp(kind,"image")){
            e.kind=COVER_IMAGE;
            ok=ok&&number(row,"width",e.width)&&number(row,"height",e.height)&&strlen(str(row,"asset"))==64;
            if(ok)strcpy(e.asset,str(row,"asset"));
            if(member(row,"floyd_steinberg"))ok=ok&&boolean(row,"floyd_steinberg",e.floyd_steinberg);
            if(member(row,"linear_gray"))ok=ok&&boolean(row,"linear_gray",e.linear_gray);
            if(member(row,"thin_line_enhancement"))ok=ok&&boolean(row,"thin_line_enhancement",e.thin_line_enhancement);
        }
        else if(!strcmp(kind,"line")){e.kind=COVER_LINE;ok=ok&&number(row,"x2",e.x2)&&number(row,"y2",e.y2)&&number(row,"stroke",e.stroke);}
        else if(!strcmp(kind,"rect")){e.kind=COVER_RECT;ok=ok&&number(row,"width",e.width)&&number(row,"height",e.height)&&number(row,"stroke",e.stroke)&&boolean(row,"fill",e.fill);}
        else if(!strcmp(kind,"circle")){e.kind=COVER_CIRCLE;ok=ok&&number(row,"radius",e.radius)&&number(row,"stroke",e.stroke)&&boolean(row,"fill",e.fill);}
        else if (!strcmp(kind, "logo")) {
            e.kind = COVER_LOGO;
            e.logo = COVER_LOGO_FANTASY;
            ok = ok && !strcmp(str(row, "variant"), "fantasy") && number(row, "scale", e.logo_scale) &&
                number(row, "stroke", e.stroke) && number(row, "hidden", e.logo_hidden);
        }
        else if (!strcmp(kind, "weather_now")) e.kind = COVER_WEATHER_NOW;
        else if (!strcmp(kind, "weather_hourly")) e.kind = COVER_WEATHER_HOURLY;
        else if (!strcmp(kind, "weather_daily")) e.kind = COVER_WEATHER_DAILY;
        else if (!strcmp(kind, "vp")) {
            e.kind = COVER_WORKBENCH;
            int section = 0;
            while (section < VP_BLOCK_COUNT && strcmp(str(row, "module"),
                   reader_workbench_key(static_cast<ReaderWorkbenchKind>(section)))) ++section;
            e.workbench_kind = static_cast<ReaderWorkbenchKind>(section);
            ok = ok && section < VP_BLOCK_COUNT && number(row, "width", e.width) &&
                number(row, "font_size", e.font_size) && number(row, "row_count", e.workbench_rows);
        }
        else if(!strcmp(kind,"text")||!strcmp(kind,"time")){
            e.kind=COVER_TEXT;ok=ok&&number(row,"font_size",e.font_size);
            const char* font=str(row,"font");e.font=!strcmp(font,"auto")?3:!strcmp(font,"chinese1")?0:!strcmp(font,"chinese2")?1:!strcmp(font,"english")?2:-1;
            if(member(row,"rotation"))ok=ok&&number(row,"rotation",e.rotation);
            if(member(row,"text_width"))ok=ok&&number(row,"text_width",e.text_width);
            if(member(row,"vertical"))ok=ok&&boolean(row,"vertical",e.vertical);
            if(member(row,"align")){const char* a=str(row,"align");e.align=!strcmp(a,"left")?0:!strcmp(a,"center")?1:!strcmp(a,"right")?2:-1;}
            if(!strcmp(kind,"time")){const char* style=str(row,"style");e.time_style=!strcmp(style,"digits")?1:!strcmp(style,"chinese")?2:0;if(!e.time_style)ok=false;}
            const char* value=e.time_style?(e.time_style==1?"08:08":"零八:零八"):str(row,"text");if(strlen(value)>192)ok=false;else strcpy(e.text,value);
        }else ok=false;
        if (e.kind == COVER_IMAGE && member(row, "image_mask"))
            ok = ok && boolean(row, "image_mask", e.image_mask);
        if (cover_is_weather(e.kind)) {
            ok = ok && number(row, "width", e.width) && number(row, "height", e.height);
            if (member(row, "forecast_count"))
                ok = ok && number(row, "forecast_count", e.forecast_count) && e.forecast_count >= 2;
        }
    }
    cJSON_Delete(root);return ok&&boot_cover_geometry_valid(out);
}
bool text_fits(const BootCover& cover) {
    if(!cover.enabled)return true;
    for(int i=0;i<cover.count;++i){const CoverElement& e=cover.elements[i];if(e.kind!=COVER_TEXT)continue;
        if(!boot_cover_text_layout(e,[](const char*,int,int){return true;}))return false;
    }
    return true;
}
void cover_binding(const char* token,CoverPurpose purpose,char binding[65]) {
    if(!token) { strcpy(binding,"local"); return; }
    char token_hash[65],input[80];
    hash(token,token_hash);
    if (const unsigned id = boot_cover_alarm_id(purpose))
        snprintf(input, sizeof(input), "alarm-cover:%u:%s", id, token_hash);
    else
        snprintf(input,sizeof(input),boot_cover_is_alarm(purpose)?"alarm-cover:%s":"boot-cover:%s",token_hash);
    hash(input,binding);
}
bool envelope_valid(const cJSON* root,const char* token,BootCover& cover,int& revision,CoverPurpose purpose) {
    char checksum[65],binding[65];
    if(!number(root,"revision",revision)||revision<1)return false;
    const char* document=str(root,"document_json");
    hash(document,checksum);
    cover_binding(token,purpose,binding);
    return !strcmp(checksum,str(root,"checksum"))&&!strcmp(binding,str(root,"binding_id"))&&decode(document,cover);
}
cJSON* read_slot(int slot,CoverPurpose purpose,bool local) {
    char named[80];
    FILE* f=fopen(slot_path(slot,purpose,local,named),"rb");if(!f)return nullptr;
    Header h={};
    if(fread(&h,sizeof(h),1,f)!=1||h.magic!=0x31435642||!h.length||h.length>=MAX_FILE){fclose(f);return nullptr;}
    char* text=(char*)ps_malloc(h.length+1);if(!text){fclose(f);return nullptr;}
    bool ok=fread(text,1,h.length,f)==h.length&&fgetc(f)==EOF;fclose(f);text[h.length]=0;
    ok=ok&&crc32(text,h.length)==h.crc;
    cJSON* root=ok?parse(text):nullptr;free(text);return root;
}
// Read only verified slots for the selected source and current cloud binding.
cJSON* latest(const char* token,BootCover& cover,int& slot,int& revision,CoverPurpose purpose) {
    cJSON* chosen=nullptr;slot=-1;revision=0;
    BootCover* candidate=(BootCover*)ps_malloc(sizeof(BootCover));if(!candidate)return nullptr;
    for(int i=0;i<2;++i){cJSON* root=read_slot(i,purpose,!token);int rev=0;
        if(root&&envelope_valid(root,token,*candidate,rev,purpose)&&rev>revision){cJSON_Delete(chosen);chosen=root;slot=i;revision=rev;cover=*candidate;}
        else cJSON_Delete(root);
    }
    free(candidate);return chosen;
}

const char* local_path(bool alarm,bool local){
 if(local)return alarm?"/sdcard/t2/config/local-alarm-image-options.json":"/sdcard/t2/config/local-boot-image-options.json";
 return alarm?"/sdcard/t2/config/alarm-cover-local.json":"/sdcard/t2/config/boot-cover-local.json";
}
cJSON* local_document(const cJSON* base,bool alarm){
 FILE* f=fopen(local_path(alarm,!strcmp(str(base,"binding_id"),"local")),"rb");if(!f)return nullptr;
 char* text=(char*)ps_malloc(MAX_FILE+1);if(!text){fclose(f);return nullptr;}
 const size_t n=fread(text,1,MAX_FILE,f);const bool ok=n<MAX_FILE&&!ferror(f);fclose(f);text[n]=0;
 cJSON* root=ok?parse(text):nullptr;free(text);
 cJSON* doc=nullptr;
 if(root&&cJSON_IsNumber(member(root,"revision"))&&cJSON_IsNumber(member(base,"revision"))&&member(root,"revision")->valueint==member(base,"revision")->valueint&&!strcmp(str(root,"binding_id"),str(base,"binding_id"))&&!strcmp(str(root,"checksum"),str(base,"checksum")))doc=parse(str(root,"document_json"));
 cJSON_Delete(root);return doc;
}
void apply_local(const cJSON* base,BootCover& cover,bool alarm){
 cJSON* doc=local_document(base,alarm);if(!doc)return;char* text=cJSON_PrintUnformatted(doc);cJSON_Delete(doc);
 BootCover* candidate=(BootCover*)ps_malloc(sizeof(BootCover));
 if(text&&candidate&&decode(text,*candidate))cover=*candidate;
 free(candidate);cJSON_free(text);
}
cJSON* settings_base(BootCover& cover,CoverPurpose purpose,bool local){
 int slot,revision;
 if(local)return latest(nullptr,cover,slot,revision,purpose);
 if(purpose==CoverPurpose::Standby)return nullptr;
 Preferences prefs;char token[65]={};if(!prefs.begin("reader_cloud",true))return nullptr;
 prefs.getString("token",token,sizeof(token));const bool bound=prefs.getUInt("user",0)>0;prefs.end();
 cJSON* root=bound&&strlen(token)==64?latest(token,cover,slot,revision,purpose):nullptr;memset(token,0,sizeof(token));return root;
}
// Cache the static prefix below the first time or weather layer.
struct RasterHeader {uint32_t magic,width,height,rotation,length,crc;char key[65];};
void raster_key(const BootCover& cover,const char* binding,int rotation,char key[65]){
 unsigned char digest[32];mbedtls_sha256_context ctx;mbedtls_sha256_init(&ctx);mbedtls_sha256_starts_ret(&ctx,0);
 mbedtls_sha256_update_ret(&ctx,(const unsigned char*)&cover,sizeof(cover));
 mbedtls_sha256_update_ret(&ctx,(const unsigned char*)binding,strlen(binding));
 mbedtls_sha256_update_ret(&ctx,(const unsigned char*)&rotation,sizeof(rotation));
 const char* firmware=reader_firmware_tag();mbedtls_sha256_update_ret(&ctx,(const unsigned char*)firmware,strlen(firmware));
 const char version[]="cover-raster-v4";mbedtls_sha256_update_ret(&ctx,(const unsigned char*)version,sizeof(version));
 mbedtls_sha256_finish_ret(&ctx,digest);mbedtls_sha256_free(&ctx);for(int i=0;i<32;++i)snprintf(key+2*i,3,"%02x",digest[i]);
}
const char* raster_path(CoverPurpose purpose){
    if (purpose == CoverPurpose::Standby) return "/sdcard/temp/cover/standby.raster";
    return boot_cover_is_alarm(purpose) ? "/sdcard/temp/cover/alarm.raster" : "/sdcard/temp/cover/boot.raster";
}
size_t raster_size(FASTEPD& d){int w=d.width(),h=d.height();if(d.getRotation()==90||d.getRotation()==270){int t=w;w=h;h=t;}return (size_t)((w+1)/2)*h;}
bool read_raster(FASTEPD& d,const char* key,CoverPurpose purpose){
 FILE* f=fopen(raster_path(purpose),"rb");if(!f)return false;RasterHeader h={};const size_t n=raster_size(d);
 bool ok=fread(&h,sizeof(h),1,f)==1&&h.magic==0x32524342&&h.width==(uint32_t)d.width()&&h.height==(uint32_t)d.height()&&h.rotation==(uint32_t)d.getRotation()&&h.length==n&&!memcmp(h.key,key,65);
 if(ok)ok=fread(d.currentBuffer(),1,n,f)==n&&fgetc(f)==EOF&&crc32((char*)d.currentBuffer(),n)==h.crc;
 fclose(f);return ok;
}
void write_raster(FASTEPD& d,const char* key,CoverPurpose purpose){
 mkdir("/sdcard/temp",0755);mkdir("/sdcard/temp/cover",0755);char part[100];snprintf(part,sizeof(part),"%s.part",raster_path(purpose));
 const size_t n=raster_size(d);RasterHeader h={0x32524342,(uint32_t)d.width(),(uint32_t)d.height(),(uint32_t)d.getRotation(),(uint32_t)n,crc32((char*)d.currentBuffer(),n),{}};memcpy(h.key,key,65);
 FILE* f=fopen(part,"wb");bool ok=f&&fwrite(&h,sizeof(h),1,f)==1&&fwrite(d.currentBuffer(),1,n,f)==n;
 if(f){if(fflush(f)||fsync(fileno(f)))ok=false;if(fclose(f))ok=false;}if(ok){remove(raster_path(purpose));rename(part,raster_path(purpose));}else remove(part);
}

bool accept_cover(const cJSON* envelope,const char* token,int width,int height,char* error,size_t size,CoverPurpose purpose) {
    auto fail=[&](const char* reason){snprintf(error,size,"%s",reason);return false;};
    BootCover* cover=(BootCover*)ps_malloc(sizeof(BootCover));if(!cover)return fail("封面内存不足");
    int revision=0;
    if(!envelope_valid(envelope,token,*cover,revision,purpose)||cover->width!=width||cover->height!=height){free(cover);return fail("封面校验或屏幕尺寸不匹配");}
    for(int i=0;i<cover->count;++i)if(cover->elements[i].kind==COVER_IMAGE&&!cover_image_valid(cover->elements[i].asset)){free(cover);return fail("图片缓存缺失或校验失败");}
    if(!text_fits(*cover)){vectorfont_close();free(cover);return fail("缺少矢量字体或字形，请检查 SD 卡字体");}
    vectorfont_close();
    int slot=-1,previous=0;cJSON* old=latest(token,*cover,slot,previous,purpose);free(cover);
    if(old&&previous==revision&&!strcmp(str(old,"checksum"),str(envelope,"checksum"))){cJSON_Delete(old);return true;}
    if(old&&previous>=revision){cJSON_Delete(old);return fail("拒绝过期或冲突封面版本");}
    cJSON_Delete(old);
    // Store only the immutable envelope fields; never save the device credential.
    cJSON* saved=cJSON_CreateObject();
    bool ok=saved&&cJSON_AddNumberToObject(saved,"revision",revision)&&
        cJSON_AddStringToObject(saved,"binding_id",str(envelope,"binding_id"))&&
        cJSON_AddStringToObject(saved,"checksum",str(envelope,"checksum"))&&
        cJSON_AddStringToObject(saved,"document_json",str(envelope,"document_json"));
    char* text=ok?cJSON_PrintUnformatted(saved):nullptr;cJSON_Delete(saved);
    if(!text)return fail("无法生成本地封面");
    size_t length=strlen(text);if(length>=MAX_FILE){cJSON_free(text);return fail("封面文件过大");}
    mkdir("/sdcard/t2",0755);mkdir("/sdcard/t2/config",0755);
    char named[80];
    const int target=slot==0?1:0;FILE* f=fopen(slot_path(target,purpose,!token,named),"wb");
    Header header={0x31435642,(uint32_t)length,crc32(text,length)};
    ok=f&&fwrite(&header,sizeof(header),1,f)==1&&fwrite(text,1,length,f)==length;
    if(f){if(fflush(f)!=0)ok=false;if(fsync(fileno(f))!=0)ok=false;if(fclose(f)!=0)ok=false;}
    cJSON_free(text);
    if(!ok)return fail("封面写入失败，已保留旧版本");
    cJSON* verified=read_slot(target,purpose,!token);
    // The server also includes status fields, so compare the immutable fields explicitly.
    ok=verified&&!strcmp(str(verified,"checksum"),str(envelope,"checksum"))&&
       !strcmp(str(verified,"document_json"),str(envelope,"document_json"));
    cJSON_Delete(verified);return ok?true:fail("封面回读校验失败");
}
}

bool boot_cover_accept(const cJSON* envelope,const char* token,int width,int height,char* error,size_t size,bool alarm,unsigned cover_id) {
    return accept_cover(envelope,token,width,height,error,size,cover_purpose(alarm,cover_id));
}

bool boot_cover_uses_local(bool alarm) {
    if(alarm)return reader_alarm_uses_local();
    Preferences prefs;
    if(!prefs.begin("reader_cover",true))return false;
    const bool local=prefs.getBool("use_local",false);
    prefs.end();
    return local;
}

bool boot_cover_select_source(bool local) {
    Preferences prefs;
    if(!prefs.begin("reader_cover",false))return false;
    const bool ok=prefs.putBool("use_local",local)==1;
    prefs.end();
    return ok;
}

cJSON* boot_cover_version(bool local,CoverPurpose purpose,int width,int height,int& revision) {
    revision=0;
    BootCover* cover=(BootCover*)ps_malloc(sizeof(BootCover));
    if(!cover)return nullptr;
    cJSON* root=settings_base(*cover,purpose,local);
    cJSON* document=nullptr;
    if(root){
        if(local||(cover->width==width&&cover->height==height))number(root,"revision",revision);
        if(cover->width==width&&cover->height==height){
            if (purpose != CoverPurpose::Standby && !boot_cover_alarm_id(purpose))
                document=local_document(root,purpose==CoverPurpose::Alarm);
            if(!document)document=parse(str(root,"document_json"));
        }
    }
    cJSON_Delete(root);
    free(cover);
    return document;
}

bool boot_cover_save_local(const cJSON* document,int expected_revision,int width,int height,
                           char* error,size_t size,CoverPurpose purpose) {
    if (boot_cover_alarm_id(purpose)) {
        const char* name = str(document, "name");
        const size_t length = strlen(name);
        if (!length || length > 96 || strspn(name, " \t\r\n") == length ||
            reader_cloud_utf8_prefix(name, length) != length || strpbrk(name, "\r\n\t")) {
            snprintf(error, size, "封面名称须为 1–96 UTF-8 字节");
            return false;
        }
    }
    int revision=0;
    BootCover* cover=(BootCover*)ps_malloc(sizeof(BootCover));
    if(!cover){snprintf(error,size,"封面内存不足");return false;}
    int slot=-1;
    cJSON_Delete(latest(nullptr,*cover,slot,revision,purpose));
    free(cover);
    if(revision!=expected_revision||revision==INT32_MAX){
        snprintf(error,size,"本机版本已变化，请刷新后重试");
        return false;
    }
    char* text=cJSON_PrintUnformatted(document);
    char checksum[65];
    if(text)hash(text,checksum);
    cJSON* envelope=cJSON_CreateObject();
    const bool ok=text&&envelope&&cJSON_AddNumberToObject(envelope,"revision",revision+1)&&
        cJSON_AddStringToObject(envelope,"binding_id","local")&&
        cJSON_AddStringToObject(envelope,"checksum",checksum)&&
        cJSON_AddStringToObject(envelope,"document_json",text);
    cJSON_free(text);
    if(!ok)snprintf(error,size,"无法生成本机封面");
    const bool saved=ok&&accept_cover(envelope,nullptr,width,height,error,size,purpose);
    cJSON_Delete(envelope);
    return saved;
}

namespace {
bool has_workbench(const BootCover& cover) {
    if (!cover.enabled) return false;
    for (int i = 0; i < cover.count; ++i)
        if (cover.elements[i].kind == COVER_WORKBENCH) return true;
    return false;
}

bool draw_cover(FASTEPD& display, CoverPurpose purpose, bool local) {
    BootCover* cover=(BootCover*)ps_malloc(sizeof(BootCover));if(!cover)return false;
    cJSON* root=settings_base(*cover,purpose,local);
    if(root && purpose != CoverPurpose::Standby && !boot_cover_alarm_id(purpose))
        apply_local(root,*cover,boot_cover_is_alarm(purpose));
    if(!root||!cover->enabled||cover->width!=display.width()||cover->height!=display.height()){
        cJSON_Delete(root);free(cover);return false;
    }
    if (has_workbench(*cover)) reader_cloud_refresh_workbench_for_cover();
    int fixed=0;while(fixed<cover->count&&!cover_is_dynamic(cover->elements[fixed]))++fixed;
    char key[65];raster_key(*cover,str(root,"binding_id"),display.getRotation(),key);cJSON_Delete(root);
    display.setMode(BB_MODE_4BPP);bool ok=true;
    if(!read_raster(display,key,purpose)){
        display.fillScreen(15);
        for(int i=0;i<fixed&&ok;++i){const auto& e=cover->elements[i];ok=e.kind==COVER_IMAGE?cover_image_draw(display,e):boot_cover_layer(display,e,ps_malloc);}
        if(ok)write_raster(display,key,purpose);
    }
    uint64_t weather_now = 0;
    const WeatherSnapshot* weather = nullptr;
    bool weather_configured = false;
    for(int i=fixed;i<cover->count&&ok;++i){auto& e=cover->elements[i];
        if(e.time_style){char time[16];sysmode_format_rtc_time(time,sizeof(time));cover_clock_text(time,e.time_style==2,e.text,sizeof(e.text));}
        if (cover_is_weather(e.kind)) {
            if (!weather) {
                WeatherLocation location;
                weather_configured = reader_weather_location(location);
                weather = &reader_weather_snapshot();
                weather_now = sysmode_rtc_timestamp();
            }
            ok = weather_cover_draw(display, e, *weather, weather_now, weather_configured);
            continue;
        }
        if (e.kind == COVER_WORKBENCH) {
            ok = workbench_cover_draw(display, e, reader_cloud_workbench(), ps_malloc);
            continue;
        }
        ok=e.kind==COVER_IMAGE?cover_image_draw(display,e):boot_cover_layer(display,e,ps_malloc);
    }
    free(cover);vectorfont_close();return ok;
}
}

bool boot_cover_draw(FASTEPD& display, bool alarm, unsigned cover_id) {
    const bool local = boot_cover_uses_local(alarm);
    if (alarm && cover_id && draw_cover(display, cover_purpose(true, cover_id), local)) return true;
    return draw_cover(display, cover_purpose(alarm), local);
}

bool boot_cover_draw_standby(FASTEPD& display) {
    return draw_cover(display, CoverPurpose::Standby, true);
}

bool boot_cover_alarm_has_workbench(unsigned cover_id) {
    auto* cover = static_cast<BootCover*>(ps_malloc(sizeof(BootCover)));
    if (!cover) return false;
    const bool local = boot_cover_uses_local(true);
    auto* root = settings_base(*cover, boot_cover_alarm_purpose(cover_id), local);
    if (cover_id && (!root || !cover->enabled)) {
        cJSON_Delete(root);
        root = settings_base(*cover, CoverPurpose::Alarm, local);
    }
    const bool found = root && has_workbench(*cover);
    cJSON_Delete(root);
    free(cover);
    return found;
}

cJSON* boot_cover_alarm_names(bool local) {
    cJSON* names = cJSON_CreateArray();
    auto* cover = static_cast<BootCover*>(ps_malloc(sizeof(BootCover)));
    if (!cover) { cJSON_Delete(names); return nullptr; }
    for (unsigned id = 1; names && id <= READER_ALARM_COVER_MAX; ++id) {
        auto* root = settings_base(*cover, boot_cover_alarm_purpose(id), local);
        if (!root) continue;
        auto* document = parse(str(root, "document_json"));
        auto* item = cJSON_CreateObject();
        if (!item || !cJSON_AddNumberToObject(item, "id", id) ||
            !cJSON_AddStringToObject(item, "name", str(document, "name")) ||
            !cJSON_AddItemToArray(names, item)) cJSON_Delete(item);
        cJSON_Delete(document);
        cJSON_Delete(root);
    }
    free(cover);
    return names;
}

bool boot_cover_has_workbench_layers() {
    auto* cover = static_cast<BootCover*>(ps_malloc(sizeof(BootCover)));
    if (!cover) return false;
    bool found = false;
    for (const auto purpose : {CoverPurpose::Boot, CoverPurpose::Alarm, CoverPurpose::Standby}) {
        const bool local = purpose == CoverPurpose::Standby || boot_cover_uses_local(purpose == CoverPurpose::Alarm);
        cJSON* root = settings_base(*cover, purpose, local);
        found = root && has_workbench(*cover);
        cJSON_Delete(root);
        if (found) break;
    }
    free(cover);
    if (found) return true;
    const auto config = reader_alarm_config();
    for (unsigned i = 0; i < config.count; ++i)
        if (config.alarms[i].cover_id && boot_cover_alarm_has_workbench(config.alarms[i].cover_id)) return true;
    return false;
}

int boot_cover_cached_revision(const char* token,int width,int height,bool alarm,unsigned cover_id){
 BootCover* cover=(BootCover*)ps_malloc(sizeof(BootCover));if(!cover)return 0;
 int slot,revision=0;cJSON* root=latest(token,*cover,slot,revision,cover_purpose(alarm,cover_id));
 if(!root||cover->width!=width||cover->height!=height)revision=0;
 for(int i=0;revision&&i<cover->count;++i)if(cover->elements[i].kind==COVER_IMAGE&&!cover_image_valid(cover->elements[i].asset))revision=0;
 cJSON_Delete(root);free(cover);return revision;
}

int boot_cover_image_count(bool alarm){
 BootCover* cover=(BootCover*)ps_malloc(sizeof(BootCover));if(!cover)return 0;cJSON* base=settings_base(*cover,cover_purpose(alarm),boot_cover_uses_local(alarm));int count=0;
 if(base)for(int i=0;i<cover->count;++i)if(cover->elements[i].kind==COVER_IMAGE)count++;
 cJSON_Delete(base);free(cover);return count;
}
bool boot_cover_image_options(bool alarm,int image,bool& fs,bool& linear,bool& thin_lines){
 BootCover* cover=(BootCover*)ps_malloc(sizeof(BootCover));if(!cover)return false;cJSON* base=settings_base(*cover,cover_purpose(alarm),boot_cover_uses_local(alarm));bool found=false;
 if(base){
  apply_local(base,*cover,alarm);
  for(int i=0;i<cover->count;++i){
   const auto& e=cover->elements[i];
   if(e.kind!=COVER_IMAGE||image--!=0)continue;
   fs=e.floyd_steinberg;linear=e.linear_gray;thin_lines=e.thin_line_enhancement;
   found=true;break;
  }
 }
 cJSON_Delete(base);free(cover);return found;
}
bool boot_cover_toggle_image_option(bool alarm,int image,CoverImageOption option){
 const char* field=nullptr;
 switch(option){
  case CoverImageOption::Dither: field="floyd_steinberg";break;
  case CoverImageOption::LinearGray: field="linear_gray";break;
  case CoverImageOption::ThinLines: field="thin_line_enhancement";break;
  default:return false;
 }
 const bool local=boot_cover_uses_local(alarm);
 BootCover* cover=(BootCover*)ps_malloc(sizeof(BootCover));if(!cover)return false;cJSON* base=settings_base(*cover,cover_purpose(alarm),local);free(cover);if(!base)return false;
 cJSON* doc=local_document(base,alarm);if(!doc)doc=parse(str(base,"document_json"));
 cJSON* rows=cJSON_GetObjectItemCaseSensitive(doc,"elements");cJSON* target=nullptr;
 for(int i=0;i<cJSON_GetArraySize(rows);++i){auto* row=cJSON_GetArrayItem(rows,i);if(!strcmp(str(row,"type"),"image")&&image--==0){target=row;break;}}
 bool ok=target;
 if(target){const bool enabled=cJSON_IsTrue(member(target,field));cJSON_DeleteItemFromObjectCaseSensitive(target,field);ok=cJSON_AddBoolToObject(target,field,!enabled);}
 char* document=ok?cJSON_PrintUnformatted(doc):nullptr;cJSON_Delete(doc);
 if(document&&strlen(document)>8192){cJSON_free(document);document=nullptr;}
 if(document){cJSON_DeleteItemFromObjectCaseSensitive(base,"document_json");ok=cJSON_AddStringToObject(base,"document_json",document);cJSON_free(document);}else ok=false;
 char* saved=ok?cJSON_PrintUnformatted(base):nullptr;cJSON_Delete(base);
 if(!saved)return false;const char* path=local_path(alarm,local);char part[100];snprintf(part,sizeof(part),"%s.part",path);FILE* f=fopen(part,"wb");const size_t n=strlen(saved);ok=f&&fwrite(saved,1,n,f)==n;
 if(f){if(fflush(f)||fsync(fileno(f)))ok=false;if(fclose(f))ok=false;}cJSON_free(saved);
 if(ok){remove(path);ok=rename(part,path)==0;}else remove(part);return ok;
}
void boot_cover_reset_image_options(bool alarm){remove(local_path(alarm,boot_cover_uses_local(alarm)));}
