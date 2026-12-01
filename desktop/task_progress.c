#include "task_progress.h"
#include "dunlin/agent_progress.h"
#include "dunlin/compact/json.h"
#include <string.h>

typedef struct json_object J;

static J *get(J *o,const char *key)
{
    J *value=NULL;
    if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&value);
    return value;
}

static const char *string(J *value)
{
    const char *text=json_object_is_type(value,json_type_string)?json_object_get_string(value):NULL;
    return text&&strlen(text)==(size_t)json_object_get_string_len(value)?text:NULL;
}

static const char *identity(J *value)
{
    const char *text=string(value);
    return text&&*text&&strlen(text)<=64&&
        strspn(text,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==strlen(text)?text:NULL;
}

static int integer(J *value,int64_t min,int64_t max)
{
    return json_object_is_type(value,json_type_int)&&json_object_get_int64(value)>=min&&
        json_object_get_uint64(value)<=(uint64_t)max;
}

static int cursor(J *request,const char *key,int64_t min,int64_t *value)
{
    J *candidate=NULL;
    *value=INT64_MAX;
    if(!json_object_object_get_ex(request,key,&candidate))return 1;
    if(!integer(candidate,min,INT64_MAX))return 0;
    *value=json_object_get_int64(candidate);
    return 1;
}

static size_t page_limit(J *request)
{
    J *value=NULL;
    if(!json_object_object_get_ex(request,"limit",&value))return 10;
    return integer(value,1,20)?(size_t)json_object_get_int64(value):0;
}

static sqlite3_stmt *query(dc_store *s,const char *statement,const char *name)
{
    sqlite3_stmt *q=NULL;
    if(sqlite3_prepare_v2(s->db,statement,-1,&q,NULL)!=SQLITE_OK)return NULL;
    sqlite3_bind_text(q,1,name,-1,SQLITE_TRANSIENT);
    return q;
}

static J *response(J *data)
{
    if(!data)return NULL;
    J *out=json_object_new_object();
    if(!out){json_object_put(data);return NULL;}
    json_object_object_add(out,"ok",json_object_new_boolean(1));
    json_object_object_add(out,"data",data);
    return out;
}

/* The caller keeps the SELECT alive while decoding the SQLite column. */
static J *project(sqlite3_stmt *q,int column,int64_t sequence,size_t limit)
{
    const char *raw=(const char*)sqlite3_column_text(q,column);
    J *state=raw?dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,column)):NULL;
    if(raw&&!state)return NULL;
    J *messages=state?json_object_get(get(state,"messages")):json_object_new_array();
    J *view=limit?dl_agent_progress_history(messages,sequence,limit):
        dl_agent_progress_project(messages,sequence);
    if(view&&!limit)json_object_object_add(view,"active",json_object_new_boolean(json_object_get_boolean(get(state,"active"))));
    json_object_put(messages);
    json_object_put(state);
    return view;
}

static J *chat_progress(dc_store *s,J *request,int history)
{
    const char *chat=identity(get(request,"chat"));
    int64_t sequence;
    size_t limit=history?page_limit(request):0;
    if(!chat||!cursor(request,history?"before":"through",history?1:0,&sequence)||(history&&!limit))return NULL;
    sqlite3_stmt *q=query(s,"SELECT state,COALESCE((SELECT status FROM run_records WHERE chat=c.id"
        " ORDER BY started DESC,rowid DESC LIMIT 1),'') FROM chats c WHERE id=?",chat);
    J *view=q&&sqlite3_step(q)==SQLITE_ROW?project(q,0,sequence,limit):NULL;
    if(view){
        if(history)json_object_object_add(view,"chat",json_object_new_string(chat));
        else json_object_object_add(view,"runStatus",json_object_new_string((const char*)sqlite3_column_text(q,1)));
    }
    sqlite3_finalize(q);
    return view;
}

/* Job status and chat's latest turn status are distinct. Keep one row per
 * visible project chat using its latest project job and never merge Todo IDs. */
static J *project_agents(dc_store *s,J *request)
{
    const char *project_id=identity(get(request,"project"));
    int64_t before;
    size_t limit=page_limit(request);
    if(!project_id||!limit||!cursor(request,"before",1,&before))return NULL;
    int64_t high_water;
    if(!cursor(request,"snapshotThrough",0,&high_water))return NULL;
    sqlite3_stmt *boundary=query(s,"SELECT COALESCE((SELECT MAX(seq) FROM agent_jobs WHERE project=p.id),0)"
        " FROM projects p WHERE id=?",project_id);
    if(!boundary||sqlite3_step(boundary)!=SQLITE_ROW){sqlite3_finalize(boundary);return NULL;}
    if(high_water>sqlite3_column_int64(boundary,0))high_water=sqlite3_column_int64(boundary,0);
    sqlite3_stmt *q=query(s,"SELECT j.seq,j.id,j.state,c.id,c.title,c.state,COALESCE((SELECT status FROM run_records"
        " WHERE chat=c.id ORDER BY started DESC,rowid DESC LIMIT 1),'') FROM agent_jobs j"
        " JOIN chats c ON c.id=j.chat JOIN chat_properties p ON p.chat=c.id AND p.project=j.project AND p.archived=0"
        " WHERE j.project=?1 AND j.seq<?2 AND j.seq<=?3"
        " AND NOT EXISTS(SELECT 1 FROM agent_ordinary_jobs WHERE job=j.id)"
        " AND NOT EXISTS(SELECT 1 FROM agent_jobs newer WHERE newer.project=j.project AND newer.chat=j.chat"
        " AND newer.seq>j.seq AND newer.seq<=?3 AND NOT EXISTS(SELECT 1 FROM agent_ordinary_jobs WHERE job=newer.id))"
        " ORDER BY j.seq DESC LIMIT ?4",project_id);
    if(!q){sqlite3_finalize(boundary);return NULL;}
    sqlite3_bind_int64(q,2,before);
    sqlite3_bind_int64(q,3,high_water);
    sqlite3_bind_int(q,4,(int)limit+1);
    J *items=json_object_new_array();
    size_t count=0;
    int rc=SQLITE_ERROR;
    int64_t next=0;
    while(items&&(rc=sqlite3_step(q))==SQLITE_ROW&&count<limit){
        J *row=project(q,5,INT64_MAX,0);
        if(!row){rc=SQLITE_ERROR;break;}
        const char *keys[]={"job","jobState","chat","title"};
        for(int i=0;i<4;i++)
            json_object_object_add(row,keys[i],json_object_new_string((const char*)sqlite3_column_text(q,i+1)));
        json_object_object_add(row,"runStatus",json_object_new_string((const char*)sqlite3_column_text(q,6)));
        next=sqlite3_column_int64(q,0);
        json_object_object_add(row,"jobSequence",json_object_new_int64(next));
        if(json_object_array_add(items,row)){json_object_put(row);rc=SQLITE_ERROR;break;}
        count++;
    }
    sqlite3_finalize(q);
    sqlite3_finalize(boundary);
    if(rc!=SQLITE_DONE&&rc!=SQLITE_ROW){json_object_put(items);return NULL;}
    J *out=json_object_new_object();
    if(!out){json_object_put(items);return NULL;}
    json_object_object_add(out,"project",json_object_new_string(project_id));
    json_object_object_add(out,"snapshotThrough",json_object_new_int64(high_water));
    json_object_object_add(out,"items",items);
    if(rc==SQLITE_ROW)json_object_object_add(out,"nextBefore",json_object_new_int64(next));
    return out;
}

J *dc_task_progress_request(dc_store *s,J *request)
{
    const char *op=string(get(request,"op"));
    if(!s||!op)return NULL;
    if(!strcmp(op,"chat.progress"))return response(chat_progress(s,request,0));
    if(!strcmp(op,"chat.progress.history"))return response(chat_progress(s,request,1));
    if(!strcmp(op,"agents.progress"))return response(project_agents(s,request));
    return NULL;
}
