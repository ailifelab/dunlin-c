#define _POSIX_C_SOURCE 200809L
#include "attachments.h"
#include "dunlin/content_window.h"
#include "attachment_queue.h"
#include "chat_workspace.h"
#include "project_image.h"
#include "preparation.h"
#include "dunlin/image_resource.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/protocol.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);const char *p=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;return p&&strlen(p)==(size_t)json_object_get_string_len(v)?p:NULL;}
static int ident(const char *s){return s&&*s&&strlen(s)<=64&&strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==strlen(s);}
static int equal(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static void text(J *o,const char *k,const char *v){json_object_object_add(o,k,json_object_new_string(v?v:""));}
static void number(J *o,const char *k,int64_t v){json_object_object_add(o,k,json_object_new_int64(v));}
static J *reply(J *data,const char *error){J *r=json_object_new_object();json_object_object_add(r,"ok",json_object_new_boolean(error==NULL));if(error)text(r,"error",error);else json_object_object_add(r,"data",data);return r;}
static char *owned(J *o){char *p=o?strdup(json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(o);return p;}
static sqlite3_stmt *prepare(dc_store *s,const char *sql){sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)!=SQLITE_OK)return NULL;return q;}
static void bind(sqlite3_stmt *q,int i,const char *p){if(q)sqlite3_bind_text(q,i,p,-1,SQLITE_TRANSIENT);}
static int sql(dc_store *s,const char *raw){return sqlite3_exec(s->db,raw,NULL,NULL,NULL)==SQLITE_OK;}
static int64_t scalar(dc_store *s,const char *raw){sqlite3_stmt *q=prepare(s,raw);int64_t n=-1;if(q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_type(q,0)==SQLITE_INTEGER)n=sqlite3_column_int64(q,0);sqlite3_finalize(q);return n;}
static const char *status_error(dl_attachment_status status){
    switch(status){case DL_ATTACHMENT_OK:return NULL;case DL_ATTACHMENT_INVALID:return "attachment_invalid_format_or_name";
    case DL_ATTACHMENT_LIMIT:return "attachment_size_or_quota_limit";case DL_ATTACHMENT_NOT_FOUND:return "attachment_not_found";
    case DL_ATTACHMENT_STALE:return "attachment_selection_changed";case DL_ATTACHMENT_TRANSACTION:return "attachment_transaction_required";
    case DL_ATTACHMENT_NOMEM:return "attachment_out_of_memory";default:return "attachment_storage_error";}
}
static void writer(sqlite3_context *context,int argc,sqlite3_value **argv){(void)argc;(void)argv;sqlite3_result_int(context,1);}
int dc_attachments_initialize(dc_store *s,int create){
    if(!s||!s->db)return 0;if(s->attachments)return 1;
    int readonly=sqlite3_db_readonly(s->db,"main");if(readonly<0||!sqlite3_get_autocommit(s->db))return 0;
    if(!readonly&&(sqlite3_create_function_v2(s->db,"dunlin_attachment_writer_v1",0,SQLITE_UTF8,NULL,writer,NULL,NULL,NULL)!=SQLITE_OK||
        sqlite3_create_function_v2(s->db,"dunlin_attachment_writer_v2",0,SQLITE_UTF8,NULL,writer,NULL,NULL,NULL)!=SQLITE_OK))return 0;
    int64_t tables=scalar(s,"SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN('attachment_resources','attachment_drafts','attachment_messages')");
    if(tables<0)return 0;if(!tables&&!create)return 1;
    int64_t guards=scalar(s,"SELECT count(*) FROM sqlite_master WHERE type='trigger' AND name IN('dunlin_attachment_writer_insert','dunlin_attachment_writer_update','dunlin_attachment_writer_delete')");
    int64_t record=scalar(s,"SELECT count(*) FROM sqlite_master WHERE type='table' AND name='desktop_attachment_migration'");
    if(guards<0||record<0)return 0;
    if(guards==3&&record==1&&tables==3){
        if(scalar(s,"SELECT count(*) FROM desktop_attachment_migration WHERE id=1 AND version=1")!=1)return 0;
        s->attachments=readonly?dl_attachments_reader(s->db):dl_attachments_open(s->db,DC_ATTACHMENT_QUOTA_BYTES);
        return s->attachments!=NULL;
    }
    if(readonly||guards||record||(tables&&tables!=3))return 0;
    /* A crash between the generic empty schema creation and guard publication
     * can be retried. A populated unversioned format is never guessed/adopted. */
    if(tables&&(scalar(s,"SELECT count(*) FROM attachment_drafts")!=0||scalar(s,"SELECT count(*) FROM attachment_messages")!=0||scalar(s,"SELECT count(*) FROM attachment_resources")!=0))return 0;
    char backup[160]="";uint64_t backup_bytes=0;
    if(!dc_backup_before_upgrade(s,"chat-attachments-v1",backup,&backup_bytes))return 0;
    dl_attachment_store *store=dl_attachments_open(s->db,DC_ATTACHMENT_QUOTA_BYTES);if(!store)return 0;
    if(!sql(s,"BEGIN IMMEDIATE")){dl_attachments_close(store);return 0;}
    int ok=sql(s,
      "CREATE TABLE desktop_attachment_migration(id INTEGER PRIMARY KEY CHECK(id=1),version INTEGER NOT NULL,backup TEXT NOT NULL,backup_bytes INTEGER NOT NULL,created INTEGER NOT NULL DEFAULT(unixepoch()));"
      "CREATE TABLE chat_attachment_policy(chat TEXT PRIMARY KEY,images INTEGER NOT NULL CHECK(typeof(images)='integer' AND images IN(0,1)));"
      "CREATE TRIGGER dunlin_attachment_writer_insert BEFORE INSERT ON chats BEGIN SELECT CASE WHEN dunlin_attachment_writer_v1()!=1 THEN RAISE(ABORT,'attachment_writer_version') END;END;"
      "CREATE TRIGGER dunlin_attachment_writer_update BEFORE UPDATE OF state,workspace ON chats BEGIN SELECT CASE WHEN dunlin_attachment_writer_v1()!=1 THEN RAISE(ABORT,'attachment_writer_version') END;END;"
      "CREATE TRIGGER dunlin_attachment_writer_delete BEFORE DELETE ON chats BEGIN SELECT CASE WHEN dunlin_attachment_writer_v1()!=1 THEN RAISE(ABORT,'attachment_writer_version') END;END;");
    sqlite3_stmt *q=ok?prepare(s,"INSERT INTO desktop_attachment_migration(id,version,backup,backup_bytes) VALUES(1,1,?,?)"):NULL;
    if(q){bind(q,1,backup);sqlite3_bind_int64(q,2,(sqlite3_int64)backup_bytes);}ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);
    if(ok)ok=sql(s,"COMMIT");if(!ok){sql(s,"ROLLBACK");dl_attachments_close(store);return 0;}
    s->attachments=store;return 1;
}
J *dc_attachment_view(const dl_attachment_draft *a){
    if(!a)return NULL;J *o=json_object_new_object();if(!o)return NULL;
    text(o,"id",a->id);text(o,"name",a->name);text(o,"kind",a->kind);text(o,"sha256",a->content.sha256);
    text(o,"format",a->content.format==DL_ATTACHMENT_PNG?"png":a->content.format==DL_ATTACHMENT_TEXT?"text":"file");text(o,"mime",dl_attachment_mime(a->content.format));
    number(o,"bytes",(int64_t)a->content.bytes);number(o,"width",a->content.width);number(o,"height",a->content.height);return o;
}
int dc_attachment_prepare_write(dc_store *s,dl_attachment_format format){
    if(!dc_attachments_initialize(s,1))return 0;
    if(format!=DL_ATTACHMENT_FILE)return 1;
    int64_t binary=scalar(s,"SELECT count(*) FROM sqlite_master WHERE type='table' AND name='attachment_binary_schema'");
    if(binary==1)return 1;
    char backup[160];uint64_t size=0;
    return binary==0&&dc_backup_before_upgrade(s,"chat-attachments-v2",backup,&size);
}
int dc_attachment_prepare_ordered_write(dc_store *s){
    if(!dc_attachments_initialize(s,1))return 0;
    int64_t ordered=scalar(s,"SELECT count(*) FROM pragma_table_info('attachment_messages') WHERE name='position'");
    if(ordered==1)return 1;
    char backup[160];uint64_t size=0;
    return ordered==0&&dc_backup_before_upgrade(s,"chat-attachments-v3",backup,&size);
}
static int64_t ordered_writer(dc_store *s){
    return scalar(s,"SELECT count(*) FROM sqlite_master WHERE type='trigger' AND name IN("
        "'dunlin_attachment_writer_insert','dunlin_attachment_writer_update','dunlin_attachment_writer_delete') "
        "AND instr(sql,'dunlin_attachment_writer_v2()')>0");
}
int dc_attachment_prepare_occurrence_write(dc_store *s){
    if(!dc_attachments_initialize(s,1))return 0;
    int64_t writer=ordered_writer(s);
    if(writer==3)return 1;
    char backup[160];uint64_t size=0;
    return writer==0&&dc_backup_before_upgrade(s,"chat-attachment-occurrences-v1",backup,&size);
}
int dc_attachment_guard_ordered_write(dc_store *s){
    if(sqlite3_txn_state(s->db,"main")!=SQLITE_TXN_WRITE)return 0;
    int64_t writer=ordered_writer(s);
    if(writer==3)return 1;
    return writer==0&&sql(s,
      "DROP TRIGGER dunlin_attachment_writer_insert;DROP TRIGGER dunlin_attachment_writer_update;DROP TRIGGER dunlin_attachment_writer_delete;"
      "CREATE TRIGGER dunlin_attachment_writer_insert BEFORE INSERT ON chats BEGIN SELECT CASE WHEN dunlin_attachment_writer_v2()!=1 THEN RAISE(ABORT,'attachment_writer_version') END;END;"
      "CREATE TRIGGER dunlin_attachment_writer_update BEFORE UPDATE OF state,workspace ON chats BEGIN SELECT CASE WHEN dunlin_attachment_writer_v2()!=1 THEN RAISE(ABORT,'attachment_writer_version') END;END;"
      "CREATE TRIGGER dunlin_attachment_writer_delete BEFORE DELETE ON chats BEGIN SELECT CASE WHEN dunlin_attachment_writer_v2()!=1 THEN RAISE(ABORT,'attachment_writer_version') END;END;");
}
int dc_attachment_payload(J *object,dl_attachment_format format,const void *bytes,size_t size){
    if(!object)return 0;
    char *url=NULL;
    J *value=NULL;
    if(format==DL_ATTACHMENT_TEXT)value=json_object_new_string_len(size?bytes:"",(int)size);
    else {
        dl_image_status status=format==DL_ATTACHMENT_PNG?dl_png_data_url(bytes,size,&url):dl_file_data_url(bytes,size,&url);
        if(status!=DL_IMAGE_OK)return 0;
        value=json_object_new_string(url);free(url);
    }
    if(value&&!json_object_object_add(object,format==DL_ATTACHMENT_TEXT?"text":"dataURL",value))return 1;
    json_object_put(value);return 0;
}
int dc_attachment_message_hash(J *m,char hash[65]){
    if(!json_object_is_type(m,json_type_object)||!hash)return 0;
    const char *raw=json_object_to_json_string_ext(m,JSON_C_TO_STRING_PLAIN);if(!raw)return 0;dc_sha256(raw,strlen(raw),hash);return 1;
}
static J *manifest_member(J *message,size_t index){
    const char *role=str(message,"role");
    if(!equal(role,"tool")&&!equal(role,"user"))return NULL;
    J *parts=get(message,DC_TOOL_ATTACHMENTS);
    if(parts)return equal(role,"tool")&&json_object_is_type(parts,json_type_array)&&
        json_object_array_length(parts)<=DC_TOOL_ATTACHMENT_GROUP_LIMIT?json_object_array_get_idx(parts,index):NULL;
    if(index)return NULL;
    parts=get(message,"_dunlin_attachments");
    if(parts)return json_object_is_type(parts,json_type_array)&&json_object_array_length(parts)==1?
        json_object_array_get_idx(parts,0):NULL;
    if(!equal(role,"tool"))return NULL;
    J *search=get(message,DC_SEARCH_RESULT_ATTACHMENT);
    return search?search:get(message,"_dunlin_tool_image");
}
int64_t dc_attachment_message_position(J *message,const char *id){
    for(size_t i=0;i<DC_TOOL_ATTACHMENT_GROUP_LIMIT;i++){
        J *part=manifest_member(message,i);if(!part)break;
        if(equal(str(part,"id"),id))return (int64_t)i;
    }
    return -1;
}
int dc_attachment_manifest_matches_at(J *message,const dl_attachment_draft *a,size_t index){
    J *part=manifest_member(message,index);
    if(!part||!a)return 0;
    J *image=get(part,"sourceImage");
    if(image){
        dc_image_format codec=dc_image_media_format(str(image,"mime"));
        J *width=get(image,"width"),*height=get(image,"height");
        if(!get(message,DC_TOOL_ATTACHMENTS)||a->content.format!=DL_ATTACHMENT_FILE||codec<=DC_IMAGE_PNG||
           !json_object_is_type(image,json_type_object)||json_object_object_length(image)!=3||
           !json_object_is_type(width,json_type_int)||!json_object_is_type(height,json_type_int)||
           json_object_get_int64(width)<1||json_object_get_int64(height)<1||
           json_object_get_uint64(width)>DL_IMAGE_IMPORT_MAX_DIMENSION||json_object_get_uint64(height)>DL_IMAGE_IMPORT_MAX_DIMENSION||
           json_object_get_uint64(width)*json_object_get_uint64(height)>DL_IMAGE_IMPORT_MAX_PIXELS)return 0;
    }
    J *expected=dc_attachment_view(a);
    if(expected&&image)json_object_object_add(expected,"sourceImage",json_object_get(image));
    if(expected&&part==get(message,"_dunlin_tool_image")&&a->content.format==DL_ATTACHMENT_PNG&&equal(str(part,"source"),"tool-extension"))
        text(expected,"source","tool-extension");
    if(expected&&get(message,DC_TOOL_ATTACHMENTS)&&equal(str(part,"source"),DC_MCP_RESOURCE_SOURCE))
        text(expected,"source",DC_MCP_RESOURCE_SOURCE);
    int ok=expected&&json_object_equal(expected,part);json_object_put(expected);return ok;
}
int dc_attachment_manifest_matches(J *message,const dl_attachment_draft *a){return dc_attachment_manifest_matches_at(message,a,0);}
J *dc_attachment_message_view_at(dc_store *s,const char *chat,int64_t seq,J *message,size_t index){
    if(index>=DC_TOOL_ATTACHMENT_GROUP_LIMIT||!manifest_member(message,index))return NULL;
    if(!s||!s->attachments)return NULL;
    char hash[65];dl_attachment_draft a;
    if(!dc_attachment_message_hash(message,hash)||dl_attachments_info_at(s->attachments,DL_ATTACHMENT_CHAT,chat,seq,(int64_t)index,hash,&a)!=DL_ATTACHMENT_OK||!dc_attachment_manifest_matches_at(message,&a,index))return NULL;
    J *out=dc_attachment_view(&a);if(out){
        text(out,"canonicalHash",hash);number(out,"sequence",seq);
        J *image=get(manifest_member(message,index),"sourceImage");
        if(image)json_object_object_add(out,"sourceImage",json_object_get(image));
    }return out;
}
J *dc_attachment_message_view(dc_store *s,const char *chat,int64_t seq,J *message){return dc_attachment_message_view_at(s,chat,seq,message,0);}
/* Match the desktop chat workspace checkpoint envelope. Model tools retain
 * their smaller source-lookup envelope. */
enum { attachment_checkpoint_limit=8*1024*1024, attachment_tool_checkpoint_limit=4*1024*1024 };
/* A malformed or active checkpoint cannot accept resource edits. */
static const char *chat_check(dc_store *s,const char *chat,int idle){
    if(!ident(chat))return "attachment_chat_invalid";
    sqlite3_stmt *q=prepare(s,"SELECT state FROM chats WHERE id=?");bind(q,1,chat);
    int row=q?sqlite3_step(q):SQLITE_ERROR;const char *error=NULL;J *value=NULL;
    if(row!=SQLITE_ROW)error=row==SQLITE_DONE?"attachment_chat_missing":"attachment_storage_error";
    else if(sqlite3_column_type(q,0)!=SQLITE_NULL){
        const char *raw=(const char*)sqlite3_column_text(q,0);int n=sqlite3_column_bytes(q,0);
        if(!raw||n<1||n>attachment_checkpoint_limit||strlen(raw)!=(size_t)n||!(value=dunlin_json_parse(raw,(size_t)n))
           ||!json_object_is_type(value,json_type_object)||!json_object_is_type(get(value,"messages"),json_type_array)||!json_object_is_type(get(value,"active"),json_type_boolean))error="attachment_history_invalid";
        else if(idle&&(json_object_get_boolean(get(value,"active"))||get(value,"pending")))error="attachment_active_checkpoint";
    }
    sqlite3_finalize(q);json_object_put(value);return error;
}
/* Only next-message draft edits may use this exception. The run record and
 * active checkpoint are published in the same transaction as input binding. */
const char *dc_attachment_draft_check(dc_store *s,J *request,const char *chat){
    J *field=get(request,"draftRun");
    if(!field)return chat_check(s,chat,1);
    const char *run=str(request,"draftRun");
    if(!run||strlen(run)!=64||strspn(run,"0123456789abcdef")!=64)return "attachment_selection_changed";
    const char *error=chat_check(s,chat,0);if(error)return error;
    sqlite3_stmt *q=prepare(s,"SELECT 1 FROM chats c JOIN run_records r ON r.chat=c.id AND r.id=?2"
        " WHERE c.id=?1 AND r.status='running' AND json_extract(c.state,'$.active')=1"
        " AND json_extract(c.state,'$._dunlin_run')=r.id");
    if(q){bind(q,1,chat);bind(q,2,run);}
    int same=q&&sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);
    return same?NULL:"attachment_selection_changed";
}
static J *stage(dc_store *s,const char *chat,const char *expected,const char *name,const char *origin,int format,const void *bytes,size_t n){
    if(!s)return reply(NULL,"attachment_invalid_store");
    const char *error=chat_check(s,chat,1);if(error)return reply(NULL,error);
    dl_attachment_info check;dl_attachment_status status=dl_attachment_inspect((dl_attachment_format)format,bytes,n,&check);
    if(status!=DL_ATTACHMENT_OK)return reply(NULL,status_error(status));
    if(!dc_attachment_prepare_write(s,check.format))return reply(NULL,"attachment_upgrade_backup_or_schema_failed");
    dl_attachment_draft a;status=dl_attachments_stage(s->attachments,DL_ATTACHMENT_CHAT,chat,expected,name,origin,(dl_attachment_format)format,bytes,n,&a);
    return reply(status==DL_ATTACHMENT_OK?dc_attachment_view(&a):NULL,status_error(status));
}
static J *preview(const char *name,const char *origin,int format,const void *bytes,size_t n){
    dl_attachment_draft a={0};dl_attachment_status status=dl_attachment_inspect((dl_attachment_format)format,bytes,n,&a.content);
    if(status!=DL_ATTACHMENT_OK)return reply(NULL,status_error(status));
    if(!name||!*name||strlen(name)>256||!ah_utf8_text(name,strlen(name))||!origin
       ||(strcmp(origin,"file")&&strcmp(origin,"clipboard")&&strcmp(origin,"screenshot")))return reply(NULL,"attachment_invalid_format_or_name");
    for(const unsigned char *p=(const unsigned char*)name;*p;p++)if(*p<32||*p==127)return reply(NULL,"attachment_invalid_format_or_name");
    snprintf(a.name,sizeof a.name,"%s",name);snprintf(a.kind,sizeof a.kind,"%s",origin);
    J *o=dc_attachment_view(&a);
    if(!dc_attachment_payload(o,a.content.format,bytes,n)){json_object_put(o);return reply(NULL,"attachment_payload_invalid");}
    return reply(o,NULL);
}
char *dc_attachment_preview(const char *name,const char *origin,int format,const void *bytes,size_t n){return owned(preview(name,origin,format,bytes,n));}
char *dc_attachment_stage(dc_store *s,const char *chat,const char *expected,const char *name,const char *origin,int format,const void *bytes,size_t size){
    return owned(stage(s,chat,expected,name,origin,format,bytes,size));
}
static J *stage_file(dc_store *s,J *r){
    const char *chat=str(r,"chat"),*path=str(r,"path"),*format=str(r,"format"),*expected=str(r,"expectedID");
    if(get(r,"expectedID")&&!expected)return reply(NULL,"attachment_selection_invalid");
    int queued=equal(str(r,"op"),"attachments.queueFile");
    const char *error=queued?dc_attachment_draft_check(s,r,chat):chat_check(s,chat,1);if(error)return reply(NULL,error);
    dl_attachment_format type=equal(format,"png")?DL_ATTACHMENT_PNG:equal(format,"text")?DL_ATTACHMENT_TEXT:
        equal(format,"file")?DL_ATTACHMENT_FILE:0;
    if(!type||!path||path[0]!='/'||strlen(path)>4095)return reply(NULL,"attachment_file_invalid");
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);struct stat before,after;
    if(fd<0)return reply(NULL,"attachment_file_unreadable");
    size_t limit=type==DL_ATTACHMENT_TEXT?65536:1048576;
    if(fstat(fd,&before)||!S_ISREG(before.st_mode)||before.st_size<0||(uint64_t)before.st_size>limit){close(fd);return reply(NULL,"attachment_file_type_or_size_limit");}
    size_t n=(size_t)before.st_size,offset=0;unsigned char *p=malloc(n+1);if(!p){close(fd);return reply(NULL,"attachment_out_of_memory");}
    while(offset<n){ssize_t got=read(fd,p+offset,n-offset);if(got<0&&errno==EINTR)continue;if(got<=0)break;offset+=(size_t)got;}
    unsigned char trailing;ssize_t extra;do{extra=read(fd,&trailing,1);}while(extra<0&&errno==EINTR);
    int ok=offset==n&&extra==0&&!fstat(fd,&after)&&before.st_dev==after.st_dev&&before.st_ino==after.st_ino&&before.st_size==after.st_size;
#ifdef __APPLE__
    ok=ok&&before.st_mtimespec.tv_sec==after.st_mtimespec.tv_sec&&before.st_mtimespec.tv_nsec==after.st_mtimespec.tv_nsec&&before.st_ctimespec.tv_sec==after.st_ctimespec.tv_sec&&before.st_ctimespec.tv_nsec==after.st_ctimespec.tv_nsec;
#else
    ok=ok&&before.st_mtim.tv_sec==after.st_mtim.tv_sec&&before.st_mtim.tv_nsec==after.st_mtim.tv_nsec&&before.st_ctim.tv_sec==after.st_ctim.tv_sec&&before.st_ctim.tv_nsec==after.st_ctim.tv_nsec;
#endif
    close(fd);const char *name=strrchr(path,'/');name=name?name+1:path;
    J *out=NULL;
    if(!ok)out=reply(NULL,"attachment_file_changed_during_read");
    else if(equal(str(r,"op"),"attachments.previewFile"))out=preview(name,"file",type,p,n);
    else if(queued)out=dc_attachment_queue_stage(s,r,chat,name,type,p,n);
    else{
        const char *hash=str(r,"expectedSHA");dl_attachment_info info;
        if(get(r,"expectedSHA")&&(!hash||dl_attachment_inspect(type,p,n,&info)!=DL_ATTACHMENT_OK||strcmp(hash,info.sha256)))out=reply(NULL,"attachment_file_changed_since_preview");
        else out=stage(s,chat,expected,name,"file",type,p,n);
    }
    free(p);return out;
}
static J *read_message(dc_store *s,const char *chat,int64_t seq,int limit){
    sqlite3_stmt *q=prepare(s,"SELECT state FROM chats WHERE id=?");bind(q,1,chat);J *state=NULL,*message=NULL;
    if(q&&sqlite3_step(q)==SQLITE_ROW){const char *raw=(const char*)sqlite3_column_text(q,0);int n=sqlite3_column_bytes(q,0);if(raw&&n>0&&n<=limit&&strlen(raw)==(size_t)n)state=dunlin_json_parse(raw,(size_t)n);}
    sqlite3_finalize(q);J *messages=get(state,"messages");
    if(json_object_is_type(messages,json_type_array)&&(uint64_t)seq<json_object_array_length(messages))message=json_object_get(json_object_array_get_idx(messages,(size_t)seq));json_object_put(state);return message;
}
static const char read_tool[]="read_chat_attachment";
static const char search_read_tool[]="read_search_result";
static const char read_schema[]=
    "{\"type\":\"function\",\"function\":{\"name\":\"read_chat_attachment\","
    "\"description\":\"Read a page of a committed binary attachment using its handle in this chat. "
    "Returns base64 bytes and the next offset. Use only an attachment handle, never a filesystem path.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{"
    "\"handle\":{\"type\":\"string\",\"pattern\":\"^[0-9a-f]{32}$\"},"
    "\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":1048576},"
    "\"max_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1048576}},"
    "\"required\":[\"handle\",\"offset\",\"max_bytes\"],\"additionalProperties\":false}}}";
static const char search_read_schema[]=
    "{\"type\":\"function\",\"function\":{\"name\":\"read_search_result\","
    "\"description\":\"Read UTF-8 text from this chat's committed full search result. "
    "Use fullResult.handle from the search and continue from nextOffset while truncated is true.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{"
    "\"handle\":{\"type\":\"string\",\"pattern\":\"^[0-9a-f]{32}$\"},"
    "\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":1048576},"
    "\"max_bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1048576}},"
    "\"required\":[\"handle\",\"offset\",\"max_bytes\"],\"additionalProperties\":false}}}";
static int add_read_schema(J *tools,const char *schema){
    J *item=dunlin_json_parse(schema,strlen(schema));
    if(item&&!json_object_array_add(tools,item))return 1;
    json_object_put(item);return 0;
}
static J *attachment_tool_schema(void *ctx){
    dc_attachment_tools *tools=ctx;
    J *all=tools->base->schema(tools->base->ctx);
    if(!json_object_is_type(all,json_type_array)||
       (tools->binary_reads&&!add_read_schema(all,read_schema))||
       (tools->search_reads&&!add_read_schema(all,search_read_schema))){
        json_object_put(all);return NULL;
    }
    return all;
}
static int attachment_tool_args(J *args,const char **handle,size_t *offset,size_t *requested){
    if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=3)return 0;
    const char *id=str(args,"handle");
    J *at=get(args,"offset"),*size=get(args,"max_bytes");
    if(!id||strlen(id)!=32||strspn(id,"0123456789abcdef")!=32||
       !json_object_is_type(at,json_type_int)||json_object_get_int64(at)<0||
       json_object_get_uint64(at)>DL_IMAGE_MAX_BYTES||
       !json_object_is_type(size,json_type_int)||json_object_get_int64(size)<=0||
       json_object_get_uint64(size)>DL_IMAGE_MAX_BYTES)return 0;
    *handle=id;*offset=(size_t)json_object_get_int64(at);*requested=(size_t)json_object_get_int64(size);
    return 1;
}
static ah_status attachment_tool_check(void *ctx,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){
    dc_attachment_tools *tools=ctx;
    int search=tools->search_reads&&!strcmp(name,search_read_tool);
    if(!search&&(!tools->binary_reads||strcmp(name,read_tool)))
        return tools->base->check(tools->base->ctx,name,args,approval,effect,error,cap);
    const char *handle;size_t offset,requested;
    if(!attachment_tool_args(args,&handle,&offset,&requested)){
        snprintf(error,cap,"expected a committed attachment handle and bounded byte range");
        return AH_INVALID_ARGUMENTS;
    }
    *approval=*effect=0;return AH_DONE;
}
static int read_committed_handle(dc_attachment_tools *tools,const char *handle,int search,
                                 void **bytes,size_t *size,dl_attachment_draft *info){
    dc_store *s=tools->store;
    if(!s->attachments)return 0;
    sqlite3_stmt *q=prepare(s,"SELECT seq FROM attachment_messages WHERE scope=1 AND owner=? AND id=?");
    bind(q,1,tools->chat);bind(q,2,handle);
    int64_t seq=-1;
    if(q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_type(q,0)==SQLITE_INTEGER){
        seq=sqlite3_column_int64(q,0);
        if(sqlite3_step(q)!=SQLITE_DONE)seq=-1;
    }
    sqlite3_finalize(q);
    if(seq<0)return 0;
    J *source=read_message(s,tools->chat,seq,attachment_tool_checkpoint_limit);
    char hash[65];
    int64_t position=dc_attachment_message_position(source,handle);
    int search_source=get(source,DC_SEARCH_RESULT_ATTACHMENT)!=NULL;
    int ok=search==search_source&&position>=0&&dc_attachment_message_hash(source,hash)&&
        dl_attachments_info_at(s->attachments,DL_ATTACHMENT_CHAT,tools->chat,seq,position,hash,info)==DL_ATTACHMENT_OK&&
        (info->content.format==DL_ATTACHMENT_FILE||(search&&info->content.format==DL_ATTACHMENT_TEXT))&&
        !strcmp(handle,info->id)&&dc_attachment_manifest_matches_at(source,info,(size_t)position)&&
        dl_attachments_read_at(s->attachments,DL_ATTACHMENT_CHAT,tools->chat,seq,position,hash,bytes,size,info)==DL_ATTACHMENT_OK;
    json_object_put(source);return ok;
}
static ah_status attachment_tool_answer(char **out,ah_status status,const char *message){
    *out=strdup(message);
    return *out?status:AH_FAILED;
}
static ah_status attachment_tool_call(void *ctx,const char *name,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    dc_attachment_tools *tools=ctx;
    int search=tools->search_reads&&!strcmp(name,search_read_tool);
    if(!search&&(!tools->binary_reads||strcmp(name,read_tool)))
        return tools->base->call(tools->base->ctx,name,args,hooks,cap,timeout,out);
    *out=NULL;
    const char *handle;size_t offset,requested;
    if(!attachment_tool_args(args,&handle,&offset,&requested))return AH_INVALID_ARGUMENTS;
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
    void *data=NULL;size_t size=0;
    dl_attachment_draft info;
    if(!read_committed_handle(tools,handle,search,&data,&size,&info))
        return attachment_tool_answer(out,AH_READ_FAILED,search?"search result unavailable in this chat":
                                      "binary attachment handle unavailable in this chat");
    if(search){
        if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){dl_attachment_free(data);return AH_CANCELLED;}
        dc_content_window_status status;
        *out=dc_content_text_page(info.name,data,size,offset,requested,cap,&status);
        dl_attachment_free(data);
        if(*out)return AH_DONE;
        return attachment_tool_answer(out,status==DC_CONTENT_WINDOW_BUDGET?AH_BUDGET:AH_READ_FAILED,
                                      "search result page exceeds the budget or has an invalid byte range");
    }
    if(offset>size){free(data);return attachment_tool_answer(out,AH_READ_FAILED,"attachment offset is beyond end of file");}
    if(cap<260){free(data);return attachment_tool_answer(out,AH_BUDGET,"attachment page exceeds the result budget");}
    if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){free(data);return AH_CANCELLED;}
    size_t length=size-offset, page=(cap-256)/4*3;
    if(length>requested)length=requested;
    if(length>page)length=page;
    char *url=NULL;
    dl_image_status encoded=dl_file_data_url((const unsigned char *)data+offset,length,&url);
    free(data);
    if(encoded!=DL_IMAGE_OK)return AH_FAILED;
    const char *base64=strchr(url,',')+1;
    size_t capacity=strlen(base64)+256;
    char *result=malloc(capacity);
    if(!result){free(url);return AH_FAILED;}
    int n=snprintf(result,capacity,"{\"offset\":%zu,\"nextOffset\":%zu,\"size\":%zu,\"eof\":%s,\"base64\":\"%s\"}",
        offset,offset+length,size,offset+length==size?"true":"false",base64);
    free(url);
    if(n<0||(size_t)n>=capacity||(size_t)n>cap){free(result);return AH_BUDGET;}
    *out=result;return AH_DONE;
}
ah_tool_service dc_attachment_read_tools(dc_attachment_tools *tools){
    return (ah_tool_service){tools,attachment_tool_schema,attachment_tool_check,attachment_tool_call};
}
J *dc_attachments_request(dc_store *s,J *r){
    const char *op=str(r,"op"),*chat=str(r,"chat");if(!s||!op)return reply(NULL,"attachment_invalid_request");
    if(equal(op,"attachments.stageFile")||equal(op,"attachments.previewFile")||equal(op,"attachments.queueFile"))return stage_file(s,r);
    const char *error=equal(op,"attachments.removeQueued")?dc_attachment_draft_check(s,r,chat)
        :chat_check(s,chat,equal(op,"attachments.remove"));if(error)return reply(NULL,error);
    if(equal(op,"attachments.remove")&&get(r,"draftRun"))return reply(NULL,"attachment_selection_changed");
    if(!dc_attachments_initialize(s,0))return reply(NULL,"attachment_schema_invalid");
    if(equal(op,"attachments.pendingList")||equal(op,"attachments.removeQueued")||equal(op,"attachments.readQueued"))return dc_attachment_queue_request(s,r);
    if(equal(op,"attachments.pending")){
        if(!s->attachments)return reply(NULL,NULL);
        dl_attachment_draft a;dl_attachment_status status=dl_attachments_draft(s->attachments,DL_ATTACHMENT_CHAT,chat,&a);
        return reply(status==DL_ATTACHMENT_OK?dc_attachment_view(&a):NULL,status==DL_ATTACHMENT_NOT_FOUND?NULL:status_error(status));
    }
    if(equal(op,"attachments.remove")){
        if(!s->attachments)return reply(NULL,"attachment_selection_changed");
        return reply(NULL,status_error(dl_attachments_remove(s->attachments,DL_ATTACHMENT_CHAT,chat,str(r,"expectedID"))));
    }
    if(!equal(op,"attachments.read"))return reply(NULL,"attachment_unsupported_operation");
    J *sequence=get(r,"sequence");int64_t seq=-1;
    if(sequence){if(!json_object_is_type(sequence,json_type_int)||json_object_get_int64(sequence)<0||json_object_get_uint64(sequence)>INT64_MAX)return reply(NULL,"attachment_sequence_invalid");seq=json_object_get_int64(sequence);}
    if(!s->attachments)return reply(NULL,"attachment_not_found");
    J *message=seq>=0?read_message(s,chat,seq,attachment_checkpoint_limit):NULL;char hash[65]="";
    if(seq>=0&&(!dc_attachment_message_hash(message,hash)||!equal(hash,str(r,"canonicalHash")))){json_object_put(message);return reply(NULL,"attachment_source_changed");}
    dl_attachment_draft a;void *p=NULL;size_t n=0;
    int64_t position=0;
    if(seq>=0&&get(r,"attachmentID"))position=dc_attachment_message_position(message,str(r,"attachmentID"));
    if(position<0){json_object_put(message);return reply(NULL,"attachment_not_found");}
    dl_attachment_status status=seq>=0?dl_attachments_read_at(s->attachments,DL_ATTACHMENT_CHAT,chat,seq,position,hash,&p,&n,&a):
        dl_attachments_read(s->attachments,DL_ATTACHMENT_CHAT,chat,seq,str(r,"draftID"),hash,&p,&n,&a);
    if(status!=DL_ATTACHMENT_OK){json_object_put(message);return reply(NULL,status_error(status));}
    if(seq>=0&&!dc_attachment_manifest_matches_at(message,&a,(size_t)position)){json_object_put(message);free(p);return reply(NULL,"attachment_manifest_invalid");}json_object_put(message);
    J *out=dc_attachment_view(&a);
    int ok=dc_attachment_payload(out,a.content.format,p,n);free(p);
    if(!ok){json_object_put(out);return reply(NULL,"attachment_payload_invalid");}
    return reply(out,NULL);
}
int dc_attachment_admit(dc_store *s,const char *chat,const char *expected,J *settings,dl_attachment_draft *out,char *error,size_t size){
    if(out)memset(out,0,sizeof *out);const char *problem=NULL;
    if(!s||!out||!ident(chat))problem="无效的附件聊天。";
    else if(!dc_attachments_initialize(s,0))problem="附件存储格式不可用，未发送请求。";
    else {
        dl_attachment_status status=s->attachments?dl_attachments_draft(s->attachments,DL_ATTACHMENT_CHAT,chat,out):DL_ATTACHMENT_NOT_FOUND;
        if(status!=DL_ATTACHMENT_OK&&status!=DL_ATTACHMENT_NOT_FOUND)problem="无法读取待发附件，未发送请求。";
        else if((expected&&(status!=DL_ATTACHMENT_OK||strcmp(expected,out->id)))||(!expected&&status!=DL_ATTACHMENT_NOT_FOUND))problem="待发附件已变化，请重新检查后发送。";
        else if(status==DL_ATTACHMENT_OK){
            if(out->content.format==DL_ATTACHMENT_PNG){
                if(!dc_attachment_model_images(settings))problem="当前模型未配置可用的图片输入，请选择支持图片的模型。原图和草稿保留。";
                else if(dc_attachment_policy(s,chat)!=1)problem="此聊天目前仅传文字，请先在模型切换确认中恢复图片输入。待发原图保留。";
            }
            if(!problem){void *p=NULL;size_t n=0;dl_attachment_draft actual;
                if(dl_attachments_read(s->attachments,DL_ATTACHMENT_CHAT,chat,-1,out->id,NULL,&p,&n,&actual)!=DL_ATTACHMENT_OK)problem="附件原始数据校验失败，未发送请求。";
                free(p);
            }
        }
    }
    if(problem&&error&&size)snprintf(error,size,"%s",problem);return problem==NULL;
}
int dc_attachment_model_images(J *settings){
    J *input=get(settings,"desktop_input_modalities");int vision=0;
    for(size_t i=0;json_object_is_type(input,json_type_array)&&i<json_object_array_length(input);i++){
        J *v=json_object_array_get_idx(input,i);if(json_object_is_type(v,json_type_string)&&json_object_get_string_len(v)==5&&equal(json_object_get_string(v),"image"))vision=1;
    }
    return vision&&dunlin_protocol_has_png_input(str(settings,"protocol"));
}
int dc_attachment_policy(dc_store *s,const char *chat){
    if(!s||!ident(chat))return -1;if(!s->attachments)return 1;
    sqlite3_stmt *q=prepare(s,"SELECT images FROM chat_attachment_policy WHERE chat=?");bind(q,1,chat);
    int row=q?sqlite3_step(q):SQLITE_ERROR,value=-1;
    if(row==SQLITE_DONE)value=1;
    else if(row==SQLITE_ROW&&sqlite3_column_type(q,0)==SQLITE_INTEGER&&(sqlite3_column_int64(q,0)==0||sqlite3_column_int64(q,0)==1))value=sqlite3_column_int(q,0);
    sqlite3_finalize(q);return value;
}
static int offload_manifest_image(J *message,const char *key){
 J *parts=get(message,key);if(!json_object_is_type(parts,json_type_array))return 0;
 for(size_t i=0;i<json_object_array_length(parts);i++){
  J *part=json_object_array_get_idx(parts,i);if(!json_object_is_type(part,json_type_object))continue;
  const char *format=str(part,"format");if(format&&!strcmp(format,"png"))return 1;
  if(get(part,"sourceImage"))return 1;
 }
 return 0;
}
int dc_attachment_is_offloaded(dc_store *s,const char *chat,int64_t seq){
 if(!s||!ident(chat))return 0;sqlite3_stmt *q=prepare(s,"SELECT 1 FROM attachment_offloads WHERE chat=? AND seq=?");if(!q)return 0;
 bind(q,1,chat);sqlite3_bind_int64(q,2,seq);int yes=sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return yes;
}
int dc_attachment_offload_oldest(dc_store *s,const char *chat,size_t count,char *error,size_t size){
 if(!s||!ident(chat)||!count){if(error&&size)snprintf(error,size,"invalid_offload_request");return -1;}
 if(!sql(s,"CREATE TABLE IF NOT EXISTS attachment_offloads(chat TEXT NOT NULL,seq INTEGER NOT NULL,created INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(chat,seq))")){
  if(error&&size)snprintf(error,size,"offload_storage_unavailable");return -1;
 }
 J *messages=dc_preparation_messages(s,chat);if(!json_object_is_type(messages,json_type_array)){json_object_put(messages);if(error&&size)snprintf(error,size,"offload_history_unavailable");return -1;}
 size_t selected=0;
 for(size_t i=0;i<json_object_array_length(messages)&&selected<count;i++){
  J *m=json_object_array_get_idx(messages,i);const char *role=str(m,"role");if(!role)continue;
  int image=0;
  if(!strcmp(role,"user"))image=offload_manifest_image(m,"_dunlin_attachments");
  else if(!strcmp(role,"tool"))image=get(m,"_dunlin_tool_image")!=NULL||offload_manifest_image(m,DC_TOOL_ATTACHMENTS);
  if(!image||dc_attachment_is_offloaded(s,chat,(int64_t)i))continue;
  sqlite3_stmt *q=prepare(s,"INSERT OR IGNORE INTO attachment_offloads(chat,seq) VALUES(?,?)");
  int ok=q!=NULL;if(q){bind(q,1,chat);sqlite3_bind_int64(q,2,(int64_t)i);ok=sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);}
  if(!ok){json_object_put(messages);if(error&&size)snprintf(error,size,"offload_storage_unavailable");return -1;}
  selected++;
 }
 json_object_put(messages);return (int)selected;
}
int dc_attachment_set_policy(dc_store *s,const char *chat,int images){
    if(!s||!s->attachments||!ident(chat)||(images!=0&&images!=1)||sqlite3_get_autocommit(s->db))return 0;
    sqlite3_stmt *q=prepare(s,"INSERT INTO chat_attachment_policy(chat,images) VALUES(?,?) ON CONFLICT(chat) DO UPDATE SET images=excluded.images");
    if(q){bind(q,1,chat);sqlite3_bind_int(q,2,images);}int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;
}
