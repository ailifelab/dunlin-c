/* 归档和清理共用同一条持久化边界。只有单聊确认可以处理已停回合，
 * 不能从选中数量、active 位或历史上曾存在调度推断本次授权。 */
typedef enum { CLEANUP_BLOCKED, CLEANUP_IDLE, CLEANUP_STOPPED, CLEANUP_STOPPED_TURN } cleanup_state;

static int stopped_schedule(dc_store *s,const char *id,J *state,const char *run){
 J *messages=get(state,"messages"),*source=NULL;
 size_t sequence=json_object_array_length(messages);
 while(sequence){
  J *m=json_object_array_get_idx(messages,--sequence);
  const char *role=str(m,"role");
  if(!role)return 0;
  if(!strcmp(role,"user")){source=get(m,"_dunlin_schedule");break;}
 }
 const char *kind=str(source,"kind");
 J *rows=get(source,"occurrences");
 if(!kind||strcmp(kind,"schedule")||!json_object_is_type(rows,json_type_array))return 0;
 size_t count=json_object_array_length(rows);
 if(!count||count>DL_SCHEDULE_SCAN_MAX)return 0;
 for(size_t i=0;i<count;++i){
  J *row=json_object_array_get_idx(rows,i),*revision=get(row,"revision"),*at=get(row,"scheduledAtMs");
  const char *schedule=str(row,"id");
  dl_schedule_receipt receipt;
  if(!ident(schedule)||!json_object_is_type(revision,json_type_int)||!json_object_is_type(at,json_type_int)||
     dl_schedule_store_receipt(s->db,(dl_schedule_scope){"local",id},schedule,json_object_get_int64(revision),
       json_object_get_int64(at),&receipt)!=DL_SCHEDULE_STORE_OK||strcmp(run,receipt.run)||
     receipt.source_sequence!=(int64_t)sequence||
     (receipt.state!=DL_SCHEDULE_FAILED&&receipt.state!=DL_SCHEDULE_STOPPED&&receipt.state!=DL_SCHEDULE_INTERRUPTED))return 0;
 }
 return 1;
}

/* 旧回合可能只落盘了运行结果。必须由同一聊天、同一轮的结束记录证明已停，
 * 不能把缺少 pending 或没有本地执行者当作效果已结算。 */
static int stopped_turn(dc_store *s,const char *id,J *state,const char *run,int stale_unfinished){
 if(!dc_chat_foreground_turn(s,id,state))return 0;
 J *messages=get(state,"messages");
 size_t n=json_object_array_length(messages);
 while(n){
  J *m=json_object_array_get_idx(messages,--n);
  const char *role=str(m,"role");
  if(!role)return 0;
  if(!strcmp(role,"user")&&!get(m,AH_STEP_INPUT_MESSAGE_KEY)){
   if(json_object_object_get_ex(m,"_dunlin_schedule",NULL))return 0;
   break;
  }
 }
 /* 已结束或陈旧的运行证明任务已停止；残留的授权、待处理标记和中断/未知工具
  * 记录随聊天一起清理，不再作为阻止用户删除失败/停止任务的理由。 */
 sqlite3_stmt *q=stale_unfinished?prep(s,
   "SELECT 1 FROM run_records WHERE chat=?1 AND id=?2 AND finished IS NULL "
   "AND status IN('running','busy') "
   "AND NOT EXISTS(SELECT 1 FROM run_records WHERE chat=?1 AND id<>?2 AND status='running')"):prep(s,
   "SELECT 1 FROM run_records WHERE chat=?1 AND id=?2 AND typeof(finished)='integer' "
   "AND status IN('busy','failed','cancelled','timeout','unknown') "
   "AND NOT EXISTS(SELECT 1 FROM run_records WHERE chat=?1 AND status='running')");
 if(!q)return 0;
 bind(q,1,id);
 bind(q,2,run);
 int ok=sqlite3_step(q)==SQLITE_ROW&&sqlite3_step(q)==SQLITE_DONE;
 sqlite3_finalize(q);
 return ok;
}

static cleanup_state cleanup_checkpoint(dc_store *s,const char *id,J *state,int active,const char *unfinished,int stale_auth){
 J *version=get(state,"version"),*cursor=get(state,"active"),*status=get(state,"status");
 if(!json_object_is_type(version,json_type_int)||(json_object_get_int64(version)!=1&&json_object_get_int64(version)!=2)||
    !json_object_is_type(get(state,"messages"),json_type_array)||!json_object_is_type(cursor,json_type_boolean)||
    json_object_get_boolean(cursor)!=active)return CLEANUP_BLOCKED;
 int has_status=json_object_object_get_ex(state,"status",NULL)!=0;
 int64_t code=has_status?json_object_get_int64(status):AH_DONE;
 if(has_status&&(!json_object_is_type(status,json_type_int)||code<AH_DONE||code>AH_TIMEOUT))return CLEANUP_BLOCKED;
 const char *run=str(state,"_dunlin_run");
 int busy=has_status&&code==AH_BUSY;
 /* 已停止的前景回合（含 unknown 结果、陈旧未完成运行、残留待处理标记/授权/
  * 中断工具记录）：只要本进程没有持有该聊天的运行操作就允许删除并清理。 */
 if(active&&ident(run)&&(unfinished?ident(unfinished)&&!strcmp(unfinished,run):1)){
  if(stopped_turn(s,id,state,run,unfinished!=NULL))return CLEANUP_STOPPED_TURN;
 }
 if(has_status&&code==AH_UNKNOWN)return CLEANUP_BLOCKED;
 if(busy)return CLEANUP_BLOCKED;
 if(!active&&!unfinished){
  const char *keys[]={"pending","sealed",AH_PENDING_OPERATION_KEY,"pending_arguments","parallel_reads"};
  for(size_t i=0;i<sizeof keys/sizeof *keys;++i)
   if(json_object_object_get_ex(state,keys[i],NULL))return CLEANUP_BLOCKED;
  return stale_auth?CLEANUP_BLOCKED:CLEANUP_IDLE;
 }
 return ident(run)&&(!unfinished||!strcmp(unfinished,run))&&stopped_schedule(s,id,state,run)
     ?CLEANUP_STOPPED:CLEANUP_BLOCKED;
}

static cleanup_state cleanup_policy(dc_store *s,const char *id){
 if(dc_media_chat_busy(s,id)||dc_extensions_chat_busy(s,id))return CLEANUP_BLOCKED;
 /* 激活状态只在当前写连接中有效。独立读视图可以预览，提交和归档必须在
  * 写连接复核，防止两个回合间还没有运行记录时误删。重启后不推断已激活。 */
 if(sqlite3_db_readonly(s->db,"main")!=1){
  sqlite3_stmt *armed=prep(s,"SELECT 1 FROM temp.goal_activation a JOIN chat_goal_changes g "
    "ON g.chat=a.chat AND g.goal=a.goal AND g.revision=a.revision "
    "WHERE a.chat=?1 AND g.seq=(SELECT MAX(seq) FROM chat_goal_changes WHERE chat=?1)");
  if(!armed)return CLEANUP_BLOCKED;
  bind(armed,1,id);
  int idle=sqlite3_step(armed)==SQLITE_DONE;
  sqlite3_finalize(armed);
  if(!idle)return CLEANUP_BLOCKED;
 }
 sqlite3_stmt *q=prep(s,
   "SELECT c.state,m.active,r.id,"
   "(EXISTS(SELECT 1 FROM grant_records WHERE chat=?1 AND status IN('awaiting','issued_once')) "
   "OR EXISTS(SELECT 1 FROM capability_leases WHERE chat=?1 AND state IN('active','revoking'))) "
   "FROM chats c JOIN chat_properties m ON m.chat=c.id "
   "LEFT JOIN run_records r ON r.chat=c.id AND r.finished IS NULL WHERE c.id=?1 "
   "AND NOT EXISTS(SELECT 1 FROM agent_jobs WHERE chat=?1 AND state IN('running','waiting','cancel_requested')) "
   "AND NOT EXISTS(SELECT 1 FROM session_schedule_receipts WHERE identity='local' AND session=?1 AND state IN(?2,?3)) LIMIT 2");
 if(!q)return CLEANUP_BLOCKED;
 bind(q,1,id);
 sqlite3_bind_int(q,2,DL_SCHEDULE_RUNNING);
 sqlite3_bind_int(q,3,DL_SCHEDULE_EFFECT_UNKNOWN);
 cleanup_state result=CLEANUP_BLOCKED;
 if(sqlite3_step(q)==SQLITE_ROW){
  int active=sqlite3_column_int(q,1),stale_auth=sqlite3_column_int(q,3);
  const char *run=(const char *)sqlite3_column_text(q,2);
  if(sqlite3_column_type(q,0)==SQLITE_NULL){
   if(!active&&!run&&!stale_auth)result=CLEANUP_IDLE;
  }else{
   const char *raw=(const char *)sqlite3_column_text(q,0);
   int n=sqlite3_column_bytes(q,0);
   J *state=raw&&n>0&&n<=8388608&&strlen(raw)==(size_t)n?dunlin_json_parse(raw,(size_t)n):NULL;
   if(state)result=cleanup_checkpoint(s,id,state,active,run,stale_auth);
   json_object_put(state);
  }
  /* 同一聊天不允许拿一份调度回执覆盖另一次未完成的运行。 */
  if(sqlite3_step(q)!=SQLITE_DONE)result=CLEANUP_BLOCKED;
 }
 sqlite3_finalize(q);
 return result;
}

/* 防止预览后换成同名聊天、同长度草稿或另一轮输入。原文只在当前连接中参与核对。 */
static int cleanup_stamp(dc_store *s,const char *id,J *data,char out[65]){
 sqlite3_stmt *q=prep(s,
  "SELECT json_array(c.id,t.epoch,c.title,c.state,c.workspace,m.draft,m.archived,m.project,m.model,m.pinned,?2,"
  "(SELECT MAX(seq) FROM chat_goal_changes WHERE chat=?1),"
  "(SELECT json_group_array(json_array(id,revision)) FROM (SELECT id,revision FROM graph_nodes "
  " WHERE source_chat=?1 AND kind='memory' AND independent=0 AND state!='deleted' ORDER BY id))) "
  "FROM chats c JOIN chat_properties m ON m.chat=c.id LEFT JOIN trace_chat_epochs t ON t.chat=c.id WHERE c.id=?1");
 if(!q)return 0;
 bind(q,1,id);
 bind(q,2,json_object_to_json_string_ext(data,JSON_C_TO_STRING_PLAIN));
 const char *raw=sqlite3_step(q)==SQLITE_ROW?(const char *)sqlite3_column_text(q,0):NULL;
 int ok=raw!=NULL;
 if(ok)dc_sha256(raw,(size_t)sqlite3_column_bytes(q,0),out);
 sqlite3_finalize(q);
 return ok;
}
