#include "../../desktop/project_files.h"
#include "dunlin/compact/readonly_command.h"
/* 迁移项目时保留用户选定的原始聊天，但清掉派生检索文本。记住新范围的第一条
 * 消息，避免下一次增量整理再次收录旧项目的原文或读取回执。 */
#define memory_schema \
 "CREATE TABLE IF NOT EXISTS compact_memory(" \
 "chat TEXT NOT NULL,seq INTEGER NOT NULL,digest TEXT NOT NULL,role TEXT NOT NULL," \
 "excerpt TEXT NOT NULL,read_record INTEGER,PRIMARY KEY(chat,seq,digest)) WITHOUT ROWID;" \
 "CREATE INDEX IF NOT EXISTS compact_source_position ON compact_sources(chat,seq,digest);" \
 "CREATE TABLE IF NOT EXISTS compact_memory_scope(chat TEXT PRIMARY KEY,first_seq INTEGER NOT NULL);" \
 "CREATE TRIGGER IF NOT EXISTS compact_memory_move AFTER UPDATE OF project ON chat_properties " \
 "WHEN NEW.project<>OLD.project BEGIN " \
 "DELETE FROM compact_memory WHERE chat=NEW.chat;" \
 "INSERT OR REPLACE INTO compact_memory_scope(chat,first_seq) " \
 "SELECT id,COALESCE(json_array_length(state,'$.messages'),0) FROM chats WHERE id=NEW.chat; END;" \
 "CREATE TRIGGER IF NOT EXISTS compact_memory_drop_scope AFTER DELETE ON chats BEGIN " \
 "DELETE FROM compact_memory_scope WHERE chat=OLD.id; END;" \
 "CREATE TRIGGER IF NOT EXISTS compact_memory_delete AFTER DELETE ON chats BEGIN " \
 "DELETE FROM compact_memory WHERE chat=OLD.id;" \
 "DELETE FROM manual_compactions WHERE chat=OLD.id; END;" \
 "CREATE TRIGGER IF NOT EXISTS compact_memory_unlink AFTER DELETE ON compact_sources " \
 "WHEN NOT EXISTS(SELECT 1 FROM compact_sources WHERE chat=OLD.chat AND seq=OLD.seq AND digest=OLD.digest) " \
 "BEGIN DELETE FROM compact_memory WHERE chat=OLD.chat AND seq=OLD.seq AND digest=OLD.digest; END;"

/* 调用方持有检查点保存点，任何写入失败均随原文清单回滚。 */
static int memory_index(dc_compactor *c,int64_t seq,const char *digest,const char *role_name,const char *text,int64_t read_record){
 sqlite3_stmt *q=prep(c->store,"SELECT 1 FROM compact_memory WHERE chat=?1 AND seq=?2 AND digest=?3 AND role=?4 "
  "UNION ALL SELECT 1 FROM compact_memory_scope WHERE chat=?1 AND first_seq>?2 LIMIT 1");
 if(!q)return 0;
 bind(q,1,c->chat);sqlite3_bind_int64(q,2,seq);bind(q,3,digest);bind(q,4,role_name);
 int rc=sqlite3_step(q);
 sqlite3_finalize(q);
 if(rc!=SQLITE_DONE)return rc==SQLITE_ROW;
 char *excerpt=dc_memory_extract(text);
 if(!excerpt)return 0;
 if(!*excerpt){free(excerpt);return 1;}
 q=prep(c->store,"INSERT OR REPLACE INTO compact_memory(chat,seq,digest,role,excerpt,read_record) VALUES(?,?,?,?,?,?)");
 int ok=q&&sqlite3_bind_text(q,1,c->chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
  sqlite3_bind_int64(q,2,seq)==SQLITE_OK&&sqlite3_bind_text(q,3,digest,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
  sqlite3_bind_text(q,4,role_name,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
  sqlite3_bind_text(q,5,excerpt,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
  sqlite3_bind_int64(q,6,read_record)==SQLITE_OK&&sqlite3_step(q)==SQLITE_DONE&&
  sqlite3_changes(c->store->db)==1;
 sqlite3_finalize(q);free(excerpt);
 return ok;
}

/* 默认工具面中的单文件 cat 由宿主执行有界只读观察。只采用此种已完整返回的
 * 字面命令；不解释管道、一般脚本、重定向、临时授权或工作区以外的路径。 */
static int source_field(J *row,const char *key,J *value);
static J *memory_read_page(const char *tool,const char *arguments,const char *root,const char *text){
 if(!tool||!arguments||!root||root[0]!='/'||!root[1]||!text)return NULL;
 J *raw=dunlin_json_parse(text,strlen(text));
 J *args=NULL,*argv=NULL,*page=NULL;
 if(!json_object_is_type(raw,json_type_object))goto done;
 if(!strcmp(tool,"read_file")){
  const char *path=str(raw,"path"),*hash=str(raw,"sha256"),*body=str(raw,"text");
  if(path&&hash&&body&&strlen(path)==(size_t)json_object_get_string_len(get(raw,"path"))&&
     strlen(body)==(size_t)json_object_get_string_len(get(raw,"text"))&&strlen(hash)==64&&
     json_object_get_string_len(get(raw,"sha256"))==64&&strspn(hash,"0123456789abcdef")==64&&
     dc_project_script_input_allowed(path)){
   /* 文档中段可能从代码围栏或凭据行内部开始。上下文不完整时只允许索引路径。 */
   if(memory_document_path(path)&&json_object_get_int64(get(raw,"offset"))>0)
    json_object_object_del(raw,"text");
   page=json_object_get(raw);
  }
  goto done;
 }
 if(strcmp(tool,"shell")||!str(raw,"execution")||strcmp(str(raw,"execution"),"bounded_read_observation")||
    !json_object_is_type(get(raw,"exit_code"),json_type_int)||json_object_get_int64(get(raw,"exit_code"))||
    !json_object_is_type(get(raw,"outputLimitReached"),json_type_boolean)||json_object_get_boolean(get(raw,"outputLimitReached"))||
    !json_object_is_type(get(raw,"effectApplied"),json_type_boolean)||json_object_get_boolean(get(raw,"effectApplied")))goto done;
 const char *output=str(raw,"output");
 if(!output||strlen(output)!=(size_t)json_object_get_string_len(get(raw,"output")))goto done;
 args=dunlin_json_parse(arguments,strlen(arguments));
 const char *command=str(args,"command");
 if(!json_object_is_type(args,json_type_object)||json_object_object_length(args)!=1||!command||
    strlen(command)!=(size_t)json_object_get_string_len(get(args,"command")))goto done;
 argv=dc_literal_broker_words(command);
 if(!json_object_is_type(argv,json_type_array)||json_object_array_length(argv)!=2)goto done;
 const char *program=json_object_get_string(json_object_array_get_idx(argv,0));
 const char *path=json_object_get_string(json_object_array_get_idx(argv,1));
 if(!program||(strcmp(program,"cat")&&strcmp(program,"/bin/cat"))||!path||*path=='-')goto done;
 if(*path=='/'){
  size_t n=strlen(root);
  if(strncmp(path,root,n)||path[n]!='/')goto done;
  path+=n+1;
 }else if(!strncmp(path,"./",2))path+=2;
 if(!dc_project_script_input_allowed(path))goto done;
 char hash[65];dc_sha256(output,strlen(output),hash);
 page=json_object_new_object();
 if(!page||!source_field(page,"path",json_object_new_string(path))||
    !source_field(page,"text",json_object_get(get(raw,"output")))||
    !source_field(page,"sha256",json_object_new_string(hash))){
  json_object_put(page);page=NULL;
 }
done:
 json_object_put(raw);json_object_put(args);json_object_put(argv);return page;
}

#define memory_read_from \
 " FROM tool_records t JOIN run_records a ON a.id=t.run AND a.chat=t.chat " \
 "JOIN chat_workspace_bindings b ON b.chat=t.chat " \
 "WHERE t.chat=?1 AND t.call_id=?2 AND t.result=?3 AND t.historical=0 " \
 "AND t.stage='committed' AND t.outcome='completed' AND t.result_sequence>=0 " \
 "AND (t.name='read_file' OR (t.name='shell' AND t.grant_id IS NULL)) " \
 "AND json_extract(a.snapshot,'$._workspace_binding.device')=b.device " \
 "AND json_extract(a.snapshot,'$._workspace_binding.inode')=b.inode "

/* 仅采纳与本地成功回执逐字一致的读取。绑定工作区、调用编号和完整回执；
 * 同名重复调用无法唯一确认来源时跳过，不能选取其中任意一条。 */
static int memory_record_page(dc_compactor *c,sqlite3_stmt **query,J *row,const char *required,
                              J **out,int64_t *seq,int64_t *record_id){
 *out=NULL;
 const char *id=str(row,"tool_call_id"),*text=str(row,"content");
 if(!role(row,"tool")||!id||!text||get(row,AH_TOOL_CONTEXT_MESSAGE_KEY)||get(row,AH_STEP_INPUT_MESSAGE_KEY)||
    strlen(id)!=(size_t)json_object_get_string_len(get(row,"tool_call_id"))||
    strlen(text)!=(size_t)json_object_get_string_len(get(row,"content")))return 1;
 if(!*query)*query=prep(c->store,"SELECT t.result_sequence,t.id,t.name,t.arguments,json_extract(a.snapshot,'$._workspace_binding.path') "
    memory_read_from "LIMIT 2");
 sqlite3_stmt *q=*query;
 if(!q||sqlite3_bind_text(q,1,c->chat,-1,SQLITE_TRANSIENT)!=SQLITE_OK||
    sqlite3_bind_text(q,2,id,-1,SQLITE_TRANSIENT)!=SQLITE_OK||
    sqlite3_bind_text(q,3,text,-1,SQLITE_TRANSIENT)!=SQLITE_OK)return 0;
 int rc=sqlite3_step(q);
 J *page=NULL;
 if(rc==SQLITE_ROW){
  *seq=sqlite3_column_int64(q,0);*record_id=sqlite3_column_int64(q,1);
  const char *tool=(const char *)sqlite3_column_text(q,2);
  if(tool&&(!required||!strcmp(required,tool)))
   page=memory_read_page(tool,(const char *)sqlite3_column_text(q,3),(const char *)sqlite3_column_text(q,4),text);
  rc=sqlite3_step(q);
 }
 int ok=sqlite3_reset(q)==SQLITE_OK&&(rc==SQLITE_DONE||rc==SQLITE_ROW);
 if(ok&&rc==SQLITE_DONE)*out=page;
 else json_object_put(page);
 return ok;
}
/* 工具回执不进入用户可重新引用的 compact_sources。 */
static int memory_reads(dc_compactor *c,J *source,size_t first,size_t end){
 sqlite3_stmt *q=NULL;
 int ok=1;
 for(size_t i=first;i<end;i++){
  J *row=json_object_array_get_idx(source,i);
  J *page=NULL;int64_t seq=0,record_id=0;
  if(!memory_record_page(c,&q,row,NULL,&page,&seq,&record_id)){ok=0;break;}
  if(!page)continue;
  const char *text=str(row,"content");
  char digest[65];dc_sha256(text,strlen(text),digest);
  const char *body=json_object_to_json_string_ext(page,JSON_C_TO_STRING_PLAIN);
  ok=body&&memory_index(c,seq,digest,"tool",body,record_id);
  json_object_put(page);
  if(!ok)break;
 }
 sqlite3_finalize(q);
 return ok;
}

static J *receipt_content(J *receipt,const char *text);
/* 按行读取、缺少唯一来源的读取均不能据内容自报的路径构造索引。
 * 此处识别回执形状仅用于省略正文，不把未核验字段当作事实。 */
static int memory_unverified_read(J *row){
 const char *text=role(row,"tool")?str(row,"content"):NULL;
 if(!text||*text!='{')return 0;
 J *raw=dunlin_json_parse(text,strlen(text));
 const char *execution=str(raw,"execution");
 int file=str(raw,"path")&&(str(raw,"text")||json_object_is_type(get(raw,"lines"),json_type_array));
 int observed=execution&&!strcmp(execution,"bounded_read_observation")&&str(raw,"output");
 json_object_put(raw);
 return file||observed;
}
/* 可检索、无检索、未启用三种模式不可共用自动摘要。切到纯聊天时仍保留路径。 */
enum { memory_disabled = 0, memory_searchable = 1, memory_without_search = 2 };
static int memory_lookup_mode(dc_compactor *c,J *tools){
 if(!c->basic_policy||c->manual||!c->automatic||c->external||strcmp(c->strategy,"semantic"))return memory_disabled;
 if(json_object_is_type(tools,json_type_array)){
  for(size_t i=0;i<json_object_array_length(tools);i++){
   const char *name=str(get(json_object_array_get_idx(tools,i),"function"),"name");
   if(name&&!strcmp(name,"context_search"))return memory_searchable;
  }
 }
 return memory_without_search;
}
/* 只让已结算、整页读完且上次已成功编入本会话的代码页转为索引。
 * 保留最近几轮的直接定位，排除附件、工具注入和未结束的用户回合。 */
static size_t memory_older_than_turns(dc_compactor *c,J *source){
 unsigned turns=c->retain?c->retain:1;
 int settled=0;
 for(size_t i=json_object_array_length(source);i>0;i--){
  J *row=json_object_array_get_idx(source,i-1);
  if(role(row,"assistant")&&!get(row,"tool_calls")&&str(row,"content"))settled=1;
  if(source_user(row)){
   if(settled&&!--turns)return i-1;
   settled=0;
  }
 }
 return 0;
}
static int memory_has_complete_page(dc_compactor *c,J *page,int64_t seq,int64_t record,const char *digest){
 const char *path=str(page,"path");
 if(!path||!memory_code_path(path)||!json_object_is_type(get(page,"truncated"),json_type_boolean)||
    json_object_get_boolean(get(page,"truncated"))||!json_object_is_type(get(page,"offset"),json_type_int)||
    json_object_get_int64(get(page,"offset"))!=0)return 0;
 sqlite3_stmt *q=prep(c->store,"SELECT m.excerpt FROM compact_memory m JOIN tool_records t "
  "ON t.id=m.read_record AND t.chat=m.chat JOIN run_records r ON r.id=t.run AND r.chat=t.chat "
  "WHERE m.chat=?1 AND m.seq=?2 AND m.digest=?3 AND m.role='tool' AND m.read_record=?4 "
  "AND r.status='completed' AND instr(m.excerpt,?5)>0");
 if(!q)return 0;
 int found=sqlite3_bind_text(q,1,c->chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
  sqlite3_bind_int64(q,2,seq)==SQLITE_OK&&sqlite3_bind_text(q,3,digest,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
  sqlite3_bind_int64(q,4,record)==SQLITE_OK&&sqlite3_bind_text(q,5,path,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
  sqlite3_step(q)==SQLITE_ROW;
 if(found){
  char *entry=dc_memory_extract(json_object_to_json_string_ext(page,JSON_C_TO_STRING_PLAIN));
  const char *stored=(const char *)sqlite3_column_text(q,0);
  found=entry&&stored&&strlen(entry)==(size_t)sqlite3_column_bytes(q,0)&&!strcmp(stored,entry);
  free(entry);
 }
 sqlite3_finalize(q);
 return found;
}
/* 历史摘要不得把源文件函数体、围栏内代码或凭据行再次存成首尾引文。
 * 查询工具仍可按实际回执取得接口索引。只投影历史副本，保留原页定位和
 * 成功回执的哈希；完整文件和工作区绑定仍由原审计记录验证。 */
static J *memory_history(dc_compactor *c,J *source,int lookup){
 J *copy=json_object_new_array();
 sqlite3_stmt *query=NULL;
 if(!copy)return NULL;
 size_t old=lookup==memory_searchable?memory_older_than_turns(c,source):0;
 for(size_t i=0;i<json_object_array_length(source);i++){
  J *row=json_object_array_get_idx(source,i),*page=NULL;
  int64_t seq=0,record=0;
  if(!memory_record_page(c,&query,row,NULL,&page,&seq,&record))goto fail;
  if(!page&&memory_unverified_read(row)){
   page=json_object_new_object();
   if(!page)goto fail;
  }
  J *item=json_object_get(row);
  if(page){
   const char *body=str(page,"text");
   if(!body||memory_code_path(str(page,"path"))||memory_private(body)||
      strstr(body,"```")||strstr(body,"~~~")){
    const char *raw=str(row,"content");
    char digest[65];dc_sha256(raw,strlen(raw),digest);
    if(i<old&&memory_has_complete_page(c,page,seq,record,digest)){
     if(!source_field(page,"lookup",json_object_new_string("context_search"))){
      json_object_put(page);json_object_put(item);goto fail;
     }
     json_object_object_del(page,"path");
    }
    json_object_object_del(page,"text");
    if(!source_field(page,"pageTextCompacted",json_object_new_boolean(1))||
       !source_field(page,"originalReceiptSHA256",json_object_new_string(digest))){
     json_object_put(page);json_object_put(item);goto fail;
    }
    const char *wire=json_object_to_json_string_ext(page,JSON_C_TO_STRING_PLAIN);
    json_object_put(item);item=wire?receipt_content(row,wire):NULL;
   }
   json_object_put(page);
  }
  if(!item||json_object_array_add(copy,item)){json_object_put(item);goto fail;}
 }
 sqlite3_finalize(query);return copy;
fail:
 sqlite3_finalize(query);json_object_put(copy);return NULL;
}
/* 旧的自然语言摘要可能仍引用已转为索引的绝对路径，甚至把省略的源码误作
 * 未执行。只在原问题、唯一只读回执、原回答三者均有精确索引时重建派生输入。
 * 只替换该次查阅。后续回答、其他用户回合、原始约束引文和审计数据保持原样。 */
static int memory_complete_text(dc_compactor *c,J *row,int64_t seq,const char *kind){
 const char *body=str(row,"content");
 if(!role(row,kind)||!body||!*body||get(row,"tool_calls")||
    get(row,AH_STEP_INPUT_MESSAGE_KEY)||get(row,AH_TOOL_CONTEXT_MESSAGE_KEY)||
    get(row,DC_QUEUED_ATTACHMENT_PARENT)||strlen(body)!=(size_t)json_object_get_string_len(get(row,"content")))return 0;
 char hash[65];dc_sha256(body,strlen(body),hash);
 sqlite3_stmt *q=prep(c->store,"SELECT 1 FROM compact_memory WHERE chat=?1 AND seq=?2 AND digest=?3 "
  "AND role=?4 AND excerpt=?5 AND read_record=0");
 if(!q)return 0;
 bind(q,1,c->chat);sqlite3_bind_int64(q,2,seq);bind(q,3,hash);bind(q,4,kind);bind(q,5,body);
 int found=sqlite3_step(q)==SQLITE_ROW;
 sqlite3_finalize(q);
 return found;
}
static J *memory_lookup_note(dc_compactor *c,J *source,J *input,size_t i,const char *summary){
 J *row=json_object_array_get_idx(source,i),*small=json_object_array_get_idx(input,i);
 if(row==small||!role(row,"tool")||!str(small,"content"))return NULL;
 J *wire=dunlin_json_parse(str(small,"content"),strlen(str(small,"content")));
 const char *lookup=str(wire,"lookup");
 int indexed=lookup&&!strcmp(lookup,"context_search")&&!get(wire,"path")&&get(wire,"originalReceiptSHA256");
 json_object_put(wire);
 if(!indexed)return NULL;
 J *question=json_object_array_get_idx(source,i-2),*caller=json_object_array_get_idx(source,i-1);
 J *calls=get(caller,"tool_calls"),*reply=json_object_array_get_idx(source,i+1);
 if(!source_user(question)||!role(caller,"assistant")||!json_object_is_type(calls,json_type_array)||
    json_object_array_length(calls)!=1||!source_user(json_object_array_get_idx(source,i+2)))return NULL;
 J *call=json_object_array_get_idx(calls,0);
 const char *tool=str(get(call,"function"),"name"),*id=str(call,"id");
 if(!tool||strcmp(tool,"read_file")||!id||!str(row,"tool_call_id")||strcmp(id,str(row,"tool_call_id")))return NULL;
 sqlite3_stmt *q=NULL;J *page=NULL,*note=NULL;
 int64_t seq=0,record=0;
 int ok=memory_record_page(c,&q,row,"read_file",&page,&seq,&record);
 sqlite3_finalize(q);
 if(!ok||!page)return NULL;
 const char *path=str(page,"path");
 if(path&&strstr(summary,path)&&seq>=2&&seq<INT64_MAX&&
    memory_complete_text(c,question,seq-2,"user")&&memory_complete_text(c,reply,seq+1,"assistant")){
  /* 从核对过的原回执重新提取接口，不信任数据库里可被改写的摘要正文。 */
  char *entry=dc_memory_extract(json_object_to_json_string_ext(page,JSON_C_TO_STRING_PLAIN));
  char *api=entry?strchr(entry,'\n'):NULL;
  if(api)api++;
  if(api&&*api&&strlen(api)<=512&&!strstr(api,path)){
   char text[896];
   int used=snprintf(text,sizeof text,"Earlier indexed read, derived evidence only. Original request at user sequence %lld "
     "and file location available via context_search. The next reply is the recorded answer, not proof of "
     "other work or permission. Preserve constraints and open tasks. Indexed interface: %s",(long long)seq-2,api);
   if(used>0&&(size_t)used<sizeof text)note=message("user",text);
  }
  free(entry);
 }
 json_object_put(page);
 return note;
}
static J *memory_refresh_lookup(dc_compactor *c,J *source,J *input,size_t cut,const char *summary,int lookup){
 if(lookup!=memory_searchable||*summary=='{')return NULL;
 size_t n=json_object_array_length(input),next=0;
 J *fresh=NULL;
 /* 第一条用户目标始终保留。后面只有完整的单次读取才有资格缩为定位提示。 */
 size_t first=0;
 while(first<n&&!source_user(json_object_array_get_idx(source,first)))first++;
 for(size_t i=first+3;i<cut&&i+2<n;i++){
  J *note=memory_lookup_note(c,source,input,i,summary);
  if(!note)continue;
  if(!fresh)fresh=json_object_new_array();
  if(!fresh){json_object_put(note);return NULL;}
  for(;next<i-2;next++)if(json_object_array_add(fresh,json_object_get(json_object_array_get_idx(input,next)))){
   json_object_put(note);json_object_put(fresh);return NULL;
  }
  if(json_object_array_add(fresh,note)){json_object_put(note);json_object_put(fresh);return NULL;}
  next=i+1;
 }
 if(!fresh)return NULL;
 for(;next<n;next++)if(json_object_array_add(fresh,json_object_get(json_object_array_get_idx(input,next)))){
  json_object_put(fresh);return NULL;
 }
 if(c->budget&&dc_context_text_tokens(fresh)>=c->budget){json_object_put(fresh);return NULL;}
 return fresh;
}

/* 只核对最近两笔单工具回执，不根据用户文字或模型自报的路径推断读取完成。 */
static int memory_paired_call(J *messages,size_t i,const char *name){
 J *row=json_object_array_get_idx(messages,i),*result=json_object_array_get_idx(messages,i+1);
 J *calls=get(row,"tool_calls");
 if(!role(row,"assistant")||!role(result,"tool")||
    !json_object_is_type(calls,json_type_array)||json_object_array_length(calls)!=1)return 0;
 J *call=json_object_array_get_idx(calls,0);
 const char *tool=str(get(call,"function"),"name"),*id=str(call,"id"),*paired=str(result,"tool_call_id");
 return tool&&!strcmp(tool,name)&&id&&*id&&paired&&!strcmp(id,paired)&&str(result,"content");
}

static int memory_verified_lookup_read(dc_compactor *c,J *messages,size_t size){
 if(size<5||!memory_paired_call(messages,size-4,"context_search")||
    !memory_paired_call(messages,size-2,"read_file"))return 0;
 J *lookup=json_object_array_get_idx(messages,size-3),*row=json_object_array_get_idx(messages,size-1);
 sqlite3_stmt *q=NULL;
 J *page=NULL;
 int64_t seq=0,record=0;
 int ok=memory_record_page(c,&q,row,"read_file",&page,&seq,&record);
 sqlite3_finalize(q);
 if(!ok||!page)return 0;
 const char *body=str(page,"text"),*hash=str(page,"sha256");
 char digest[65];
 ok=body&&hash&&json_object_is_type(get(page,"truncated"),json_type_boolean)&&
    !json_object_get_boolean(get(page,"truncated"))&&json_object_is_type(get(page,"offset"),json_type_int)&&
    json_object_get_int64(get(page,"offset"))==0&&json_object_is_type(get(page,"totalBytes"),json_type_int)&&
    json_object_get_int64(get(page,"totalBytes"))==(int64_t)strlen(body);
 if(ok){
  dc_sha256(body,strlen(body),digest);
  ok=!strcmp(digest,hash);
 }
 if(ok){
  /* 只认同一会话同次运行中，原检索确实命中的路径与版本。部分读取或改写后不提示。 */
  q=prep(c->store,"SELECT 1 FROM tool_records r JOIN tool_records h ON r.run=h.run AND h.chat=r.chat "
    "JOIN json_each(h.result) hit WHERE r.id=?1 AND r.chat=?2 AND h.result_sequence=r.result_sequence-2 "
    "AND h.call_id=?3 AND h.result=?4 AND h.name='context_search' AND h.stage='committed' "
    "AND h.outcome='completed' AND h.historical=0 AND json_extract(hit.value,'$.role')='tool' "
    "AND json_extract(hit.value,'$.path')=?5 AND json_extract(hit.value,'$.sha256')=?6 LIMIT 1");
  ok=q&&sqlite3_bind_int64(q,1,record)==SQLITE_OK&&sqlite3_bind_text(q,2,c->chat,-1,SQLITE_TRANSIENT)==SQLITE_OK&&
    sqlite3_bind_text(q,3,str(lookup,"tool_call_id"),-1,SQLITE_TRANSIENT)==SQLITE_OK&&
    sqlite3_bind_text(q,4,str(lookup,"content"),-1,SQLITE_TRANSIENT)==SQLITE_OK&&
    sqlite3_bind_text(q,5,str(page,"path"),-1,SQLITE_TRANSIENT)==SQLITE_OK&&
    sqlite3_bind_text(q,6,hash,-1,SQLITE_TRANSIENT)==SQLITE_OK&&sqlite3_step(q)==SQLITE_ROW;
  sqlite3_finalize(q);
 }
 json_object_put(page);
 return ok;
}
