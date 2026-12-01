#include <dunlin/host_knowledge_graph.h>
#include <sqlite3.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char digest[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static const dc_host_graph_person alex_a={"a","alex"}, alex_b={"b","alex"};
static const dc_host_graph_person ava={"a","ava"}, ben={"a","ben"};

typedef struct {
    sqlite3 *db;
    const char *user;
} host;

static void sql(sqlite3 *db,const char *statement)
{
    char *message=NULL;
    int rc=sqlite3_exec(db,statement,NULL,NULL,&message);
    if(rc!=SQLITE_OK)fprintf(stderr,"%s: %s\n",statement,message);
    sqlite3_free(message);
    assert(rc==SQLITE_OK);
}

static int allowed_row(sqlite3 *db,const char *statement,const char *const *args,size_t count)
{
    sqlite3_stmt *query=NULL;
    assert(sqlite3_prepare_v2(db,statement,-1,&query,NULL)==SQLITE_OK);
    for (size_t i=0;i<count;++i)
        assert(sqlite3_bind_text(query,(int)i+1,args[i],-1,SQLITE_STATIC)==SQLITE_OK);
    int result=sqlite3_step(query);
    assert(result==SQLITE_ROW || result==SQLITE_DONE);
    assert(sqlite3_finalize(query)==SQLITE_OK);
    return result==SQLITE_ROW;
}

static int present(sqlite3 *db,const dc_host_graph_person *person)
{
    const char *args[]={person->account,person->person};
    return allowed_row(db,"SELECT 1 FROM people WHERE account=? AND person=? AND active=1",args,2);
}

static int policy(void *user,dc_host_graph_action action,const char *domain,
                  const dc_host_graph_person *source,const dc_host_graph_person *target)
{
    host *h=user;
    if(action==DC_HOST_GRAPH_PURGE)return !strcmp(h->user,"admin");
    const char *mode=action==DC_HOST_GRAPH_ERASE_RELATION?"d":action==DC_HOST_GRAPH_WRITE?"w":"r";
    const char *args[]={h->user,domain,mode};
    if(!allowed_row(h->db,"SELECT 1 FROM access WHERE user=? AND domain=? AND mode=?",args,3))return 0;
    if(!source)return (action==DC_HOST_GRAPH_WRITE || action==DC_HOST_GRAPH_ERASE_RELATION) && !target;
    if(!present(h->db,source) || (target && !present(h->db,target)))return 0;
    if(!target || !strcmp(source->account,target->account))return 1;
    const char *grant[]={domain,source->account,source->person,target->account,target->person};
    return allowed_row(h->db,"SELECT 1 FROM bridges WHERE domain=? AND a=? AND p=? AND b=? AND q=?",grant,5);
}

static int64_t number(sqlite3 *db,const char *statement)
{
    sqlite3_stmt *query=NULL;
    assert(sqlite3_prepare_v2(db,statement,-1,&query,NULL)==SQLITE_OK && sqlite3_step(query)==SQLITE_ROW);
    int64_t result=sqlite3_column_int64(query,0);
    assert(sqlite3_finalize(query)==SQLITE_OK);
    return result;
}

typedef struct {
    const char *id;
    const char *evidence;
    int64_t revision;
    unsigned count;
} seen;

static void check_edge(void *user,int64_t sequence,int64_t revision,const dc_host_graph_relation *edge)
{
    seen *page=user;
    assert(sequence>0 && page->id && !strcmp(edge->id,page->id));
    assert(page->revision==revision && !strcmp(edge->evidence_id,page->evidence));
    ++page->count;
}

static int64_t read_page(dc_host_graph *graph,const char *domain,const dc_host_graph_person *person,
                         int64_t after,unsigned limit,seen *page)
{
    int64_t next=-1;
    assert(dc_host_graph_neighbors(graph,domain,person,after,limit,check_edge,page,&next)==DC_GRAPH_OK);
    return next;
}

static void check_single_erasure(dc_host_graph *graph,host *permissions)
{
    sqlite3 *db=graph->db;
    assert(dc_host_graph_erase_relation(graph,"a","corrected",3)==DC_GRAPH_INVALID);
    assert(dc_host_graph_erase_relation(graph,NULL,"corrected",3)==DC_GRAPH_INVALID);
    sql(db,"BEGIN IMMEDIATE");
    assert(dc_host_graph_erase_relation(graph,"a","corrected",0)==DC_GRAPH_INVALID);
    assert(dc_host_graph_erase_relation(graph,"a","corrected",3)==DC_GRAPH_DENIED);
    sql(db,"INSERT INTO access VALUES('admin','a','d'),('admin','shared','d');"
           "INSERT INTO bridges VALUES('shared','a','ava','b','alex');"
           "INSERT INTO host_log VALUES('check retained during rollback');");
    dc_host_graph_relation other={"b","corrected",alex_b,{"b","beth"},"peer","independent-v2",digest};
    dc_host_graph_relation edge={"shared","erase-revoked",ava,alex_b,"mentor","edge-old",digest};
    int64_t revision=-1;
    assert(dc_host_graph_put(graph,&other,1,&revision)==DC_GRAPH_OK && revision==2);
    assert(dc_host_graph_put(graph,&edge,0,&revision)==DC_GRAPH_OK && revision==1);
    edge.evidence_id="edge-corrected";
    assert(dc_host_graph_put(graph,&edge,1,&revision)==DC_GRAPH_OK && revision==2);
    assert(dc_host_graph_revoke(graph,"shared","erase-revoked",2,&revision)==DC_GRAPH_OK && revision==3);
    sql(db,"COMMIT");

    sql(db,"BEGIN IMMEDIATE; DELETE FROM bridges WHERE p='ava'");
    assert(dc_host_graph_erase_relation(graph,"shared","erase-revoked",3)==DC_GRAPH_DENIED);
    sql(db,"ROLLBACK");
    sql(db,"BEGIN IMMEDIATE; INSERT INTO host_log VALUES('outer still open');");
    permissions->user="viewer";
    assert(dc_host_graph_erase_relation(graph,"a","corrected",3)==DC_GRAPH_DENIED);
    permissions->user="admin";
    assert(dc_host_graph_erase_relation(graph,"a","corrected",2)==DC_GRAPH_CONFLICT);
    assert(dc_host_graph_erase_relation(graph,"shared","erase-revoked",2)==DC_GRAPH_CONFLICT);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history")==4);
    sql(db,"CREATE TEMP TRIGGER fail_one_edge BEFORE DELETE ON dunlin_host_edges"
           " WHEN OLD.domain='shared' BEGIN SELECT RAISE(ABORT,'after history deletion'); END;");
    assert(dc_host_graph_erase_relation(graph,"shared","erase-revoked",3)==DC_GRAPH_STORAGE);
    assert(!sqlite3_get_autocommit(db));
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history")==4);
    assert(number(db,"SELECT count(*) FROM host_log")==3);
    sql(db,"DROP TRIGGER fail_one_edge");
    assert(dc_host_graph_erase_relation(graph,"a","corrected",3)==DC_GRAPH_OK);
    assert(dc_host_graph_erase_relation(graph,"shared","erase-revoked",3)==DC_GRAPH_OK);
    assert(dc_host_graph_erase_relation(graph,"a","corrected",3)==DC_GRAPH_NOT_FOUND);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history")==1);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history WHERE evidence_id='independent'")==1);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edges")==1);
    sql(db,"ROLLBACK");
    assert(number(db,"SELECT count(*) FROM host_log")==2);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history")==4);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edges")==3);

    sql(db,"BEGIN IMMEDIATE");
    assert(dc_host_graph_erase_relation(graph,"a","corrected",3)==DC_GRAPH_OK);
    assert(dc_host_graph_erase_relation(graph,"shared","erase-revoked",3)==DC_GRAPH_OK);
    sql(db,"COMMIT");
    assert(number(db,"SELECT count(*) FROM access WHERE mode='d'")==2);
    assert(number(db,"SELECT count(*) FROM bridges WHERE p='ava'")==1);
}

int main(int argc,char **argv)
{
    assert(argc==2);
    sqlite3 *db=NULL;
    assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
    host permissions={db,"admin"};
    dc_host_graph graph={db,policy,&permissions};
    sql(db,"CREATE TABLE people(account,person,active,PRIMARY KEY(account,person));"
           "INSERT INTO people VALUES('a','alex',1),('a','ava',1),('a','ben',1),('b','alex',1);"
           "CREATE TABLE access(user,domain,mode);"
           "INSERT INTO access VALUES('admin','a','w'),('admin','a','r'),('admin','b','w'),('admin','b','r'),"
           "('admin','shared','w'),('admin','shared','r'),('viewer','a','r'),('viewer','shared','r');"
           "CREATE TABLE bridges(domain,a,p,b,q); CREATE TABLE host_log(event);");
    assert(dc_host_graph_prepare(&graph)==DC_GRAPH_INVALID);
    sql(db,"BEGIN IMMEDIATE");
    assert(dc_host_graph_prepare(&graph)==DC_GRAPH_OK);
    sql(db,"ROLLBACK");
    assert(number(db,"SELECT count(*) FROM sqlite_master WHERE name='dunlin_host_edges'")==0);

    sql(db,"BEGIN IMMEDIATE");
    assert(dc_host_graph_prepare(&graph)==DC_GRAPH_OK);
    sql(db,"COMMIT");
    dc_host_graph_relation edge={"a","corrected",ava,ben,"colleague","clean-v1",digest};
    int64_t revision=-1;
    assert(dc_host_graph_put(&graph,&edge,0,&revision)==DC_GRAPH_INVALID && revision==-1);
    sql(db,"BEGIN IMMEDIATE; INSERT INTO host_log VALUES('will rollback')");
    assert(dc_host_graph_put(&graph,&edge,0,&revision)==DC_GRAPH_OK && revision==1);
    assert(dc_host_graph_put(&graph,&edge,0,&revision)==DC_GRAPH_REPLAY && revision==1);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edges")==1);
    sql(db,"ROLLBACK");
    assert(number(db,"SELECT count(*) FROM dunlin_host_edges")==0);
    assert(number(db,"SELECT count(*) FROM host_log")==0);

    sql(db,"BEGIN IMMEDIATE; INSERT INTO host_log VALUES('persisted')");
    assert(dc_host_graph_put(&graph,&edge,0,&revision)==DC_GRAPH_OK);
    edge.source=alex_a;edge.evidence_id="person-ref";
    assert(dc_host_graph_put(&graph,&edge,1,&revision)==DC_GRAPH_OK && revision==2);
    assert(dc_host_graph_put(&graph,&edge,1,&revision)==DC_GRAPH_REPLAY && revision==2);
    edge.source=ava;edge.evidence_id="clean-v3";
    assert(dc_host_graph_put(&graph,&edge,1,&revision)==DC_GRAPH_CONFLICT && revision==2);
    assert(dc_host_graph_put(&graph,&edge,2,&revision)==DC_GRAPH_OK && revision==3);
    dc_host_graph_relation erased={"a","revoked",alex_a,ben,"friend","erased-reference",digest};
    assert(dc_host_graph_put(&graph,&erased,0,&revision)==DC_GRAPH_OK);
    assert(dc_host_graph_revoke(&graph,"a","revoked",1,&revision)==DC_GRAPH_OK && revision==2);
    assert(dc_host_graph_revoke(&graph,"a","revoked",1,&revision)==DC_GRAPH_REPLAY);
    dc_host_graph_relation crossing={"shared","bridge",alex_a,alex_b,"mentor","shared-reference",digest};
    assert(dc_host_graph_put(&graph,&crossing,0,&revision)==DC_GRAPH_DENIED);
    sql(db,"INSERT INTO bridges VALUES('shared','a','alex','b','alex')");
    assert(dc_host_graph_put(&graph,&crossing,0,&revision)==DC_GRAPH_OK && revision==1);
    dc_host_graph_relation separate={"b","corrected",alex_b,{"b","beth"},"peer","independent",digest};
    sql(db,"INSERT INTO people VALUES('b','beth',1)");
    assert(dc_host_graph_put(&graph,&separate,0,&revision)==DC_GRAPH_OK);
    sql(db,"COMMIT");
    seen shared={"bridge","shared-reference",1,0};
    int64_t cursor=read_page(&graph,"shared",&alex_b,0,1,&shared);
    assert(cursor>0 && shared.count==1);
    assert(read_page(&graph,"shared",&alex_b,cursor,1,&shared)==cursor && shared.count==1);
    assert(dc_host_graph_neighbors(&graph,"shared",&alex_b,0,101,check_edge,&shared,&cursor)==DC_GRAPH_INVALID);

    permissions.user="viewer";
    seen owned={"corrected","clean-v3",3,0}, denied={0};
    assert(read_page(&graph,"a",&ben,0,1,&owned)>0 && owned.count==1);
    assert(dc_host_graph_neighbors(&graph,"b",&alex_b,0,1,check_edge,&denied,&cursor)==DC_GRAPH_DENIED);
    sql(db,"BEGIN IMMEDIATE; DELETE FROM bridges");
    assert(read_page(&graph,"shared",&alex_b,0,1,&denied)>0 && denied.count==0);
    assert(dc_host_graph_erase_person(&graph,&alex_a,&cursor,&revision)==DC_GRAPH_DENIED);
    sql(db,"ROLLBACK");
    shared.count=0;
    assert(read_page(&graph,"shared",&alex_b,0,1,&shared)>0 && shared.count==1);

    permissions.user="admin";
    sql(db,"BEGIN IMMEDIATE; UPDATE people SET active=0 WHERE account='a' AND person='alex';"
           "CREATE TEMP TRIGGER abort_erase BEFORE DELETE ON dunlin_host_edges"
           " BEGIN SELECT RAISE(ABORT,'fixture after history removal'); END;");
    int64_t edges=-1,versions=-1;
    assert(dc_host_graph_erase_person(&graph,&alex_a,&edges,&versions)==DC_GRAPH_STORAGE);
    assert(edges==-1 && versions==-1 && !sqlite3_get_autocommit(db));
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history")==3);
    sql(db,"DROP TRIGGER abort_erase");
    assert(dc_host_graph_erase_person(&graph,&alex_a,&edges,&versions)==DC_GRAPH_OK);
    assert(edges==2 && versions==2);
    sql(db,"ROLLBACK");
    assert(number(db,"SELECT count(*) FROM dunlin_host_edges")==4);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history")==3);
    assert(present(db,&alex_a));

    sql(db,"BEGIN IMMEDIATE; UPDATE people SET active=0 WHERE account='a' AND person='alex';");
    assert(dc_host_graph_erase_person(&graph,&alex_a,&edges,&versions)==DC_GRAPH_OK && edges==2 && versions==2);
    assert(dc_host_graph_erase_person(&graph,&alex_a,&edges,&versions)==DC_GRAPH_OK && edges==0 && versions==0);
    assert(dc_host_graph_put(&graph,&crossing,0,&revision)==DC_GRAPH_DENIED);
    sql(db,"COMMIT");
    assert(sqlite3_close(db)==SQLITE_OK);
    assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
    graph.db=permissions.db=db;
    assert(!present(db,&alex_a) && present(db,&alex_b));
    assert(number(db,"SELECT count(*) FROM dunlin_host_edges")==2);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history WHERE evidence_id='clean-v1'")==1);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history")==1);
    assert(number(db,"SELECT count(*) FROM host_log")==1);
    seen unaffected={"corrected","independent",1,0};
    assert(read_page(&graph,"b",&alex_b,0,1,&unaffected)>0 && unaffected.count==1);
    assert(read_page(&graph,"shared",&alex_b,0,1,&denied)==0 && denied.count==0);
    check_single_erasure(&graph,&permissions);
    assert(sqlite3_close(db)==SQLITE_OK);
    assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
    graph.db=permissions.db=db;
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history")==1);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edge_history WHERE evidence_id='independent'")==1);
    assert(number(db,"SELECT count(*) FROM dunlin_host_edges")==1);
    unaffected.count=0;
    unaffected.evidence="independent-v2";
    unaffected.revision=2;
    assert(read_page(&graph,"b",&alex_b,0,1,&unaffected)>0 && unaffected.count==1);
    assert(sqlite3_close(db)==SQLITE_OK);
    printf("PASS SQLite %s: caller rollback, authorized domains and exact bridges, savepoint isolation, scoped erasure and cold reopen\n",sqlite3_libversion());
    puts("PASS exact single-edge erasure: active and revoked records including all history, stale and denied confirmation, caller rollback, savepoint failure and same ID in another domain");
}
