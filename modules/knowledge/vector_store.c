#include "vector_store.h"
#include "index_outbox.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct json_object J;
typedef struct {
    char model[129], salt[33];
    sqlite3_int64 generation;
    int dimensions, enabled, paused;
} Model;
typedef struct {
    sqlite3_int64 number;
    char node[129], fingerprint[65], ticket[65];
    J *source;
} Work;

enum { MAX_VECTOR_DIMENSIONS=4096, MAX_VECTOR_HITS=20, MAX_VECTOR_CANDIDATES=256 };

static J *field(J *o,const char *key)
{
    return json_object_object_get(o,key);
}

static const char *string(J *o,const char *key)
{
    J *value=field(o,key);
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *text=json_object_get_string(value);
    return strlen(text)==(size_t)json_object_get_string_len(value)?text:NULL;
}

static J *reply(const char *error,J *data)
{
    J *reply=json_object_new_object();
    json_object_object_add(reply,"ok",json_object_new_boolean(!error));
    if(error)json_object_object_add(reply,"error",json_object_new_string(error));
    if(data)json_object_object_add(reply,"data",data);
    return reply;
}

static int execute(sqlite3 *db,const char *query)
{
    return sqlite3_exec(db,query,NULL,NULL,NULL)==SQLITE_OK;
}

static sqlite3_stmt *prepare(sqlite3 *db,const char *query)
{
    sqlite3_stmt *stmt=NULL;
    return sqlite3_prepare_v2(db,query,-1,&stmt,NULL)==SQLITE_OK?stmt:NULL;
}

static int done(sqlite3_stmt *stmt)
{
    int ok=stmt&&sqlite3_step(stmt)==SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

static int bind_text(sqlite3_stmt *stmt,int column,const char *value)
{
    return sqlite3_bind_text(stmt,column,value,-1,SQLITE_TRANSIENT)==SQLITE_OK;
}

int dc_knowledge_vector_schema(sqlite3 *db)
{
    return execute(db,
        "CREATE TABLE IF NOT EXISTS knowledge_vector_model(singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
        " name TEXT NOT NULL, dimensions INTEGER NOT NULL, generation INTEGER NOT NULL);"
        "INSERT OR IGNORE INTO knowledge_vector_model VALUES(1,'',0,0);"
        "CREATE TABLE IF NOT EXISTS knowledge_vectors(node TEXT PRIMARY KEY,generation INTEGER NOT NULL,"
        " fingerprint TEXT NOT NULL, coefficients TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS knowledge_vector_usage(singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
        " bytes INTEGER NOT NULL CHECK(bytes>=0),quota INTEGER NOT NULL CHECK(quota>0),"
        " sweep_after INTEGER NOT NULL,sweep_until INTEGER NOT NULL);"
        "INSERT INTO knowledge_vector_usage SELECT 1,"
        " (SELECT COALESCE(sum(length(CAST(coefficients AS BLOB))),0) FROM knowledge_vectors),67108864,0,0"
        " WHERE NOT EXISTS(SELECT 1 FROM knowledge_vector_usage WHERE singleton=1);"
        "CREATE TRIGGER IF NOT EXISTS knowledge_vector_count_insert AFTER INSERT ON knowledge_vectors BEGIN"
        " UPDATE knowledge_vector_usage SET bytes=bytes+length(CAST(NEW.coefficients AS BLOB)) WHERE singleton=1; END;"
        "CREATE TRIGGER IF NOT EXISTS knowledge_vector_count_update AFTER UPDATE OF coefficients ON knowledge_vectors BEGIN"
        " UPDATE knowledge_vector_usage SET bytes=bytes-length(CAST(OLD.coefficients AS BLOB))"
        " +length(CAST(NEW.coefficients AS BLOB)) WHERE singleton=1; END;"
        "CREATE TRIGGER IF NOT EXISTS knowledge_vector_count_delete AFTER DELETE ON knowledge_vectors BEGIN"
        " UPDATE knowledge_vector_usage SET bytes=bytes-length(CAST(OLD.coefficients AS BLOB)) WHERE singleton=1; END;"
        "CREATE TRIGGER IF NOT EXISTS knowledge_local_pause_epoch AFTER UPDATE OF paused ON knowledge_index_control"
        " WHEN OLD.paused<>NEW.paused BEGIN"
        " UPDATE knowledge_meta SET value=json_set(value,'$.epoch',CASE"
        " WHEN json_extract(value,'$.epoch') BETWEEN 0 AND 9223372036854775806"
        " THEN json_extract(value,'$.epoch')+1 ELSE -1 END) WHERE key='local_embedding'; END;");
}

static int load_model(sqlite3 *db,Model *model)
{
    sqlite3_stmt *stmt=prepare(db,
        "SELECT m.name,m.dimensions,m.generation,c.enabled,c.paused,s.value"
        " FROM knowledge_vector_model m,knowledge_index_control c,knowledge_meta s"
        " WHERE m.singleton=1 AND c.singleton=1 AND s.key='search_store'");
    int ok=stmt&&sqlite3_step(stmt)==SQLITE_ROW&&sqlite3_column_bytes(stmt,0)<(int)sizeof model->model
        &&sqlite3_column_bytes(stmt,5)==32;
    if(ok){
        snprintf(model->model,sizeof model->model,"%s",sqlite3_column_text(stmt,0));
        snprintf(model->salt,sizeof model->salt,"%s",sqlite3_column_text(stmt,5));
        model->dimensions=sqlite3_column_int(stmt,1);
        model->generation=sqlite3_column_int64(stmt,2);
        model->enabled=sqlite3_column_int(stmt,3);
        model->paused=sqlite3_column_int(stmt,4);
    }
    sqlite3_finalize(stmt);
    return ok;
}

static J *model_data(const Model *model)
{
    J *data=json_object_new_object();
    json_object_object_add(data,"model",json_object_new_string(model->model));
    json_object_object_add(data,"dimensions",json_object_new_int(model->dimensions));
    json_object_object_add(data,"generation",json_object_new_int64(model->generation));
    return data;
}

static J *usage(sqlite3 *db)
{
    sqlite3_stmt *stmt=prepare(db,"SELECT bytes,quota FROM knowledge_vector_usage WHERE singleton=1");
    J *data=NULL;
    if(stmt&&sqlite3_step(stmt)==SQLITE_ROW){
        sqlite3_int64 bytes=sqlite3_column_int64(stmt,0),quota=sqlite3_column_int64(stmt,1);
        data=json_object_new_object();
        json_object_object_add(data,"bytes",json_object_new_int64(bytes));
        json_object_object_add(data,"quota",json_object_new_int64(quota));
        json_object_object_add(data,"overQuota",json_object_new_boolean(bytes>quota));
    }
    sqlite3_finalize(stmt);
    return reply(data?NULL:"storage_error",data);
}

static J *set_quota(sqlite3 *db,J *request)
{
    J *value=field(request,"bytes");
    sqlite3_int64 limit=json_object_get_int64(value);
    if(!json_object_is_type(value,json_type_int)||limit<1||limit>4294967296LL)
        return reply("invalid_vector_quota",NULL);
    sqlite3_stmt *stmt=prepare(db,"UPDATE knowledge_vector_usage SET quota=?1 WHERE singleton=1");
    if(!stmt||sqlite3_bind_int64(stmt,1,limit)!=SQLITE_OK){sqlite3_finalize(stmt);return reply("storage_error",NULL);}
    return done(stmt)?usage(db):reply("storage_error",NULL);
}

static J *configure(sqlite3 *db,const Model *old,J *request)
{
    const char *name=string(request,"model");
    J *size=field(request,"dimensions");
    int64_t dimensions=json_object_get_int64(size);
    if(!name||!*name||strlen(name)>=sizeof old->model||
       strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:/@+")!=strlen(name)||
       !json_object_is_type(size,json_type_int)||dimensions<1||dimensions>MAX_VECTOR_DIMENSIONS)
        return reply("invalid_vector_model",NULL);
    if(!strcmp(old->model,name)&&old->dimensions==dimensions)return reply(NULL,model_data(old));
    sqlite3_stmt *stmt=prepare(db,"UPDATE knowledge_vector_model SET name=?1,dimensions=?2,"
        "generation=generation+1 WHERE singleton=1 AND generation<9223372036854775807");
    int bound=stmt&&bind_text(stmt,1,name)&&sqlite3_bind_int64(stmt,2,dimensions)==SQLITE_OK;
    if(!bound){sqlite3_finalize(stmt);return reply("storage_error",NULL);}
    if(!done(stmt)||sqlite3_changes(db)!=1||!execute(db,"DELETE FROM knowledge_vectors;"
        " UPDATE knowledge_vector_usage SET sweep_after=0,sweep_until=0 WHERE singleton=1;")||
       !dc_knowledge_outbox_rebuild(db))
        return reply("storage_error",NULL);
    Model now;
    return load_model(db,&now)?reply(NULL,model_data(&now)):reply("storage_error",NULL);
}

static J *local_settings(sqlite3 *db)
{
    sqlite3_stmt *q=prepare(db,"SELECT value FROM knowledge_meta WHERE key='local_embedding'");
    int rc=q?sqlite3_step(q):SQLITE_ERROR;
    J *settings=NULL;
    if(rc==SQLITE_ROW)settings=dunlin_json_parse((const char *)sqlite3_column_text(q,0),
                                                 (size_t)sqlite3_column_bytes(q,0));
    if(rc==SQLITE_DONE){
        settings=json_object_new_object();
        json_object_object_add(settings,"enabled",json_object_new_boolean(0));
        json_object_object_add(settings,"epoch",json_object_new_int64(0));
    }
    sqlite3_finalize(q);
    return settings;
}

static int identifier(const char *text,size_t max)
{
    return text&&*text&&strlen(text)<=max&&
        strspn(text,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:/@+")==strlen(text);
}

/* 只复用设置和用量的读取逻辑，不把向量请求分派器暴露给只读连接。
 * 调用方已开启快照，避免两次取值之间发生重建或换绑。 */
J *dc_vector_local_overview(sqlite3 *db)
{
    Model model;
    if(!db||sqlite3_get_autocommit(db)||!load_model(db,&model))return reply("storage_error",NULL);
    J *result=usage(db),*data=field(result,"data");
    if(!data)return result;
    J *settings=local_settings(db);
    if(!json_object_is_type(settings,json_type_object)||json_object_object_add(data,"settings",settings)){
        json_object_put(settings);
        json_object_put(result);
        return reply("storage_error",NULL);
    }
    return result;
}

static J *change_local_settings(sqlite3 *db,const Model *model,J *request)
{
    J *enabled=field(request,"enabled");
    if(!json_object_is_type(enabled,json_type_boolean))return reply("invalid_local_embedding",NULL);
    int active=json_object_get_boolean(enabled);
    const char *wire=string(request,"wireModel"),*version=string(request,"version");
    J *port_field=field(request,"port"),*dims_field=field(request,"dimensions"),*v6=field(request,"ipv6");
    int64_t port=json_object_get_int64(port_field),dims=json_object_get_int64(dims_field);
    if(active&&(!identifier(wire,128)||!identifier(version,128)||
       !json_object_is_type(port_field,json_type_int)||port<1||port>65535||
       !json_object_is_type(dims_field,json_type_int)||dims<1||dims>MAX_VECTOR_DIMENSIONS||
       !json_object_is_type(v6,json_type_boolean)))return reply("invalid_local_embedding",NULL);
    J *requires_bearer=field(request,"requiresBearer");
    if(requires_bearer&&!json_object_is_type(requires_bearer,json_type_boolean))
        return reply("invalid_local_embedding",NULL);
    int expected_fields=active?(requires_bearer?8:7):2;
    if(json_object_object_length(request)!=expected_fields)return reply("invalid_local_embedding",NULL);
    J *settings=local_settings(db);
    if(!settings)return reply("storage_error",NULL);
    int64_t epoch=json_object_get_int64(field(settings,"epoch"));
    if(epoch<0||epoch==INT64_MAX){json_object_put(settings);return reply("storage_error",NULL);}

    if(active){
        char basis[320],binding[71]="local/";
        int n=snprintf(basis,sizeof basis,"%lld %d %lld %s %s",(long long)port,
                       json_object_get_boolean(v6),(long long)dims,wire,version);
        if(n<0||(size_t)n>=sizeof basis){json_object_put(settings);return reply("invalid_local_embedding",NULL);}
        dc_sha256(basis,(size_t)n,binding+6);
        J *config=json_object_new_object();
        json_object_object_add(config,"model",json_object_new_string(binding));
        json_object_object_add(config,"dimensions",json_object_get(dims_field));
        J *configured=configure(db,model,config);
        json_object_put(config);
        if(!json_object_get_boolean(field(configured,"ok"))){json_object_put(settings);return configured;}
        J *data=field(configured,"data");
        json_object_object_add(settings,"model",json_object_get(field(data,"model")));
        json_object_object_add(settings,"generation",json_object_get(field(data,"generation")));
        json_object_object_add(settings,"dimensions",json_object_get(dims_field));
        json_object_object_add(settings,"port",json_object_get(port_field));
        json_object_object_add(settings,"ipv6",json_object_get(v6));
        json_object_object_add(settings,"wireModel",json_object_new_string(wire));
        json_object_object_add(settings,"version",json_object_new_string(version));
        if(requires_bearer)json_object_object_add(settings,"requiresBearer",json_object_get(requires_bearer));
        else json_object_object_del(settings,"requiresBearer");
        json_object_put(configured);
    }
    json_object_object_add(settings,"enabled",json_object_get(enabled));
    json_object_object_add(settings,"epoch",json_object_new_int64(epoch+1));
    sqlite3_stmt *q=prepare(db,"INSERT OR REPLACE INTO knowledge_meta VALUES('local_embedding',?1)");
    if(!q||!bind_text(q,1,json_object_to_json_string_ext(settings,JSON_C_TO_STRING_PLAIN))){
        sqlite3_finalize(q);
        json_object_put(settings);
        return reply("storage_error",NULL);
    }
    if(!done(q)){json_object_put(settings);return reply("storage_error",NULL);}
    return reply(NULL,settings);
}

static int local_binding_allowed(sqlite3 *db,const Model *model,J *request)
{
    J *settings=local_settings(db),*epoch=field(request,"epoch");
    const char *name=string(settings,"model");
    int64_t supplied=json_object_get_int64(epoch);
    int allowed=json_object_get_boolean(field(settings,"enabled"))&&name&&
        !strcmp(name,model->model)&&json_object_get_int64(field(settings,"generation"))==model->generation&&
        json_object_is_type(epoch,json_type_int)&&supplied>0&&supplied==json_object_get_int64(field(settings,"epoch"));
    json_object_put(settings);
    return allowed;
}

static void fingerprint(J *source,char digest[65])
{
    if(!source){digest[0]='\0';return;}
    const char *wire=json_object_to_json_string_ext(source,JSON_C_TO_STRING_PLAIN);
    dc_sha256(wire,strlen(wire),digest);
}

/* 1 means work found, 0 means absent, -1 means storage failure. */
static int load_work(sqlite3 *db,const Model *model,sqlite3_int64 job,
                     dc_vector_source_fn resolve,void *context,Work *work)
{
    sqlite3_stmt *stmt=prepare(db,job?"SELECT job,node FROM knowledge_index_outbox WHERE job=?1":
                                    "SELECT job,node FROM knowledge_index_outbox ORDER BY job LIMIT 1");
    int rc=stmt&&(!job||sqlite3_bind_int64(stmt,1,job)==SQLITE_OK)?sqlite3_step(stmt):SQLITE_ERROR;
    if(rc==SQLITE_ROW&&sqlite3_column_bytes(stmt,1)<(int)sizeof work->node){
        work->number=sqlite3_column_int64(stmt,0);
        snprintf(work->node,sizeof work->node,"%s",sqlite3_column_text(stmt,1));
    }else if(rc==SQLITE_ROW)rc=SQLITE_ERROR;
    sqlite3_finalize(stmt);
    if(rc!=SQLITE_ROW)return rc==SQLITE_DONE?0:-1;
    work->source=resolve(context,work->node);
    fingerprint(work->source,work->fingerprint);
    char basis[256];
    int len=snprintf(basis,sizeof basis,"%s:%lld:%lld:%s",model->salt,(long long)model->generation,
                     (long long)work->number,work->fingerprint);
    dc_sha256(basis,(size_t)len,work->ticket);
    return 1;
}

static J *next(sqlite3 *db,const Model *model,dc_vector_source_fn resolve,void *context)
{
    Work work={0};
    int found=load_work(db,model,0,resolve,context,&work);
    if(found<0)return reply("storage_error",NULL);
    if(!found)return reply(NULL,json_object_new_object());
    J *data=model_data(model);
    json_object_object_add(data,"job",json_object_new_int64(work.number));
    json_object_object_add(data,"node",json_object_new_string(work.node));
    json_object_object_add(data,"ticket",json_object_new_string(work.ticket));
    json_object_object_add(data,"remove",json_object_new_boolean(!work.source));
    if(work.source)json_object_object_add(data,"text",json_object_get(field(work.source,"text")));
    json_object_put(work.source);
    return reply(NULL,data);
}

static int valid_vector(J *values,int dimensions)
{
    if(!json_object_is_type(values,json_type_array)||(int)json_object_array_length(values)!=dimensions)return 0;
    int nonzero=0;
    for(int index=0;index<dimensions;index++){
        J *value=json_object_array_get_idx(values,(size_t)index);
        if(!json_object_is_type(value,json_type_double)&&!json_object_is_type(value,json_type_int))return 0;
        double number=json_object_get_double(value);
        if(!isfinite(number))return 0;
        nonzero|=number!=0.0;
    }
    return nonzero;
}

/* Scaling before normalizing keeps finite coefficients near either limit of
 * double precision comparable without overflowing a square or underflowing a norm. */
static int unit_vector(J *values,int dimensions,double *unit)
{
    if(dimensions<1||dimensions>MAX_VECTOR_DIMENSIONS||!valid_vector(values,dimensions))return 0;
    double scale=0.0;
    for(int i=0;i<dimensions;i++){
        unit[i]=json_object_get_double(json_object_array_get_idx(values,(size_t)i));
        if(fabs(unit[i])>scale)scale=fabs(unit[i]);
    }
    double norm=0.0;
    for(int i=0;i<dimensions;i++){
        unit[i]/=scale;
        norm+=unit[i]*unit[i];
    }
    norm=sqrt(norm);
    for(int i=0;i<dimensions;i++)unit[i]/=norm;
    return 1;
}

/* The caller rolls back on quota or storage failure, preserving both the
 * previous vector and the unacknowledged job. */
static const char *publish(sqlite3 *db,const Model *model,const Work *work,J *values)
{
    sqlite3_stmt *stmt=prepare(db,"DELETE FROM knowledge_vectors WHERE node=?1");
    if(!stmt||!bind_text(stmt,1,work->node)){sqlite3_finalize(stmt);return "storage_error";}
    if(!done(stmt))return "storage_error";
    if(work->source){
        stmt=prepare(db,"INSERT INTO knowledge_vectors(node,generation,fingerprint,coefficients)"
            " SELECT ?1,?2,?3,?4 FROM knowledge_vector_usage WHERE singleton=1"
            " AND bytes+length(CAST(?4 AS BLOB))<=quota");
        int bound=stmt&&bind_text(stmt,1,work->node)&&sqlite3_bind_int64(stmt,2,model->generation)==SQLITE_OK&&
            bind_text(stmt,3,work->fingerprint)&&bind_text(stmt,4,json_object_to_json_string_ext(values,JSON_C_TO_STRING_PLAIN));
        if(!bound){sqlite3_finalize(stmt);return "storage_error";}
        if(!done(stmt))return "storage_error";
        if(sqlite3_changes(db)!=1)return "vector_quota_exceeded";
    }
    stmt=prepare(db,"DELETE FROM knowledge_index_outbox WHERE job=?1");
    if(!stmt||sqlite3_bind_int64(stmt,1,work->number)!=SQLITE_OK){sqlite3_finalize(stmt);return "storage_error";}
    return done(stmt)&&sqlite3_changes(db)==1?NULL:"storage_error";
}

static J *commit(sqlite3 *db,const Model *model,J *request,dc_vector_source_fn resolve,void *context)
{
    J *job=field(request,"job"),*values=field(request,"vector");
    const char *ticket=string(request,"ticket");
    sqlite3_int64 number=json_object_get_int64(job);
    if(!ticket||strlen(ticket)!=64||!json_object_is_type(job,json_type_int)||number<=0||
       json_object_get_uint64(job)>INT64_MAX)
        return reply("invalid_vector_job",NULL);
    Work work={0};
    int found=load_work(db,model,number,resolve,context,&work);
    const char *error=NULL;
    if(found<0)error="storage_error";
    else if(!found||strcmp(ticket,work.ticket))error="stale_vector_job";
    else if(work.source?!valid_vector(values,model->dimensions):values!=NULL)error="invalid_vector";
    else error=publish(db,model,&work,values);
    json_object_put(work.source);
    return reply(error,error?NULL:json_object_new_object());
}

static J *read_vector(sqlite3 *db,const Model *model,J *request,dc_vector_source_fn resolve,
                      dc_vector_scope_fn check_scope,void *context)
{
    const char *node=string(request,"node"),*scope=string(request,"scope"),*scope_id=string(request,"scopeID");
    if(!node||!*node||strlen(node)>128||!check_scope(context,scope,scope_id))return reply("invalid_vector_scope",NULL);
    J *source=resolve(context,node);
    const char *source_scope=string(source,"scope"),*source_id=string(source,"scopeID");
    if(!source_scope||!source_id||
       (strcmp(source_scope,"global")&&(strcmp(scope,source_scope)||strcmp(scope_id,source_id)))){
        json_object_put(source);
        return reply("vector_not_found",NULL);
    }
    char digest[65];
    fingerprint(source,digest);
    json_object_put(source);
    sqlite3_stmt *stmt=prepare(db,
        "SELECT coefficients FROM knowledge_vectors WHERE node=?1 AND generation=?2 AND fingerprint=?3"
        " AND NOT EXISTS(SELECT 1 FROM knowledge_index_outbox WHERE node=?1)");
    int rc=stmt&&bind_text(stmt,1,node)&&sqlite3_bind_int64(stmt,2,model->generation)==SQLITE_OK&&
        bind_text(stmt,3,digest)?sqlite3_step(stmt):SQLITE_ERROR;
    J *values=rc==SQLITE_ROW?dunlin_json_parse((const char *)sqlite3_column_text(stmt,0),
                                             (size_t)sqlite3_column_bytes(stmt,0)):NULL;
    sqlite3_finalize(stmt);
    if(rc==SQLITE_DONE)return reply("vector_not_found",NULL);
    if(rc!=SQLITE_ROW||!valid_vector(values,model->dimensions)){
        json_object_put(values);
        return reply("storage_error",NULL);
    }
    J *data=model_data(model);
    json_object_object_add(data,"vector",values);
    return reply(NULL,data);
}

typedef struct {J *source;double score;} RankedVector;

static void retain_hit(RankedVector *hits,int *count,int limit,J *source,double score)
{
    const char *id=string(source,"id");
    int position=0;
    while(position<*count){
        RankedVector next=hits[position];
        if(score>next.score||(score==next.score&&strcmp(id,string(next.source,"id"))<0))break;
        position++;
    }
    if(position>=limit){json_object_put(source);return;}
    if(*count==limit)json_object_put(hits[limit-1].source);
    else (*count)++;
    for(int i=*count-1;i>position;i--)hits[i]=hits[i-1];
    hits[position]=(RankedVector){source,score};
}

/* The bound is on ranked candidates. Scope/policy filtering and the pending
 * join run before that bound, and canonical source validation precedes scoring. */
static J *search_vectors(sqlite3 *db,const Model *model,J *request,dc_vector_source_fn resolve,
                         dc_vector_scope_fn check_scope,void *context,int local,const char *project)
{
    const char *name=string(request,"model"),*scope=string(request,"scope"),*scope_id=string(request,"scopeID");
    const char *kind=string(request,"kind");
    J *generation=field(request,"generation"),*limit_value=field(request,"limit");
    int64_t limit=limit_value?json_object_get_int64(limit_value):(local?MAX_VECTOR_HITS:8);
    if(!name||strcmp(name,model->model)||!json_object_is_type(generation,json_type_int)||
       json_object_get_int64(generation)!=model->generation||json_object_get_uint64(generation)>INT64_MAX)
        return reply("stale_vector_model",NULL);
    if(!check_scope(context,scope,scope_id))return reply("invalid_vector_scope",NULL);
    if((field(request,"kind")&&(!kind||(strcmp(kind,"chunk")&&strcmp(kind,"memory"))))||
       (limit_value&&!json_object_is_type(limit_value,json_type_int))||limit<1||limit>MAX_VECTOR_HITS)
        return reply("invalid_vector_search_options",NULL);
    double query[MAX_VECTOR_DIMENSIONS],candidate[MAX_VECTOR_DIMENSIONS];
    if(!unit_vector(field(request,"vector"),model->dimensions,query))return reply("invalid_vector",NULL);

    sqlite3_stmt *stmt=prepare(db,
        "SELECT v.node,v.fingerprint,v.coefficients FROM knowledge_vectors v JOIN graph_nodes n ON n.id=v.node"
        " WHERE v.generation=?1 AND n.owner=(SELECT value FROM knowledge_meta WHERE key='owner')"
        " AND n.state='active' AND (n.scope='global' OR (n.scope=?2 AND n.scope_id=?3)"
        " OR (?6<>'' AND n.scope='project' AND n.scope_id=?6))"
        " AND (?4='' OR n.kind=?4)"
        " AND (n.kind='chunk' OR (n.kind='memory' AND json_extract(n.body,'$.status')='confirmed'"
        " AND (COALESCE(json_extract(n.body,'$.expiresAt'),0)=0 OR json_extract(n.body,'$.expiresAt')>unixepoch())"
        " AND NOT EXISTS(SELECT 1 FROM paused_memory_sources p WHERE p.chat=n.source_chat)))"
        " AND NOT EXISTS(SELECT 1 FROM knowledge_index_outbox o WHERE o.node=n.id)"
        " ORDER BY v.rowid DESC LIMIT ?5");
    int bound=stmt&&sqlite3_bind_int64(stmt,1,model->generation)==SQLITE_OK&&bind_text(stmt,2,scope)&&
        bind_text(stmt,3,scope_id)&&bind_text(stmt,4,kind?kind:"")&&
        sqlite3_bind_int(stmt,5,MAX_VECTOR_CANDIDATES+1)==SQLITE_OK&&bind_text(stmt,6,project?project:"");
    int rc=SQLITE_ERROR,visited=0,count=0,partial=0,matched=0;
    RankedVector hits[MAX_VECTOR_HITS];
    while(bound&&(rc=sqlite3_step(stmt))==SQLITE_ROW){
        if(visited==MAX_VECTOR_CANDIDATES){partial=1;break;}
        visited++;
        const char *id=(const char *)sqlite3_column_text(stmt,0);
        J *source=resolve(context,id);
        if(!source)continue;
        const char *source_id=string(source,"id");
        if(!source_id||strcmp(source_id,id)){json_object_put(source);continue;}
        char digest[65];
        fingerprint(source,digest);
        if(strcmp(digest,(const char *)sqlite3_column_text(stmt,1))){
            json_object_put(source);
            continue;
        }
        J *values=dunlin_json_parse((const char *)sqlite3_column_text(stmt,2),(size_t)sqlite3_column_bytes(stmt,2));
        int valid=unit_vector(values,model->dimensions,candidate);
        json_object_put(values);
        if(!valid){json_object_put(source);continue;}
        double score=0.0;
        for(int i=0;i<model->dimensions;i++)score+=query[i]*candidate[i];
        if(score>0.0){
            matched++;
            retain_hit(hits,&count,(int)limit,source,score>1.0?1.0:score);
        }else json_object_put(source);
    }
    sqlite3_finalize(stmt);
    int indexing=0,ok=partial||rc==SQLITE_DONE;
    if(ok){
        stmt=prepare(db,"SELECT scan_after<scan_until OR EXISTS(SELECT 1 FROM knowledge_index_outbox)"
                          " FROM knowledge_index_control WHERE singleton=1");
        ok=stmt&&sqlite3_step(stmt)==SQLITE_ROW;
        if(ok)indexing=sqlite3_column_int(stmt,0);
        sqlite3_finalize(stmt);
    }
    if(!ok){
        for(int i=0;i<count;i++)json_object_put(hits[i].source);
        return reply("storage_error",NULL);
    }
    J *data=model_data(model),*rows=json_object_new_array();
    for(int i=0;i<count;i++){
        json_object_object_add(hits[i].source,"score",json_object_new_double(hits[i].score));
        json_object_array_add(rows,hits[i].source);
    }
    json_object_object_add(data,"rows",rows);
    json_object_object_add(data,"partial",json_object_new_boolean(partial));
    json_object_object_add(data,"indexing",json_object_new_boolean(indexing));
    if(local)json_object_object_add(data,"moreMatches",json_object_new_boolean(matched>limit));
    return reply(NULL,data);
}

J *dc_vector_local_query(sqlite3 *db,J *request,dc_vector_source_fn source,
                         dc_vector_scope_fn scope,void *context,const char *project)
{
    Model model;
    if(!load_model(db,&model))return reply("storage_error",NULL);
    if(request){
        if(!model.enabled||model.paused||!local_binding_allowed(db,&model,request))
            return reply("stale_vector_model",NULL);
        return search_vectors(db,&model,request,source,scope,context,1,project);
    }
    J *settings=local_settings(db);
    if(!settings)return reply("storage_error",NULL);
    const char *name=string(settings,"model");
    if(!model.enabled||model.paused||!name||strcmp(name,model.model)||
       json_object_get_int64(field(settings,"generation"))!=model.generation||
       json_object_get_int64(field(settings,"epoch"))<=0||
       !json_object_get_boolean(field(settings,"enabled"))){
        json_object_put(settings);
        settings=json_object_new_object();
        json_object_object_add(settings,"enabled",json_object_new_boolean(0));
    }
    return reply(NULL,settings);
}

static J *sweep(sqlite3 *db,const Model *model,J *request,dc_vector_source_fn resolve,void *context)
{
    enum { MAX_SWEEP=64 };
    J *value=field(request,"limit");
    sqlite3_int64 limit=value?json_object_get_int64(value):32;
    if((value&&!json_object_is_type(value,json_type_int))||limit<1||limit>MAX_SWEEP)
        return reply("invalid_vector_sweep_limit",NULL);
    struct {
        sqlite3_int64 row,generation;
        char node[129],fingerprint[65];
    } rows[MAX_SWEEP];
    sqlite3_stmt *stmt=prepare(db,"SELECT sweep_after,CASE WHEN sweep_after>0 THEN sweep_until"
        " ELSE (SELECT COALESCE(max(rowid),0) FROM knowledge_vectors) END"
        " FROM knowledge_vector_usage WHERE singleton=1");
    if(!stmt||sqlite3_step(stmt)!=SQLITE_ROW){sqlite3_finalize(stmt);return reply("storage_error",NULL);}
    sqlite3_int64 after=sqlite3_column_int64(stmt,0),until=sqlite3_column_int64(stmt,1);
    sqlite3_finalize(stmt);
    stmt=prepare(db,"SELECT rowid,node,fingerprint,generation FROM knowledge_vectors"
        " WHERE rowid>?1 AND rowid<=?2 ORDER BY rowid LIMIT ?3");
    int count=0,rc=SQLITE_ERROR;
    if(stmt&&sqlite3_bind_int64(stmt,1,after)==SQLITE_OK&&sqlite3_bind_int64(stmt,2,until)==SQLITE_OK&&
       sqlite3_bind_int64(stmt,3,limit)==SQLITE_OK){
        while((rc=sqlite3_step(stmt))==SQLITE_ROW){
            if(sqlite3_column_bytes(stmt,1)>128||sqlite3_column_bytes(stmt,2)!=64){rc=SQLITE_ERROR;break;}
            rows[count].row=sqlite3_column_int64(stmt,0);
            rows[count].generation=sqlite3_column_int64(stmt,3);
            snprintf(rows[count].node,sizeof rows[count].node,"%s",sqlite3_column_text(stmt,1));
            snprintf(rows[count].fingerprint,sizeof rows[count].fingerprint,"%s",sqlite3_column_text(stmt,2));
            count++;
        }
    }
    sqlite3_finalize(stmt);
    if(rc!=SQLITE_DONE)return reply("storage_error",NULL);
    int removed=0;
    for(int i=0;i<count;i++){
        J *source=resolve(context,rows[i].node);
        char digest[65];
        fingerprint(source,digest);
        json_object_put(source);
        if(rows[i].generation==model->generation&&!strcmp(digest,rows[i].fingerprint))continue;
        stmt=prepare(db,"DELETE FROM knowledge_vectors WHERE rowid=?1");
        if(!stmt||sqlite3_bind_int64(stmt,1,rows[i].row)!=SQLITE_OK){sqlite3_finalize(stmt);return reply("storage_error",NULL);}
        if(!done(stmt))return reply("storage_error",NULL);
        removed+=sqlite3_changes(db);
    }
    after=count==limit?rows[count-1].row:0;
    stmt=prepare(db,"UPDATE knowledge_vector_usage SET sweep_after=?1,sweep_until=?2 WHERE singleton=1");
    if(!stmt||sqlite3_bind_int64(stmt,1,after)!=SQLITE_OK||sqlite3_bind_int64(stmt,2,after?until:0)!=SQLITE_OK){
        sqlite3_finalize(stmt);
        return reply("storage_error",NULL);
    }
    if(!done(stmt))return reply("storage_error",NULL);
    J *data=json_object_new_object();
    json_object_object_add(data,"visited",json_object_new_int(count));
    json_object_object_add(data,"removed",json_object_new_int(removed));
    json_object_object_add(data,"after",json_object_new_int64(after));
    return reply(NULL,data);
}

J *dc_vector_request(sqlite3 *db,J *request,dc_vector_source_fn resolve,dc_vector_scope_fn check_scope,void *context)
{
    const char *op=string(request,"op");
    if(!op)return reply("invalid_vector_operation",NULL);
    int selecting=!strcmp(op,"configure"),settling=!strcmp(op,"commit");
    int local_next=!strcmp(op,"local.next"),local_commit=!strcmp(op,"local.commit");
    int local_config=!strcmp(op,"local.configure"),local_status=!strcmp(op,"local.settings");
    int fetching=!strcmp(op,"next")||local_next,reading=!strcmp(op,"read");
    int searching=!strcmp(op,"search");
    int setting_quota=!strcmp(op,"quota"),reading_usage=!strcmp(op,"usage");
    int sweeping=!strcmp(op,"sweep");
    if(!selecting&&!settling&&!fetching&&!reading&&!searching&&!setting_quota&&!reading_usage&&!sweeping&&
       !local_config&&!local_status&&!local_commit)
        return reply("invalid_vector_operation",NULL);
    if(!execute(db,selecting||settling||setting_quota||sweeping||local_config||local_commit?"BEGIN IMMEDIATE":"BEGIN"))
        return reply("storage_error",NULL);
    Model model;
    J *result;
    if(setting_quota)result=set_quota(db,request);
    else if(reading_usage)result=usage(db);
    else if(!load_model(db,&model))result=reply("storage_error",NULL);
    else if(local_status){
        J *settings=local_settings(db);
        result=reply(settings?NULL:"storage_error",settings);
    }
    else if(local_config)result=change_local_settings(db,&model,request);
    else if((local_next||local_commit)&&!local_binding_allowed(db,&model,request))result=reply("stale_vector_job",NULL);
    else if(selecting)result=configure(db,&model,request);
    else if(!model.enabled||!model.dimensions)result=reply("vector_model_not_configured",NULL);
    else if(sweeping)result=sweep(db,&model,request,resolve,context);
    else if(reading)result=read_vector(db,&model,request,resolve,check_scope,context);
    else if(searching)result=search_vectors(db,&model,request,resolve,check_scope,context,0,NULL);
    else if(model.paused)result=reply("knowledge_index_paused",NULL);
    else if(fetching)result=next(db,&model,resolve,context);
    else result=commit(db,&model,request,resolve,context);
    if(!json_object_get_boolean(field(result,"ok"))){execute(db,"ROLLBACK");return result;}
    if(execute(db,"COMMIT"))return result;
    execute(db,"ROLLBACK");
    json_object_put(result);
    return reply("storage_error",NULL);
}
