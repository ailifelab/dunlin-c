/* 直接用同一编译单元验证私有投影。仅完整外层哈希可从文本重算，
 * 不能改变工具字段、切片证明、缓存内容或其他来源的投影。 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "../modules/context/compaction.c"

static void check_receipts(void){
 const char *body="{\"path\":\"受限.c\",\"sha256\":\"file-sha\",\"originalReceiptSHA256\":\"receipt\"}";
 J *source=json_object_new_array(),*quotes=json_object_new_array();
 J *row=message("tool",body);
 assert(source&&quotes&&row&&gs_add(row,"tool_call_id",json_object_new_string("read-42")));
 assert(gs_push(source,row));
 size_t n=strlen(body);
 assert(gs_push(quotes,gs_quote(source,0,0,n)));
 assert(gs_push(quotes,gs_quote(source,0,0,n-1)));
 assert(gs_push(quotes,gs_quote(source,0,1,n)));
 J *wrong=gs_quote(source,0,0,n);
 assert(wrong&&gs_add(wrong,"sha256",json_object_new_string("mismatch"))&&gs_push(quotes,wrong));
 J *copy=NULL;
 assert(json_object_deep_copy(quotes,&copy,NULL)==0);
 omit_reproducible_hashes(copy);
 J *full=json_object_array_get_idx(copy,0);
 assert(!get(full,"sha256")&&!strcmp(str(full,"text"),body)&&!strcmp(str(full,"toolCallId"),"read-42"));
 char hash[65];dc_sha256(str(full,"text"),strlen(str(full,"text")),hash);
 assert(gs_add(full,"sha256",json_object_new_string(hash)));
 /* 恢复可计算的一项后，其余每个键、数据类型和数值均须和原始对象一致。 */
 assert(json_object_equal(copy,quotes));
 json_object_put(copy);json_object_put(quotes);json_object_put(source);
}

static void check_local_basis(void){
 char text[1100];
 memset(text,'a',sizeof text-1);text[sizeof text-1]=0;
 dc_compactor c={0};
 J *source=json_object_new_array(),*history=json_object_new_array();
 assert(source&&history&&gs_push(source,message("user",text)));
 assert(gs_push(history,json_object_get(json_object_array_get_idx(source,0))));
 assert(gs_push(history,message("user","保留后续原文。")));
 unsigned kept,dropped;int fallback;
 char *local=grounded_summary(source,NULL,&kept,&dropped,&fallback);
 assert(local&&fallback&&retain_original_task(source,&local));
 char *saved=strdup(local);
 assert(saved);
 /* 纯文本来源不包含工具或索引。显式匹配无检索能力的投影接口。 */
 J *view=narrow_basic_checkpoint(&c,history,source,local,memory_disabled);
 assert(view&&json_object_array_length(view)==2&&!strcmp(saved,local));
 assert(json_object_equal(json_object_array_get_idx(view,1),json_object_array_get_idx(history,1)));
 const char *wire=str(json_object_array_get_idx(view,0),"content"),*body=strchr(wire,'\n');
 assert(body);
 J *shortened=dunlin_json_parse(body+1,strlen(body+1)),*full=dunlin_json_parse(local,strlen(local));
 assert(shortened&&full&&json_object_array_length(get(shortened,"task"))==2);
 assert(json_object_equal(get(shortened,"task"),get(full,"originalTaskQuotations")));
 assert(json_object_equal(get(shortened,"quotes"),get(full,"originalSourceQuotations")));
 /* 语义形似正确也不能替代当前来源的逐字核对。 */
 char *changed=strstr(local,"\"sha256\":\"");
 assert(changed);
 changed+=strlen("\"sha256\":\"");*changed=(*changed=='0'?'1':'0');
 assert(!narrow_basic_checkpoint(&c,history,source,local,memory_disabled));
 assert(!narrow_basic_checkpoint(&c,history,source,"## Primary Request and Intent\n- ordinary",memory_disabled));
 assert(gs_add(json_object_array_get_idx(source,0),"content",json_object_new_string("另一条来源。")));
 assert(!narrow_basic_checkpoint(&c,history,source,saved,memory_disabled));
 free(saved);free(local);
 json_object_put(shortened);json_object_put(full);json_object_put(source);json_object_put(history);json_object_put(view);
}
int main(void){
 check_receipts();check_local_basis();
 puts("PASS complete quote reconstruction, partial ranges and tool fields retained, changed quotes and unrelated sources refused");
 return 0;
}
