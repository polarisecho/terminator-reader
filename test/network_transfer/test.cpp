#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <utime.h>
#include "detail/RawBodyReader.h"
#include "local_network.h"
using std::min;
class String : public std::string {
public:
    using std::string::string;
    using std::string::operator=;
    String(const std::string& s):std::string(s){}
    String(unsigned v):std::string(std::to_string(v)){}
    size_t length()const{return size();}
};
static uint32_t tick;
uint32_t millis(){return tick;}
void power_note_activity(){}
uint64_t sysmode_rtc_timestamp(){return 0;}
struct {template<class... A>void printf(const char*,A...){} } Serial;
using local_network::TransferStage;
enum {RAW_START,RAW_WRITE,RAW_END,RAW_ABORTED};
enum {UPLOAD_FILE_START,UPLOAD_FILE_WRITE,UPLOAD_FILE_END,UPLOAD_FILE_ABORTED};
struct HTTPRaw {int status=0;size_t currentSize=0;uint8_t buf[1436];};
struct HTTPUpload {int status=0;String filename;size_t currentSize=0;uint8_t buf[1436];};
struct Server {
    std::map<std::string,String> headers,args;
    HTTPRaw r;HTTPUpload u;int length=0,status=0;String response;
    HTTPRaw& raw(){return r;} HTTPUpload& upload(){return u;}
    String header(const char* n){return headers[n];}
    bool hasHeader(const char* n){return headers.count(n);}
    bool hasArg(const char* n){return args.count(n);}
    String arg(const char* n){return args[n];}
    int clientContentLength(){return length;}
    void sendHeader(const char*,const char*){}
    void send(int code,const char*,const String& body){status=code;response=body;}
} g_server;
static bool fail_write,fail_flush,fail_seek,fail_close,fail_rename;
size_t test_write(const void* p,size_t s,size_t n,FILE* f){return fail_write?0:std::fwrite(p,s,n,f);}
int test_flush(FILE* f){return fail_flush?EOF:std::fflush(f);}
int test_seek(FILE* f,long n,int w){return fail_seek?-1:std::fseek(f,n,w);}
int test_close(FILE* f){int r=std::fclose(f);return fail_close?EOF:r;}
int test_rename(const char* a,const char* b){return fail_rename?-1:std::rename(a,b);}
bool prepare_upload_folders(){return true;}
bool prepare_image_upload_folder(const String&,char* out,size_t n){snprintf(out,n,".");return true;}
bool safe_upload_name(const String& in,char* out,size_t n){if(in.empty()||in.size()>=n)return false;snprintf(out,n,"%s",in.c_str());return true;}
bool upload_extension_allowed(const char*,int){return true;}
static unsigned paths;
bool choose_upload_path(const char*,const char* name,char* out,size_t n){snprintf(out,n,"%u-%s",++paths,name);return true;}
#define fwrite test_write
#define fflush test_flush
#define fseek test_seek
#define fclose test_close
#define rename test_rename
#include "handlers.inc"
#undef fwrite
#undef fflush
#undef fseek
#undef fclose
#undef rename

void reset(){
    fail_write=fail_flush=fail_seek=fail_close=fail_rename=false;
    reset_upload_state();for(auto& r:g_upload_receipts)r.clear();g_multipart_busy=false;
    tick=0;g_server.headers.clear();g_server.args.clear();
}
void begin(const char* id,size_t offset,size_t total,size_t length,const char* name="book.epub"){
    g_server.headers={{"X-Upload-Id",id},{"X-Upload-Kind","book"},{"X-Upload-Name",name},
        {"X-Upload-Folder",""},{"X-Upload-Offset",std::to_string(offset)},{"X-Upload-Total",std::to_string(total)}};
    g_server.length=length;g_server.r.status=RAW_START;handle_raw_upload_chunk();
}
void write(const std::string& bytes){
    for(size_t i=0;i<bytes.size();i+=1436){
        auto& r=g_server.r;r.currentSize=min(size_t(1436),bytes.size()-i);
        memcpy(r.buf,bytes.data()+i,r.currentSize);r.status=RAW_WRITE;handle_raw_upload_chunk();
    }
}
void end(){g_server.r.status=RAW_END;handle_raw_upload_chunk();send_chunk_upload_result();}
void abort_body(){g_server.r.status=RAW_ABORTED;handle_raw_upload_chunk();}
std::string contents(const std::string& path){std::ifstream f(path,std::ios::binary);return {std::istreambuf_iterator<char>(f),{}};}
void session_checks(){
    reset();uint64_t n=0;
    assert(parse_u64_text("18446744073709551615",&n)&&n==UINT64_MAX);
    for(const char* bad:{"","-1","+1"," 1","1x","18446744073709551616"})assert(!parse_u64_text(bad,&n));
    begin("a",0,12,4);write("abcd");end();assert(g_server.status==200&&g_chunk_committed==4);
    const std::string temp=g_upload_temp,final=g_upload_final;
    begin("b",0,6,6);write("wrong!");end();assert(g_server.status==409&&g_chunk_upload_id=="a"&&contents(temp)=="abcd");
    // Legacy multipart uploads cannot delete a paused raw session either.
    g_server.u.status=UPLOAD_FILE_START;handle_upload_stream(UPLOAD_BOOK);
    g_server.u.status=UPLOAD_FILE_ABORTED;handle_upload_stream(UPLOAD_BOOK);
    send_upload_result();assert(g_server.status==409&&g_chunk_upload_id=="a");
    begin("a",0,12,4);write("abcd");end();assert(g_chunk_committed==4&&contents(temp)=="abcd");
    begin("a",2,12,4);end();assert(g_server.status==409&&g_chunk_committed==4);
    begin("a",4,12,4,"different.epub");end();assert(g_server.status==409);
    begin("a",4,12,4);write("ef");abort_body();assert(g_chunk_committed==4&&g_upload_bytes==4&&g_transfer_stage==TransferStage::Interrupted);
    g_server.args["id"]="a";send_chunk_upload_status();assert(g_server.status==200&&g_server.response.find("\"offset\":4")!=std::string::npos);
    // The replay replaces even a partial chunk whose old suffix is longer.
    begin("a",4,12,2);write("ef");end();assert(g_chunk_committed==6);
    begin("a",6,12,6);write("ghijkl");end();assert(contents(final)=="abcdefghijkl"&&g_transfer_stage==TransferStage::Saved&&g_chunk_reply_complete);
    unsigned saved_paths=paths;
    begin("a",6,12,6);write("ghijkl");end();assert(paths==saved_paths&&g_chunk_reply_complete);
    begin("b",0,6,6);write("123");abort_body();
    g_server.args["id"]="a";send_chunk_upload_status();assert(g_server.status==200&&g_server.response.find("\"complete\":true")!=std::string::npos);
    // An aborted, rejected request may not cancel the active writer.
    begin("c",0,6,6);abort_body();assert(g_chunk_upload_id=="b"&&g_upload_active);
    tick+=kUploadIdleMs;expire_chunk_upload();assert(!g_upload_active&&!find_upload_receipt("a"));
    assert(contents(final)=="abcdefghijkl");
    begin("cancel",0,6,6);write("123");
    const std::string abandoned=g_upload_temp;
    g_upload_cancelled=true;abort_body();g_upload_cancelled=false;
    assert(!g_upload_active&&!std::filesystem::exists(abandoned));
    g_server.args["id"]="cancel";send_chunk_upload_status();
    assert(g_server.status==409&&g_server.response.find("cancelled")!=std::string::npos);
    begin("cancel",0,6,6);end();assert(g_server.status==409&&!g_upload_active);
    // Completion records are not evicted by later completed uploads.
    reset();
    for(int i=0;i<8;++i){const auto id="saved"+std::to_string(i);begin(id.c_str(),0,1,1);write("x");end();assert(g_server.status==200);}
    assert(find_upload_receipt("saved0"));
    begin("ninth",0,1,1);end();assert(g_server.status==409);
    g_server.args["id"]="saved0";acknowledge_chunk_upload();assert(!find_upload_receipt("saved0"));
    begin("ninth",0,2,1);write("y");end();assert(g_server.status==200);
    // A late ACK for a prior file cannot close the new writer.
    g_server.args["id"]="saved1";acknowledge_chunk_upload();assert(g_upload_active&&g_chunk_upload_id=="ninth");
    begin("ninth",1,2,1);write("z");end();assert(g_server.status==200);
    g_server.args["id"]="ninth";acknowledge_chunk_upload();assert(g_chunk_upload_id.empty()&&!g_upload_file);
    reset();
    begin("gone",2,6,4);end();assert(g_server.status==410);
    begin("bad",0,4,5);end();assert(g_server.status==400&&!g_upload_file);
    begin("big",0,0x80000000ULL,2);end();assert(g_server.status==400);
    // Storage faults never produce a successful commit.
    for(int fault=0;fault<5;++fault){
        reset();begin("fault",0,4,4);std::string target=g_upload_final;
        if(fault==0)fail_write=true;
        if(fault==1)fail_flush=true;
        if(fault==2)fail_close=true;
        if(fault==3)fail_rename=true;
        write("data");if(fault==4){fail_seek=true;abort_body();}else end();
        assert(!g_upload_active&&!std::filesystem::exists(target));
    }
    reset();tick=UINT32_MAX-1000;begin("wrap",0,4,4);write("x");abort_body();
    tick+=kUploadIdleMs-1;expire_chunk_upload();assert(g_upload_active);
    ++tick;expire_chunk_upload();assert(!g_upload_active);
}
struct Client {
    std::vector<uint8_t> input;size_t pos=0,calls=0,maxRead=1436;
    bool online=true;uint32_t readyAt=0;size_t stallAfter=SIZE_MAX;
    int available(){return tick>=readyAt&&pos<stallAfter?int(input.size()-pos):0;}
    bool connected(){return online;}
    int read(uint8_t* p,size_t n){++calls;n=min(n,maxRead);memcpy(p,input.data()+pos,n);pos+=n;return int(n);}
};
void raw_checks(){
    for(size_t size:{size_t(1),size_t(100),size_t(1436),size_t(1437),size_t(735232),size_t(735333)}){
        Client c;c.input.resize(size+17,0x5a);tick=0;uint8_t buf[1436];std::vector<uint8_t> output;
        assert(readRawBody(c,size,buf,sizeof(buf),5000,[&](size_t n){output.insert(output.end(),buf,buf+n);},millis,[]{++tick;}));
        assert(output.size()==size&&c.pos==size&&tick==0&&c.calls==(size+1435)/1436);
    }
    Client c;c.input.resize(200);c.maxRead=3;c.readyAt=20;tick=0;uint8_t buf[1436];size_t got=0;
    assert(readRawBody(c,200,buf,sizeof(buf),5000,[&](size_t n){got+=n;},millis,[]{++tick;}));assert(got==200&&tick==20);
    c=Client{};c.input.resize(100);tick=0;got=0;
    assert(!readRawBody(c,200,buf,sizeof(buf),5000,[&](size_t n){got+=n;},millis,[]{++tick;}));assert(got==100&&tick==5000);
    c=Client{};tick=UINT32_MAX-100;
    assert(!readRawBody(c,1,buf,sizeof(buf),5000,[](size_t){},millis,[]{++tick;}));
    assert(tick==uint32_t(UINT32_MAX-100+5000U));
    c=Client{};c.input.resize(3);c.maxRead=1;c.readyAt=2000;tick=0;
    assert(readRawBody(c,3,buf,sizeof(buf),5000,[&](size_t){c.readyAt=tick+2000;},millis,[]{++tick;}));
    assert(tick==6000); // inactivity timeout, not a total duration limit
    c=Client{};c.online=false;tick=0;
    assert(!readRawBody(c,1,buf,sizeof(buf),5000,[](size_t){},millis,[]{++tick;}));assert(tick==0);
    c=Client{};c.input.resize(4);c.readyAt=4000;tick=0;
    assert(!readRawBody(c,4,buf,sizeof(buf),5000,[](size_t){},millis,[]{++tick;},[]{return tick<20;}));
    assert(c.pos==0&&tick==20);
}
int main(){raw_checks();session_checks();reset();puts("PASS: bulk reads, short tails, request boundaries, disconnects, session ownership, replay, resume, receipts, expiry and storage faults");}
