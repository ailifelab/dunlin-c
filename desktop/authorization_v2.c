#ifdef __APPLE__
#include "authorization_v2.h"
#include "dunlin/compact/json.h"
#include <string.h>
#include <stdlib.h>
#include <time.h>
typedef struct json_object J;
static J *get(J *o,const char *k){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,k,&v);return v;}
static const char *str(J *o,const char *k){J *v=get(o,k);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int eq(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
static void text(J *o,const char *k,const char *v){json_object_object_add(o,k,json_object_new_string(v?v:""));}
static int may(const char *risk){return eq(risk,"remote-connect");}
J *dc_authorization_risk(J *normalized,int checked,int configured,int blocked,int readonly){
 if(!json_object_is_type(normalized,json_type_object))return NULL;
 /* Deliberately reject unknown members rather than accidentally forwarding
  * text/new_text/old_text, responses, observations or generic payloads. */
 json_object_object_foreach(normalized,key,value){(void)value;if(strcmp(key,"tool")&&strcmp(key,"argv")&&strcmp(key,"path")&&strcmp(key,"workspace")&&strcmp(key,"target"))return NULL;}
 const char *tool=str(normalized,"tool"),*path=str(normalized,"path");
 if(!tool)return NULL;
 const char *risk="host-effect",*rule="unclassified-host-effect";
 if(blocked){risk="blocked";rule="hard-refusal";}
 else if(readonly){risk="readonly";rule="canonical-readonly-plan";}
 else if(checked&&path&&(eq(tool,"write_file")||eq(tool,"patch_file")||eq(tool,"mkdir_workspace")||eq(tool,"write")||eq(tool,"edit"))){risk="workspace-write";rule="workspace-nofollow-parent";}
 else if(configured){risk="remote-connect";rule="configured-ssh-connection-probe";}
 else if(path&&path[0]=='/'){risk="system-effect";rule="outside-bound-workspace";}
 return dc_authorization_scoped(normalized,risk,rule);
}
J *dc_authorization_scoped(J *normalized,const char *risk,const char *rule){
 J *out=json_object_new_object();if(!out)return NULL;
 text(out,"riskClass",risk);text(out,"rule",rule);json_object_object_add(out,"modelMayApprove",json_object_new_boolean(may(risk)));json_object_object_add(out,"action",json_object_get(normalized));return out;
}
J *dc_authorization_verdict(const char *answer,const char *risk){
 J *out=json_object_new_object();if(!out)return NULL;
 text(out,"decision","ask");text(out,"reason","review_unavailable_or_invalid");json_object_object_add(out,"downgraded",json_object_new_boolean(0));
 J *v=answer&&strlen(answer)<=4096?dunlin_json_parse(answer,strlen(answer)):NULL;
 const char *decision=str(v,"decision"),*reason=str(v,"reason");size_t chars=0;if(reason)for(const unsigned char *p=(const unsigned char*)reason;*p;p++)if((*p&0xc0)!=0x80)chars++;
 int valid=json_object_is_type(v,json_type_object)&&decision&&reason&&*reason&&chars<=40&&
  (eq(decision,"allow")||eq(decision,"ask")||eq(decision,"deny"))&&
  json_object_object_length(v)==2;
 if(valid){
  /* Reason is untrusted model data, not executable policy. Never retain a
   * multiline/raw output in audit; the small schema field is all we keep. */
  for(const unsigned char *p=(const unsigned char*)reason;*p;p++)if(*p<32||*p==127)valid=0;
 }
 json_object_object_add(out,"validVerdict",json_object_new_boolean(valid));
 if(valid){int downgrade=eq(decision,"allow")&&!may(risk);text(out,"decision",downgrade?"ask":decision);text(out,"reason",downgrade?"outside_envelope_allow_downgraded":reason);json_object_object_add(out,"downgraded",json_object_new_boolean(downgrade));}
 json_object_put(v);return out;
}
static int schema(dc_store *s){return sqlite3_exec(s->db,
 "CREATE TABLE IF NOT EXISTS grant_risk_v2(grant_id INTEGER PRIMARY KEY,risk TEXT NOT NULL,rule TEXT NOT NULL,via TEXT NOT NULL,model TEXT NOT NULL,decision TEXT NOT NULL,reason TEXT NOT NULL,downgraded INTEGER NOT NULL,at INTEGER NOT NULL);"
 "CREATE TRIGGER IF NOT EXISTS grant_risk_v2_delete AFTER DELETE ON grant_records BEGIN DELETE FROM grant_risk_v2 WHERE grant_id=OLD.id;END;",NULL,NULL,NULL)==SQLITE_OK;}
int dc_authorization_audit(dc_store *s,long long grant,J *risk,J *review,const char *model,int host_allowed){
 if(!s||!grant||!risk||!schema(s))return 0;
 sqlite3_stmt *q=NULL;int ok=sqlite3_prepare_v2(s->db,"INSERT INTO grant_risk_v2 VALUES(?,?,?,?,?,?,?,?,?)",-1,&q,NULL)==SQLITE_OK;
 const char *via=host_allowed?"host_policy":review?"model_review":"host_envelope";
 const char *decision=host_allowed?"allow":review?str(review,"decision"):"mode-policy";
 const char *reason=host_allowed?(eq(str(risk,"riskClass"),"workspace-write")?"verified_workspace_write":str(risk,"rule")):
  review?str(review,"reason"):"host_classification";
 const char *values[]={str(risk,"riskClass"),str(risk,"rule"),via,model?model:"",decision,reason};
 if(ok){sqlite3_bind_int64(q,1,grant);for(int i=0;i<6;i++){if(!values[i])ok=0;else sqlite3_bind_text(q,i+2,values[i],-1,SQLITE_TRANSIENT);}sqlite3_bind_int(q,8,json_object_get_boolean(get(review,"downgraded")));sqlite3_bind_int64(q,9,(sqlite3_int64)time(NULL)*1000);}
 ok=ok&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;
}
int dc_authorization_host_rule(dc_store *s,long long grant,const char *rule){
 sqlite3_stmt *q=NULL;
 if(!s||grant<=0||sqlite3_prepare_v2(s->db,"SELECT 1 FROM grant_risk_v2 WHERE grant_id=? AND rule=? AND via='host_policy' AND decision='allow'",-1,&q,NULL)!=SQLITE_OK)return 0;
 sqlite3_bind_int64(q,1,grant);sqlite3_bind_text(q,2,rule,-1,SQLITE_STATIC);
 int found=sqlite3_step(q)==SQLITE_ROW;sqlite3_finalize(q);return found;
}
void dc_authorization_audit_read(dc_store *s,long long grant,J *row){
 sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(s->db,"SELECT risk,rule,via,model,decision,reason,downgraded,at FROM grant_risk_v2 WHERE grant_id=?",-1,&q,NULL)!=SQLITE_OK)return;
 sqlite3_bind_int64(q,1,grant);
 if(sqlite3_step(q)==SQLITE_ROW){J *v=json_object_new_object();const char *keys[]={"riskClass","rule","via","model","decision","reason"};for(int i=0;i<6;i++)text(v,keys[i],(const char*)sqlite3_column_text(q,i));json_object_object_add(v,"downgraded",json_object_new_boolean(sqlite3_column_int(q,6)));json_object_object_add(v,"at",json_object_new_int64(sqlite3_column_int64(q,7)));json_object_object_add(row,"authorization",v);
  int host=eq(str(v,"via"),"host_policy");
  if(host||(eq(str(v,"via"),"model_review")&&!eq(str(v,"decision"),"ask"))){
   J *audit=json_object_new_object();text(audit,"via",str(v,"via"));text(audit,"approvedBy",host?"Dunlin":str(v,"model"));if(!host)text(audit,"model",str(v,"model"));text(audit,"reason",str(v,"reason"));text(audit,"riskClass",str(v,"riskClass"));json_object_object_add(audit,"firstApprovedAt",json_object_new_int64(sqlite3_column_int64(q,7)));json_object_object_add(row,"audit",audit);
  }
 }
 sqlite3_finalize(q);
}
#endif
