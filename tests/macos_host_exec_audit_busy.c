/* Test-only actual SQLite write lock at settlement; never loaded by broker. */
#include <sqlite3.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static _Atomic unsigned attempts;
static void *unlock(void *db){struct timespec delay={3,200000000};nanosleep(&delay,NULL);sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);sqlite3_close(db);return NULL;}
static int busy_step(sqlite3_stmt *q){
 const char *mode=getenv("DUNLIN_TEST_AUDIT_BUSY"),*sql=sqlite3_sql(q);
 if(!mode||!sql||strncmp(sql,"UPDATE host_exec_audit SET",25))return sqlite3_step(q);
 unsigned attempt=atomic_fetch_add(&attempts,1)+1;
 if(!strcmp(mode,"twice")&&attempt<=2){fprintf(stderr,"audit attempt=%u injected_busy=5\n",attempt);return SQLITE_BUSY;}
 if(!strcmp(mode,"once")&&attempt==1){
  sqlite3 *lock=NULL;pthread_t thread;
  if(sqlite3_open_v2(sqlite3_db_filename(sqlite3_db_handle(q),"main"),&lock,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOFOLLOW,NULL)!=SQLITE_OK)abort();
  sqlite3_busy_timeout(lock,5000);if(sqlite3_exec(lock,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)abort();
  if(pthread_create(&thread,NULL,unlock,lock))abort();
  int code=sqlite3_step(q);pthread_join(thread,NULL);fprintf(stderr,"audit attempt=1 actual_busy=%d\n",code);return code;
 }
 int code=sqlite3_step(q);fprintf(stderr,"audit attempt=%u result=%d\n",attempt,code);return code;
}
__attribute__((used)) static struct {const void *replacement,*original;} interpose[] __attribute__((section("__DATA,__interpose")))={{(const void*)busy_step,(const void*)sqlite3_step}};
