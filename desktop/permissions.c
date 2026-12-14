#include "permissions.h"
#include "persistent_shell.h"
#include "project_files.h"
#include <string.h>
#ifdef __APPLE__
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include "dunlin/compact/json.h"
#endif
typedef struct json_object J;
static const char *text(J *o,const char *key){J *v=NULL;if(!json_object_object_get_ex(o,key,&v)||!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static J *reply(int ok,const char *error,const char *mode){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(o,"error",json_object_new_string(error));if(mode){J *data=json_object_new_object();json_object_object_add(data,"mode",json_object_new_string(mode));json_object_object_add(o,"data",data);}return o;}
int dc_permissions_schema(dc_store *s){return sqlite3_exec(s->db,"CREATE TABLE IF NOT EXISTS chat_permission_modes(chat TEXT PRIMARY KEY,mode TEXT NOT NULL CHECK(mode IN('request','agent','full-access')));CREATE TABLE IF NOT EXISTS chat_shell_preferences(chat TEXT PRIMARY KEY,enabled INTEGER NOT NULL CHECK(enabled IN (0,1)));CREATE TRIGGER IF NOT EXISTS shell_preference_chat_delete AFTER DELETE ON chats BEGIN DELETE FROM chat_shell_preferences WHERE chat=OLD.id;END;CREATE TRIGGER IF NOT EXISTS permission_chat_delete AFTER DELETE ON chats BEGIN DELETE FROM chat_permission_modes WHERE chat=OLD.id;END;",NULL,NULL,NULL)==SQLITE_OK;}
/* Native settings live in the injected identity directory; never consult HOME.
 * Missing, malformed or untrusted file types fail closed to request approval. */
static const char *default_mode(dc_store *s){
 const char *mode="request";
#ifdef __APPLE__
 char path[4096],buffer[65537];
 int n=snprintf(path,sizeof path,"%s/settings.json",s->directory);
 if(n<0||(size_t)n>=sizeof path)return mode;
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
 if(fd<0)return mode;
 struct stat st;
 ssize_t used=0,got=0;
 if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_size>=0&&st.st_size<=65536){
  while(used<65537&&(got=read(fd,buffer+used,sizeof buffer-(size_t)used))>0)used+=got;
 }
 close(fd);
 if(got<0||used<=0||used>65536)return mode;
 J *root=dunlin_json_parse(buffer,(size_t)used),*general=NULL;
 if(json_object_is_type(root,json_type_object))json_object_object_get_ex(root,"general",&general);
 const char *value=json_object_is_type(general,json_type_object)?text(general,"defaultPermissionMode"):NULL;
 if(value&&!strcmp(value,"agent"))mode="agent";
 else if(value&&!strcmp(value,"full-access"))mode="full-access";
 json_object_put(root);
#else
 (void)s;
#endif
 return mode;
}
int dc_permissions_mode(dc_store *s,const char *chat,dunlin_permission_mode *mode){
 sqlite3_stmt *q=NULL;if(!s||!chat||!mode||sqlite3_prepare_v2(s->db,"SELECT COALESCE(p.mode,?2) FROM chats c LEFT JOIN chat_permission_modes p ON p.chat=c.id WHERE c.id=?1",-1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);sqlite3_bind_text(q,2,default_mode(s),-1,SQLITE_STATIC);int ok=sqlite3_step(q)==SQLITE_ROW&&dunlin_permission_mode_parse((const char*)sqlite3_column_text(q,0),mode);sqlite3_finalize(q);return ok;
}
int dc_permissions_shell_enabled(dc_store *s,const char *chat)
{
    sqlite3_stmt *q=NULL;
    if(sqlite3_prepare_v2(s->db,"SELECT enabled FROM chat_shell_preferences WHERE chat=?",-1,&q,NULL)!=SQLITE_OK)return 0;
    sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
    int enabled=sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0)==1;
    sqlite3_finalize(q);
    return enabled;
}

int dc_revoke_temporary_paths(dc_store *s,const char *chat)
{
    return s&&chat&&*chat&&strlen(chat)<=64&&dc_temporary_paths_revoke(s->temporary_paths,chat);
}

static J *shell_preferences(dc_store *s,const char *chat,const char *op,J *r)
{
    int supported=s->shell_pool!=NULL;
#ifdef __linux__
    if(s->lock<0)supported=1;
#endif
    int setting=!strcmp(op,"permissions.shell.set");
    if(setting){
        J *value=NULL;
        if(!s->shell_pool)return reply(0,"persistent_shell_unavailable",NULL);
        if(json_object_object_length(r)!=3||!json_object_object_get_ex(r,"enabled",&value)||
           !json_object_is_type(value,json_type_boolean))return reply(0,"invalid_request",NULL);
        int enabled=json_object_get_boolean(value);
        if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)
            return reply(0,"storage_error",NULL);
        sqlite3_stmt *q=NULL;
        const char *sql="INSERT OR REPLACE INTO chat_shell_preferences(chat,enabled) SELECT id,?2 FROM chats "
            "WHERE id=?1 AND (state IS NULL OR (json_valid(state) AND json_type(state,'$.active')='false' "
            "AND json_type(state,'$.pending') IS NULL))";
        int rc=sqlite3_prepare_v2(s->db,sql,-1,&q,NULL);
        if(rc==SQLITE_OK){
            sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
            sqlite3_bind_int(q,2,enabled);
            rc=sqlite3_step(q);
        }
        sqlite3_finalize(q);
        const char *error=rc!=SQLITE_DONE?"storage_error":sqlite3_changes(s->db)!=1?"active_turn":NULL;
        if(!error&&!enabled&&!dc_shell_drop_chat(s->shell_pool,chat))error="persistent_shell_busy";
        if(!error&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)!=SQLITE_OK)error="storage_error";
        if(error){
            sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
            return reply(0,error,NULL);
        }
    }else if(strcmp(op,"permissions.shell.get")||json_object_object_length(r)!=2)
        return reply(0,"invalid_request",NULL);
    J *out=reply(1,NULL,NULL),*data=json_object_new_object();
    json_object_object_add(data,"supported",json_object_new_boolean(supported));
    json_object_object_add(data,"enabled",json_object_new_boolean(supported&&dc_permissions_shell_enabled(s,chat)));
    json_object_object_add(out,"data",data);
    return out;
}
J *dc_permissions_request(dc_store *s,J *r){
 const char *op=text(r,"op"),*chat=text(r,"chat");dunlin_permission_mode mode;
 if(!chat||!*chat||strlen(chat)>64||!dc_permissions_mode(s,chat,&mode))return reply(0,"chat_missing",NULL);
 if(op&&!strncmp(op,"permissions.shell.",18))return shell_preferences(s,chat,op,r);
 if(!op)return reply(0,"invalid_request",NULL);
 if(!strcmp(op,"permissions.paths.revoke")){
    if(json_object_object_length(r)!=2)return reply(0,"invalid_request",NULL);
    int ok=dc_revoke_temporary_paths(s,chat);
    return reply(ok,ok?NULL:"temporary_paths_unavailable",NULL);
 }
 if(!strcmp(op,"permissions.get"))return reply(1,NULL,dunlin_permission_mode_name(mode));
 if(strcmp(op,"permissions.set")||json_object_object_length(r)!=3||!dunlin_permission_mode_parse(text(r,"mode"),&mode))return reply(0,"invalid_request",NULL);
 sqlite3_stmt *q=NULL;
 /* A single conditional write guards against a frozen/active turn. Native store
  * ownership serializes this call with run admission; no second writer allowed. */
 const char *sql="INSERT OR REPLACE INTO chat_permission_modes(chat,mode) SELECT id,?2 FROM chats WHERE id=?1 AND (state IS NULL OR (json_valid(state) AND json_type(state,'$.active')='false'))";
 if(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return reply(0,"storage_error",NULL);
 sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);sqlite3_bind_text(q,2,dunlin_permission_mode_name(mode),-1,SQLITE_STATIC);int rc=sqlite3_step(q),changed=sqlite3_changes(s->db);sqlite3_finalize(q);
 if(rc!=SQLITE_DONE)return reply(0,"storage_error",NULL);return changed?reply(1,NULL,dunlin_permission_mode_name(mode)):reply(0,"active_turn",NULL);
}
