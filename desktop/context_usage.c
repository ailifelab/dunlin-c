/* 当前对话上下文占用只读视图（Codex 风格信息窗的数据层，macOS GTK 共用）。
 * 窗口按模型能力计算，已用取轨迹中最近一次主回合请求的服务商统计输入 token；
 * 统计缺失时明确不可用，不用估算冒充观测值。 */
#include "context_usage.h"
#include "internal.h"
#include "config_registry.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/session.h"
#include "dunlin/compact/protocol.h"
#include "dunlin/context_budget.h"
#include "../modules/context/token_estimate.h"
#include "../dunlin-compact/platform/clock.h"
#include <json-c/json.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
static sqlite3_stmt *cu_prep(dc_store *s,const char *sql){
 sqlite3_stmt *q=NULL;
 return sqlite3_prepare_v2(s->db,sql,-1,&q,NULL)==SQLITE_OK?q:NULL;
}
static void cu_bind(sqlite3_stmt *q,int index,const char *value){
 sqlite3_bind_text(q,index,value,-1,SQLITE_TRANSIENT);
}
static J *cu_get(J *o,const char *key){
 J *v=NULL;
 if(o&&json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);
 return v;
}
static const char *cu_text(J *o,const char *key){
 J *v=cu_get(o,key);
 return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
}
static int64_t cu_int(J *o,const char *key){
 J *v=cu_get(o,key);
 return json_object_is_type(v,json_type_int)?json_object_get_int64(v):0;
}
static J *cu_reply(J *data,const char *error){
 J *out=json_object_new_object();
 if(!out)return NULL;
 json_object_object_add(out,"ok",json_object_new_boolean(error==NULL));
 if(error)json_object_object_add(out,"error",json_object_new_string(error));
 else json_object_object_add(out,"data",data);
 return out;
}
static J *cu_unavailable(const char *chat,const char *reason){
 J *data=json_object_new_object();
 if(!data)return NULL;
 json_object_object_add(data,"available",json_object_new_boolean(0));
 json_object_object_add(data,"chat",json_object_new_string(chat?chat:""));
 json_object_object_add(data,"reason",json_object_new_string(reason?reason:"当前对话暂不可计量。"));
 return cu_reply(data,NULL);
}
int dc_context_usage_schema(dc_store *s){
 if(!s||!s->db)return 0;
 return sqlite3_exec(s->db,"CREATE TABLE IF NOT EXISTS chat_context_usage("
  "chat TEXT PRIMARY KEY,input_tokens INTEGER NOT NULL,output_tokens INTEGER,"
  "updated INTEGER NOT NULL)",NULL,NULL,NULL)==SQLITE_OK;
}
/* 每次主回合 model.metrics 到达时更新最近用量；辅助摘要（context.model.metrics）
 * 不经过这里，不会覆盖主对话占用。 */
void dc_context_usage_record(dc_store *s,const char *chat,const char *body,size_t length){
 if(!s||!s->db||!chat||!*chat||!body||!length||length>1048576)return;
 J *metrics=dunlin_json_parse(body,length);
 J *in=cu_get(metrics,"input_tokens"),*out=cu_get(metrics,"output_tokens");
 if(json_object_is_type(in,json_type_int)&&json_object_get_int64(in)>=0){
  int64_t input=json_object_get_int64(in);
  int64_t output=json_object_is_type(out,json_type_int)?json_object_get_int64(out):-1;
  sqlite3_stmt *q=cu_prep(s,"INSERT INTO chat_context_usage(chat,input_tokens,output_tokens,updated) "
   "VALUES(?,?,?,?) ON CONFLICT(chat) DO UPDATE SET input_tokens=excluded.input_tokens,"
   "output_tokens=excluded.output_tokens,updated=excluded.updated");
  if(q){
   cu_bind(q,1,chat);
   sqlite3_bind_int64(q,2,input);
   if(output>=0)sqlite3_bind_int64(q,3,output);else sqlite3_bind_null(q,3);
   sqlite3_bind_int64(q,4,(int64_t)ah_linux_now_ms(NULL));
   sqlite3_step(q);
   sqlite3_finalize(q);
  }
 }
 json_object_put(metrics);
}
/* 最近一次主回合（不含辅助摘要）的 model.metrics 输入/输出统计。 */
static int cu_latest_usage(const char *directory,const char *chat,int64_t *input,int64_t *output){
 *input=-1;*output=-1;
 if(!directory||!chat)return 0;
 char path[4200];
 int n=snprintf(path,sizeof path,"%s/trajectory.sqlite",directory);
 if(n<0||(size_t)n>=sizeof path)return 0;
 sqlite3 *db=NULL;
 if(sqlite3_open_v2(path,&db,SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK){
  if(db)sqlite3_close(db);
  return 0;
 }
 sqlite3_busy_timeout(db,500);
 sqlite3_stmt *q=NULL;
 int ok=0;
 if(sqlite3_prepare_v2(db,"SELECT e.body FROM events e JOIN segments s ON s.id=e.segment "
   "WHERE s.chat=? AND e.kind='model.metrics' ORDER BY e.id DESC LIMIT 1",-1,&q,NULL)==SQLITE_OK){
  sqlite3_bind_text(q,1,chat,-1,SQLITE_TRANSIENT);
  if(sqlite3_step(q)==SQLITE_ROW){
   const char *body=(const char*)sqlite3_column_text(q,0);
   int len=sqlite3_column_bytes(q,0);
   if(body&&len>0&&len<=1048576){
    J *metrics=dunlin_json_parse(body,(size_t)len);
    J *in=cu_get(metrics,"input_tokens"),*out=cu_get(metrics,"output_tokens");
    if(json_object_is_type(in,json_type_int)&&json_object_get_int64(in)>=0){
     *input=json_object_get_int64(in);
     ok=1;
    }
    if(json_object_is_type(out,json_type_int)&&json_object_get_int64(out)>=0)*output=json_object_get_int64(out);
    json_object_put(metrics);
   }
  }
  sqlite3_finalize(q);
 }
 sqlite3_close(db);
 return ok;
}
/* 完整会话 token：对聊天完整规范历史的启发式估算（与运行时同一定价器）。 */
static int cu_full_tokens(dc_store *s,const char *chat,size_t *tokens){
 *tokens=0;
 sqlite3_stmt *q=cu_prep(s,"SELECT state FROM chats WHERE id=?");
 if(!q)return 0;
 cu_bind(q,1,chat);
 int ok=0;
 if(sqlite3_step(q)==SQLITE_ROW){
  const char *raw=(const char*)sqlite3_column_text(q,0);
  int n=sqlite3_column_bytes(q,0);
  if(!raw||n<=0){ok=1;*tokens=0;}
  else if(n<=16777216){
   J *checkpoint=dunlin_json_parse(raw,(size_t)n);
   J *messages=cu_get(checkpoint,"messages");
   if(json_object_is_type(messages,json_type_array)){
    *tokens=dc_context_text_tokens(messages);
    ok=1;
   }
   json_object_put(checkpoint);
  }
 }
 sqlite3_finalize(q);
 return ok;
}
/* 历史压缩 token：最近一次已提交压缩摘要按同一启发式估算，并附来源消息数。 */
static void cu_compaction(dc_store *s,const char *chat,J *data){
 J *compaction=json_object_new_object();
 if(!compaction)return;
 sqlite3_stmt *q=cu_prep(s,"SELECT summary,source_count,before_bytes,after_bytes FROM compaction_records "
  "WHERE chat=? AND status='committed' ORDER BY id DESC LIMIT 1");
 int found=0;
 if(q){
  cu_bind(q,1,chat);
  if(sqlite3_step(q)==SQLITE_ROW){
   const char *summary=(const char*)sqlite3_column_text(q,0);
   int source_count=sqlite3_column_int(q,1);
   int64_t before=sqlite3_column_int64(q,2),after=sqlite3_column_int64(q,3);
   size_t tokens=0;
   if(summary&&*summary){
    J *array=json_object_new_array(),*message=json_object_new_object();
    if(array&&message){
     json_object_object_add(message,"role",json_object_new_string("system"));
     json_object_object_add(message,"content",json_object_new_string(summary));
     json_object_array_add(array,message);
     tokens=dc_context_text_tokens(array);
    } else {
     if(message)json_object_put(message);
    }
    json_object_put(array);
   }
   json_object_object_add(compaction,"active",json_object_new_boolean(1));
   json_object_object_add(compaction,"tokens",json_object_new_int64((int64_t)tokens));
   json_object_object_add(compaction,"sourceMessages",json_object_new_int(source_count));
   json_object_object_add(compaction,"beforeBytes",json_object_new_int64(before));
   json_object_object_add(compaction,"afterBytes",json_object_new_int64(after));
   found=1;
  }
  sqlite3_finalize(q);
 }
 if(!found)json_object_object_add(compaction,"active",json_object_new_boolean(0));
 json_object_object_add(data,"compaction",compaction);
}
J *dc_context_usage_request(dc_store *s,J *request){
 const char *chat=cu_text(request,"chat");
 if(!s||!chat||!*chat||strlen(chat)>64)return cu_reply(NULL,"invalid_context_usage_request");
 J *indicator=NULL;
 if(json_object_object_get_ex(request,"indicatorOnly",&indicator)&&!json_object_is_type(indicator,json_type_boolean))
  return cu_reply(NULL,"invalid_context_usage_request");
 int indicator_only=indicator&&json_object_get_boolean(indicator);
 sqlite3_stmt *q=cu_prep(s,"SELECT COALESCE(model,''),COALESCE(archived,0) FROM chat_properties WHERE chat=?");
 if(!q)return cu_reply(NULL,"storage_error");
 cu_bind(q,1,chat);
 int row=sqlite3_step(q);
 if(row!=SQLITE_ROW){sqlite3_finalize(q);return cu_unavailable(chat,"聊天不存在。");}
 char model[128]="";
 const char *model_value=(const char*)sqlite3_column_text(q,0);
 if(model_value&&strlen(model_value)<sizeof model)snprintf(model,sizeof model,"%s",model_value);
 int archived=sqlite3_column_int(q,1);
 sqlite3_finalize(q);
 if(!model[0])return cu_unavailable(chat,"当前对话尚未绑定模型。");
 q=cu_prep(s,"SELECT models FROM configuration_registry WHERE singleton=1 ORDER BY revision DESC LIMIT 1");
 J *models=NULL;
 if(q){
  if(sqlite3_step(q)==SQLITE_ROW){
   const char *raw=(const char*)sqlite3_column_text(q,0);
   if(raw)models=dunlin_json_parse(raw,strlen(raw));
  }
  sqlite3_finalize(q);
 }
 J *profile=NULL;
 if(json_object_is_type(models,json_type_array))
  for(size_t i=0;i<json_object_array_length(models);i++){
   J *item=json_object_array_get_idx(models,i);
   if(!strcmp(cu_text(item,"id")?cu_text(item,"id"):"",model)){profile=item;break;}
  }
 if(!profile){json_object_put(models);return cu_unavailable(chat,"模型配置已变化或不可用，请刷新模型设置。");}
 dc_context_capabilities caps={
  .model_limit=(uint64_t)cu_int(profile,"contextLimit"),
  .deployment_limit=(uint64_t)cu_int(profile,"deploymentLimit"),
  .selected_limit=(uint64_t)cu_int(profile,"contextBudget"),
  .client_limit=4194304,
  .output_limit=DUNLIN_OUTPUT_TOKENS_MAX,
  .requested_output=(uint64_t)cu_int(profile,"maxOutput"),
  .overhead_reserve=cu_get(profile,"contextReserve")?(uint64_t)cu_int(profile,"contextReserve"):512};
 const char *limits[]={"outputLimit","advertisedOutputLimit"};
 for(size_t i=0;i<2;i++)if(cu_get(profile,limits[i])&&(uint64_t)cu_int(profile,limits[i])<caps.output_limit)
  caps.output_limit=(uint64_t)cu_int(profile,limits[i]);
 int64_t input_limit=0;
 if(dc_config_model_input_limit(s,profile,&input_limit)&&input_limit<0)input_limit=0;
 dc_context_range range;
 dc_context_status status=dc_context_budget_with_input_limit(&caps,(uint64_t)input_limit,&range);
 if(status!=DC_CONTEXT_VALID){
  json_object_put(models);
  return cu_unavailable(chat,"模型上下文窗口未知或配置无效，请在模型设置中确认窗口。");
 }
 int64_t used=-1,output=-1,updated=0;
 int observed=0;
 q=cu_prep(s,"SELECT input_tokens,output_tokens,updated FROM chat_context_usage WHERE chat=?");
 if(q){
  cu_bind(q,1,chat);
  if(sqlite3_step(q)==SQLITE_ROW){
   used=sqlite3_column_int64(q,0);
   output=sqlite3_column_type(q,1)==SQLITE_NULL?-1:sqlite3_column_int64(q,1);
   updated=sqlite3_column_int64(q,2);
   observed=used>=0;
  }
  sqlite3_finalize(q);
 }
 if(!observed)observed=cu_latest_usage(s->directory,chat,&used,&output);
 J *data=json_object_new_object();
 if(!data){json_object_put(models);return NULL;}
 json_object_object_add(data,"available",json_object_new_boolean(1));
 json_object_object_add(data,"chat",json_object_new_string(chat));
 json_object_object_add(data,"model",json_object_new_string(model));
 json_object_object_add(data,"archived",json_object_new_boolean(archived!=0));
 /* window 是当前生效窗口（selected），maximum 是模型声明的上限；两者可能因
  * contextBudget 覆盖而不同，界面同时展示避免误导。 */
 json_object_object_add(data,"window",json_object_new_int64((int64_t)range.selected));
 json_object_object_add(data,"maximum",json_object_new_int64((int64_t)range.maximum));
 json_object_object_add(data,"outputReserve",json_object_new_int64((int64_t)range.output));
 json_object_object_add(data,"overheadReserve",json_object_new_int64((int64_t)caps.overhead_reserve));
 json_object_object_add(data,"inputBudget",json_object_new_int64((int64_t)range.input_budget));
 /* 消息流会频繁刷新图标。只有详情请求才读取完整会话和历史摘要，避免
  * 在读线程反复解析大段 JSON。默认请求及两种视图的窗口、用量口径不变。 */
 if(!indicator_only){
  size_t full_tokens=0;
  if(cu_full_tokens(s,chat,&full_tokens))
   json_object_object_add(data,"fullTokens",json_object_new_int64((int64_t)full_tokens));
  cu_compaction(s,chat,data);
 }
 if(observed){
  int64_t remaining=(int64_t)range.selected>used?(int64_t)range.selected-used:0;
  json_object_object_add(data,"usedTokens",json_object_new_int64(used));
  if(output>=0)json_object_object_add(data,"outputTokens",json_object_new_int64(output));
  json_object_object_add(data,"remainingTokens",json_object_new_int64(remaining));
  int64_t percent=(range.selected?used*10000/(int64_t)range.selected:0);
  json_object_object_add(data,"usedPercent",json_object_new_int64(percent));
  if(updated)json_object_object_add(data,"updatedAt",json_object_new_int64(updated));
  json_object_object_add(data,"source",json_object_new_string("provider-metrics"));
 }else{
  json_object_object_add(data,"source",json_object_new_string("none"));
  json_object_object_add(data,"reason",json_object_new_string("尚无服务商返回的请求用量。"));
 }
 json_object_put(models);
 return cu_reply(data,NULL);
}
