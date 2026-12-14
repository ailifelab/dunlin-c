/* Actual legacy admission/settlement seam, including fail-closed job failure.
 * Native UI acceptance is separate; this file does not impersonate it. */
#include "../desktop/docker_broker.c"
#include <assert.h>
static int number(sqlite3 *db,const char *sql){sqlite3_stmt *q=NULL;assert(sqlite3_prepare_v2(db,sql,-1,&q,NULL)==SQLITE_OK);assert(sqlite3_step(q)==SQLITE_ROW);int n=sqlite3_column_int(q,0);sqlite3_finalize(q);return n;}
int main(int argc,char **argv){
 assert(argc==3);sqlite3 *db=NULL;assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
 assert(sqlite3_exec(db,"CREATE TABLE grant_decision_audit(grant_id INTEGER,via TEXT);INSERT INTO grant_decision_audit VALUES(7,'manual'),(8,'turn_class');",NULL,NULL,NULL)==SQLITE_OK);
 assert(docker_audit(db,"once","project","docker_compose_up",7,0,0,NULL));
 assert(sqlite3_changes(db)==1);assert(number(db,"SELECT count(*) FROM docker_broker_audit_events WHERE event='admitted' AND grant_id=7 AND via='manual'")==1);
 assert(docker_audit(db,"once","project","docker_compose_up",7,1,0,"digest"));assert(sqlite3_changes(db)==1);
 assert(number(db,"SELECT count(*) FROM docker_broker_audit_events WHERE id='once'")==2);
 assert(!docker_audit(db,"once","project","docker_compose_up",7,0,0,NULL));
 assert(!docker_audit(db,"once","project","docker_compose_up",7,1,0,"digest"));
 assert(docker_audit(db,"reuse","project","docker_compose_down",8,0,0,NULL));
 assert(number(db,"SELECT count(*) FROM docker_broker_audit_events WHERE id='reuse' AND via='turn_class'")==1);
 assert(sqlite3_exec(db,"CREATE TRIGGER reject_event BEFORE INSERT ON docker_broker_audit_events BEGIN SELECT RAISE(ABORT,'owned injected audit failure');END;",NULL,NULL,NULL)==SQLITE_OK);
 assert(!docker_audit(db,"fail","project","docker_compose_up",7,0,0,NULL));
 assert(number(db,"SELECT count(*) FROM docker_broker_audit WHERE id='fail'")==0);
 struct stat st;assert(!stat(argv[2],&st));docker_job job={.device=st.st_dev,.inode=st.st_ino,.database=argv[1],.grant=7,.timeout=1000};
 snprintf(job.root,sizeof job.root,"%s",argv[2]);strcpy(job.id,"fail");strcpy(job.project,"project");strcpy(job.action,"docker_compose_up");strcpy(job.broker,"/not-executed");
 char *out=NULL;assert(invoke(&job,NULL,4096,&out,NULL)==AH_DENIED);assert(strstr(out,"audit unavailable"));free(out);
 int exit_code=999;assert(execute(&job,NULL,&exit_code)==DL_JOB_FAILED);assert(exit_code==-1);
 assert(number(db,"SELECT count(*) FROM docker_broker_audit WHERE id='fail'")==0);
 assert(sqlite3_exec(db,"DROP TRIGGER reject_event",NULL,NULL,NULL)==SQLITE_OK);
 assert(docker_audit(db,"worker-not-run","project","docker_compose_up",7,0,0,NULL));
 assert(sqlite3_exec(db,"CREATE TRIGGER reject_settlement BEFORE INSERT ON docker_broker_audit_events WHEN NEW.event='returned' BEGIN SELECT RAISE(ABORT,'owned settlement failure');END;",NULL,NULL,NULL)==SQLITE_OK);
 assert(!docker_audit(db,"worker-not-run","project","docker_compose_up",7,1,0,"digest"));
 assert(number(db,"SELECT count(*) FROM docker_broker_audit WHERE id='worker-not-run' AND state='admitted'")==1);
 assert(sqlite3_exec(db,"CREATE TABLE grant_records(id INTEGER PRIMARY KEY);INSERT INTO grant_records VALUES(7),(8)",NULL,NULL,NULL)==SQLITE_OK);
 docker_job start={.id="once",.auto_plan="fixture-digest"};
 assert(record_start(db,&start));
 assert(number(db,"SELECT count(*) FROM docker_automatic_plans WHERE id='once' AND digest='fixture-digest'")==1);
 assert(!record_start(db,&start));
 assert(sqlite3_exec(db,"DELETE FROM docker_broker_audit WHERE id='once'",NULL,NULL,NULL)==SQLITE_OK);
 assert(number(db,"SELECT count(*) FROM docker_automatic_plans")==0);
 docker_job second={.id="reuse",.auto_plan="second-digest"};
 assert(record_start(db,&second));
 assert(sqlite3_exec(db,"DELETE FROM grant_records WHERE id=8",NULL,NULL,NULL)==SQLITE_OK);
 assert(number(db,"SELECT count(*) FROM docker_automatic_plans")==0);
 sqlite3_close(db);puts("PASS admission changes=1; two durable audit events; manual/turn_class; audit failure denied before spawn, job failed exit -1; settlement rollback");return 0;
}
