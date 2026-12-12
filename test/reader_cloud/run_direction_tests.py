from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'src/reader_cloud.cpp').read_text(encoding='utf-8')
def function(name):
 start=s.index(name+'(');start=s.rfind('\n',0,start)+1
 pos=s.index('{',start);depth=1;end=pos+1
 while depth:
  depth+=(s[end]=='{')-(s[end]=='}');end+=1
 return s[start:end]
code=r'''#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include "reader_cloud.h"
#include "reader_cover_log.h"
bool conflict_pending=false,busy=false,opened=false,automatic_pending=false,take_cloud=false,force_upload=false,download_only=false,enabled=true,sync_succeeded=false;
bool offline=false,ready=true,workbench_pending=false;
bool cloud_configured=true;
bool reader_cloud_configured(){return cloud_configured;}
ReaderCoverLog cover_log;
struct { bool stored=false, fail=false; size_t putBool(const char*,bool value){if(fail)return 0;stored=value;return 1;} } prefs;
bool manual_sync=false,incremental_mode=false;int all_sync_stage=0,paused_stage=0,begin_count=0,done_count=0;
uint32_t allowed_version=0,remote_version=7,due=0;char book_cursor[17]="oldcursor";
size_t status_cursor=1;
struct Book{char book_id[17];};Book book;Book* book_batch=&book;
enum Mode{IDLE,BOOK_CHECK,BOOK_SYNC,SYNC,BOOK_STATUS};Mode mode=IDLE;
void* ps_malloc(size_t n){return malloc(n);}uint32_t millis(){return 10;}
bool reader_cloud_busy(){return busy;}bool reader_document_is_open(){return opened;}bool app_settings_sync_enabled(){return enabled;}
void say(const char*){}void finish(const char*){mode=IDLE;all_sync_stage=0;}bool begin(Mode next){mode=next;++begin_count;return true;}
void step_done(const char*){++done_count;}
'''+s[s.index('struct CheckedBook'):s.index('void step_done(const char* text);')]+'\n'.join(
    function(name) for name in ('offline_blocks_request','reader_cloud_set_offline','reader_cloud_queue_reading_sync',
                               'reader_cloud_resolve_conflict','complete_book_scan'))+r'''
int main(){
 reader_cloud_queue_reading_sync(false);assert(!automatic_pending);
 cloud_configured=false;reader_cloud_queue_reading_sync(true);assert(!automatic_pending);
 cloud_configured=true;
 enabled=false;reader_cloud_queue_reading_sync(true);assert(!automatic_pending);
 enabled=true;reader_cloud_queue_reading_sync(true);assert(automatic_pending);
 busy=true;reader_cloud_queue_reading_sync(true);assert(automatic_pending);busy=false;
 busy=true;assert(!reader_cloud_set_offline(true)&&!offline);busy=false;
 prefs.fail=true;assert(!reader_cloud_set_offline(true)&&!offline);prefs.fail=false;
 conflict_pending=true;
 assert(reader_cloud_set_offline(true)&&offline&&prefs.stored&&!automatic_pending&&!conflict_pending);
 reader_cloud_queue_reading_sync(true);assert(!automatic_pending);
 assert(reader_cloud_set_offline(false)&&!offline&&!prefs.stored);
 conflict_pending=true;opened=true;reader_cloud_resolve_conflict(2);assert(conflict_pending&&begin_count==0);opened=false;
 manual_sync=true;incremental_mode=false;paused_stage=1;reader_cloud_resolve_conflict(2);
 assert(!conflict_pending&&take_cloud&&!force_upload&&allowed_version==7&&all_sync_stage==1&&begin_count==1);
 assert(manual_sync&&!incremental_mode&&!strcmp(book_cursor,"oldcursor"));
 conflict_pending=true;reader_cloud_resolve_conflict(1);assert(force_upload&&!take_cloud&&begin_count==2);
 conflict_pending=true;reader_cloud_resolve_conflict(0);assert(!conflict_pending&&!automatic_pending&&begin_count==2);
 for(int i=0;i<100;++i){char id[17];snprintf(id,sizeof(id),"%016x",i);assert(remember_full_version(id,i+1));}
 full_preflight=true;changed_count=75;complete_book_scan();assert(conflict_pending&&batch_conflict&&checked_count==100&&!book_cursor[0]);
 reader_cloud_resolve_conflict(1);assert(!conflict_pending&&!batch_conflict&&full_approved&&mode==SYNC&&!download_only);
 for(int i=0;i<100;++i){char id[17];snprintf(id,sizeof(id),"%016x",i);assert(full_version_approved(id,i+1));assert(!full_version_approved(id,i+2));}
 strcpy(book.book_id,checked_books[0].id);auto& r=checked_books[0].result;r.local_seconds=900;r.cloud_seconds=100;
 finish_book_report(1);assert(r.status==1&&r.cloud_seconds==900);
 strcpy(book.book_id,checked_books[1].id);auto& d=checked_books[1].result;d.local_seconds=900;d.cloud_seconds=100;finish_book_report(2);assert(d.status==2&&d.local_seconds==900);
 assert(checked_books[2].result.status==0);
 complete_book_scan();assert(mode==BOOK_STATUS&&!status_cursor&&!sync_succeeded&&!done_count);
 full_preflight=true;changed_count=1;complete_book_scan();reader_cloud_resolve_conflict(2);assert(mode==BOOK_SYNC&&download_only&&full_approved);
 complete_book_scan();assert(sync_succeeded&&done_count==1);
 free(checked_books);
 puts("directions: one batch confirmation for 100 books, approved versions bound to each book, upload/download reports and concurrent-change rejection passed");
}
'''
with tempfile.TemporaryDirectory() as folder:
 path=Path(folder);(path/'test.cpp').write_text(code,encoding='utf-8')
 subprocess.run(['g++','-std=c++17','-I'+str(root/'src'),str(path/'test.cpp'),'-o',str(path/'test.exe')],check=True)
 subprocess.run([str(path/'test.exe')],check=True)
