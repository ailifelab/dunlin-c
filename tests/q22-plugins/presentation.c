/* 只验私有的条件更新与只读投影，不伪造发布者身份。完整发布准入另由工作台联调验证拒绝路径。 */
#include "../../desktop/extensions.c"
#include <assert.h>

#ifdef NDEBUG
#error "验收必须保留全部断言"
#endif

static void check_projection(void){
    J *request=json_object_new_object();
    assert(public_add_text(request,"method","jobs.kill"));
    dc_store reader={.lock=-1};
    J *response=workbench_read(&reader,request);
    assert(eq(str(response,"error"),"unsupported_read_view"));
    json_object_put(response);
    assert(public_add_text(request,"method","session.prompt"));
    response=workbench_read(&reader,request);
    assert(eq(str(response,"error"),"unsupported_read_view"));
    json_object_put(response);
    json_object_put(request);
    puts("PASS 只读工作台拒绝取消和推理请求");
}

static void check_value(dc_store *s,J *expected){
    sqlite3_stmt *q=prep(s,"SELECT value FROM extension_presentations");
    assert(q&&sqlite3_step(q)==SQLITE_ROW);
    const char *raw=NULL;
    assert(client_data_text(q,0,&raw)&&raw);
    J *item=dunlin_json_parse(raw,strlen(raw));
    assert(presentation_valid(item)&&json_object_equal(item,expected));
    json_object_put(item);
    assert(sqlite3_step(q)==SQLITE_DONE);
    sqlite3_finalize(q);
}

int main(void){
    check_projection();
    dc_store s={.lock=-1};
    assert(sqlite3_open(":memory:",&s.db)==SQLITE_OK);
    assert(sql(&s,"CREATE TABLE extension_presentations(source TEXT,package TEXT,version TEXT,digest TEXT,value TEXT)"));
    const char *raw="{\"selectedCSS\":\".s{}\",\"globalCSS\":\".g{}\",\"glow\":true,"
        "\"glass\":{\"enabled\":true,\"mode\":\"mica\",\"blur\":2,\"frost\":40,\"brightness\":100}}";
    J *original=dunlin_json_parse(raw,strlen(raw)),*edited=NULL,*request=json_object_new_object();
    assert(presentation_valid(original));
    assert(!json_object_deep_copy(original,&edited,NULL));
    assert(dc_public_add_bool(edited,"glow",0));
    assert(put(get(edited,"glass"),"blur",json_object_new_double(12.5)));
    assert(presentation_valid(edited));
    char before[65],after[65];
    assert(client_value_hash(original,before)&&client_value_hash(edited,after)&&strcmp(before,after));
    assert(public_add_text(request,"source","owned")&&public_add_text(request,"package","fixture")&&
           public_add_text(request,"version","1")&&public_add_text(request,"expectedHash",before));
    sqlite3_stmt *q=prep(&s,"INSERT INTO extension_presentations VALUES('owned','fixture','1','owned-digest',?)");
    assert(q);bind(q,1,raw);assert(step(q));
    assert(!presentation_update(&s,request,edited,"other"));
    check_value(&s,original);
    assert(presentation_update(&s,request,edited,"owned-digest"));
    check_value(&s,edited);
    assert(!presentation_update(&s,request,original,"owned-digest"));
    assert(public_add_text(request,"expectedHash",after));
    assert(public_add_text(original,"selectedCSS",".altered{}"));
    assert(!presentation_update(&s,request,original,"owned-digest"));
    assert(public_add_text(original,"selectedCSS",".s{}")&&public_add_text(original,"globalCSS",".altered{}"));
    assert(!presentation_update(&s,request,original,"owned-digest"));
    assert(public_add_text(original,"globalCSS",".g{}"));
    assert(sql(&s,"CREATE TRIGGER blocked BEFORE UPDATE ON extension_presentations BEGIN SELECT RAISE(ABORT,'stop');END"));
    assert(!presentation_update(&s,request,original,"owned-digest"));
    check_value(&s,edited);
    assert(sqlite3_get_autocommit(s.db)&&!sqlite3_next_stmt(s.db,NULL));
    json_object_put(request);json_object_put(edited);json_object_put(original);
    assert(sqlite3_close(s.db)==SQLITE_OK);
    puts("PASS SQLite 展示更新、旧摘要、错误版本摘要、两类 CSS 变更、事务失败和资源释放");
    return 0;
}
