from pathlib import Path
import os
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'src/reader_cloud.cpp').read_text(encoding='utf-8')
def function(name):
 prefix={'books_body':'char* ', 'field':'const char* '}.get(name,'bool ')
 a=s.index(prefix+name+'(');a=s.rfind('\n',0,a)+1;p=s.index('{',a)+1;depth=1
 while depth:depth+=(s[p]=='{')-(s[p]=='}');p+=1
 return s[a:p]
code=r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cassert>
#include "reader_storage.h"
#include "reader_cloud.h"
#include "cJSON.h"
enum Mode{IDLE,SYNC_CHECK,BOOK_SYNC,BOOK_CHECK,BOOK_SEND};Mode mode=IDLE;
bool bound=true,blocked=false,offline=false,automatic_pending=false,manual_sync=false,incremental_mode=false;
bool reader_cloud_configured(){return true;}
bool conflict_pending=false,download_only=false,take_cloud=false,force_upload=false,full_approved=false,batch_conflict=false,full_preflight=false,compare_upload=false,pending_only=true,reading_flow=false,report_ready=false,sync_succeeded=false,full_cursor_valid=false;
void* inflight=nullptr;uint32_t allowed_version=0,remote_version=17,user_id=9,due=0;
int uploaded=0;size_t checked_count=0,changed_count=0,skipped_conflicts=0,book_count=0;
char book_cursor[17]={},source_id[33]="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
ReaderBookSnapshot fixture={},*book_batch=nullptr;ReaderDailyRecord full_cursor={};
struct Checked {ReaderCloudBookResult result;};Checked checked_books[10];
bool dirty=true,scan_full=false,scan_reuse=false,selected_finished=false;uint32_t selected_pending=0,local_cloud_version=0;uint8_t report_status=0;int calls=0;
void* ps_malloc(size_t n){return malloc(n);}uint32_t millis(){return 1;}
bool reader_document_is_open(){return false;}bool prepare_source(){return true;}
bool reader_storage_refresh_primary_shelf(bool full,bool reuse,bool with_status){assert(with_status);scan_full=full;scan_reuse=reuse;return true;}
bool begin(Mode m){mode=m;return true;}void say(const char*){}void finish(const char*){mode=IDLE;}
bool remember_full_version(const char*,uint32_t){++checked_count;return true;}
void complete_book_scan(){mode=IDLE;}
void finish_book_report(uint8_t status){report_status=status;}
bool reader_storage_cloud_version(uint32_t,const char*,uint32_t* out,bool save){
 assert(!save);
 if(!local_cloud_version)return false;
 *out=local_cloud_version;return true;
}
size_t reader_storage_snapshots(ReaderBookSnapshot* out,size_t,const char* after,uint32_t pending,bool shelf,bool finished){assert(shelf);++calls;selected_pending=pending;selected_finished=finished;if((pending&&!dirty)||(after&&strcmp(fixture.book_id,after)<=0))return 0;*out=fixture;return 1;}
size_t reader_storage_download_targets(ReaderBookSnapshot* out,size_t n,const char* after){return reader_storage_snapshots(out,n,after,0,true);}
uint64_t reader_storage_book_updated(const char*){return 0;}
size_t reader_cloud_utf8_prefix(const char*,size_t n){return n;}
'''+'\n'.join(function(n) for n in ['offline_blocks_request','reader_cloud_sync','reader_cloud_sync_incremental','reader_cloud_sync_normal','reader_cloud_download','books_body','skip_incremental_conflict','field','decode_book_recovery'])+r'''
void reset(){mode=IDLE;conflict_pending=false;dirty=true;calls=0;checked_count=0;}
int main(){
 offline=true;
 assert(!reader_cloud_sync(false,true)&&!reader_cloud_sync_incremental()&&!reader_cloud_download());
 assert(mode==IDLE&&!automatic_pending&&!scan_full);
 offline=false;
 strcpy(fixture.book_id,"0123456789abcdef");strcpy(fixture.title,"book");fixture.revision=1;
 fixture.page_index=42;fixture.total_pages=123;fixture.bookmark_pages[1]=9;
 fixture.state.position_offset=123456;fixture.state.position_flags=4;
 fixture.state.bookmark_offsets[1]=98765;fixture.state.bookmark_flags[1]=2;
 reset();assert(reader_cloud_sync_incremental());assert(!full_preflight&&!compare_upload&&pending_only&&!scan_full);dirty=false;mode=BOOK_SYNC;assert(!books_body()&&mode==IDLE&&selected_pending==9);
 reset();assert(reader_cloud_sync_incremental());mode=BOOK_SYNC;assert(!books_body()&&mode==BOOK_SEND&&selected_pending==9&&selected_finished);char* text=books_body();cJSON* body=cJSON_Parse(text);assert(!cJSON_GetObjectItem(body,"overwrite"));assert(cJSON_GetObjectItem(body,"expected_cloud_version")->valueint==0);cJSON_Delete(body);free(text);
 local_cloud_version=13;text=books_body();body=cJSON_Parse(text);
 assert(cJSON_GetObjectItem(body,"expected_cloud_version")->valueint==13);
 auto* book=cJSON_GetArrayItem(cJSON_GetObjectItem(body,"books"),0);
 auto* mark=cJSON_GetArrayItem(cJSON_GetObjectItem(book,"bookmarks"),1);
 assert(!cJSON_GetObjectItem(book,"page_index")&&!cJSON_GetObjectItem(book,"total_pages"));
 assert(cJSON_GetObjectItem(book,"progress_percent")->valueint==34);
 assert(reader_page_progress_percent(0, 123)==0);
 assert(reader_page_progress_percent(122, 123)==100);
 assert(reader_page_progress_percent(0, 1)==100);
 assert(reader_page_progress_percent(1, 1)==-1);
 assert(!cJSON_GetObjectItem(mark,"page_index"));
 ReaderBookSnapshot restored={};
 assert(decode_book_recovery(book,fixture.book_id,restored));
 assert(restored.state.position_offset==123456&&restored.state.position_flags==4);
 assert(restored.state.bookmark_offsets[1]==98765&&restored.state.bookmark_flags[1]==2);
 cJSON_AddNumberToObject(book,"page_index",99);
 cJSON_AddNumberToObject(book,"total_pages",100);
 cJSON_AddNumberToObject(mark,"page_index",77);
 assert(decode_book_recovery(book,fixture.book_id,restored));
 assert(restored.page_index==-1&&restored.bookmark_pages[1]==-1&&restored.state.bookmark_offsets[1]==98765);
 cJSON_ReplaceItemInObject(mark,"flags",cJSON_CreateNumber(-1));
 assert(!decode_book_recovery(book,fixture.book_id,restored));
 cJSON_Delete(body);free(text);
 assert(!skip_incremental_conflict(429,"cloud_changed"));
 assert(skip_incremental_conflict(409,"cloud_changed")&&report_status==5&&skipped_conflicts==1&&mode==BOOK_SYNC);
 assert(!strcmp(book_cursor,fixture.book_id));
 strcpy(fixture.book_id,"0123456789abcdf0");
 assert(!books_body()&&mode==BOOK_SEND); // The next book still uploads.
 strcpy(fixture.book_id,"0123456789abcdef");remote_version=17;
 reset();assert(reader_cloud_sync_normal());assert(full_preflight&&compare_upload&&!pending_only&&!scan_full);dirty=false;mode=BOOK_SYNC;assert(!books_body()&&mode==BOOK_CHECK&&selected_pending==0&&!selected_finished);
 mode=BOOK_SEND;text=books_body();body=cJSON_Parse(text);assert(cJSON_GetObjectItem(body,"expected_cloud_version")->valueint==17);assert(!cJSON_GetObjectItem(body,"overwrite"));cJSON_Delete(body);free(text);
 reset();assert(reader_cloud_sync(true,true));assert(scan_full&&!pending_only&&!full_preflight&&!compare_upload);dirty=false;mode=BOOK_SYNC;assert(!books_body()&&mode==BOOK_SEND&&selected_pending==0);
 text=books_body();body=cJSON_Parse(text);assert(cJSON_IsTrue(cJSON_GetObjectItem(body,"overwrite")));assert(!cJSON_GetObjectItem(body,"expected_cloud_version"));cJSON_Delete(body);free(text);
 assert(!skip_incremental_conflict(409,"cloud_changed"));
 reset();assert(reader_cloud_download());assert(download_only&&scan_full&&!pending_only&&!full_preflight&&!compare_upload);mode=BOOK_SYNC;assert(!books_body()&&mode==BOOK_CHECK&&selected_pending==0&&!selected_finished);
 reset();assert(reader_cloud_sync(false,true));assert(pending_only&&!full_preflight&&!compare_upload&&!scan_full&&scan_reuse);
 mode=BOOK_SYNC;assert(!books_body()&&mode==BOOK_SEND&&selected_finished);text=books_body();body=cJSON_Parse(text);
 assert(cJSON_GetObjectItem(body,"expected_cloud_version")->valueint==13);assert(!cJSON_GetObjectItem(body,"overwrite"));cJSON_Delete(body);free(text);
 fixture.total_pages=0;
 mode=BOOK_SYNC;
 assert(!books_body()&&mode==BOOK_SEND);
 text=books_body();body=cJSON_Parse(text);
 book=cJSON_GetArrayItem(cJSON_GetObjectItem(body,"books"),0);
 assert(!cJSON_GetObjectItem(book,"progress_percent"));cJSON_Delete(body);free(text);
 free(book_batch);puts("PASS upload policy: guarded incremental and automatic, skip conflict and continue, compare, explicit overwrite and full download");
}
'''
json=Path(os.environ.get('PLATFORMIO_CORE_DIR', Path.home() / '.platformio')) / 'packages/framework-espidf/components/json/cJSON'
with tempfile.TemporaryDirectory() as folder:
 p=Path(folder);(p/'test.cpp').write_text(code,encoding='utf-8')
 subprocess.run(['g++','-std=c++17','-I'+str(root/'src'),'-I'+str(json),str(p/'test.cpp'),str(json/'cJSON.c'),'-o',str(p/'test.exe')],check=True)
 subprocess.run([str(p/'test.exe')],check=True)
