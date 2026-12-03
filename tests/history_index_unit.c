#include "dunlin/history_index.h"
#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#ifdef HISTORY_INDEX_TEST_INTERRUPT
static int rows_until_interrupt=-1;
static int interrupt_search(void *unused) {
 (void)unused;
 return rows_until_interrupt==0;
}
static int see_search_row(unsigned event,void *unused,void *statement,void *detail) {
 (void)unused;
 (void)detail;
 sqlite3_stmt *q=statement;
 if(event==SQLITE_TRACE_ROW&&rows_until_interrupt>0&&sqlite3_column_count(q)==4
    &&!strcmp(sqlite3_column_name(q,0),"chat"))rows_until_interrupt--;
 return 0;
}
/* The fixture compiles index.c with its open call redirected here. */
int history_index_test_open_v2(const char *path,sqlite3 **db,int flags,const char *vfs) {
 int rc=sqlite3_open_v2(path,db,flags,vfs);
 if(rc==SQLITE_OK){
  sqlite3_trace_v2(*db,SQLITE_TRACE_ROW,see_search_row,NULL);
  sqlite3_progress_handler(*db,1,interrupt_search,NULL);
 }
 return rc;
}
#endif
static void sql(sqlite3 *db,const char *statement) {
 assert(sqlite3_exec(db,statement,NULL,NULL,NULL)==SQLITE_OK);
}
static char *page(dl_index *s,int offset) {
 return dl_index_search_page(s,"legacy","果",offset);
}
static void check_positions(const char *result,int first,int last) {
 assert(result);
 for(int i=first;i>=last;i--){
  char item[32];
  snprintf(item,sizeof item,"\"sequence\":%d,",i);
  result=strstr(result,"\"sequence\":");
  assert(result&&!strncmp(result,item,strlen(item)));
  result+=strlen(item);
 }
 assert(!strstr(result,"\"sequence\":"));
}
static int check_single_han(const char *path) {
 dl_index *s=dl_index_open(path);assert(s);dl_index_close(s);
 sqlite3 *db;assert(sqlite3_open(path,&db)==SQLITE_OK);
 /* Rows as written by the old analyzer, with bigrams and no standalone 果. */
 sql(db,"INSERT INTO history_fts VALUES('legacy','original',0,"
       "'我不喜欢苹果 [原话] \"原文\"','我 我不 不喜 喜欢 欢苹 苹果 原 原话 原 原文');"
       "INSERT INTO history_fts VALUES('private','private',0,'苹果','苹 苹果');");
 assert(sqlite3_close(db)==SQLITE_OK);
 s=dl_index_open(path);assert(s);
 char *r=dl_index_search(s,"legacy","苹果");
 assert(r&&strstr(r,"\"chat\":\"original\""));dl_index_free(r);
 puts("PASS legacy double-Han control");
 r=dl_index_search(s,"legacy","果");
 if(!r||!strstr(r,"\"chat\":\"original\"")){
  fprintf(stderr,"FAIL single-Han legacy lookup for 果: %s\n",r?r:"NULL");
  dl_index_free(r);dl_index_close(s);return 1;
 }
 assert(strstr(r,"\"text\":\"我不喜欢苹果 [原话] \\\"原文\\\"\""));
 assert(strstr(r,"\"matchSnippet\":\"[果]\"")&&!strstr(r,"private"));dl_index_free(r);
 r=dl_index_search(s,"legacy"," \t果\r\n");
 assert(r&&strstr(r,"[果]"));dl_index_free(r);
 r=dl_index_search(s,"legacy","梨");assert(r&&!strcmp(r,"[]"));dl_index_free(r);
 assert(!dl_index_search(s,"legacy","\xEF\x80\x00"));
 r=dl_index_search(s,"legacy","梨 OR 果");
 assert(r&&!strcmp(r,"[]"));dl_index_free(r);
 r=dl_index_search(s,"private","果");
 assert(r&&strstr(r,"\"chat\":\"private\"")&&!strstr(r,"original"));dl_index_free(r);
 assert(dl_index_put(s,"supplementary","cjk",0,"識𠮷字"));
 r=dl_index_search(s,"supplementary","𠮷");
 assert(r&&strstr(r,"\"text\":\"識𠮷字\"")&&strstr(r,"[𠮷]"));dl_index_free(r);
 for(int i=1;i<=102;i++)assert(dl_index_put(s,"legacy","original",i,"苹果"));
 r=page(s,0);check_positions(r,102,53);dl_index_free(r);
 r=page(s,50);check_positions(r,52,3);dl_index_free(r);
 r=page(s,100);check_positions(r,2,0);dl_index_free(r);
 r=page(s,103);assert(r&&!strcmp(r,"[]"));dl_index_free(r);
 dl_index_close(s);

#ifdef HISTORY_INDEX_TEST_INTERRUPT
 s=dl_index_open(path);assert(s);
 rows_until_interrupt=2;
 r=page(s,0);
 assert(!r&&rows_until_interrupt==0);
 rows_until_interrupt=-1;
 r=page(s,0);check_positions(r,102,53);dl_index_free(r);
 dl_index_close(s);
 puts("PASS SQLite interruption after a row was encoded and retry without partial output");
#endif
 assert(sqlite3_open(path,&db)==SQLITE_OK);
 sql(db,"INSERT INTO history_fts(rowid,scope,chat,sequence,text,terms) "
        "VALUES(4097,'legacy','unrelated',0,'unrelated','unrelated');");
 assert(sqlite3_close(db)==SQLITE_OK);
 s=dl_index_open(path);assert(s);
 r=page(s,100);check_positions(r,2,1);dl_index_free(r);
 assert(dl_index_count(s)==106);
 dl_index_close(s);
 puts("PASS fixed 4096-rowid window excludes its lower bound without rewriting the index");
 assert(sqlite3_open(path,&db)==SQLITE_OK);
 sql(db,"INSERT INTO history_fts(rowid,scope,chat,sequence,text,terms) VALUES"
        "(4098,'compat','direct-old',3,'果','果'),"
        "(8194,'compat','direct-recent',2,'果','果'),"
        "(8195,'compat','fallback-recent',1,'苹果','苹 苹果');");
 assert(sqlite3_close(db)==SQLITE_OK);
 s=dl_index_open(path);assert(s);
 r=dl_index_search(s,"compat","果");
 check_positions(r,3,1);
 dl_index_free(r);
 r=dl_index_search_page(s,"compat","果",1);
 check_positions(r,2,1);
 dl_index_free(r);
 dl_index_close(s);
 puts("PASS full-index direct match and recent direct match appear once before fallback");
 puts("PASS single-Han legacy rows, encoded original and match label, scope and paging");
 return 0;
}
int main(int argc,char **argv) {
 assert(argc==3);
 dl_index *s=dl_index_open(argv[1]);assert(s);
 assert(dl_index_put(s,"a","one",1,"我不喜欢苹果，Node foo_bar 2.1"));
 assert(dl_index_put(s,"b","private",1,"苹果私人信息"));
 char *r=dl_index_search(s,"a","苹果");assert(r&&strstr(r,"one")&&!strstr(r,"private")&&strstr(r,"不喜欢"));dl_index_free(r);
 r=dl_index_search(s,"a","NODE");assert(r&&strstr(r,"one"));dl_index_free(r);
 r=dl_index_search(s,"a","\" OR * \";DROP TABLE");assert(r);dl_index_free(r);
 assert(!dl_index_put(s,"a","bad",1,"\xF0\x80\x80\x80"));
 assert(dl_index_put(s,"a","one",1,"只保留香蕉"));
 r=dl_index_search(s,"a","苹果");assert(r&&!strcmp(r,"[]"));dl_index_free(r);
 assert(dl_index_delete(s,"a","one"));r=dl_index_search(s,"a","香蕉");assert(r&&!strcmp(r,"[]"));dl_index_free(r);
 dl_index_close(s);puts("PASS standalone C index: Chinese, original negation, scope, ASCII case, query escaping, malformed UTF-8, replacement and deletion");
 return check_single_han(argv[2]);
}
