#include "remote_hosts.h"
#include "docker_broker.h"
#include "dunlin/identity.h"
#include "dunlin/knowledge.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
typedef struct json_object J;
static atomic_int entered,finish;
/* 只阻塞本进程线程，取消后仍等测试释放，以核对结算窗口。 */
static dl_job_state hold(void *ctx,const dl_job_worker *w,int *code){
 (void)ctx;
 atomic_store(&entered,1);
 while(!atomic_load(&finish))usleep(1000);
 *code=0;
 return w->cancelled(w->user)?DL_JOB_CANCELLED:DL_JOB_COMPLETED;
}
static void sql(sqlite3 *db,const char *query){
 char *reason=NULL;
 int rc=sqlite3_exec(db,query,NULL,NULL,&reason);
 if(rc!=SQLITE_OK)fprintf(stderr,"fixture SQL failed %s\n",reason);
 assert(rc==SQLITE_OK);
}
static J *request(dc_store *s,const char *body){
#ifdef BEFORE
 J *q=json_tokener_parse(body);assert(q);
 J *v=dc_remote_hosts_request(s,q);
 json_object_put(q);
#else
 char *raw=dc_workspace_request(s,body);assert(raw);
 J *v=json_tokener_parse(raw);dc_free(raw);
#endif
 assert(v&&sqlite3_get_autocommit(s->db));return v;
}
static int save(dc_store *s,const char *name){
 char buf[512];
 snprintf(buf,sizeof buf,"{\"op\":\"remote_hosts.save\",\"expectedRevision\":0,\"host\":{\"name\":\"%s\",\"host\":\"127.0.0.1\",\"port\":2222,\"user\":\"fixture\",\"identity\":\"/nonexistent/private\",\"known_hosts\":\"/nonexistent/known\"}}",name);
 J *v=request(s,buf);int n=json_object_get_int(json_object_object_get(json_object_object_get(v,"data"),"revision"));
 assert(n>0);json_object_put(v);return n;
}
static void audit(sqlite3 *db,const char *id,const char *name){
 char *q=sqlite3_mprintf("INSERT INTO ssh_broker_audit(id,chat,target,host,port,user,identity,known_hosts,target_revision,command_summary,command_sha256,grant_id,state,ssh_spawned) SELECT %Q,'fixture',name,host,port,user,identity,known_hosts,revision,'fixture','fixture',0,'admitted',0 FROM remote_hosts WHERE name=%Q",id,name);
 sql(db,q);sqlite3_free(q);assert(sqlite3_changes(db)==1);
}
static void check(dc_store *s,const char *name,int rev,const char *reason){
 char buf[256];snprintf(buf,sizeof buf,"{\"op\":\"remote_hosts.remove\",\"name\":\"%s\",\"expectedRevision\":%d}",name,rev);
 J *before=dc_remote_host_load(s->db,name);assert(before);
 J *v=request(s,buf),*after=dc_remote_host_load(s->db,name);
 printf("remove %s rev %d -> %s\n",name,rev,json_object_to_json_string(v));
 assert(json_object_get_boolean(json_object_object_get(v,"ok"))==!reason);
 if(reason){
  assert(!strcmp(reason,json_object_get_string(json_object_object_get(v,"error"))));
  assert(json_object_equal(before,after)&&json_object_object_length(v)==2);
 }else assert(!after);
 json_object_put(after);json_object_put(before);json_object_put(v);
}
static void wait_state(dl_process_jobs *jobs,const char *id,dl_job_state state){
 dl_job_info info;
 for(int i=0;i<3000;i++){
  assert(dl_process_job_status(jobs,"fixture",id,&info)==DL_JOB_OK);
  if(info.state==state)return;
  usleep(1000);
 }
 assert(0);
}
#ifdef A16_CLI
void verify_cli(dc_store *,const char *,int,int,const char *);
#ifdef A16_SWIFT
void verify_swift(dc_store *,const char *,int64_t,int);
#endif
#endif
int main(int argc,char **argv){
 assert(argc==2);setbuf(stdout,NULL);
 dc_identity_catalog *cat=dc_identity_open(argv[1]);assert(cat);
 dc_store *s=dc_open(argv[1]);assert(s&&dc_bind_identity(s,"local"));
 assert(dc_add_chat(s,"fixture","fixture","")&&dc_add_chat(s,"other","other",""));
 dl_process_jobs *jobs=dc_background_job_registry(s->background_jobs);assert(jobs);
 sqlite3 *db=s->db;
 const char *id="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
 int rev=save(s,"current");
 audit(db,id,"current");
 assert(dl_process_job_start(jobs,"fixture",id,hold,NULL,NULL)==DL_JOB_OK);
 for(int i=0;i<2000&&!atomic_load(&entered);i++)usleep(1000);
 assert(atomic_load(&entered));wait_state(jobs,id,DL_JOB_RUNNING);
 puts("real registry worker running, matching audit chat/id/name/revision");
 check(s,"current",rev+1,"remote host changed; reload before saving");
 check(s,"current",rev,"remote host in use");
#ifdef A16_CLI
#ifdef A16_SWIFT
 verify_swift(s,"current",rev,1);
 verify_swift(s,"current",rev+1,3);
 verify_swift(s,"detached",save(s,"detached"),0);
#endif
 verify_cli(s,"current",rev,69,"still uses");
 verify_cli(s,"current",rev+1,69,"changed");
 verify_cli(s,"independent",save(s,"independent"),0,NULL);
#endif
 check(s,"other",save(s,"other"),NULL);
 int n=save(s,"missing");audit(db,"absent","missing");check(s,"missing",n,NULL);
 sql(db,"UPDATE ssh_broker_audit SET chat='other' WHERE target='current'");
 check(s,"current",rev,NULL);
 rev=save(s,"current");
 sql(db,"UPDATE ssh_broker_audit SET chat='fixture' WHERE target='current'");
 check(s,"current",rev,NULL);
 rev=save(s,"current");
 sql(db,"UPDATE ssh_broker_audit SET target_revision=(SELECT revision FROM remote_hosts WHERE name='current'),state='returned' WHERE target='current'");
 check(s,"current",rev,NULL);
 puts("PASS unrelated, missing job, different scope, earlier revision, returned while job still live");
 rev=save(s,"active");
 sql(db,"UPDATE ssh_broker_audit SET target='active',target_revision=(SELECT revision FROM remote_hosts WHERE name='active'),state='admitted' WHERE target='current'");
 dl_job_info info;assert(dl_process_job_cancel(jobs,"fixture",id,&info)==DL_JOB_OK);
 wait_state(jobs,id,DL_JOB_CANCELLING);check(s,"active",rev,"remote host in use");
 atomic_store(&finish,1);wait_state(jobs,id,DL_JOB_CANCELLED);
 check(s,"active",rev,NULL);
 puts("PASS cancelling protected until settled, stale admitted after cancellation removable");
 rev=save(s,"done");
 audit(db,"finished","done");
 assert(dl_process_job_start(jobs,"fixture","finished",hold,NULL,NULL)==DL_JOB_OK);
 wait_state(jobs,"finished",DL_JOB_COMPLETED);
 sql(db,"UPDATE process_jobs SET state=999 WHERE id='finished'");
 check(s,"done",rev,"remote host usage unavailable");
 sql(db,"UPDATE process_jobs SET state=2 WHERE id='finished'");
 check(s,"done",rev,NULL);
 rev=save(s,"broken");
 sql(db,"ALTER TABLE ssh_broker_audit RENAME COLUMN target_revision TO wrong_revision");
 check(s,"broken",rev,"remote host usage unavailable");
#ifdef A16_CLI
#ifdef A16_SWIFT
 verify_swift(s,"broken",rev,2);
#endif
 verify_cli(s,"broken",rev,1,"cannot verify local job references");
#endif
 sql(db,"ALTER TABLE ssh_broker_audit RENAME COLUMN wrong_revision TO target_revision");
 sql(db,"CREATE TRIGGER refuse BEFORE DELETE ON remote_hosts BEGIN SELECT RAISE(ABORT,'private-failure');END");
 check(s,"broken",rev,"remote host settings write failed");
 sql(db,"DROP TRIGGER refuse");check(s,"broken",rev,NULL);
 sqlite3_stmt *q=NULL;
 assert(sqlite3_prepare_v2(db,"SELECT count(*),sum(ssh_spawned) FROM ssh_broker_audit",-1,&q,NULL)==SQLITE_OK);
 assert(sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0)==3&&!sqlite3_column_int(q,1));sqlite3_finalize(q);
 puts("PASS completed, read failure, rollback, audit retained, zero SSH");
#ifdef A16_CLI
 /* 合成崩溃残留。独占维护连接不能执行恢复或把旧行当作在用任务。 */
 rev=save(s,"orphan");
 sql(db,"UPDATE ssh_broker_audit SET target='orphan',target_revision=(SELECT revision FROM remote_hosts WHERE name='orphan') WHERE id='finished'");
 dc_close(s);
 s=dc_open_grant_writer(argv[1],"local");
 assert(s&&s->lock>=0&&!s->background_jobs);
 sql(s->db,"UPDATE process_jobs SET state=0 WHERE id='finished'");
 assert(sqlite3_changes(s->db)==1);
 verify_cli(s,"orphan",rev,0,NULL);
 assert(sqlite3_prepare_v2(s->db,"SELECT state FROM process_jobs WHERE id='finished'",-1,&q,NULL)==SQLITE_OK);
 assert(sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0)==0);
 sqlite3_finalize(q);
 puts("PASS exclusive grant writer ignored orphan without recovering job");
#endif
 dc_close(s);dc_identity_close(cat);
}
