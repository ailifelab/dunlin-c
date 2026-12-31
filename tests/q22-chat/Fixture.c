#include "desktop/chat_followups.h"
#include <assert.h>

/* 只在测试宿主的独占写连接登记当前回合，不启动模型或工具。 */
static dc_chat_input_slot slot;
void fixture_input(dc_store *owner,const char *run){
    if(!run){
        dc_chat_input_retire(&slot);
        assert(sqlite3_exec(owner->db,"UPDATE chats SET state=NULL WHERE id='b'",NULL,NULL,NULL)==SQLITE_OK);
        return;
    }
    sqlite3_stmt *q=NULL;
    assert(sqlite3_prepare_v2(owner->db,"UPDATE chats SET state=json_object('active',json('true'),'_dunlin_run',?) WHERE id='b'",-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_bind_text(q,1,run,-1,SQLITE_TRANSIENT)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(owner->db)==1);
    sqlite3_finalize(q);
    dc_chat_input_register(owner,&slot,"b",run);
}
