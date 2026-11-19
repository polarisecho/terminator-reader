#pragma once
#include <stdio.h>
#include <string.h>
inline void cover_clock_text(const char* time,bool chinese,char* out,size_t size){
 if(!chinese){snprintf(out,size,"%s",time);return;}
 const char* digits[]={"零","一","二","三","四","五","六","七","八","九"};
 out[0]=0;
 for(const char* p=time;*p;++p){char single[2]={*p,0};const char* value=*p>='0'&&*p<='9'?digits[*p-'0']:single;
  if(strlen(out)+strlen(value)>=size)break;strcat(out,value);
 }
}
