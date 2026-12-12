#include "cover_image.h"
#include "boot_cover.h"
#include "boot_cover_layer.h"
#include "FastEPD.h"
#include "img.h"
#include "table_image_enhancement.h"
#include <Arduino.h>
#include <cJSON.h>
#include <esp_http_client.h>
#include <esp_tls.h>
#include <esp_wifi.h>
#include <errno.h>
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);
#include <mbedtls/sha256.h>
#include <sys/stat.h>
#include <stdio.h>
#include <unistd.h>
#include <algorithm>
namespace {
const size_t MAX_BYTES=20U*1024U*1024U;
bool id_valid(const char* id){if(!id||strlen(id)!=64)return false;for(int i=0;i<64;++i)if(!((id[i]>='0'&&id[i]<='9')||(id[i]>='a'&&id[i]<='f')))return false;return true;}
void path_for(const char* id,char* path){snprintf(path,160,"/sdcard/t2/config/images/%s.g4",id);}
bool header(FILE* f,uint32_t& w,uint32_t& h){unsigned char b[12];if(fread(b,1,12,f)!=12||memcmp(b,"RG04",4))return false;memcpy(&w,b+4,4);memcpy(&h,b+8,4);return w&&h&&w<=4096&&h<=4096;}
bool verify(const char* path,const char* id){
 FILE* f=fopen(path,"rb");if(!f)return false;uint32_t w=0,h=0;const bool packed=header(f,w,h);bool ok=true;
 if(!packed){int iw=0,ih=0;ok=img_get_dimensions(path,&iw,&ih)&&iw<=16384&&ih<=16384&&(uint64_t)iw*ih<=64000000;if(!ok){fclose(f);return false;}}rewind(f);
 mbedtls_sha256_context ctx;mbedtls_sha256_init(&ctx);mbedtls_sha256_starts_ret(&ctx,0);
 unsigned char buffer[2048],digest[32];size_t n,total=0;while((n=fread(buffer,1,sizeof(buffer),f))){total+=n;if(total>MAX_BYTES){ok=false;break;}mbedtls_sha256_update_ret(&ctx,buffer,n);}
 ok=ok&&!ferror(f)&&(!packed||total==12+((size_t)w*h+1)/2);fclose(f);mbedtls_sha256_finish_ret(&ctx,digest);mbedtls_sha256_free(&ctx);
 char hex[65];for(int i=0;i<32;++i)snprintf(hex+i*2,3,"%02x",digest[i]);return ok&&!strcmp(hex,id);
}
struct ImageConnectionError {int tls=0,code=0,flags=0;};
esp_err_t image_event(esp_http_client_event_t* event){
 if(event->event_id==HTTP_EVENT_DISCONNECTED&&event->data){auto* error=static_cast<ImageConnectionError*>(event->user_data);error->tls=esp_tls_get_and_clear_last_error(static_cast<esp_tls_error_handle_t>(event->data),&error->code,&error->flags);}return ESP_OK;
}
// Preserve the caller's power policy on every success and error return.
struct DownloadWifiPower {
 wifi_ps_type_t previous=WIFI_PS_NONE;
 bool restore=esp_wifi_get_ps(&previous)==ESP_OK;
 DownloadWifiPower(){if(restore)esp_wifi_set_ps(WIFI_PS_NONE);}
 ~DownloadWifiPower(){if(restore)esp_wifi_set_ps(previous);}
};
bool download(const char* id,const char* origin,const char* authorization,char* error,size_t error_size){
 auto fail=[&](const char* message){snprintf(error,error_size,"%s",message);return false;};
 if(!id_valid(id))return fail("图片编号无效");if(cover_image_valid(id))return true;
 mkdir("/sdcard/t2",0755);mkdir("/sdcard/t2/config",0755);mkdir("/sdcard/t2/config/images",0755);
 char path[160],part[168],url[256];path_for(id,path);snprintf(part,sizeof(part),"%s.part",path);snprintf(url,sizeof(url),"%s/api/reader/v1/gallery/%s",origin,id);
 DownloadWifiPower wifi_power;
 ImageConnectionError connection;
 esp_http_client_config_t config={};config.url=url;config.timeout_ms=20000;config.buffer_size=16384;config.crt_bundle_attach=esp_crt_bundle_attach;config.disable_auto_redirect=true;config.event_handler=image_event;config.user_data=&connection;
 auto client=esp_http_client_init(&config);if(!client)return fail("图片连接内存不足");
 esp_http_client_set_header(client,"Authorization",authorization);
 esp_http_client_set_header(client,"Accept-Encoding","identity");
 const char* stage="连接";int result=esp_http_client_open(client,0);bool ok=result==ESP_OK;
 int status=0;int64_t length=-1;
 if(ok){stage="响应头";length=esp_http_client_fetch_headers(client);status=esp_http_client_get_status_code(client);ok=length>=0&&length<=(int64_t)MAX_BYTES&&status==200;}
 FILE* file=nullptr;size_t total=0;int file_error=0;char fallback[4096];
 char* receive_buffer=static_cast<char*>(ps_malloc(16384));
 char* data=receive_buffer?receive_buffer:fallback;const size_t capacity=receive_buffer?16384:sizeof(fallback);
 char* disk_buffer=static_cast<char*>(ps_malloc(128*1024));
 const uint32_t start=millis();uint32_t last_data=start,read_ms=0,write_ms=0;
 if(ok){stage="写入SD";file=fopen(part,"wb");ok=file!=nullptr;if(!ok)file_error=errno;}
 if(file&&disk_buffer)setvbuf(file,disk_buffer,_IOFBF,128*1024);
 while(ok){
  stage="接收";
  if((uint32_t)(millis()-last_data)>30000){result=ESP_ERR_TIMEOUT;ok=false;break;}
  const uint32_t read_start=millis();
  const int n=esp_http_client_read(client,data,capacity);read_ms+=millis()-read_start;
  if(n==-ESP_ERR_HTTP_EAGAIN){delay(10);continue;}
  if(n<0){result=n;ok=false;break;}
  if(!n){if(esp_http_client_is_complete_data_received(client))break;delay(10);continue;}
  last_data=millis();
  total+=n;if(total>MAX_BYTES){ok=false;stage="图片过大";break;}
  const uint32_t write_start=millis();
  stage="写入SD";ok=fwrite(data,1,n,file)==(size_t)n;if(!ok)file_error=errno;write_ms+=millis()-write_start;
 }
 const uint32_t flush_start=millis();
 if(file){if(fflush(file)!=0){if(ok)stage="保存SD";file_error=errno;ok=false;}if(fsync(fileno(file))!=0){if(ok)stage="保存SD";file_error=errno;ok=false;}if(fclose(file)!=0){if(ok)stage="关闭SD";file_error=errno;ok=false;}}
 write_ms+=millis()-flush_start;
 free(disk_buffer);free(receive_buffer);
 Serial.printf("[cover-image] HTTP%d bytes=%lu/%lld receive_ms=%lu sd_ms=%lu elapsed_ms=%lu\n",status,(unsigned long)total,(long long)length,(unsigned long)read_ms,(unsigned long)write_ms,(unsigned long)(millis()-start));
 const int socket_error=esp_http_client_get_errno(client);
 esp_http_client_close(client);esp_http_client_cleanup(client);
 if(ok){stage="长度校验";ok=length<=0||total==(size_t)length;}
 if(ok){stage="像素或哈希校验";ok=verify(part,id);}
 if(ok){stage="替换缓存";remove(path);ok=rename(part,path)==0;if(!ok)file_error=errno;}
 if(!ok){remove(part);const unsigned code=connection.code<0?0U-(unsigned)connection.code:(unsigned)connection.code;
  snprintf(error,error_size,"图片%s失败 HTTP%d err%X TLS%X/%X 证书%X net%d SD%d %lu字节",stage,status,(unsigned)result,(unsigned)connection.tls,code,(unsigned)connection.flags,socket_error,file_error,(unsigned long)total);
 }
 return ok;
}
}
bool cover_image_valid(const char* id){if(!id_valid(id))return false;char path[160];path_for(id,path);return verify(path,id);}
const char* cover_image_upload_path(){return "/sdcard/t2/config/images/local-upload.jpg";}
bool cover_image_install_upload(char asset[65]){
 const char* part=cover_image_upload_path();
 FILE* file=fopen(part,"rb");
 if(!file)return false;
 const bool jpeg=fgetc(file)==0xff&&fgetc(file)==0xd8;
 rewind(file);
 mbedtls_sha256_context ctx;
 mbedtls_sha256_init(&ctx);
 mbedtls_sha256_starts_ret(&ctx,0);
 unsigned char buffer[2048],digest[32];
 size_t n;
 while((n=fread(buffer,1,sizeof(buffer),file)))mbedtls_sha256_update_ret(&ctx,buffer,n);
 const bool read_ok=!ferror(file);
 fclose(file);
 mbedtls_sha256_finish_ret(&ctx,digest);
 mbedtls_sha256_free(&ctx);
 int width=0,height=0;
 if(!jpeg||!read_ok||!img_get_dimensions(part,&width,&height)||width>4096||height>4096)return false;
 for(int i=0;i<32;++i)snprintf(asset+i*2,3,"%02x",digest[i]);
 if(cover_image_valid(asset))return true;
 char path[160];
 path_for(asset,path);
 remove(path);
 return rename(part,path)==0;
}

FILE* cover_image_open(const char* id,const char*& media_type){
 if(!id_valid(id))return nullptr;
 char path[160];
 path_for(id,path);
 FILE* file=fopen(path,"rb");
 if(!file)return nullptr;
 const int magic=fgetc(file);
 rewind(file);
 media_type=magic==0xff?"image/jpeg":magic==137?"image/png":"application/octet-stream";
 return file;
}
bool cover_image_draw(FASTEPD& d,const CoverElement& e){
 if(!cover_image_valid(e.asset))return false;
 char path[160];path_for(e.asset,path);
 FILE* f=fopen(path,"rb");if(!f)return false;
 cover_fill_background(d, e, {e.x, e.y, e.x + e.width, e.y + e.height});
 uint32_t w,h;
 if(!header(f,w,h)){
  rewind(f);const bool png=fgetc(f)==137;fclose(f);
  return img_draw_cover(d,path,png,e.x,e.y,e.width,e.height,e.floyd_steinberg,
                        e.linear_gray,e.image_mask?e.paint:-2,e.thin_line_enhancement);
 }

 const int left=std::max(0,e.x),right=std::min<int>(d.width(),e.x+e.width);
 const int top=std::max(0,e.y),bottom=std::min<int>(d.height(),e.y+e.height);
 if(left>=right||top>=bottom){fclose(f);return true;}
 const int margin=e.thin_line_enhancement?TableImageEnhancement::kRows-1:0;
 const int scan_left=std::max(e.x,left-margin),scan_right=std::min(e.x+e.width,right+margin);
 const int scan_top=std::max(e.y,top-margin),scan_bottom=std::min(e.y+e.height,bottom+margin);
 const int scan_width=scan_right-scan_left;
 TableImageEnhancement enhancement;
 uint8_t* gray_row=nullptr;
 if(e.thin_line_enhancement){
  const size_t storage=TableImageEnhancement::storage_size(scan_width);
  enhancement.storage=(uint8_t*)ps_malloc(storage+scan_width);
  if(!enhancement.storage){fclose(f);return false;}
  gray_row=enhancement.storage+storage;
 }
 auto draw_pixel=[&](int x,int y,unsigned gray){
  if(e.image_mask){
   if(gray==15)return;
   gray=cover_blend(cover_read_gray(d,x,y),e.paint,15-gray);
  }
  d.drawPixel(x,y,gray);
 };
 unsigned char row[2050];int previous=-1;bool ok=true;
 for(int y=scan_top;y<scan_bottom;++y){
  const unsigned sy=(uint64_t)(y-e.y)*h/e.height;
  const size_t start=(size_t)sy*w,bytes=((start&1)+w+1)/2;
  if((int)sy!=previous){
   ok=fseek(f,12+start/2,SEEK_SET)==0&&fread(row,1,bytes,f)==bytes;
   if(!ok)break;
   previous=sy;
  }
  for(int x=scan_left;x<scan_right;++x){
   const size_t sx=(uint64_t)(x-e.x)*w/e.width+(start&1);
   const unsigned gray=(row[sx/2]>>((sx&1)?0:4))&15;
   if(gray_row)gray_row[x-scan_left]=gray*17;
   else draw_pixel(x,y,gray);
  }
  if(gray_row)enhancement.push(y-scan_top,scan_width,scan_bottom-scan_top,gray_row,
    [&](int output_y,const uint8_t* pixels){
     output_y+=scan_top;
     if(output_y<top||output_y>=bottom)return;
     for(int x=left;x<right;++x)draw_pixel(x,output_y,pixels[x-scan_left]/17);
    });
 }
 free(enhancement.storage);
 fclose(f);return ok;
}
bool boot_cover_download_assets(const cJSON* envelope,const char* origin,const char* authorization,char* error,size_t error_size){
 snprintf(error,error_size,"图片配置无效");
 const auto* doc=cJSON_GetObjectItemCaseSensitive(envelope,"document_json");if(!cJSON_IsString(doc))return true;
 cJSON* root=cJSON_Parse(doc->valuestring);if(!root)return false;const auto* rows=cJSON_GetObjectItemCaseSensitive(root,"elements");bool ok=cJSON_IsArray(rows);
 for(int i=0;ok&&i<cJSON_GetArraySize(rows);++i){const auto* row=cJSON_GetArrayItem(rows,i);const auto* type=cJSON_GetObjectItemCaseSensitive(row,"type");if(cJSON_IsString(type)&&!strcmp(type->valuestring,"image")){const auto* asset=cJSON_GetObjectItemCaseSensitive(row,"asset");ok=cJSON_IsString(asset)&&download(asset->valuestring,origin,authorization,error,error_size);}}
 cJSON_Delete(root);return ok;
}
