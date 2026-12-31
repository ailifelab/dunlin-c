#define _POSIX_C_SOURCE 200809L
#include "ptc.h"
#if defined(__APPLE__) || defined(__linux__)
#include "authorization_v2.h"
#endif
#include "attachments.h"
#include "project_files.h"
#include "../dunlin-compact/platform/tool_workers.h"
#include "background_jobs.h"
#include "extension_tools.h"
#include "extensions.h"
#include "grants.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct json_object J;
enum { CALL_LIMIT=DC_PTC_CALL_LIMIT, PROGRAM_LIMIT=65536 };

static J *get(J *object,const char *key){
    J *value=NULL;
    json_object_object_get_ex(object,key,&value);
    return value;
}
static const char *str(J *object,const char *key){
    J *value=get(object,key);
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *s=json_object_get_string(value);
    return strlen(s)==(size_t)json_object_get_string_len(value)?s:NULL;
}
static void text(J *object,const char *key,const char *value){
    json_object_object_add(object,key,json_object_new_string(value?value:""));
}
static sqlite3_stmt *prepare(dc_store *s,const char *sql){
    sqlite3_stmt *q=NULL;
    return sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;
}
static void bind(sqlite3_stmt *q,int i,const char *s){
    sqlite3_bind_text(q,i,s?s:"",-1,SQLITE_TRANSIENT);
}
static int changed(dc_store *s,sqlite3_stmt *q){
    int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    return ok;
}
static uint64_t clock_ms(void){
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}

int dc_ptc_schema(dc_store *s){
    if(sqlite3_exec(s->db,
        "CREATE TABLE IF NOT EXISTS ptc_calls(chat TEXT NOT NULL,run TEXT NOT NULL,proposal INTEGER NOT NULL,"
        "outer_call TEXT NOT NULL,sequence INTEGER NOT NULL,id TEXT NOT NULL UNIQUE,name TEXT NOT NULL,"
        "arguments TEXT NOT NULL,status TEXT NOT NULL,result TEXT,grant_id INTEGER,"
        "proposed TEXT,projected TEXT,projection_stage TEXT,projection_contexts TEXT,attachment_layout TEXT,"
        "PRIMARY KEY(chat,run,proposal,outer_call,sequence));"
        "UPDATE ptc_calls SET status='unknown' WHERE status='pending';",NULL,NULL,NULL)!=SQLITE_OK)return 0;
    const char *columns[]={"proposed","projected","projection_stage","projection_contexts","attachment_layout"};
    unsigned present=0;
    sqlite3_stmt *q=prepare(s,"PRAGMA table_info(ptc_calls)");
    if(!q)return 0;
    int rc;
    while((rc=sqlite3_step(q))==SQLITE_ROW){
        const char *name=(const char*)sqlite3_column_text(q,1);
        for(size_t i=0;i<sizeof columns/sizeof *columns;i++)
            if(name&&!strcmp(name,columns[i]))present|=1u<<i;
    }
    sqlite3_finalize(q);
    if(rc!=SQLITE_DONE)return 0;
    for(size_t i=0;i<sizeof columns/sizeof *columns;i++){
        if(!(present&(1u<<i))){
            char sql[128];
            snprintf(sql,sizeof sql,"ALTER TABLE ptc_calls ADD COLUMN %s TEXT",columns[i]);
            if(sqlite3_exec(s->db,sql,NULL,NULL,NULL)!=SQLITE_OK)return 0;
        }
    }
    return 1;
}

int dc_ptc_drop_attachments(dc_store *s,const char *chat){
    if(!s->attachments)return 1; /* A text-only layout needs no resource store. */
    sqlite3_stmt *q=prepare(s,"SELECT id FROM ptc_calls WHERE chat=? AND attachment_layout IS NOT NULL");
    if(!q)return 0;
    bind(q,1,chat);
    int rc;
    while((rc=sqlite3_step(q))==SQLITE_ROW){
        const char *id=(const char*)sqlite3_column_text(q,0);
        if(dl_attachments_delete_owner(s->attachments,DL_ATTACHMENT_EXTENSION,id)!=DL_ATTACHMENT_OK)break;
    }
    sqlite3_finalize(q);
    return rc==SQLITE_DONE;
}

J *dc_ptc_receipts(dc_store *s,const char *chat,const char *run,int64_t proposal,const char *outer){
    sqlite3_stmt *q=prepare(s,"SELECT id,name,arguments,status,result,grant_id,proposed,projected,projection_stage,projection_contexts FROM ptc_calls "
        "WHERE chat=? AND run=? AND proposal=? AND outer_call=? ORDER BY sequence");
    if(!q)q=prepare(s,"SELECT id,name,arguments,status,result,grant_id FROM ptc_calls "
        "WHERE chat=? AND run=? AND proposal=? AND outer_call=? ORDER BY sequence");
    if(!q)return NULL;
    int projected_columns=sqlite3_column_count(q)==10;
    bind(q,1,chat);bind(q,2,run);sqlite3_bind_int64(q,3,proposal);bind(q,4,outer);
    J *items=json_object_new_array();
    int row;
    while((row=sqlite3_step(q))==SQLITE_ROW){
        J *item=json_object_new_object();
        const char *keys[]={"callID","name","arguments","status","result"};
        for(int i=0;i<5;i++)
            if(sqlite3_column_type(q,i)!=SQLITE_NULL)text(item,keys[i],(const char*)sqlite3_column_text(q,i));
        if(sqlite3_column_type(q,5)!=SQLITE_NULL)
            json_object_object_add(item,"grantID",json_object_new_int64(sqlite3_column_int64(q,5)));
        if(projected_columns){
            const char *details[]={"proposedArguments","projectedResult","projectionFailure"};
            for(int i=0;i<3;i++)
                if(sqlite3_column_type(q,i+6)!=SQLITE_NULL)text(item,details[i],(const char*)sqlite3_column_text(q,i+6));
            if(sqlite3_column_type(q,9)!=SQLITE_NULL){
                const char *raw=(const char*)sqlite3_column_text(q,9);
                J *contexts=dunlin_json_parse(raw,strlen(raw));
                if(contexts)json_object_object_add(item,"projectionContexts",contexts);
            }
        }
        json_object_array_add(items,item);
    }
    sqlite3_finalize(q);
    if(row!=SQLITE_DONE){json_object_put(items);return NULL;}
    return items;
}

static int push(J *array,J *value){
    if(value&&!json_object_array_add(array,value))return 1;
    json_object_put(value);
    return 0;
}
static int append_attachment_contexts(J *layout,J *children,J *source,const char *child,
    size_t offset,size_t count,int include_primary){
    size_t contexts=json_object_is_type(source,json_type_array)?json_object_array_length(source):0;
    if(!contexts||contexts>DC_TOOL_ATTACHMENT_LIMIT+1)return 0;
    /* Pinned PTC emits primary content only for a successful image result. */
    for(size_t i=include_primary?0:1;i<contexts;i++){
        J *slots=json_object_array_get_idx(source,i);
        if(!json_object_is_type(slots,json_type_array)||json_object_array_length(slots)>DC_TOOL_ATTACHMENT_LIMIT)return 0;
        J *entries=json_object_new_array();
        if(!push(layout,entries)||!push(children,json_object_new_string(child)))return 0;
        for(size_t j=0;j<json_object_array_length(slots);j++){
            J *slot=json_object_array_get_idx(slots,j);
            if(json_object_is_type(slot,json_type_string)){
                if(!push(entries,json_object_get(slot)))return 0;
            }else{
                if(!json_object_is_type(slot,json_type_int)||json_object_get_int64(slot)<0||
                   json_object_get_uint64(slot)>=count||
                   !push(entries,json_object_new_int64((int64_t)offset+json_object_get_int64(slot))))return 0;
            }
        }
    }
    return 1;
}
typedef struct {
    char id[65],hash[65];
    size_t count;
} attachment_child;

static int primary_has_image(J *result){
    J *blocks=get(result,"content");
    if(!json_object_is_type(blocks,json_type_array))return 0;
    for(size_t i=0;i<json_object_array_length(blocks);i++){
        const char *type=str(json_object_array_get_idx(blocks,i),"type");
        if(type&&!strcmp(type,"image"))return 1;
    }
    return 0;
}
static int copy_child_result(sqlite3_stmt *q,attachment_child *child,J *manifest,J *layout,J *children){
    const char *id=(const char*)sqlite3_column_text(q,0),*raw=(const char*)sqlite3_column_text(q,1);
    const char *slots=(const char*)sqlite3_column_text(q,2);
    int n=sqlite3_column_bytes(q,1),size=sqlite3_column_bytes(q,2);
    if(!id||strlen(id)!=64||strspn(id,"0123456789abcdef")!=64||
       !raw||n<=0||n>PROGRAM_LIMIT||strlen(raw)!=(size_t)n||
       !slots||size<=0||size>PROGRAM_LIMIT||strlen(slots)!=(size_t)size)return 0;
    J *result=dunlin_json_parse(raw,(size_t)n),*source=dunlin_json_parse(slots,(size_t)size);
    J *group=get(result,"attachments"),*single=get(result,"attachment");
    size_t count=json_object_is_type(group,json_type_array)?json_object_array_length(group):
        json_object_is_type(single,json_type_object)?1:0;
    size_t offset=json_object_array_length(manifest);
    int include_primary=!json_object_get_boolean(get(result,"isError"))&&primary_has_image(result);
    int ok=result&&count<=DC_TOOL_ATTACHMENT_LIMIT&&offset+count<=DC_TOOL_ATTACHMENT_GROUP_LIMIT&&
        append_attachment_contexts(layout,children,source,id,offset,count,include_primary);
    for(size_t i=0;ok&&i<count;i++){
        J *part=group?json_object_array_get_idx(group,i):single;
        ok=json_object_is_type(part,json_type_object)&&push(manifest,json_object_get(part));
    }
    if(ok){
        memcpy(child->id,id,sizeof child->id);
        dc_sha256(raw,(size_t)n,child->hash);
        child->count=count;
    }
    json_object_put(result);
    json_object_put(source);
    return ok;
}

static int bind_child_members(dc_store *s,const char *chat,int64_t seq,J *message,
    const attachment_child *children,size_t count){
    char hash[65];
    if(!s->attachments||!dc_attachment_message_hash(message,hash))return 0;
    size_t position=0;
    for(size_t i=0;i<count;i++){
        const attachment_child *child=&children[i];
        for(size_t j=0;j<child->count;j++,position++){
            dl_attachment_draft part;void *data=NULL;size_t n=0;
            int ok=dl_attachments_read_at(s->attachments,DL_ATTACHMENT_EXTENSION,child->id,0,(int64_t)j,
                child->hash,&data,&n,&part)==DL_ATTACHMENT_OK&&
                dc_attachment_manifest_matches_at(message,&part,position)&&
                dl_attachments_commit_at(s->attachments,DL_ATTACHMENT_CHAT,chat,part.id,seq,(int64_t)position,
                    hash,part.name,part.kind,part.content.format,data,n)==DL_ATTACHMENT_OK;
            dl_attachment_free(data);
            if(!ok)return 0;
        }
    }
    return 1;
}
static int assign(J *object,const char *key,J *value){
    if(value&&!json_object_object_add(object,key,value))return 1;
    json_object_put(value);
    return 0;
}
static int bind_outer_attachments(dc_store *s,const char *chat,int64_t seq,int64_t proposal,const char *call,J *message){
    sqlite3_stmt *q=prepare(s,"SELECT id,result,attachment_layout,sequence FROM ptc_calls "
        "WHERE chat=? AND proposal=? AND outer_call=? AND status IN('completed','execution_failed') "
        "AND attachment_layout IS NOT NULL AND projection_stage IS NULL AND projected IS NULL ORDER BY sequence");
    if(!q)return 0;
    bind(q,1,chat);sqlite3_bind_int64(q,2,proposal);bind(q,3,call);
    int row=sqlite3_step(q);
    if(row!=SQLITE_ROW){sqlite3_finalize(q);return row==SQLITE_DONE;}
    attachment_child records[CALL_LIMIT];
    size_t count=0;
    int64_t previous=0;
    J *manifest=json_object_new_array(),*layout=json_object_new_array(),*children=json_object_new_array();
    int ok=manifest&&layout&&children;
    while(ok&&row==SQLITE_ROW){
        int64_t ordinal=sqlite3_column_int64(q,3);
        ok=count<CALL_LIMIT&&ordinal>previous&&ordinal<=CALL_LIMIT&&copy_child_result(q,&records[count],manifest,layout,children);
        if(ok){count++;previous=ordinal;row=sqlite3_step(q);}
    }
    sqlite3_finalize(q);
    int has_members=manifest&&json_object_array_length(manifest)>0;
    ok=ok&&row==SQLITE_DONE&&
        (!has_members||assign(message,DC_TOOL_ATTACHMENTS,json_object_get(manifest)))&&
        assign(message,DC_TOOL_ATTACHMENT_LAYOUT,json_object_get(layout))&&
        assign(message,DC_TOOL_ATTACHMENT_CHILDREN,json_object_get(children))&&
        (!has_members||bind_child_members(s,chat,seq,message,records,count));
    json_object_put(manifest);json_object_put(layout);json_object_put(children);
    return ok;
}

int dc_ptc_bind_attachments(dc_store *s,const char *chat,J *messages,size_t before){
    /* A result can arrive after a resume. Chat, canonical proposal and
     * exact call ID remain stable even if the Desktop turn's run ID changes. */
    size_t first=before;
    while(first>0&&!get(json_object_array_get_idx(messages,first-1),"tool_calls"))first--;
    if(first)first--;
    J *calls=NULL;
    int64_t proposal=-1;
    for(size_t i=first;i<json_object_array_length(messages);i++){
        J *message=json_object_array_get_idx(messages,i);
        const char *role=str(message,"role");
        if(!role)continue;
        if(!strcmp(role,"assistant")&&json_object_is_type(get(message,"tool_calls"),json_type_array)){
            calls=get(message,"tool_calls");proposal=(int64_t)i;
            continue;
        }
        if(i<before||!calls||strcmp(role,"tool")||get(message,"_dunlin_result_failure"))continue;
        const char *id=str(message,"tool_call_id");
        if(!id)continue;
        for(size_t j=0;j<json_object_array_length(calls);j++){
            J *call=json_object_array_get_idx(calls,j);
            const char *name=str(get(call,"function"),"name"),*candidate=str(call,"id");
            if(!name||strcmp(name,"run_code")||!candidate||strcmp(candidate,id))continue;
            if(!bind_outer_attachments(s,chat,(int64_t)i,proposal,id,message))return 0;
            break;
        }
    }
    return 1;
}

static int project_tool(const char *name){
    const char *names[]={"read_file","list_files","write_file","patch_file","read","write","edit","glob","grep"};
    for(size_t i=0;name&&i<sizeof names/sizeof names[0];i++)
        if(!strcmp(name,names[i]))return 1;
    return 0;
}
static J *find(J *definitions,const char *name){
    size_t length=json_object_is_type(definitions,json_type_array)?json_object_array_length(definitions):0;
    for(size_t i=0;name&&i<length;i++){
        J *definition=json_object_array_get_idx(definitions,i);
        const char *key=str(definition,"name");
        if(key&&!strcmp(key,name))return definition;
    }
    return NULL;
}
static J *schema(void *user){
    dc_ptc_run *run=user;
    J *schemas=run->only?json_object_new_array():run->base->schema(run->base->ctx);
    if(!json_object_is_type(schemas,json_type_array))return schemas;
    J *entry=json_tokener_parse("{\"type\":\"function\",\"function\":{\"name\":\"run_code\","
        "\"parameters\":{\"type\":\"object\",\"required\":[\"description\",\"code\"],"
        "\"additionalProperties\":false,\"properties\":{\"description\":{\"type\":\"string\"},\"code\":{\"type\":\"string\"}}}}}");
    const char *defs=json_object_to_json_string_ext(run->definitions,JSON_C_TO_STRING_PLAIN);
    const char *guide="Run an erasable TypeScript async function body. Use await tools.name(args), inspect(value), and return. "
        "Each mutation, extension or MCP call requires separate approval. Frozen project SDK: ";
    size_t bytes=strlen(guide)+strlen(defs)+1;
    char *description=malloc(bytes);
    if(!entry||!description){json_object_put(entry);free(description);json_object_put(schemas);return NULL;}
    snprintf(description,bytes,"%s%s",guide,defs);
    text(get(entry,"function"),"description",description);
    free(description);
    json_object_array_add(schemas,entry);
    return schemas;
}
static ah_status check(void *user,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){
    dc_ptc_run *run=user;
    if(strcmp(name,"run_code")){
        if(!run->only)return run->base->check(run->base->ctx,name,args,approval,effect,error,cap);
        snprintf(error,cap,"Direct tool calls are disabled in PTC mode");
        return AH_DENIED;
    }
    const char *code=str(args,"code"),*description=str(args,"description");
    if(!code||!*code||strlen(code)>PROGRAM_LIMIT||!description||!*description||strlen(description)>1024||
       json_object_object_length(args)!=2){
        snprintf(error,cap,"Invalid run_code arguments");return AH_INVALID_ARGUMENTS;
    }
    if(dc_extensions_ptc_generation(run->history->store)!=run->generation){
        snprintf(error,cap,"PTC engine is unavailable or changed");return AH_DENIED;
    }
    /* The enclosing Compact pending checkpoint protects against replay. */
    *approval=0;*effect=1;
    return AH_DONE;
}

typedef struct {
    dc_ptc_run *run;
    const ah_hooks *hooks;
    dc_file_history_run outer;
    uint64_t deadline;
    unsigned sequence;
    size_t output;
    int effect_started,unknown,caller_stopped,deadline_expired,concludes_batch;
} dispatch;

static int stopped(void *user){
    dispatch *d=user;
    if(d->unknown||d->caller_stopped||d->deadline_expired)return 1;
    if(d->hooks&&d->hooks->cancelled&&d->hooks->cancelled(d->hooks->user))d->caller_stopped=1;
    if(d->caller_stopped)return 1;
    d->deadline_expired=clock_ms()>=d->deadline;
    return d->deadline_expired||
        dc_extensions_ptc_generation(d->outer.store)!=d->run->generation;
}

static int begin_record(dispatch *d,const char *id,const char *name,const char *args,const char *proposed){
    dc_file_history_run *outer=&d->outer;
    sqlite3_stmt *q=prepare(outer->store,"INSERT INTO ptc_calls "
        "(chat,run,proposal,outer_call,sequence,id,name,arguments,proposed,status) VALUES(?,?,?,?,?,?,?,?,?, 'pending')");
    if(q){
        bind(q,1,outer->chat);bind(q,2,outer->run);sqlite3_bind_int64(q,3,outer->proposal);
        bind(q,4,outer->call);sqlite3_bind_int(q,5,(int)d->sequence);
        bind(q,6,id);bind(q,7,name);bind(q,8,args);
        if(proposed)bind(q,9,proposed);
    }
    return changed(outer->store,q);
}
static int finish_record(dispatch *d,const char *id,ah_status status,const char *output,long long grant,
    const ah_tool_result_view *view,J *layout){
    sqlite3_stmt *q=prepare(d->outer.store,"UPDATE ptc_calls SET status=?,result=?,grant_id=?,"
        "projected=?,projection_stage=?,projection_contexts=?,attachment_layout=? WHERE id=? AND status='pending'");
    if(q){
        const char *slots=layout?json_object_to_json_string_ext(layout,JSON_C_TO_STRING_PLAIN):NULL;
        if(sqlite3_bind_text(q,1,ah_status_name(status),-1,SQLITE_STATIC)!=SQLITE_OK||
           sqlite3_bind_text(q,2,output,-1,SQLITE_TRANSIENT)!=SQLITE_OK||
           (layout&&(!slots||sqlite3_bind_text(q,7,slots,-1,SQLITE_TRANSIENT)!=SQLITE_OK))){
            sqlite3_finalize(q);
            return 0;
        }
        if(grant)sqlite3_bind_int64(q,3,grant);
        if(view){
            if(strcmp(view->content,output)||view->failure_stage)bind(q,4,view->content);
            if(view->failure_stage)bind(q,5,view->failure_stage);
            if(view->additional_contexts)
                bind(q,6,json_object_to_json_string_ext((J*)view->additional_contexts,JSON_C_TO_STRING_PLAIN));
        }
        bind(q,8,id);
    }
    return changed(d->outer.store,q);
}
static int record_result(dispatch *d,const char *id,ah_status status,const char *output,long long grant,
    const ah_tool_result_view *view,dc_ptc_attachment_batch *batch){
    if(!batch||!batch->call||strcmp(batch->call,id)||(status!=AH_DONE&&status!=AH_EXEC_FAILED))
        return finish_record(d,id,status,output,grant,view,NULL);
    dc_store *s=d->outer.store;
    if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return 0;
    if(batch->commit(batch->context)&&finish_record(d,id,status,output,grant,view,batch->layout)&&
       sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return 1;
    sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    /* The tool ran, but its result could not be durably recorded as a whole. */
    finish_record(d,id,AH_UNKNOWN,"Nested attachment commit failed",grant,NULL,NULL);
    return 0;
}
#ifdef __APPLE__
/* 只认当前宿主目录与冻结定义中完全相同的插件工具。前缀、描述和外层授权都不能证明来源。 */
static int admitted_extension(dc_ptc_run *run,J *definition,J *args){
    if(!definition||!run->extensions||!json_object_is_type(args,json_type_object))return 0;
    /* 插件准入只验证参数对象和体积。不能把无效目标当作缺省值，也不猜测复合参数的作用范围。 */
    static const char *const selectors[]={"path","file_path","uri","url","target","command","executable","argv"};
    for(size_t i=0;i<sizeof selectors/sizeof *selectors;i++)
        if(json_object_object_get_ex(args,selectors[i],NULL))return 0;
    json_object_object_foreach(args,key,value){
        (void)key;
        if(json_object_is_type(value,json_type_object)||json_object_is_type(value,json_type_array))return 0;
    }
    J *schemas=dc_extension_tools_owned_schemas(run->extensions);
    size_t n=json_object_is_type(schemas,json_type_array)?json_object_array_length(schemas):0;
    int found=0;
    for(size_t i=0;i<n&&!found;i++)
        found=json_object_equal(definition,get(json_object_array_get_idx(schemas,i),"function"));
    json_object_put(schemas);
    return found;
}
#endif
static ah_status authorize_checked(dispatch *d,const char *name,const char *raw,long long *grant,
        dl_grant_registration **registration,J *catalog_definition){
#ifndef __APPLE__
    (void)catalog_definition;
#endif
    dc_store *store=d->outer.store;
    *grant=dc_grant_begin(store,d->outer.chat,name,raw);
    if(!*grant)return AH_FAILED;
    if(store->grant_cancellation){
        *registration=dl_grant_cancellation_begin(store->grant_cancellation,(uint64_t)*grant);
        if(!*registration)return AH_FAILED;
    }
    const dc_hooks *host=d->run->host;
    uint64_t started=clock_ms();
    int allowed=0;
#if defined(__APPLE__) || defined(__linux__)
    /* 逐项核验最终改写参数。外层调用的权限不能替代子调用的授权和审计。 */
    dunlin_permission_mode mode=d->run->assisted?
        d->run->assisted(d->run->approval_context):DUNLIN_PERMISSION_REQUEST;
    int project=project_tool(name);
    int scoped=project;
#ifdef __APPLE__
    scoped|=catalog_definition!=NULL;
#endif
    if(mode==DUNLIN_PERMISSION_AGENT||(mode==DUNLIN_PERMISSION_FULL_ACCESS&&scoped)){
        J *args=dunlin_json_parse(raw,strlen(raw)),*risk=NULL;
        if(project)risk=dc_project_authorization_risk(d->run->project,name,args);
#ifdef __APPLE__
        else{
            risk=dc_mcp_metadata_risk(d->run->mcp,name,args);
            /* 目录查询只接受宿主生成的空参路由。任意 URI 和自定义 MCP 工具保留原复审边界。 */
            if(risk&&mode==DUNLIN_PERMISSION_FULL_ACCESS){
                const char *rule=str(risk,"rule");
                if(!rule||strcmp(rule,"mcp-resource-catalog")){json_object_put(risk);risk=NULL;}
            }else if(!risk&&admitted_extension(d->run,catalog_definition,args)){
                /* 与直接调用共用分类，插件声明的文件目标不得借用工作区文件授权。 */
                risk=dc_project_authorization_risk(d->run->project,name,args);
            }
        }
#endif
        const char *kind=str(risk,"riskClass");
        int blocked=kind&&!strcmp(kind,"blocked");
        /* Linux 只接入通过同一检查的工作区文件写入，其他子调用保留原复审。 */
        int eligible=kind&&!strcmp(kind,"workspace-write");
#ifdef __APPLE__
        eligible|=mode==DUNLIN_PERMISSION_AGENT||catalog_definition!=NULL;
#endif
        allowed=eligible&&dc_authorization_assisted(risk);
        json_object_put(args);
        if(stopped(d)){
            json_object_put(risk);
            return dc_grant_interrupt(store,*grant,clock_ms()-started)?AH_CANCELLED:AH_FAILED;
        }
        if(blocked){
            json_object_put(risk);
            return dc_grant_decide(store,*grant,0,clock_ms()-started)?AH_DENIED:AH_FAILED;
        }
        if(allowed&&!dc_authorization_audit(store,*grant,risk,NULL,NULL,1)){
            json_object_put(risk);dc_grant_interrupt(store,*grant,clock_ms()-started);return AH_FAILED;
        }
        json_object_put(risk);
    }
#endif
    if(!allowed)allowed=host&&host->approve&&host->approve(host->user,name,raw);
    uint64_t elapsed=clock_ms()-started;
    if(stopped(d))return dc_grant_interrupt(store,*grant,elapsed)?AH_CANCELLED:AH_FAILED;
    if(!dc_grant_decide(store,*grant,allowed,elapsed))return AH_FAILED;
    return allowed?AH_DONE:AH_DENIED;
}
static ah_status authorize(dispatch *d,const char *name,const char *raw,long long *grant,
        dl_grant_registration **registration){
    return authorize_checked(d,name,raw,grant,registration,NULL);
}
static J *nested_response(ah_status status,const char *content){
    J *data=json_object_new_object();
    text(data,"status",ah_status_name(status));
    if(status==AH_DONE){
        J *value=content?dunlin_json_parse(content,strlen(content)):NULL;
        json_object_object_add(data,"value",value?value:json_object_new_string(content?content:""));
    }else{
        J *value=status==AH_EXEC_FAILED&&content?dunlin_json_parse(content,strlen(content)):NULL;
        const char *message=json_object_get_boolean(get(value,"isError"))?str(get(value,"error"),"message"):NULL;
        text(data,"error",message?message:content?content:ah_status_name(status));
        json_object_put(value);
    }
    return data;
}
static ah_status check_nested(void *user,const char *name,J *args,int *approval,int *effect,
    char *error,size_t cap){
    dc_ptc_run *run=user;
    ah_status status=run->base->check(run->base->ctx,name,args,approval,effect,error,cap);
    if(status==AH_DONE&&project_tool(name)){
        int project_approval=0,project_effect=0;
        status=run->project->check(run->project->ctx,name,args,&project_approval,&project_effect,error,cap);
        *approval|=project_approval;
        *effect|=project_effect;
    }
    return status;
}
typedef struct {
    const char *name;
    J *args;
    char id[65],error[256];
    ah_status status;
    int approval,effect,recorded,issued,returned;
    long long grant;
    dl_grant_registration *registration;
    char *output;
} nested_call;

static void prepare_nested(dispatch *d,J *invocation,nested_call *call){
    dc_ptc_run *run=d->run;
    J *args=get(invocation,"arguments"),*ordinal=get(invocation,"call");
    call->name=str(invocation,"name");
    call->status=AH_DENIED;
    snprintf(call->error,sizeof call->error,"Nested invocation is out of scope");
    if(stopped(d)){
        if(d->caller_stopped)call->status=AH_CANCELLED;
        if(d->unknown)call->status=AH_UNKNOWN;
        return;
    }
    if(!find(run->definitions,call->name)||!json_object_is_type(args,json_type_object)||
       json_object_object_length(invocation)!=3||!json_object_is_type(ordinal,json_type_int)||
       d->sequence>=CALL_LIMIT||json_object_get_int64(ordinal)!=(int64_t)d->sequence+1)return;
    d->sequence++;
    char identity[384];
    int size=snprintf(identity,sizeof identity,"%s:%lld:%s:%u",d->outer.run,d->outer.proposal,d->outer.call,d->sequence);
    if(size<0||(size_t)size>=sizeof identity)return;
    dc_sha256(identity,(size_t)size,call->id);
    call->args=json_object_get(args);
    ah_tool_service tools={.ctx=run,.check=check_nested};
    ah_tool_admission admission;
    const dc_ptc_pipeline_v1 *pipeline=run->pipeline;
    snprintf(call->error,sizeof call->error,"Nested tool failed");
    call->status=ah_tool_admit(&tools,pipeline?pipeline->admission:NULL,call->id,
        call->name,&call->args,&admission,call->error,sizeof call->error);
    call->approval=admission.approval;
    call->effect=admission.effect;
    const char *raw=json_object_to_json_string_ext(call->args,JSON_C_TO_STRING_PLAIN);
    const char *original=admission.rewritten?json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN):NULL;
    call->recorded=begin_record(d,call->id,call->name,raw,original);
    if(!call->recorded){
        call->status=AH_UNKNOWN;
        d->unknown=1;
        snprintf(call->error,sizeof call->error,"Nested audit unavailable");
    }
}

static void call_nested(dispatch *d,nested_call *call){
    if(call->status!=AH_DONE)return;
    if(stopped(d)){call->status=AH_CANCELLED;return;}
    dc_ptc_run *run=d->run;
    const char *raw=json_object_to_json_string_ext(call->args,JSON_C_TO_STRING_PLAIN);
    if(call->approval||call->effect){
#ifdef __APPLE__
        /* 只有经过 prepare_nested 最终参数准入、记录成功的目录调用才能携带冻结定义。 */
        if(call->recorded&&!project_tool(call->name)&&!dc_background_tool_known(call->name)){
            J *definition=find(run->definitions,call->name);
            call->status=authorize_checked(d,call->name,raw,&call->grant,&call->registration,definition);
        }else
#endif
            call->status=authorize(d,call->name,raw,&call->grant,&call->registration);
        if(call->status!=AH_DONE){
            const char *message=call->status==AH_CANCELLED?"Nested approval interrupted":
                call->status==AH_DENIED?"Nested tool permission denied":"Nested approval could not be recorded";
            snprintf(call->error,sizeof call->error,"%s",message);
            return;
        }
        call->issued=1;
    }
    uint64_t now=clock_ms();
    if(stopped(d)||now>=d->deadline){call->status=AH_CANCELLED;return;}
    dc_file_history_run *history=run->history;
    snprintf(history->call,sizeof history->call,"%s",call->id);
    history->grant=call->grant;
    history->authorized_arguments=raw;
    if(call->effect)d->effect_started=1;
    if(call->issued==1)dc_extension_tools_nested_binding(run->extensions,call->name,call->id);
    call->status=run->base->call(run->base->ctx,call->name,call->args,d->hooks,d->output,
        (unsigned)(d->deadline-now),&call->output);
    dc_extension_tools_nested_binding(run->extensions,NULL,NULL);
    call->returned=1;
    *history=d->outer;
}

static J *settle_nested(dispatch *d,nested_call *call){
    /* Even a refused/interrupted admission owns its registration. Retire before
     * projection callbacks, SQL finalization and the next nested invocation. */
    dl_grant_cancellation_end(call->registration);call->registration=NULL;
    ah_status status=call->status;
    int concludes=status==AH_TOOL_CONCLUDE_BATCH;
    if(concludes)status=AH_DONE;
    if(!call->recorded){
        json_object_put(call->args);
        return nested_response(status,call->error);
    }
    dc_ptc_run *run=d->run;
    const dc_ptc_pipeline_v1 *pipeline=run->pipeline;
    if(call->returned&&run->host&&run->host->event)
        run->host->event(run->host->user,"ptc.tool.returned",call->id);
    char *output=call->output;
    if((status==AH_DONE||output)&&ah_tool_output_status(output,d->output)!=AH_DONE){
        free(output);output=NULL;
        status=call->effect?AH_UNKNOWN:AH_FAILED;
    }
    const char *fallback=status==AH_DONE?"":call->error;
    const char *visible=output?output:fallback;
    ah_tool_projection projection={0};
    const ah_tool_result_pipeline_v2 *results=call->returned&&pipeline?pipeline->results:NULL;
    if(status!=AH_UNKNOWN){
        ah_limits limits={.max_output_bytes=d->output,.max_messages=CALL_LIMIT};
        ah_tool_project_result(&limits,d->hooks,NULL,results,call->id,call->name,status,output,fallback,&projection);
        visible=projection.view.content;
    }
    const ah_tool_result_view *view=status!=AH_UNKNOWN&&results?&projection.view:NULL;
    dc_ptc_attachment_batch *batch=run->attachments;
    if((call->issued==1&&!dc_grant_end(d->outer.store,call->grant))||
       !record_result(d,call->id,status,output?output:fallback,call->grant,view,batch))status=AH_UNKNOWN;
    if(batch&&batch->call&&!strcmp(batch->call,call->id))batch->clear(batch->context);
    if(status!=AH_UNKNOWN&&results&&results->committed)
        results->committed(results->user,call->id,call->name,view);
    if(status==AH_UNKNOWN)d->unknown=1;
    /* The journal records the actual execution; the program sees the projected outcome. */
    ah_status projected_status=status==AH_DONE&&view&&view->failure_stage?AH_FAILED:status;
    if(concludes&&projected_status==AH_DONE)d->concludes_batch=1;
    J *result=nested_response(projected_status,status==AH_UNKNOWN?"Nested tool outcome is uncertain":visible);
    ah_tool_projection_dispose(&projection);
    free(output);json_object_put(call->args);
    return result;
}

static J *invoke_one(dispatch *d,J *invocation){
    nested_call call={0};
    prepare_nested(d,invocation,&call);
    call_nested(d,&call);
    return settle_nested(d,&call);
}

#ifdef DUNLIN_POSIX_TOOL_WORKERS
typedef struct {
    dunlin_tool_worker worker;
    nested_call *call;
    ah_parallel_tools_v1 *reads;
    const ah_hooks *hooks;
    size_t output;
    unsigned timeout;
} read_job;

static int read_cancelled(void *user){return atomic_load((atomic_bool*)user);}
static uint64_t read_clock(void *user){(void)user;return clock_ms();}
static void *run_read(void *user){
    read_job *job=user;
    nested_call *call=job->call;
    call->status=AH_CANCELLED;
    if(!read_cancelled(job->hooks->user)){
        call->returned=1;
        call->status=job->reads->execute(job->reads->user,call->name,call->args,
            job->hooks,job->output,job->timeout,&call->output);
    }
    atomic_store(&job->worker.done,1);
    return NULL;
}
static J *invoke_pair(dispatch *d,J *invocations){
    if(!json_object_is_type(invocations,json_type_array)||json_object_array_length(invocations)!=2)
        return NULL;
    J *first=json_object_array_get_idx(invocations,0),*second=json_object_array_get_idx(invocations,1);
    dc_project_read_group group={.project=d->run->project,.route=d->run->base};
    ah_parallel_tools_v1 reads=dc_project_parallel_reads(&group);
    const char *name1=str(first,"name"),*name2=str(second,"name");
    J *results=json_object_new_array();
    /* A worker hint is never authority: only the current project adapter
     * supplies concurrency eligibility. All other calls go through serial admission. */
    if(!name1||!name2||!reads.readonly(reads.user,group.route,name1,get(first,"arguments"))||
       !reads.readonly(reads.user,group.route,name2,get(second,"arguments"))){
        json_object_array_add(results,invoke_one(d,first));
        json_object_array_add(results,invoke_one(d,second));
        return results;
    }
    nested_call pair[2]={{0}};
    prepare_nested(d,first,&pair[0]);
    if(pair[0].status!=AH_DONE||pair[0].approval||pair[0].effect){
        call_nested(d,&pair[0]);
        json_object_array_add(results,settle_nested(d,&pair[0]));
        json_object_array_add(results,invoke_one(d,second));
        return results;
    }
    prepare_nested(d,second,&pair[1]);
    if(pair[1].status!=AH_DONE||pair[1].approval||pair[1].effect){
        for(size_t i=0;i<2;i++){
            call_nested(d,&pair[i]);
            json_object_array_add(results,settle_nested(d,&pair[i]));
        }
        return results;
    }
    uint64_t now=clock_ms();
    unsigned timeout=now<d->deadline?(unsigned)(d->deadline-now):0;
    ah_status lease=timeout&&!stopped(d)?reads.begin_group(reads.user,d->hooks,timeout):AH_CANCELLED;
    if(lease==AH_DONE){
        atomic_bool halt;
        atomic_init(&halt,0);
        const ah_hooks worker_hooks={.user=&halt,.cancelled=read_cancelled,.now_ms=read_clock};
        read_job jobs[2];
        size_t started=0;
        for(;started<2;started++){
            if(stopped(d)){atomic_store(&halt,1);break;}
            jobs[started]=(read_job){.call=&pair[started],.reads=&reads,.hooks=&worker_hooks,
                .output=d->output,.timeout=timeout};
            if(!dunlin_tool_worker_start(&jobs[started].worker,run_read,&jobs[started]))break;
        }
        for(size_t i=0;i<started;i++){
            const struct timespec pause={.tv_nsec=2000000L};
            while(!atomic_load(&jobs[i].worker.done)){
                if(stopped(d))atomic_store(&halt,1);
                nanosleep(&pause,NULL);
            }
            dunlin_tool_worker_join(&jobs[i].worker);
            json_object_array_add(results,settle_nested(d,&pair[i]));
        }
        reads.end_group(reads.user);
        for(size_t i=started;i<2;i++){
            call_nested(d,&pair[i]);
            json_object_array_add(results,settle_nested(d,&pair[i]));
        }
    }else for(size_t i=0;i<2;i++){
        pair[i].status=lease;
        json_object_array_add(results,settle_nested(d,&pair[i]));
    }
    return results;
}
#endif

static char *invoke(void *user,const char *wire,const dc_hooks *owner){
    (void)owner;
    dispatch *d=user;
    J *frame=dunlin_json_parse(wire,strlen(wire)),*invocation=get(frame,"arguments");
    const char *method=str(frame,"method");
    J *data=NULL;
    if(method&&!strcmp(method,"ptc.invoke"))data=invoke_one(d,invocation);
#ifdef DUNLIN_POSIX_TOOL_WORKERS
    else if(method&&!strcmp(method,"ptc.invoke_pair"))data=invoke_pair(d,get(invocation,"calls"));
#endif
    J *reply=json_object_new_object();
    json_object_object_add(reply,"ok",json_object_new_boolean(data!=NULL));
    if(data)json_object_object_add(reply,"data",data);
    char *result=strdup(json_object_to_json_string_ext(reply,JSON_C_TO_STRING_PLAIN));
    json_object_put(reply);json_object_put(frame);
    return result;
}
static ah_status call(void *user,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **output){
    dc_ptc_run *run=user;
    if(strcmp(name,"run_code")){
        if(!run->only)return run->base->call(run->base->ctx,name,args,hooks,cap,timeout,output);
        *output=NULL;return AH_DENIED;
    }
    *output=NULL;
    char error[128];int approval=0,effect=0;
    ah_status checked=check(user,name,args,&approval,&effect,error,sizeof error);
    if(checked!=AH_DONE){*output=strdup(error);return checked;}
    if(cap<256||!timeout||run->history->proposal<0||!*run->history->call)return AH_BUDGET;
    size_t visible=cap>PROGRAM_LIMIT?PROGRAM_LIMIT:cap;
    if(timeout>120000)timeout=120000;
    dispatch d={.run=run,.hooks=hooks,.outer=*run->history,.deadline=clock_ms()+timeout,
        .output=visible/2};
    dc_hooks owner={.user=&d,.cancelled=stopped};
    char *home=NULL,*failure=NULL;
    dc_worker *worker=dc_extensions_ptc_open(d.outer.store,run->generation,timeout,d.deadline,&owner,&home,&failure);
    J *receipt=NULL;
    if(worker){
        J *input=json_object_new_object(),*limits=json_object_new_object();
        json_object_object_add(input,"code",json_object_get(get(args,"code")));
        json_object_object_add(input,"tools",json_object_get(run->definitions));
#ifdef DUNLIN_POSIX_TOOL_WORKERS
        dc_project_read_group group={.project=run->project,.route=run->base};
        ah_parallel_tools_v1 reads=dc_project_parallel_reads(&group);
        J *parallel=json_object_new_array();
        for(size_t i=0;i<json_object_array_length(run->definitions);i++){
            const char *name=str(json_object_array_get_idx(run->definitions,i),"name");
            if(name&&reads.readonly(reads.user,group.route,name,NULL))
                json_object_array_add(parallel,json_object_new_string(name));
        }
        json_object_object_add(input,"parallelReads",parallel);
#endif

        json_object_object_add(input,"limits",limits);
        json_object_object_add(limits,"maxCalls",json_object_new_int(CALL_LIMIT));
        json_object_object_add(limits,"maxOutputBytes",json_object_new_int((int)(visible-128)));
        json_object_object_add(limits,"syncTimeoutMs",json_object_new_int(timeout<1000?(int)timeout:1000));
        char *wire=dc_worker_call_native(worker,"ptc.run",json_object_to_json_string_ext(input,JSON_C_TO_STRING_PLAIN),
            &owner,invoke,&d);
        receipt=wire?dunlin_json_parse(wire,strlen(wire)):NULL;
        free(wire);json_object_put(input);dc_worker_close(worker);
    }
    int clean=dc_extensions_workflow_cleanup(home);
    J *data=get(receipt,"data");
    int valid=clean&&json_object_get_boolean(get(receipt,"ok"))&&json_object_is_type(data,json_type_object);
    const char *encoded=valid?json_object_to_json_string_ext(data,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE):NULL;
    if(encoded&&strlen(encoded)>cap)valid=0;
    ah_status status=AH_FAILED;
    const char *worker_error=receipt?str(receipt,"error"):failure;
    /* Native callbacks settle synchronously before the owner can stop the
     * worker. Its script value may be lost while its recorded effects are known. */
    if(clean&&!d.unknown&&d.caller_stopped&&worker_error&&!strcmp(worker_error,"cancelled")){
        *output=strdup(ah_status_name(AH_CANCELLED));
        status=*output?AH_CANCELLED:d.effect_started?AH_UNKNOWN:AH_FAILED;
    }else if(d.unknown||(!valid&&d.effect_started)){
        *output=strdup("Nested tool outcome is uncertain. Inspect the saved receipts before continuing.");
        status=AH_UNKNOWN;
    }else if(clean&&!valid&&d.deadline_expired){
        *output=strdup("Program tool deadline exceeded");
#ifdef __APPLE__
        /* 已派发嵌套效果或未知结果已在上方拦截。 */
        status=AH_TOOL_TIMEOUT_BEFORE_EFFECT;
#else
        status=AH_TIMEOUT;
#endif
    }else if(valid){
        *output=strdup(encoded);status=*output?AH_DONE:d.effect_started?AH_UNKNOWN:AH_FAILED;
        const char *reason=str(data,"stopReason");
        if(status==AH_DONE&&d.concludes_batch&&reason&&!strcmp(reason,"completed"))
            status=AH_TOOL_CONCLUDE_BATCH;
    }else *output=strdup(failure?failure:"Program worker did not return a result");
    free(failure);json_object_put(receipt);
    return status;
}
static void freeze(J *definitions,J *all,J *native,int (*supported)(const char *)){
    if(json_object_is_type(all,json_type_array)&&json_object_is_type(native,json_type_array)){
        for(size_t i=0;i<json_object_array_length(native);i++){
            J *def=get(json_object_array_get_idx(native,i),"function");
            const char *name=str(def,"name");
            if(!name||(supported&&!supported(name)))continue;
            size_t matches=0;
            for(size_t j=0;j<json_object_array_length(all);j++){
                J *other=get(json_object_array_get_idx(all,j),"function");
                const char *other_name=str(other,"name");
                if(other_name&&!strcmp(other_name,name))matches+=json_object_equal(def,other)?1:2;
            }
            J *copy=NULL;
            if(matches==1&&!json_object_deep_copy(def,&copy,NULL))
                json_object_array_add(definitions,copy);
        }
    }
    json_object_put(native);
}
int dc_ptc_tools(dc_ptc_run *run,const ah_tool_service *project,const ah_tool_service *background,
    const ah_tool_service *extensions,dc_mcp_session *mcp,ah_tool_service *out){
    *out=(ah_tool_service){0};
    if(!run->base||!project)return 1;
    run->project=project;
#ifdef __APPLE__
    run->mcp=mcp;
#endif
    run->extensions=extensions;
    run->generation=dc_extensions_ptc_generation(run->history->store);
    if(!run->generation)return 1;
    J *all=run->base->schema(run->base->ctx);
    run->definitions=json_object_new_array();
    if(run->definitions){
        freeze(run->definitions,all,project->schema(project->ctx),project_tool);
        if(background&&background->ctx)
            freeze(run->definitions,all,background->schema(background->ctx),dc_background_tool_known);
        freeze(run->definitions,all,dc_extension_tools_owned_schemas(extensions),NULL);
        if(mcp)freeze(run->definitions,all,dc_mcp_session_owned_schemas(mcp),NULL);
    }
    json_object_put(all);
    if(json_object_array_length(run->definitions))*out=(ah_tool_service){run,schema,check,call};
    return 1;
}
void dc_ptc_close(dc_ptc_run *run){json_object_put(run->definitions);}
