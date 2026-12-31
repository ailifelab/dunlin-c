/* 直接链接已有桌面 SDK，检查扩展查询自身的连接边界。测试目录由调用方隔离。 */
#define _XOPEN_SOURCE 700
#include "../desktop/extensions.h"
#include "../modules/json_fields.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef NDEBUG
#error "该测试必须启用断言"
#endif

typedef struct json_object J;

static int reader_authorize(void *user,int op,const char *name,const char *b,const char *db,const char *from){
    (void)b;(void)db;(void)from;
    if(op==SQLITE_READ||op==SQLITE_SELECT||op==SQLITE_FUNCTION||op==SQLITE_RECURSIVE)return SQLITE_OK;
    if(op==SQLITE_TRANSACTION&&(eq(name,"BEGIN")||eq(name,"ROLLBACK")))return SQLITE_OK;
    ++*(int *)user;
    return SQLITE_DENY;
}

static J *reader_check(dc_store *store,const char *op,const char *error){
    J *q=json_object_new_object();
    json_object_object_add(q,"op",json_object_new_string(op));
    json_object_object_add(q,"source",json_object_new_string("owned"));
    json_object_object_add(q,"package",json_object_new_string("fixture"));
    json_object_object_add(q,"version",json_object_new_string("1"));
    J *response=dc_extensions_read(store,q);
    assert(response&&json_object_is_type(get(response,"ok"),json_type_boolean));
    if(error)assert(!json_object_get_boolean(get(response,"ok"))&&eq(str(response,"error"),error));
    else assert(json_object_get_boolean(get(response,"ok"))&&get(response,"data"));
    assert(eq(str(q,"op"),op));
    json_object_put(q);
    J *data=json_object_get(get(response,"data"));
    json_object_put(response);
    return data;
}

int main(int argc,char **argv){
    assert(argc==2&&argv[1][0]=='/');
    umask(077);
    char dir[PATH_MAX],path[PATH_MAX];
    int n=snprintf(dir,sizeof dir,"%s/reader-XXXXXX",argv[1]);
    assert(n>0&&(size_t)n<sizeof dir&&mkdtemp(dir));
    dc_store *writer=dc_open(dir);
    assert(writer);
    n=snprintf(path,sizeof path,"%s/conversations.sqlite",dir);
    assert(n>0&&(size_t)n<sizeof path);
    dc_store reader={.directory=dir,.lock=-1};
    assert(sqlite3_open_v2(path,&reader.db,SQLITE_OPEN_READONLY|SQLITE_OPEN_NOFOLLOW,NULL)==SQLITE_OK);
    int denied=0;
    assert(sqlite3_set_authorizer(reader.db,reader_authorize,&denied)==SQLITE_OK);
    const char *unavailable="extension_reader_unavailable";
    assert(!reader_check(NULL,"extensions.list",unavailable));
    assert(!reader_check(writer,"extensions.list",unavailable));
    dc_store writable={.directory=dir,.db=writer->db,.lock=-1};
    assert(!reader_check(&writable,"extensions.list",unavailable));
    reader.extensions=writer->extensions;
    assert(!reader_check(&reader,"extensions.list",unavailable));
    reader.extensions=NULL;
    assert(sqlite3_exec(reader.db,"BEGIN",NULL,NULL,NULL)==SQLITE_OK);
    assert(!reader_check(&reader,"extensions.list",unavailable)&&!sqlite3_get_autocommit(reader.db));
    assert(sqlite3_exec(reader.db,"ROLLBACK",NULL,NULL,NULL)==SQLITE_OK);
    const char *invalid[]={"extensions.restore","extensions.assets","extensions.tools","extensions.command",
        "extensions.bind","extensions.quiesce","extensions.config.save","extensions.faultPolicy.set",
        "extensions.uninstall","extensions.switchRollback","compat.plan","compat.enable","compat.switch",
        "python.configure","catalog.install","extensions.list.extra"};
    for(size_t i=0;i<sizeof invalid/sizeof *invalid;i++)
        assert(!reader_check(&reader,invalid[i],"unsupported_read_view"));
    const char embedded[]="extensions.list\0hidden";
    J *q=json_object_new_object();
    json_object_object_add(q,"op",json_object_new_string_len(embedded,sizeof embedded-1));
    J *reply=dc_extensions_read(&reader,q);
    assert(eq(str(reply,"error"),"unsupported_read_view"));
    json_object_put(reply);json_object_put(q);
    const char *arrays[]={"extensions.list","extensions.switches","extensions.faults","compat.transitions"};
    int before=sqlite3_total_changes(writer->db);
    for(int pass=0;pass<8;pass++){
        for(size_t i=0;i<sizeof arrays/sizeof *arrays;i++){
            J *rows=reader_check(&reader,arrays[i],NULL);
            assert(json_object_is_type(rows,json_type_array)&&!json_object_array_length(rows));
            json_object_put(rows);
        }
        J *policy=reader_check(&reader,"extensions.faultPolicy.get",NULL);
        assert(json_object_get_int64(get(policy,"revision"))==1);
        json_object_put(policy);
        J *status=reader_check(&reader,"compat.status",NULL);
        assert(eq(str(status,"state"),"off")&&!json_object_get_boolean(get(status,"healthy")));
        json_object_put(status);
        assert(!reader_check(&reader,"extensions.config.get","extension_version_missing"));
        assert(!reader.extensions&&sqlite3_get_autocommit(reader.db)&&!sqlite3_next_stmt(reader.db,NULL));
    }
    assert(sqlite3_total_changes(writer->db)==before&&sqlite3_total_changes(reader.db)==0&&denied==0);
    assert(sqlite3_close(reader.db)==SQLITE_OK);
    dc_close(writer);
    puts("PASS independent read-only SQLite, 7 queries x 8, zero writes, no open statements or transactions");
    puts("PASS writer, shared state, existing transaction, 16 unsupported operations and embedded NUL denied");
    return 0;
}
