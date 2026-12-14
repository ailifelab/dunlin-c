#include "dunlin/trajectory.h"
#include <assert.h>
#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

typedef struct { dl_trace_span *span; int stream; } producer;
static void *produce(void *arg) {
    producer *p=arg;
    for(int i=0;i<500;i++){
        if(p->stream) dl_trajectory_event(p->span,"delta","x",1);
        dl_trajectory_event(p->span,p->stream?"model.transport":"model.progress","{}",2);
    }
    return NULL;
}
static void exercise(dl_trajectory *t,const char *run){
    dl_trace_span *s=dl_trajectory_begin(t,"chat",run,"model","mock",0,NULL);
    assert(s);
    dl_trajectory_event(s,"model.request","{}",2);
    producer p[]={{s,1},{s,0},{s,1}};
    pthread_t threads[3];
    for(int i=0;i<3;i++)assert(!pthread_create(&threads[i],NULL,produce,p+i));
    for(int i=0;i<3;i++)assert(!pthread_join(threads[i],NULL));
    dl_trajectory_event(s,"model.request.end","{}",2);
    dl_trajectory_finish(s,"done",1);
}
int main(int argc,char **argv){
    assert(argc==2);
    if(!strcmp(argv[1],"multi"))assert(sqlite3_config(SQLITE_CONFIG_MULTITHREAD)==SQLITE_OK);
    dl_trajectory *owner=dl_trajectory_open(".");
    assert(owner);
    dl_trajectory *worker=dl_trajectory_open_worker(owner);
    assert(worker);
    exercise(worker,"worker");
    exercise(owner,"owner");
    dl_trajectory_close(worker);
    dl_trajectory_close(owner);
    sqlite3 *db=NULL;
    assert(sqlite3_open_v2("trajectory.sqlite",&db,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK);
    sqlite3_stmt *q=NULL;
    assert(sqlite3_prepare_v2(db,"SELECT count(*) FROM (SELECT segment FROM events GROUP BY segment "
        "HAVING sum(kind='model.progress')=500 AND sum(kind='model.transport')=1000 "
        "AND sum(kind='model.first_visible_text')=1 AND sum(kind='model.visible_text')=1 "
        "AND max(CASE WHEN kind='model.visible_text' THEN length(json_extract(body,'$.text')) END)=1000 "
        "AND sum(partial)=0)",-1,&q,NULL)==SQLITE_OK);
    assert(sqlite3_step(q)==SQLITE_ROW && sqlite3_column_int(q,0)==2);
    sqlite3_finalize(q);
    assert(sqlite3_close(db)==SQLITE_OK);
    printf("PASS owner + worker concurrent events (%s)\n",argv[1]);
}
