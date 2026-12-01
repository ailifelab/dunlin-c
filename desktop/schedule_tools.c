#define _POSIX_C_SOURCE 200809L
#include "schedules.h"
#include "agents.h"
#include "dunlin/schedule_posix_zone.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
static const char *const tools[]={"schedule_create","schedule_list","schedule_update","schedule_delete"};
static const char *const operations[]={"schedule.create","schedule.list","schedule.update","schedule.delete"};
static const char *const selectors[]={"after_seconds","at","every_seconds","daily","weekly","cron"};
static const char *const timing_kinds[]={"after","at","every","daily","weekly","cron"};

#define STRING_FIELD "{\"type\":\"string\"}"
#define ZONE_FIELD "\"time_zone\":" STRING_FIELD
#define TIME_FIELD "\"time\":" STRING_FIELD
#define TIMING_FIELDS \
    "\"at\":{\"oneOf\":[" STRING_FIELD ",{\"type\":\"object\",\"properties\":{\"date\":" STRING_FIELD "," TIME_FIELD "," ZONE_FIELD "}," \
    "\"required\":[\"date\",\"time\",\"time_zone\"],\"additionalProperties\":false}]}," \
    "\"every_seconds\":{\"type\":\"integer\",\"minimum\":60}," \
    "\"daily\":{\"type\":\"object\",\"properties\":{" TIME_FIELD "," ZONE_FIELD "}," \
    "\"required\":[\"time\",\"time_zone\"],\"additionalProperties\":false}," \
    "\"weekly\":{\"type\":\"object\",\"properties\":{" TIME_FIELD "," ZONE_FIELD ",\"weekdays\":{\"type\":\"array\",\"items\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":7}}}," \
    "\"required\":[\"time\",\"time_zone\",\"weekdays\"],\"additionalProperties\":false}," \
    "\"cron\":{\"type\":\"object\",\"properties\":{\"expression\":" STRING_FIELD "," ZONE_FIELD "}," \
    "\"required\":[\"expression\",\"time_zone\"],\"additionalProperties\":false}"
static const char schemas[]=
    "[{\"type\":\"function\",\"function\":{\"name\":\"schedule_create\","
    "\"description\":\"Create a reminder for this session. Supply one timing selector. Use a concise title and put instructions in prompt. Local time uses HH:mm:ss and an IANA zone.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"title\":" STRING_FIELD ",\"prompt\":" STRING_FIELD ","
    "\"after_seconds\":{\"type\":\"integer\",\"minimum\":1}," TIMING_FIELDS "},"
    "\"required\":[\"title\",\"prompt\"],\"additionalProperties\":false}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"schedule_list\",\"description\":\"List active reminders in this session.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"schedule_update\",\"description\":\"Update a reminder in place. Omitted fields keep their values. Create a new reminder to use a relative delay.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"id\":" STRING_FIELD ",\"title\":" STRING_FIELD ",\"prompt\":" STRING_FIELD "," TIMING_FIELDS "},"
    "\"required\":[\"id\"],\"additionalProperties\":false}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"schedule_delete\",\"description\":\"Delete a reminder from this session. A committed reminder message remains in history.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"id\":" STRING_FIELD "},\"required\":[\"id\"],\"additionalProperties\":false}}}]";

int dc_schedule_tool_index(const char *name)
{
    for(int i=DC_SCHEDULE_CREATE;i<=DC_SCHEDULE_DELETE;++i)
        if(!strcmp(tools[i],name))return i;
    return -1;
}

int dc_schedule_tool_schemas(J *array)
{
    J *extra=dunlin_json_parse(schemas,sizeof schemas-1);
    if(!json_object_is_type(extra,json_type_array)){json_object_put(extra);return 0;}
    int ok=1;
    for(size_t i=0;ok&&i<json_object_array_length(extra);++i){
        J *value=json_object_get(json_object_array_get_idx(extra,i));
        if(json_object_array_add(array,value)){json_object_put(value);ok=0;}
    }
    json_object_put(extra);
    return ok;
}

static J *get(J *o,const char *key)
{
    J *value=NULL;
    if(o)json_object_object_get_ex(o,key,&value);
    return value;
}

static const char *text(J *value)
{
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *s=json_object_get_string(value);
    return s&&strlen(s)==(size_t)json_object_get_string_len(value)?s:NULL;
}

static int digit(char c){return c>='0'&&c<='9';}
static int pair(const char *s){return digit(s[0])&&digit(s[1])?(s[0]-'0')*10+s[1]-'0':-1;}

static dl_schedule_zone_status adjust_offset(void *context,int64_t wall,int64_t *utc)
{
    *utc=wall-*(const int *)context*INT64_C(60000);
    return DL_SCHEDULE_ZONE_OK;
}

static int offset_at(const char *s,int64_t *utc)
{
    size_t length=strlen(s);
    if(length<20||length>29||s[10]!='T')return 0;
    size_t end=length-1;
    int offset=0;
    if(s[end]!='Z'){
        if(length<25)return 0;
        end=length-6;
        int hour=pair(s+end+1),minute=pair(s+end+4);
        if((s[end]!='+'&&s[end]!='-')||s[end+3]!=':'||hour<0||hour>23||minute<0||minute>59)
            return 0;
        offset=hour*60+minute;
        if(s[end]=='-'){if(!offset)return 0;offset=-offset;}
    }
    if(end<19||end>23)return 0;
    char date[11],time[13];
    memcpy(date,s,10);date[10]=0;
    memcpy(time,s+11,end-11);time[end-11]=0;
    dl_schedule_zone zone={.context=&offset,.from_wall=adjust_offset};
    return dl_schedule_local_at(&zone,date,time,DL_SCHEDULE_MIN_MS,utc)==DL_SCHEDULE_OK;
}

static void field(J *from,const char *key,J *to,const char *alias)
{
    json_object_object_add(to,alias,json_object_get(get(from,key)));
}

static const char *timing(J *request,int selector,J *value)
{
    J *rule=json_object_new_object();
    if(!rule)return "internal_error";
    const char *error="invalid_rule";
    json_object_object_add(rule,"kind",json_object_new_string(timing_kinds[selector]));
    if(selector==0||selector==2){
        int64_t interval=json_object_get_int64(value);
        if(!json_object_is_type(value,json_type_int)||json_object_get_uint64(value)>UINT64_C(9007199254740991))
            goto reject;
        if(selector==2&&interval<60){error="frequency_too_high";goto reject;}
        if(interval<=0)goto reject;
        json_object_object_add(rule,"seconds",json_object_get(value));
    }else if(selector==1&&text(value)){
        int64_t utc;
        if(!offset_at(text(value),&utc))goto reject;
        json_object_object_add(rule,"utcMs",json_object_new_int64(utc));
    }else{
        size_t expected=selector==1||selector==4?3:2;
        if(!json_object_is_type(value,json_type_object)||(size_t)json_object_object_length(value)!=expected)
            goto reject;
        if(!text(get(value,"time_zone"))){error="invalid_time_zone";goto reject;}
        field(value,"time_zone",rule,"timeZone");
        if(selector==5){
            if(!text(get(value,"expression")))goto reject;
            field(value,"expression",rule,"expression");
        }else{
            if(!text(get(value,"time")))goto reject;
            field(value,"time",rule,"time");
        }
        if(selector==1){
            if(!text(get(value,"date")))goto reject;
            field(value,"date",rule,"date");
        }else if(selector==4){
            J *days=get(value,"weekdays");
            if(!json_object_is_type(days,json_type_array)||!json_object_array_length(days))goto reject;
            unsigned mask=0;
            for(size_t i=0;i<json_object_array_length(days);++i){
                J *day=json_object_array_get_idx(days,i);
                int64_t number=json_object_get_int64(day);
                if(!json_object_is_type(day,json_type_int)||number<1||number>7)goto reject;
                unsigned bit=1u<<(number-1);
                if(mask&bit)goto reject;
                mask|=bit;
            }
            json_object_object_add(rule,"weekdayMask",json_object_new_int((int)mask));
        }
    }
    json_object_object_add(request,"timing",rule);
    return NULL;
reject:
    json_object_put(rule);
    return error;
}

static int blank(char c){return c==' '||c=='\t'||c=='\r'||c=='\n'||c=='\f'||c=='\v';}

static int transfer_text(J *value,J *request,const char *key)
{
    const char *start=text(value);
    if(!start)return 0;
    while(blank(*start))++start;
    size_t length=strlen(start);
    while(length&&blank(start[length-1]))--length;
    size_t units=0;
    for(size_t i=0;i<length;++i){
        unsigned char byte=(unsigned char)start[i];
        if((byte&0xc0)!=0x80)units+=byte>=0xf0?2:1;
    }
    if(!length||length>16384||(!strcmp(key,"title")&&units>120))return 0;
    json_object_object_add(request,key,json_object_new_string_len(start,(int)length));
    return 1;
}

static const char *normalize(dc_schedule_tool tool,J *args,J *request)
{
    if(!json_object_is_type(args,json_type_object))return "invalid_selector";
    if(tool==DC_SCHEDULE_LIST)return json_object_object_length(args)?"invalid_selector":NULL;
    if(tool==DC_SCHEDULE_UPDATE||tool==DC_SCHEDULE_DELETE){
        const char *id=text(get(args,"id"));
        if(!id||!*id||blank(*id)||blank(id[strlen(id)-1]))return "invalid_rule";
        field(args,"id",request,"id");
    }
    if(tool==DC_SCHEDULE_DELETE)return json_object_object_length(args)!=1?"invalid_selector":NULL;
    int selector=-1,body=0;
    J *input=NULL;
    json_object_object_foreach(args,key,value){
        if(tool==DC_SCHEDULE_UPDATE&&!strcmp(key,"id"))continue;
        if(!strcmp(key,"title")||!strcmp(key,"prompt")){
            if(!transfer_text(value,request,key))return "invalid_prompt";
            ++body;
        }else{
            int found=-1;
            for(int i=tool==DC_SCHEDULE_UPDATE?1:0;i<6;++i)
                if(!strcmp(key,selectors[i])){found=i;break;}
            if(found<0||selector>=0)return "invalid_selector";
            selector=found;input=value;
        }
    }
    if((tool==DC_SCHEDULE_CREATE&&selector<0)||(tool==DC_SCHEDULE_UPDATE&&selector<0&&!body))
        return "invalid_selector";
    if(tool==DC_SCHEDULE_CREATE&&body!=2)return "invalid_prompt";
    return selector<0?NULL:timing(request,selector,input);
}

ah_status dc_schedule_tool_call(dc_store *store,const char *chat,const char *run,dc_schedule_tool tool,
    J *args,const ah_hooks *hooks,size_t limit,char **out)
{
    *out=NULL;
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
    J *request=json_object_new_object();
    if(!request)return AH_FAILED;
    json_object_object_add(request,"op",json_object_new_string(operations[tool]));
    const char *error=dc_agents_job_input(store)?"subagent_session":normalize(tool,args,request);
    if(error)json_object_object_add(request,"_error",json_object_new_string(error));
    ah_status result=dc_schedule_model_request(store,chat,run,tool,request,hooks,limit,out);
    json_object_put(request);
    return result;
}
