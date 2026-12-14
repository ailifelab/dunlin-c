#ifdef __APPLE__
#include "ssh_broker.h"
int dc_ssh_audit_finish(sqlite3 *db,const char *id,const char *state,int spawned,int code,const char *hash){
 sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(db,"UPDATE ssh_broker_audit SET state=?,ssh_spawned=?,exit_code=?,output_sha256=? WHERE id=? AND state='admitted'",-1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_text(q,1,state,-1,SQLITE_TRANSIENT);if(spawned<0)sqlite3_bind_null(q,2);else sqlite3_bind_int(q,2,spawned);sqlite3_bind_int(q,3,code);sqlite3_bind_text(q,4,hash,-1,SQLITE_TRANSIENT);sqlite3_bind_text(q,5,id,-1,SQLITE_TRANSIENT);
 int ok=sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(db)==1;sqlite3_finalize(q);return ok;
}
#endif
