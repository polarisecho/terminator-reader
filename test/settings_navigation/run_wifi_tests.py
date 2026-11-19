from pathlib import Path
import importlib.util
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("extract", ROOT / "tool/ui_simulator/run.py")
extract = importlib.util.module_from_spec(spec)
spec.loader.exec_module(extract)
network = (ROOT / "src/local_network.cpp").read_text(encoding="utf-8")
state = extract.between(network, "bool g_wifi_prefs_ready", "enum UploadKind")
names = """
station_connected hotspot_channel select_hotspot_channel start_wifi_portal_radio saved_wifi submit_wifi_credentials
send_wifi_connection_status poll_wifi_connection finish_portal_start start_portal start_saved_station
stop_portal stop_radio open_portal open_station close_ui acquire_cloud_wifi
release_cloud_wifi status poll
""".split()
code = r'''
#include <cassert>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#include "local_network.h"

namespace local_network {
struct String : std::string {
    using std::string::string;
    using std::string::operator=;
    String(unsigned number) : std::string(std::to_string(number)) {}
    String(const std::string& text) : std::string(text) {}
    void trim() {
        const auto start = find_first_not_of(" \t");
        *this = start == npos ? "" : substr(start, find_last_not_of(" \t") - start + 1);
    }
};
struct IPAddress {
    bool valid;
    IPAddress(int a,int,int,int) : valid(a!=0) {}
    bool operator!=(const IPAddress& other) const {return valid!=other.valid;}
    String toString() const {return valid?"192.168.1.2":"0.0.0.0";}
};
constexpr int WIFI_AP_STA=3, WIFI_AP=2, WIFI_STA=1, WL_CONNECTED=1;
constexpr int ESP_OK=0;
using esp_err_t=int;
int stopped=0, restarted=0;
esp_err_t esp_wifi_stop(){++stopped;return ESP_OK;}
esp_err_t esp_wifi_start(){++restarted;return ESP_OK;}
uint32_t tick=0;
uint32_t millis(){return tick;}
void power_note_activity(){}
bool sysmode_rtc_needs_sync(){return false;}
struct {template<class... T> void printf(T...) {}} Serial;
struct {
    bool mode_ok=true,ap_ok=true,connected=false;
    int last_mode=0,begins=0,ap_channel=0,scans=0;
    bool scan_fails=false;
    std::vector<std::pair<int,int>> scan_results;
    String ssid,password;
    bool mode(int m){last_mode=m;return mode_ok;}
    bool softAP(const char* s,const char*,int channel){
        assert(!strcmp(s,"Terminator-V2"));
        assert(last_mode==WIFI_AP || last_mode==WIFI_AP_STA);
        ap_channel=channel;
        return ap_ok;
    }
    int scanNetworks(bool async,bool hidden,bool passive,unsigned){
        assert(last_mode==WIFI_STA && !connected && !async && hidden && !passive);
        ++scans;
        return scan_fails ? -2 : int(scan_results.size());
    }
    int channel(int i){return scan_results.at(i).first;}
    int RSSI(int i){return scan_results.at(i).second;}
    void scanDelete(){scan_results.clear();}
    void begin(const char* name,const char* pass){++begins;ssid=name;password=pass;connected=false;}
    void disconnect(bool,bool){connected=false;}
    void softAPdisconnect(bool){}
    int status(){return connected?WL_CONNECTED:0;}
    String SSID(){return ssid;}
    IPAddress localIP(){return {connected?192:0,0,0,0};}
    IPAddress softAPIP(){return {192,168,4,1};}
    int getMode(){return last_mode;}
    int softAPgetStationNum(){return 1;}
} WiFi;
using wifi_second_chan_t=int;
esp_err_t esp_wifi_get_channel(uint8_t* channel,wifi_second_chan_t*){
    *channel=WiFi.ap_channel;
    return ESP_OK;
}
struct {
    std::map<std::string,String> args;
    String location,body;
    int response=0,polls=0;
    bool running=false;
    void begin(){running=true;}
    void stop(){running=false;}
    void handleClient(){assert(running);++polls;}
    String arg(const char* key){return args[key];}
    void sendHeader(const char* key,const String& value){if(!strcmp(key,"Location"))location=value;}
    void send(int code,const char*,const String& text){response=code;body=text;}
} g_server;
struct {
    std::map<std::string,String> saved;
    std::map<std::string,std::vector<unsigned char>> blobs;
    bool writes_ok=true;
    String getString(const char* key,const char*){return saved[key];}
    size_t getBytesLength(const char* key){return blobs[key].size();}
    size_t getBytes(const char* key,void* value,size_t count){
        if(blobs[key].size()!=count)return 0;
        memcpy(value,blobs[key].data(),count);return count;
    }
    size_t putBytes(const char* key,const void* value,size_t count){
        if(!writes_ok)return 0;
        const auto* bytes=static_cast<const unsigned char*>(value);
        blobs[key].assign(bytes,bytes+count);return count;
    }
} g_wifi_prefs;
struct { void clear(){} void expire(uint32_t){} } g_screenshot_browser;
TransferStage g_transfer_stage=TransferStage::Waiting;
struct {void clear(){}} g_upload_receipts[1];
bool g_multipart_busy=false;
void reset_upload_state(){}
void expire_chunk_upload(){}
void register_routes(){}
String g_cancelled_upload_id;
bool g_upload_cancelled=false;
uint32_t g_upload_poll_ms=0;
''' + state + "\n" + "\n".join(extract.function(network, name) for name in names) + r'''
} // namespace local_network
''' + r'''

int main(){
    using namespace local_network;
    assert(!status().portal_ready);
    g_wifi_prefs_ready=true;
    acquire_cloud_wifi();
    open_portal(true);
    assert(status().portal_pending && !g_server.running && WiFi.last_mode==WIFI_STA);
    release_cloud_wifi();
    assert(poll() && g_server.running && WiFi.last_mode==WIFI_AP);
    assert(status().hotspot_channel == 6);

    g_server.args={{"ssid","  "}};
    submit_wifi_credentials();
    assert(g_server.response==400 && WiFi.begins==0);
    g_server.args={{"ssid"," Router "},{"password","testpass"}};
    submit_wifi_credentials();
    assert(g_server.response==303 && WiFi.begins==0);
    assert(g_server.location=="/wifi/status?id=1");
    g_server.args["id"]="1";
    send_wifi_connection_status();
    assert(g_server.response==202 && g_server.body.find("http-equiv=refresh")!=String::npos);
    acquire_cloud_wifi();
    poll();
    assert(WiFi.begins==0 && g_server.polls>=2);
    release_cloud_wifi();
    tick=UINT32_MAX-2000;
    poll();
    assert(WiFi.begins==1 && WiFi.last_mode==WIFI_AP_STA && !saved_wifi().ssid[0]);
    tick+=kWifiConnectTimeoutMs-1;
    poll();
    assert(status().attempt==ConnectionAttempt::Connecting);
    ++tick;
    assert(poll() && status().attempt==ConnectionAttempt::TimedOut);
    assert(!saved_wifi().ssid[0]);
    send_wifi_connection_status();
    assert(g_server.response==408);

    g_server.args["ssid"]="Other";
    submit_wifi_credentials();
    send_wifi_connection_status();
    assert(g_server.response==404); // A stale result cannot track a newer submission.
    g_server.args["id"]="2";
    poll();
    WiFi.connected=true;
    WiFi.ssid="Router"; // Previous SSID cannot complete the current request.
    poll();
    assert(status().attempt==ConnectionAttempt::Connecting);
    WiFi.ssid="Other";
    assert(poll() && status().attempt==ConnectionAttempt::Connected);
    assert(!strcmp(saved_wifi().ssid,"Other") && !strcmp(saved_wifi().password,"testpass"));
    assert(status().has_saved_wifi && status().hotspot_channel==6);
    send_wifi_connection_status();
    assert(g_server.response==200);

    g_wifi_prefs.writes_ok=false;
    g_server.args["ssid"]="Third";
    submit_wifi_credentials();
    poll();
    WiFi.connected=true;
    assert(poll() && status().attempt==ConnectionAttempt::SaveFailed);
    assert(!strcmp(saved_wifi().ssid,"Other") && !strcmp(saved_wifi().password,"testpass"));
    g_wifi_prefs.writes_ok=true;

    acquire_cloud_wifi();
    submit_wifi_credentials();
    const int before_close=WiFi.begins;
    close_ui();
    poll();
    assert(!g_server.running && status().radio_enabled && stopped==0);
    assert(status().attempt==ConnectionAttempt::Idle && WiFi.begins==before_close);
    release_cloud_wifi();
    assert(!status().radio_enabled && stopped==1);

    WiFi.scans=0;
    WiFi.ap_ok=false;
    open_portal(true);
    assert(!g_server.running && status().start_error);
    close_ui();
    WiFi.scans=0;
    WiFi.ap_ok=true;
    WiFi.mode_ok=false;
    open_portal();
    assert(status().start_error && !g_server.running);
    close_ui();
    WiFi.mode_ok=true;
    open_portal();
    assert(!g_server.running && status().transfer_starting && WiFi.scans==0);
    WiFi.connected=true;
    assert(poll() && g_server.running && status().connected && WiFi.last_mode==WIFI_STA);
    assert(status().hotspot_channel==0 && WiFi.scans==0);
    WiFi.connected=false;
    WiFi.scan_results={{1,-45},{4,-55},{11,-92}};
    assert(poll() && g_server.running && WiFi.last_mode==WIFI_AP);
    assert(status().hotspot_channel==11 && WiFi.scans==1 && WiFi.scan_results.empty());
    close_ui();

    open_portal();
    assert(status().transfer_starting && !g_server.running);
    tick+=kTransferStationWaitMs-1;
    poll();
    assert(!g_server.running && WiFi.scans==1);
    ++tick;
    WiFi.scan_fails=true;
    assert(poll() && status().hotspot_channel==6 && WiFi.scans==2);
    close_ui();

    WiFi.scan_fails=false;
    WiFi.scan_results={{6,-40},{11,-45},{1,-90}};
    const int before_hotspot=WiFi.begins;
    open_portal(true);
    assert(g_server.running && status().hotspot_channel==1 && WiFi.scans==3);
    assert(WiFi.begins==before_hotspot);
    close_ui();

    g_wifi_prefs.blobs.clear();
    g_wifi_prefs.saved.clear();
    open_portal();
    assert(status().portal_ready && !status().has_saved_wifi && !status().transfer_starting);
    assert(status().hotspot_channel==6 && WiFi.scans==4);
    close_ui();
    puts("Wi-Fi portal: connection, timeout, independent hotspot, channel selection and cloud lease passed");
}
'''
with tempfile.TemporaryDirectory() as folder:
    source = Path(folder) / "test.cpp"
    executable = source.with_suffix(".exe")
    source.write_text(code, encoding="utf-8")
    subprocess.run(["g++", "-std=c++17", "-Wall", "-I" + str(ROOT / "src"),
                    str(source), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True, timeout=10)

