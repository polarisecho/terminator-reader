#include "reader_alarm.h"
#include <Preferences.h>
#include <string.h>
namespace {
ReaderAlarmConfig config={};bool loaded=false,local_enabled=true;char bound_token[65]={};
ReaderAlarmConfig local_config={};
bool use_local=false;
bool test_enabled = false;
struct Stored {ReaderAlarmConfig config;char token[65];};
struct V3Entry {uint16_t minutes;bool enabled;uint8_t weekdays;uint32_t once_day;};
struct V3Config {uint32_t revision;uint16_t minutes;bool enabled,configured;uint8_t count;V3Entry alarms[READER_ALARM_MAX];};
struct V3Stored {V3Config config;char token[65];};
struct V2Entry {uint16_t minutes;bool enabled;};
struct V2Config {uint32_t revision;uint16_t minutes;bool enabled,configured;uint8_t count;V2Entry alarms[READER_ALARM_MAX];};
struct V2Stored {V2Config config;char token[65];};
struct LegacyConfig {uint32_t revision;uint16_t minutes;bool enabled,configured;};
struct LegacyStored {LegacyConfig config;char token[65];};
bool valid_entries(const ReaderAlarmEntry* entries,size_t count){
 if(count>READER_ALARM_MAX)return false;
 for(size_t i=0;i<count;++i){
  const auto& entry=entries[i];
  if(entry.minutes>=1440||entry.weekdays>127||entry.once_day>84005||(!entry.weekdays&&!entry.once_day)||entry.cover_id>READER_ALARM_COVER_MAX)return false;
 }
 return true;
}
ReaderAlarmConfig upgrade(const V3Config& old) {
 ReaderAlarmConfig result={old.revision,old.minutes,old.enabled,old.configured,old.count,{}};
 for(unsigned i=0;i<old.count&&i<READER_ALARM_MAX;++i){
  const auto& a=old.alarms[i];result.alarms[i]={a.minutes,a.enabled,a.weekdays,a.once_day};
 }
 return result;
}
void load(){
 if(loaded)return;loaded=true;Preferences p,auth;char token[65]={};
 if(auth.begin("reader_cloud",true)){auth.getString("token",token,sizeof(token));auth.end();}
 if(!p.begin("reader_alarm",true))return;
 local_enabled=p.getBool("local_on",true);Stored stored={};
 use_local=p.getBool("use_local",false);
 test_enabled = p.getBool("test_five", false);
 if(p.getBytesLength("local_v2")==sizeof(local_config))p.getBytes("local_v2",&local_config,sizeof(local_config));
 else if(p.getBytesLength("local_v1")==sizeof(V3Config)){
  V3Config old={};p.getBytes("local_v1",&old,sizeof(old));local_config=upgrade(old);
 }
 if(!local_config.revision||!valid_entries(local_config.alarms,local_config.count))local_config={};
 if(p.getBytesLength("config4")==sizeof(stored))p.getBytes("config4",&stored,sizeof(stored));
 else if(p.getBytesLength("config3")==sizeof(V3Stored)){
  V3Stored old={};p.getBytes("config3",&old,sizeof(old));stored.config=upgrade(old.config);memcpy(stored.token,old.token,65);
 }
 else if(p.getBytesLength("config2")==sizeof(V2Stored)){V2Stored old={};p.getBytes("config2",&old,sizeof(old));stored.config={old.config.revision,old.config.minutes,old.config.enabled,old.config.configured,old.config.count,{}};for(unsigned i=0;i<old.config.count&&i<READER_ALARM_MAX;++i)stored.config.alarms[i]={old.config.alarms[i].minutes,old.config.alarms[i].enabled};memcpy(stored.token,old.token,65);}
 else if(p.getBytesLength("config")==sizeof(LegacyStored)){LegacyStored old={};p.getBytes("config",&old,sizeof(old));stored.config={old.config.revision,old.config.minutes,old.config.enabled,old.config.configured,1,{{old.config.minutes,true}}};memcpy(stored.token,old.token,65);}
 p.end();stored.token[64]=0;
 const bool valid=stored.config.minutes<1440&&valid_entries(stored.config.alarms,stored.config.count);
 if(valid&&strlen(token)==64&&!strcmp(token,stored.token)){config=stored.config;strcpy(bound_token,token);}
}
}
ReaderAlarmConfig reader_alarm_version(bool local){load();return local?local_config:config;}
bool reader_alarm_uses_local(){load();return use_local;}
ReaderAlarmConfig reader_alarm_config(){
 auto result=reader_alarm_version(reader_alarm_uses_local());
 result.enabled=result.enabled&&local_enabled;
 return result;
}
bool reader_alarm_select_source(bool local){
 load();
 if(local==use_local)return true;
 Preferences p;
 if(!p.begin("reader_alarm",false))return false;
 const bool ok=p.putBool("use_local",local)==1;
 p.end();
 if(ok)use_local=local;
 return ok;
}
bool reader_alarm_save_local(uint32_t expected_revision,bool enabled,const ReaderAlarmEntry* entries,size_t count){
 load();
 if(local_config.revision!=expected_revision||expected_revision==UINT32_MAX||!valid_entries(entries,count))return false;
 ReaderAlarmConfig candidate={expected_revision+1,0,enabled&&count!=0,true,(uint8_t)count,{}};
 if(count)memcpy(candidate.alarms,entries,count*sizeof(*entries));
 Preferences p;
 if(!p.begin("reader_alarm",false))return false;
 const bool ok=p.putBytes("local_v2",&candidate,sizeof(candidate))==sizeof(candidate);
 p.end();
 if(ok)local_config=candidate;
 return ok;
}
bool reader_alarm_local_enabled(){load();return local_enabled;}
bool reader_alarm_set_local_enabled(bool enabled){load();Preferences p;if(!p.begin("reader_alarm",false))return false;bool ok=p.putBool("local_on",enabled)==1;p.end();if(ok)local_enabled=enabled;return ok;}
bool reader_alarm_test_enabled() {
 load();
 return test_enabled;
}
bool reader_alarm_set_test_enabled(bool enabled) {
 load();
 if (test_enabled == enabled) return true;
 Preferences prefs;
 if (!prefs.begin("reader_alarm", false) || prefs.putBool("test_five", enabled) != 1) return false;
 test_enabled = enabled;
 return true;
}
bool reader_alarm_save_many(uint32_t revision,bool enabled,const ReaderAlarmEntry* entries,size_t count,const char* token){
 if(!count||count>READER_ALARM_MAX||!token||strlen(token)!=64)return false;
 if(!valid_entries(entries,count))return false;
 load();if(!strcmp(token,bound_token)&&config.configured&&config.revision==revision)return true;
 Stored stored={};stored.config={revision,entries[0].minutes,enabled,true,(uint8_t)count,{}};
 memcpy(stored.config.alarms,entries,count*sizeof(*entries));strcpy(stored.token,token);
 Preferences p;if(!p.begin("reader_alarm",false))return false;
 bool ok=p.putBytes("config4",&stored,sizeof(stored))==sizeof(stored);p.end();
 if(ok){config=stored.config;strcpy(bound_token,token);}return ok;
}
bool reader_alarm_save(uint32_t revision,int minutes,bool enabled,const char* token){
 if(minutes<0||minutes>=1440)return false;ReaderAlarmEntry entry={(uint16_t)minutes,true};return reader_alarm_save_many(revision,enabled,&entry,1,token);
}
void reader_alarm_clear(){
 load();
 Preferences p;
 if(p.begin("reader_alarm",false)){
  p.remove("config");
  p.remove("config2");
  p.remove("config3");
  p.remove("config4");
  p.end();
 }
 config={};
 bound_token[0]=0;
}
void reader_alarm_reset(){
 Preferences p;
 if(p.begin("reader_alarm",false)){
  p.clear();
  p.end();
 }
 config={};
 local_config={};
 bound_token[0]=0;
 loaded=true;
 local_enabled=true;
 use_local=false;
 test_enabled = false;
}
