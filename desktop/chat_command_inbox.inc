/* 在聊天的原写宿主内维护活跃插入点。不能把一条旧进度、重启后残留的状态
 * 或待审批的任务当作新的运行。锁内只比较和复制短标识，不调用数据库或宿主。 */
#include <pthread.h>

struct dc_chat_inputs {
    pthread_mutex_t mutex;
    dc_chat_input_slot *head;
};

struct dc_chat_inputs *dc_chat_inputs_open(void){
    struct dc_chat_inputs *table=calloc(1,sizeof *table);
    if(table&&pthread_mutex_init(&table->mutex,NULL)){free(table);return NULL;}
    return table;
}
void dc_chat_inputs_close(struct dc_chat_inputs *table){
    if(!table)return;
    pthread_mutex_destroy(&table->mutex);
    free(table);
}

void dc_chat_input_register(dc_store *s,dc_chat_input_slot *slot,const char *chat,const char *run){
    dc_store *owner=s->goal_owner?s->goal_owner:s;
    struct dc_chat_inputs *table=owner->chat_inputs;
    if(!table||slot->table||!chat||!*chat||strlen(chat)>64||!run_hash(run))return;
    strcpy(slot->chat,chat);
    strcpy(slot->run,run);
    slot->table=table;
    pthread_mutex_lock(&table->mutex);
    slot->next=table->head;
    table->head=slot;
    pthread_mutex_unlock(&table->mutex);
}
void dc_chat_input_retire(dc_chat_input_slot *slot){
    struct dc_chat_inputs *table=slot->table;
    if(!table)return;
    pthread_mutex_lock(&table->mutex);
    dc_chat_input_slot **at=&table->head;
    while(*at&&*at!=slot)at=&(*at)->next;
    if(*at)*at=slot->next;
    pthread_mutex_unlock(&table->mutex);
    slot->table=NULL;
    slot->next=NULL;
}
static int input_target(dc_store *s,const char *chat,char out[65]){
    struct dc_chat_inputs *table=s->chat_inputs;
    if(!table)return 0;
    int found=0;
    pthread_mutex_lock(&table->mutex);
    for(dc_chat_input_slot *i=table->head;i;i=i->next){
        if(strcmp(chat,i->chat))continue;
        memcpy(out,i->run,65);
        found++;
    }
    pthread_mutex_unlock(&table->mutex);
    return found==1;
}
static int online_current(dc_store *s,const char *chat,const char *run){
    char offered[65];
    if(!input_target(s,chat,offered)||strcmp(run,offered))return 0;
    sqlite3_stmt *stmt=query(s,"SELECT 1 FROM chats c JOIN chat_properties p ON p.chat=c.id"
        " WHERE c.id=?1 AND p.archived=0 AND CASE WHEN json_valid(c.state) THEN"
        " json_type(c.state,'$.active')='true' AND json_extract(c.state,'$._dunlin_run')=?2 ELSE 0 END");
    int ok=stmt&&bind(stmt,1,chat)&&bind(stmt,2,run)&&sqlite3_step(stmt)==SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

/* 单行确认不把整份队列正文带到本机连接上。消耗、撤销、仍在待发区分开表示。 */
static J *online_receipt(dc_store *s,const char *chat,const char *id){
    sqlite3_stmt *q=query(s,"SELECT CAST(seq AS TEXT),digest,steer_run IS NOT NULL,"
        " CASE WHEN withdrawn THEN 'withdrawn' WHEN canonical_seq IS NULL THEN 'pending'"
        " ELSE 'committed' END FROM chat_followups WHERE chat=?1 AND id=?2");
    J *out=NULL;
    if(q&&bind(q,1,chat)&&bind(q,2,id)&&sqlite3_step(q)==SQLITE_ROW){
        out=json_object_new_object();
        if(out){
            json_object_object_add(out,"chat",json_object_new_string(chat));
            json_object_object_add(out,"id",json_object_new_string(id));
            json_object_object_add(out,"receipt",json_object_new_string((const char *)sqlite3_column_text(q,0)));
            json_object_object_add(out,"version",json_object_new_string((const char *)sqlite3_column_text(q,1)));
            json_object_object_add(out,"insertRequested",json_object_new_boolean(sqlite3_column_int(q,2)));
            json_object_object_add(out,"state",json_object_new_string((const char *)sqlite3_column_text(q,3)));
        }
    }
    sqlite3_finalize(q);
    return out;
}
