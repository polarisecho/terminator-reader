#pragma once
#include <stdint.h>
#include <stddef.h>
constexpr unsigned READER_ALARM_MAX=8;
constexpr unsigned READER_ALARM_COVER_MAX=8;
struct ReaderAlarmEntry {uint16_t minutes;bool enabled;uint8_t weekdays;uint32_t once_day;uint8_t cover_id;
 constexpr ReaderAlarmEntry(uint16_t m=0,bool e=false,uint8_t days=127,uint32_t once=0,uint8_t cover=0)
     :minutes(m),enabled(e),weekdays(days),once_day(once),cover_id(cover){}
};
struct ReaderAlarmConfig {uint32_t revision;uint16_t minutes;bool enabled,configured;uint8_t count;ReaderAlarmEntry alarms[READER_ALARM_MAX];};
ReaderAlarmConfig reader_alarm_config();
ReaderAlarmConfig reader_alarm_version(bool local);
bool reader_alarm_uses_local();
bool reader_alarm_select_source(bool local);
bool reader_alarm_save_local(uint32_t expected_revision,bool enabled,const ReaderAlarmEntry* entries,size_t count);
bool reader_alarm_save(uint32_t revision,int minutes,bool enabled,const char* token);
bool reader_alarm_save_many(uint32_t revision,bool enabled,const ReaderAlarmEntry* entries,size_t count,const char* token);
bool reader_alarm_local_enabled();
bool reader_alarm_set_local_enabled(bool enabled);
bool reader_alarm_test_enabled();
bool reader_alarm_set_test_enabled(bool enabled);
void reader_alarm_clear();
void reader_alarm_reset();
inline bool reader_alarm_matches(const ReaderAlarmConfig& c,unsigned minutes){
 if(!c.configured||!c.enabled)return false;
 if(!c.count)return c.minutes==minutes;
 for(unsigned i=0;i<c.count&&i<READER_ALARM_MAX;++i)if(c.alarms[i].enabled&&c.alarms[i].minutes==minutes)return true;
 return false;
}
// Weekday bits: Monday=bit 0 ... Sunday=bit 6. once_day is a local civil Unix day.
inline bool reader_alarm_day_matches(const ReaderAlarmEntry& e,uint64_t day){return e.once_day?day==e.once_day:(e.weekdays&(1U<<((day+3)%7)))!=0;}
inline int reader_alarm_matching_cover(const ReaderAlarmConfig& c,uint64_t now){
 if(!c.configured||!c.enabled||!now)return -1;
 if(!c.count)return c.minutes==(now/60)%1440 ? 0 : -1;
 for(unsigned i=0;i<c.count&&i<READER_ALARM_MAX;++i){const auto& e=c.alarms[i];if(e.enabled&&e.minutes==(now/60)%1440&&reader_alarm_day_matches(e,now/86400))return e.cover_id;}
 return -1;
}
inline bool reader_alarm_matches_at(const ReaderAlarmConfig& c,uint64_t now){
 return reader_alarm_matching_cover(c,now)>=0;
}
inline unsigned reader_alarm_day_of_month(uint64_t day){
 const int64_t z=(int64_t)day+719468,era=(z>=0?z:z-146096)/146097;
 const unsigned doe=(unsigned)(z-era*146097),yoe=(doe-doe/1460+doe/36524-doe/146096)/365;
 const unsigned doy=doe-(365*yoe+yoe/4-yoe/100),mp=(5*doy+2)/153;
 return doy-(153*mp+2)/5+1;
}
inline uint64_t reader_alarm_next(const ReaderAlarmConfig& c,uint64_t now){
 uint64_t next=0;if(!c.configured||!c.enabled)return 0;
 for(unsigned i=0;i<(c.count?c.count:1)&&i<READER_ALARM_MAX;++i){
  const ReaderAlarmEntry e=c.count?c.alarms[i]:ReaderAlarmEntry{c.minutes,true};if(!e.enabled||e.minutes>=1440)continue;
  for(unsigned offset=0;offset<=7;++offset){const uint64_t day=e.once_day?e.once_day:now/86400+offset;
   const uint64_t candidate=day*86400+e.minutes*60;
   if(candidate>now&&reader_alarm_day_matches(e,day)){if(!next||candidate<next)next=candidate;break;}
   if(e.once_day)break;
  }
 }return next;
}

inline uint64_t reader_alarm_next_trigger(const ReaderAlarmConfig& config, uint64_t now, bool test) {
    const uint64_t scheduled = reader_alarm_next(config, now);
    if (!test || !now) return scheduled;
    const uint64_t next_five_minutes = (now / 300 + 1) * 300;
    return !scheduled || next_five_minutes < scheduled ? next_five_minutes : scheduled;
}

inline bool reader_alarm_trigger_matches(const ReaderAlarmConfig& config, uint64_t now, bool test) {
    return reader_alarm_matches_at(config, now) || (test && now && (now / 60) % 5 == 0);
}
