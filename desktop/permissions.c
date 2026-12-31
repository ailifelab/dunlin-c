#include "permissions.h"
#include "persistent_shell.h"
#include "project_files.h"
#include <string.h>
#ifdef __APPLE__
#include "workspace_commands.h"
#include <errno.h>
#endif
#if defined(__APPLE__) || defined(__linux__)
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include "dunlin/compact/json.h"
#endif
typedef struct json_object J;
static const char *text(J *o,const char *key){J *v=NULL;if(!json_object_object_get_ex(o,key,&v)||!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static J *reply(int ok,const char *error,const char *mode){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(o,"error",json_object_new_string(error));if(mode){J *data=json_object_new_object();json_object_object_add(data,"mode",json_object_new_string(mode));json_object_object_add(o,"data",data);}return o;}
int dc_permissions_schema(dc_store *s){
 return sqlite3_exec(s->db,
  "CREATE TABLE IF NOT EXISTS chat_permission_modes(chat TEXT PRIMARY KEY,mode TEXT NOT NULL CHECK(mode IN('request','agent','full-access')));"
#ifdef __linux__
  "CREATE TABLE IF NOT EXISTS local_chat_default(singleton INTEGER PRIMARY KEY CHECK(singleton=1),mode TEXT NOT NULL CHECK(mode IN('request','agent','full-access')));"
#endif
  "CREATE TABLE IF NOT EXISTS chat_shell_preferences(chat TEXT PRIMARY KEY,enabled INTEGER NOT NULL CHECK(enabled IN (0,1)));"
  "CREATE TRIGGER IF NOT EXISTS shell_preference_chat_delete AFTER DELETE ON chats BEGIN DELETE FROM chat_shell_preferences WHERE chat=OLD.id;END;"
  "CREATE TRIGGER IF NOT EXISTS permission_chat_delete AFTER DELETE ON chats BEGIN DELETE FROM chat_permission_modes WHERE chat=OLD.id;END;",
  NULL,NULL,NULL)==SQLITE_OK;
}
#ifdef __APPLE__
/* 旧设置可能只存有审批模式。只为明确保存了合法模式的旧对象补缺，
 * 不修复类型错误，也不把空对象或损坏配置当成第一次启动。 */
int dc_macos_complete_preferences(J *root){
 if(!json_object_is_type(root,json_type_object))return 0;
 J *general=NULL,*v=NULL;
 json_object_object_get_ex(root,"general",&general);
 const char *mode=json_object_is_type(general,json_type_object)?text(general,"defaultPermissionMode"):NULL;
 int legacy=mode&&(!strcmp(mode,"request")||!strcmp(mode,"agent")||!strcmp(mode,"full-access"));
 static const char *const names[]={"profileID","theme","showReasoning"};
 for(unsigned i=0;i<3;i++){
  if(json_object_object_get_ex(root,names[i],&v)){
   if(i==2?!json_object_is_type(v,json_type_boolean):!text(root,names[i]))return 0;
   continue;
  }
  if(!legacy)return 0;
  v=i==2?json_object_new_boolean(0):json_object_new_string(i?"system":"");
  if(!v||json_object_object_add(root,names[i],v)!=0){json_object_put(v);return 0;}
 }
 return 1;
}

static J *mac_preferences(const char *directory,int defaults,int require_private){
 if(!directory||!*directory)return NULL;
 int dir=open(directory,O_DIRECTORY|O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
 if(dir<0)return NULL;
 int fd=openat(dir,"settings.json",O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
 int missing=fd<0&&errno==ENOENT;
 close(dir);
 if(fd<0){
  static const char initial[]="{\"profileID\":\"\",\"theme\":\"system\",\"showReasoning\":false}";
  return missing&&defaults?dunlin_json_parse(initial,sizeof initial-1):NULL;
 }
 char buffer[65537];
 struct stat st;
 ssize_t used=0,got=0;
 if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid()&&st.st_nlink==1&&
    !(st.st_mode&0022)&&(!require_private||!(st.st_mode&0077))&&st.st_size>0&&st.st_size<=65536){
  while(used<65537){
   got=read(fd,buffer+used,sizeof buffer-(size_t)used);
   if(got<0&&errno==EINTR)continue;
   if(got<=0)break;
   used+=got;
  }
 }
 close(fd);
 if(got<0||used<=0||used>65536||used!=st.st_size)return NULL;
 J *root=dunlin_json_parse(buffer,(size_t)used);
 if(dc_macos_complete_preferences(root))return root;
 json_object_put(root);
 return NULL;
}

char *dc_read_macos_preferences(const char *directory,int require_private){
 J *root=mac_preferences(directory,!require_private,require_private);
 const char *wire=root?json_object_to_json_string_ext(root,JSON_C_TO_STRING_PLAIN):NULL;
 char *result=wire?strdup(wire):NULL;
 json_object_put(root);
 return result;
}
#endif

/* 只读宿主指定的身份目录，不能使用 HOME。缺失、损坏和不可信类型均回落逐次询问。 */
const char *dc_permissions_default(const char *directory){
 const char *mode="request";
#ifdef __APPLE__
 J *root=mac_preferences(directory,0,0),*general=NULL;
 if(json_object_is_type(root,json_type_object))json_object_object_get_ex(root,"general",&general);
 const char *value=json_object_is_type(general,json_type_object)?text(general,"defaultPermissionMode"):NULL;
 if(value&&!strcmp(value,"agent"))mode="agent";
 else if(value&&!strcmp(value,"full-access"))mode="full-access";
 json_object_put(root);
#else
 (void)directory;
#endif
 return mode;
}
int dc_permissions_resolve(dc_store *s,const char *chat,const char *fallback,dunlin_permission_mode *mode){
 sqlite3_stmt *q=NULL;if(!s||!chat||!mode||sqlite3_prepare_v2(s->db,"SELECT COALESCE(p.mode,?2) FROM chats c LEFT JOIN chat_permission_modes p ON p.chat=c.id WHERE c.id=?1",-1,&q,NULL)!=SQLITE_OK)return 0;
 const char *value=fallback?fallback:dc_permissions_default(s->directory);
 int ok=sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
        sqlite3_bind_text(q,2,value,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW&&
        dunlin_permission_mode_parse((const char*)sqlite3_column_text(q,0),mode);
 sqlite3_finalize(q);return ok;
}
int dc_permissions_mode(dc_store *s,const char *chat,dunlin_permission_mode *mode){
 return dc_permissions_resolve(s,chat,NULL,mode);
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

/* 在线请求不能把存储故障误读为关闭。无偏好行才使用默认的关闭值。 */
static int shell_matches(dc_store *s,const char *chat,int enabled){
    sqlite3_stmt *q=NULL;
    int ok=sqlite3_prepare_v2(s->db,
        "SELECT COALESCE((SELECT enabled FROM chat_shell_preferences WHERE chat=?1),0) "
        "FROM chats WHERE id=?1",-1,&q,NULL)==SQLITE_OK&&
        sqlite3_bind_text(q,1,chat,-1,SQLITE_STATIC)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW&&
        sqlite3_column_type(q,0)==SQLITE_INTEGER&&sqlite3_column_int64(q,0)==enabled;
    sqlite3_finalize(q);
    return ok;
}

/* 本地界面和独占写者保留原设置入口。在线关闭另须在同一写事务内核对身份及预期值。 */
static const char *save_shell_preference(dc_store *s,const char *chat,int enabled,
                                         const char *principal,int expected){
    if(sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return "storage_error";
    const char *error=NULL;
    if(expected>=0&&(enabled||dc_identity_access_error(s,principal)||!shell_matches(s,chat,expected)))
        error="shell_preference_changed";
    if(!error){
        sqlite3_stmt *q=NULL;
        const char *sql="INSERT OR REPLACE INTO chat_shell_preferences(chat,enabled) SELECT id,?2 FROM chats "
            "WHERE id=?1 AND (state IS NULL OR (json_valid(state) AND json_type(state,'$.active')='false' "
            "AND json_type(state,'$.pending') IS NULL))";
        int ok=sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK&&
            sqlite3_bind_text(q,1,chat,-1,SQLITE_STATIC)==SQLITE_OK&&
            sqlite3_bind_int(q,2,enabled)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE;
        sqlite3_finalize(q);
        if(!ok)error="storage_error";
        else if(sqlite3_changes(s->db)!=1)error="active_turn";
        else if(expected>=0&&!shell_matches(s,chat,0))error="storage_error";
    }
    if(!error&&!enabled&&!dc_shell_drop_chat(s->shell_pool,chat))error="persistent_shell_busy";
    if(!error&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)!=SQLITE_OK)error="storage_error";
    if(error)sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
    return error;
}

#ifdef __APPLE__
static int shell_available(dc_store *s){
    /* 只读视图没有会话池，不能因此误报签名应用不支持。写宿主还须持有真实池。
     * 与执行路径复用同一个本机助手签名核验，不用已保存的偏好推断运行状态。 */
    return s&&(s->shell_pool||s->lock<0)&&dc_workspace_local_command_available();
}
#endif

static J *shell_preferences(dc_store *s,const char *chat,const char *op,J *r)
{
    int supported=s->shell_pool!=NULL;
#ifdef __APPLE__
    supported=shell_available(s);
#elif defined(__linux__)
    if(s->lock<0)supported=1;
#endif
    int setting=!strcmp(op,"permissions.shell.set");
    if(setting){
        J *value=NULL;
        if(!s->shell_pool||!supported)return reply(0,"persistent_shell_unavailable",NULL);
        if(json_object_object_length(r)!=3||!json_object_object_get_ex(r,"enabled",&value)||
           !json_object_is_type(value,json_type_boolean))return reply(0,"invalid_request",NULL);
        int enabled=json_object_get_boolean(value);
        const char *error=save_shell_preference(s,chat,enabled,NULL,-1);
        if(error)return reply(0,error,NULL);
    }else if(strcmp(op,"permissions.shell.get")||json_object_object_length(r)!=2)
        return reply(0,"invalid_request",NULL);
    J *out=reply(1,NULL,NULL),*data=json_object_new_object();
    json_object_object_add(data,"supported",json_object_new_boolean(supported));
    json_object_object_add(data,"enabled",json_object_new_boolean(supported&&dc_permissions_shell_enabled(s,chat)));
    json_object_object_add(out,"data",data);
    return out;
}
const char *dc_permissions_save_mode(dc_store *s,const char *chat,dunlin_permission_mode mode){
 /* 写入与活动状态检查共用一条语句，新建聊天时还要复用外层的目录绑定事务。 */
 const char *sql="INSERT OR REPLACE INTO chat_permission_modes(chat,mode) SELECT id,?2 FROM chats WHERE id=?1 AND (state IS NULL OR (json_valid(state) AND json_type(state,'$.active')='false'))";
 sqlite3_stmt *q=NULL;
 const char *value=dunlin_permission_mode_name(mode);
 if(!s||!chat||!value||sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return "storage_error";
 int ok=sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
        sqlite3_bind_text(q,2,value,-1,SQLITE_STATIC)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE;
 int changed=ok&&sqlite3_changes(s->db)==1;
 if(sqlite3_finalize(q)!=SQLITE_OK||!ok)return "storage_error";
 return changed?NULL:"active_turn";
}
#ifdef __linux__
/* 只在 GTK 用户新建聊天时取一次。其它入口、历史聊天和排队任务不因新偏好而取得额外权限。 */
static int local_default(dc_store *s,dunlin_permission_mode *mode){
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"SELECT mode FROM local_chat_default WHERE singleton=1",-1,&q,NULL)!=SQLITE_OK)return 0;
 int rc=sqlite3_step(q);
 *mode=DUNLIN_PERMISSION_REQUEST;
 const char *value=rc==SQLITE_ROW?(const char *)sqlite3_column_text(q,0):NULL;
 int ok=rc==SQLITE_DONE||(value&&strlen(value)==(size_t)sqlite3_column_bytes(q,0)&&
                          dunlin_permission_mode_parse(value,mode));
 sqlite3_finalize(q);return ok;
}
int dc_permissions_copy_local_default(dc_store *s,const char *chat){
 dunlin_permission_mode mode;
 return s&&!s->agent_worker&&sqlite3_txn_state(s->db,"main")==SQLITE_TXN_WRITE&&
        local_default(s,&mode)&&!dc_permissions_save_mode(s,chat,mode);
}
static const char *remember_selection(dc_store *s,const char *chat,dunlin_permission_mode mode){
 /* 菜单选择将聊天和默认值一起提交。单独更改新聊天默认值时不回写任何已有聊天。 */
 if(s->lock<0||s->agent_worker||!sqlite3_get_autocommit(s->db)||
    sqlite3_exec(s->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return "storage_error";
 const char *error=chat?dc_permissions_save_mode(s,chat,mode):NULL;
 sqlite3_stmt *q=NULL;
 int ok=!error&&sqlite3_prepare_v2(s->db,"INSERT OR REPLACE INTO local_chat_default(singleton,mode) VALUES(1,?)",-1,&q,NULL)==SQLITE_OK&&
        sqlite3_bind_text(q,1,dunlin_permission_mode_name(mode),-1,SQLITE_STATIC)==SQLITE_OK&&
        sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
 if(sqlite3_finalize(q)==SQLITE_OK&&ok&&sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK)return NULL;
 sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
 return error?error:"storage_error";
}
#endif
J *dc_permissions_request(dc_store *s,J *r){
 const char *op=text(r,"op"),*chat=text(r,"chat");dunlin_permission_mode mode;
#ifdef __linux__
 if(op&&!strcmp(op,"permissions.default.get")&&json_object_object_length(r)==1)
    return local_default(s,&mode)?reply(1,NULL,dunlin_permission_mode_name(mode)):reply(0,"storage_error",NULL);
 if(op&&!strcmp(op,"permissions.default.set")){
    const char *value=text(r,"mode");
    if(json_object_object_length(r)!=2||!value||!dunlin_permission_mode_parse(value,&mode)||
       strcmp(value,dunlin_permission_mode_name(mode)))return reply(0,"invalid_request",NULL);
    const char *error=remember_selection(s,NULL,mode);
    return error?reply(0,error,NULL):reply(1,NULL,dunlin_permission_mode_name(mode));
 }
 if(op&&!strcmp(op,"permissions.default.reset")&&json_object_object_length(r)==1){
    if(s->lock<0||s->agent_worker||!sqlite3_get_autocommit(s->db)||
       sqlite3_exec(s->db,"DELETE FROM local_chat_default WHERE singleton=1",NULL,NULL,NULL)!=SQLITE_OK)
        return reply(0,"storage_error",NULL);
    return reply(1,NULL,"request");
 }
#endif
 if(!chat||!*chat||strlen(chat)>64||!dc_permissions_mode(s,chat,&mode))return reply(0,"chat_missing",NULL);
 if(op&&!strncmp(op,"permissions.shell.",18))return shell_preferences(s,chat,op,r);
 if(!op)return reply(0,"invalid_request",NULL);
 if(!strcmp(op,"permissions.paths.revoke")){
    if(json_object_object_length(r)!=2)return reply(0,"invalid_request",NULL);
    int ok=dc_revoke_temporary_paths(s,chat);
    return reply(ok,ok?NULL:"temporary_paths_unavailable",NULL);
 }
 if(!strcmp(op,"permissions.get"))return reply(1,NULL,dunlin_permission_mode_name(mode));
 if(json_object_object_length(r)!=3||!dunlin_permission_mode_parse(text(r,"mode"),&mode))return reply(0,"invalid_request",NULL);
 const char *error;
 if(!strcmp(op,"permissions.set"))error=dc_permissions_save_mode(s,chat,mode);
#ifdef __linux__
 else if(!strcmp(op,"permissions.select"))error=remember_selection(s,chat,mode);
#endif
 else return reply(0,"invalid_request",NULL);
 return error?reply(0,error,NULL):reply(1,NULL,dunlin_permission_mode_name(mode));
}

#if defined(__APPLE__) || defined(__linux__)
#include "../modules/native_task_service/owner.h"
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

/* 只读借用 project_files.c 私有类型。两处 C 声明须完全兼容，由隔离测试逐字核对。 */
typedef struct temporary_path_run temporary_path_run;
typedef enum { TEMP_FILE_READ, TEMP_FILE_WRITE, TEMP_DIRECTORY_WRITE, TEMP_DIRECTORY_LIST } temporary_scope;
typedef struct temporary_grant {
 struct temporary_grant *next;
 temporary_path_run *task;
 temporary_scope scope;
 int denied;
 dev_t device;
 ino_t inode;
 char chat[65];
 char path[];
} temporary_grant;

struct dc_temporary_paths {
 _Atomic unsigned refs;
 pthread_mutex_t lock;
 temporary_grant *grants;
 temporary_path_run *runs;
};
struct temporary_path_run {
 dc_temporary_paths *registry;
 temporary_path_run *next;
 int revoked;
 int (*review)(void *,const char *,const char *);
 void *user;
 char chat[65];
 char home[PATH_MAX],output[PATH_MAX],data[PATH_MAX];
};

/* 每个执行根只在宿主登记期间可唤醒。临时路径表由同一 owner 的工作连接共享，
 * 以它的对象身份隔离不同登录代次，禁止仅凭同名聊天或授权号跨根通知。 */
struct dc_owner_root {
    dc_temporary_paths *identity;
    dl_grant_cancellation *control;
    void (*wake)(void *);
    void *context;
    dc_owner_root *next;
};
static pthread_mutex_t roots_lock=PTHREAD_MUTEX_INITIALIZER;
static dc_owner_root *active_roots;

dc_owner_root *dc_owner_root_attach(dc_store *worker,void (*wake)(void *),void *context){
    if(!worker||!worker->temporary_paths||!worker->grant_cancellation||!wake)return NULL;
    dc_owner_root *root=malloc(sizeof *root);
    if(!root)return NULL;
    *root=(dc_owner_root){worker->temporary_paths,worker->grant_cancellation,wake,context,NULL};
    pthread_mutex_lock(&roots_lock);
    for(dc_owner_root *p=active_roots;p;p=p->next){
        if(p->control==root->control){
            pthread_mutex_unlock(&roots_lock);
            free(root);
            return NULL;
        }
    }
    root->next=active_roots;
    active_roots=root;
    pthread_mutex_unlock(&roots_lock);
    return root;
}
void dc_owner_root_detach(dc_owner_root *root){
    if(!root)return;
    pthread_mutex_lock(&roots_lock);
    dc_owner_root **link=&active_roots;
    while(*link&&*link!=root)link=&(*link)->next;
    if(*link)*link=root->next;
    pthread_mutex_unlock(&roots_lock);
    free(root);
}
dc_owner_root *dc_owner_execution_begin(dc_store *store,void (*wake)(void *),void *context){
    if(!store||store->grant_cancellation||!wake)return NULL;
    store->grant_cancellation=dl_grant_cancellation_open();
    if(!store->grant_cancellation)return NULL;
    dc_owner_root *root=dc_owner_root_attach(store,wake,context);
    if(!root)dc_set_grant_cancellation(store,NULL);
    return root;
}
void dc_owner_execution_end(dc_store *store,dc_owner_root *root){
    if(!root)return;
    /* 先等服务线程完成最后一次通知，再释放借用的控制，避免影响下一轮。 */
    dc_owner_root_detach(root);
    dc_set_grant_cancellation(store,NULL);
}
static int request_stop(dc_temporary_paths *identity,int64_t id){
    int found=0;
    pthread_mutex_lock(&roots_lock);
    for(dc_owner_root *p=active_roots;p;p=p->next){
        if(p->identity==identity&&dl_grant_cancellation_request(p->control,(uint64_t)id)){
            found=1;
            p->wake(p->context);
            break;
        }
    }
    pthread_mutex_unlock(&roots_lock);
    return found;
}

static int owner_matches(dc_store *s,int root){
    struct stat actual,expected,lease,held,db;
    return s&&s->directory&&s->lock>=0&&!s->agent_worker&&s->temporary_paths&&
        !fstat(root,&expected)&&!lstat(s->directory,&actual)&&S_ISDIR(actual.st_mode)&&
        actual.st_uid==geteuid()&&!(actual.st_mode&077)&&
        actual.st_dev==expected.st_dev&&actual.st_ino==expected.st_ino&&
        !fstatat(root,"desktop.lock",&lease,AT_SYMLINK_NOFOLLOW)&&!fstat(s->lock,&held)&&
        S_ISREG(lease.st_mode)&&lease.st_nlink==1&&lease.st_uid==geteuid()&&
        held.st_ino==lease.st_ino&&held.st_dev==lease.st_dev&&
        !fstatat(root,"conversations.sqlite",&db,AT_SYMLINK_NOFOLLOW)&&S_ISREG(db.st_mode)&&
        db.st_nlink==1&&db.st_uid==geteuid();
}

/* 独立只读连接不触发启动恢复，也不使用主连接的事务。 */
static int owner_admitted(dc_store *s,int root,const char *chat,int64_t id){
    char dir[PATH_MAX],path[PATH_MAX];
    if(!owner_matches(s,root)||!realpath(s->directory,dir))return 0;
    int n=snprintf(path,sizeof path,"%s/conversations.sqlite",dir);
    if(n<0||(size_t)n>=sizeof path)return 0;
    sqlite3 *db=NULL;
    sqlite3_stmt *q=NULL;
    const char *sql=id?
        "SELECT 1 FROM chats c JOIN grant_records g ON g.chat=c.id WHERE c.id=?1 AND g.id=?2 "
        "AND g.status IN ('awaiting','issued_once') AND g.ended IS NULL":
        "SELECT 1 FROM chats WHERE id=?1";
    int ok=sqlite3_open_v2(path,&db,SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW,NULL)==SQLITE_OK&&
        sqlite3_prepare_v2(db,sql,-1,&q,NULL)==SQLITE_OK&&
        sqlite3_bind_text(q,1,chat,-1,SQLITE_STATIC)==SQLITE_OK&&
        (!id||sqlite3_bind_int64(q,2,id)==SQLITE_OK)&&sqlite3_step(q)==SQLITE_ROW;
    sqlite3_finalize(q);
    sqlite3_close(db);
    return ok&&owner_matches(s,root);
}
/* 两端在同一临界区读取同一代登记表。拒绝记录不是有效授权，计数不包含其他会话。 */
static void path_counts(dc_temporary_paths *paths,const char *chat,int64_t *grants,
                        int64_t *runs,int64_t *revoked){
    *grants=*runs=*revoked=0;
    pthread_mutex_lock(&paths->lock);
    for(temporary_grant *g=paths->grants;g;g=g->next)
        if(!g->denied&&!strcmp(g->chat,chat))(*grants)++;
    for(temporary_path_run *r=paths->runs;r;r=r->next)
        if(!strcmp(r->chat,chat)){(*runs)++;if(r->revoked)(*revoked)++;}
    pthread_mutex_unlock(&paths->lock);
}
#ifdef __APPLE__
int dc_temporary_path_counts(dc_store *s,const char *chat,int64_t *grants,
                             int64_t *runs,int64_t *revoked){
    if(!s||!s->temporary_paths||!chat||!*chat||strlen(chat)>64||!grants||!runs||!revoked||
       grants==runs||runs==revoked||grants==revoked)return 0;
    path_counts(s->temporary_paths,chat,grants,runs,revoked);
    return 1;
}
#endif
static J *owner_permissions(dc_store *s,int root,const char *op,const char *chat,int64_t id){
    if(!op||!chat||!*chat||strlen(chat)>64)return NULL;
    int grant=!strcmp(op,"grant.revoke"),revoke=!strcmp(op,"permissions.paths.revoke");
    if((grant?id<=0:id!=0)||(!grant&&!revoke&&strcmp(op,"permissions.paths.get"))||
       !owner_admitted(s,root,chat,id))return NULL;
    dc_temporary_paths *paths=s->temporary_paths;
    J *data=json_object_new_object();
    if(!data)return NULL;
    json_object_object_add(data,"chat_id",json_object_new_string(chat));
    if(grant){
        if(!request_stop(paths,id))goto fail;
        json_object_object_add(data,"grant_id",json_object_new_int64(id));
        json_object_object_add(data,"state",json_object_new_string("cancel_requested"));
        json_object_object_add(data,"externalEffects",json_object_new_string("not_reverted"));
    }else{
        if(revoke&&!dc_revoke_temporary_paths(s,chat))goto fail;
        int64_t grants,runs,revoked;
        path_counts(paths,chat,&grants,&runs,&revoked);
        if(revoke&&(grants||runs!=revoked))goto fail;
        json_object_object_add(data,"grants",json_object_new_int64(grants));
        json_object_object_add(data,"runs",json_object_new_int64(runs));
        json_object_object_add(data,"revokedRuns",json_object_new_int64(revoked));
    }
    return data;
fail:
    json_object_put(data);
    return NULL;
}
#ifdef __linux__
static int owner_clear_shell(dc_store *s,int root,const char *principal,const char *chat,int expected){
    int moved=1;
    if(!owner_matches(s,root)||!principal||!chat||!*chat||!s->shell_pool||!s->db||
       (expected!=0&&expected!=1)||!sqlite3_get_autocommit(s->db)||
       sqlite3_file_control(s->db,"main",SQLITE_FCNTL_HAS_MOVED,&moved)!=SQLITE_OK||moved)return 0;
    /* 协作线程可使用同一宿主的池；已有执行根时不得清理。 */
    int idle=1;
    pthread_mutex_lock(&roots_lock);
    for(dc_owner_root *p=active_roots;p;p=p->next)
        if(p->identity==s->temporary_paths){idle=0;break;}
    pthread_mutex_unlock(&roots_lock);
    return idle&&!save_shell_preference(s,chat,0,principal,expected)&&shell_matches(s,chat,0);
}
#endif
const dc_owner_adapter *dc_owner_for_inbox(dc_native_inbox_fn inbox){
    static const dc_owner_adapter adapter={
        .database="conversations.sqlite",.call=owner_permissions,
#ifdef __APPLE__
        .shell_available=shell_available,
#endif
#ifdef __linux__
        .clear_shell=owner_clear_shell,
#endif
    };
    return inbox==dc_desktop_command_inbox?&adapter:NULL;
}
#endif
