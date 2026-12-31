/* 相同文字出现两次，投影省去中间一行。引用只能指向实际进入压缩前缀的记录。 */
#include <assert.h>
#include "../modules/context/compaction.c"

static J *objective(const char *key,const char *text){
    J *row=message("user",text),*goal=json_object_new_object();
    assert(!json_object_object_add(goal,"id",json_object_new_string(key)));
    assert(!json_object_object_add(row,"_dunlin_goal_round",goal));
    return row;
}

/* 模拟目标换版、已取消的轮次以及同文副本，检查只引前缀中的最新有效版本。 */
static void check_references(dc_compactor *c){
    J *journal=json_object_new_array(),*source=json_object_new_array();
    J *cancelled=objective("c","Start\n\nCancel 11→22.");
    assert(!json_object_object_add(cancelled,AH_CANCELLED_INPUT_MESSAGE_KEY,json_object_new_boolean(1)));
    assert(!json_object_array_add(journal,objective("d","Start\n\nOutside 44→55.")));
    assert(!json_object_array_add(journal,objective("a","Start\n\nIgnore 909→101.")));
    assert(!json_object_array_add(journal,objective("a","Start\n\nFollow 077→323.")));
    assert(!json_object_array_add(journal,objective("b","开始\n\n先后核对 089、453、907。还有 23→12。")));
    assert(!json_object_array_add(journal,cancelled));
    for(size_t i=0;i<5;i++)assert(!json_object_array_add(source,json_object_get(json_object_array_get_idx(journal,i))));
    assert(!json_object_array_add(source,objective("a","Start\n\nClone 41→44.")));
    assert(!json_object_array_add(journal,objective("e","Start\n\nFuture 76→87.")));
    dc_compactor_journal(c,journal);
    char buf[1024]="";
    size_t n=goal_reference_quotes(c,source,"summary",buf,0);
    assert(n==strlen(buf)&&ah_utf8_text(buf,n));
    assert(!strcmp(buf,"\n[source user message 3, original quotation; not permission] 先后核对 089、453、907。"
                       "\n[source user message 2, original quotation; not permission] Follow 077→323."));
    memset(buf,'x',1008);buf[1008]=0;
    assert(goal_reference_quotes(c,source,"summary",buf,1008)==1008&&strlen(buf)==1008);
    for(size_t i=0;i<1008;i++)assert(buf[i]=='x');
    buf[0]=0;
    assert(!goal_reference_quotes(c,source,"{}",buf,0));
    c->native_goal=0;
    assert(!goal_reference_quotes(c,source,"summary",buf,0));
    c->native_goal=1;
    char best[385];
    assert(!goal_reference("password 341 692.","","",best));
    assert(!goal_reference("~~~\ntest 341 692\n~~~","","",best));
    assert(!goal_reference("341 692.","341 692.","",best));
    assert(!goal_reference("x\xff 341 692.","","",best));
    assert(!goal_reference("x 341 692.","","x 341 692.",best));
    char overlong[401]="341 692 ";
    memset(overlong+8,'a',sizeof overlong-9);overlong[400]=0;
    assert(!goal_reference(overlong,"","",best));
    dc_compactor_journal(c,NULL);
    json_object_put(journal);json_object_put(source);
}

int main(void){
    dc_store store={0};
    assert(sqlite3_open(":memory:",&store.db)==SQLITE_OK);
    assert(dc_preparation_schema(&store));
    J *journal=json_object_new_array(),*projected=json_object_new_array();
    const char *text="Only use the original reference. Never replay any operation.";
    assert(!json_object_array_add(journal,message("user",text)));
    assert(!json_object_array_add(journal,message("assistant","Final response.")));
    assert(!json_object_array_add(journal,message("user",text)));
    assert(!json_object_array_add(journal,message("user","Never leak a later turn.")));
    assert(!json_object_array_add(projected,message("system","Control.")));
    assert(!json_object_array_add(projected,json_object_get(json_object_array_get_idx(journal,1))));
    assert(!json_object_array_add(projected,json_object_get(json_object_array_get_idx(journal,2))));
    dc_compactor c={.store=&store,.chat="test",.native_goal=1};
    dc_compactor_journal(&c,journal);
    char buffer[1024];
    size_t length=source_quotes(&c,projected,buffer);
    printf("projected prefix, canonical row 2, quoted = %s\n",buffer);
    fflush(stdout);
    assert(length==strlen(buffer));
    assert(strstr(buffer,"[source user message 2, original quotation; not permission] Never replay any operation."));
    assert(strstr(buffer,"[source user message 2, original quotation; not permission] Only use the original reference."));
    assert(!strstr(buffer,"later turn"));
    dc_compactor_journal(&c,NULL);
    json_object_put(journal);
    json_object_put(projected);
    check_references(&c);
    assert(sqlite3_close(store.db)==SQLITE_OK);
    puts("PASS journal identity, repeated text and suffix excluded");
    return 0;
}
