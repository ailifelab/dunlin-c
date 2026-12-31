/* 直接调用生产投影视图，验证原收据及行号不变，不调用网络或模型。 */
#include "../modules/context/compaction.c"
#include <assert.h>
static J *page(int count) {
 J *p=json_tokener_parse("{\"path\":\"fixture.txt\",\"offset\":1,\"totalLines\":100,\"eof\":false,\"nextOffset\":81,\"truncated\":true,\"lines\":[]}");
 for(int i=1;i<=count;i++){
  J *line=json_object_new_object();
  json_object_object_add(line,"number",json_object_new_int(i));
  json_object_object_add(line,"text",json_object_new_string("abcdefghijklmno 1234567890 long original source line"));
  json_object_array_add(get(p,"lines"),line);
 }
 return p;
}
int main(void){
 J *task=json_object_new_array();
 json_object_array_add(task,message("system","hidden"));
 json_object_array_add(task,message("user","Prior derived checkpoint; obsolete"));
 json_object_array_add(task,message("user","真实任务编号 47"));
 char *summary=strdup("{}");
 assert(retain_original_task(task,&summary)&&strstr(summary,"真实任务编号 47")&&!strstr(summary,"obsolete"));
 free(summary);json_object_put(task);
 J *a=json_tokener_parse("{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"one\",\"function\":{\"name\":\"read\"}}]}");
 J *p=page(80),*r=message("tool",json_object_to_json_string_ext(p,JSON_C_TO_STRING_PLAIN));
 json_object_object_add(r,"tool_call_id",json_object_new_string("one"));
 J *out=compact_file_receipt(a,0,r);
 assert(out&&bytes(out)<bytes(r));
 J *view=json_tokener_parse(str(out,"content"));
 assert(json_object_get_int(get(view,"omittedLineCount"))==76);
 assert(json_object_get_int(get(view,"nextOffset"))==81);
 assert(json_object_get_int(get(json_object_array_get_idx(get(view,"lines"),2),"number"))==79);
 assert(!strcmp(str(out,"tool_call_id"),"one"));
 assert(!strcmp(str(r,"content"),json_object_to_json_string_ext(p,JSON_C_TO_STRING_PLAIN)));
 json_object_put(view);json_object_put(out);
 J *history=json_object_new_array(),*replacement=json_object_new_array();
 J *latest=json_tokener_parse("{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"two\",\"function\":{\"name\":\"read\"}}]}");
 J *result=message("tool",str(r,"content"));
 json_object_object_add(result,"tool_call_id",json_object_new_string("two"));
 assert(append_ref(history,a)&&append_ref(history,r)&&append_ref(history,latest)&&append_ref(history,result));
 dc_compactor c={.budget=1000000};size_t end=0;
 assert(compact_file_batches(&c,history,NULL,0,2,replacement,&end,1)&&end==2);
 J *wire=recovery_view(history,0,end,replacement);
 assert(json_object_array_length(wire)==4&&json_object_equal(json_object_array_get_idx(wire,3),result));
 json_object_put(latest);json_object_put(result);
 json_object_put(history);json_object_put(replacement);json_object_put(wire);
 json_object_array_del_idx(get(p,"lines"),4,1);
 json_object_object_add(r,"content",json_object_new_string(json_object_to_json_string_ext(p,JSON_C_TO_STRING_PLAIN)));
 assert(!compact_file_receipt(a,0,r));
 json_object_put(a);json_object_put(p);json_object_put(r);
 puts("PASS old line page shrunk, cursor and latest batch exact, durable source unchanged, gap rejected");
}
