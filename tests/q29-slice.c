/* 自动分段前后的模型视图必须一致，日志仍要能区分未执行与跳过。 */
#include "../dunlin-compact/plugins/agent/loop.c"
#include <assert.h>
int main(void){
 const char *reasons[]={"not_executed","skipped","invalid_json","cancelled_after_return"};
 for(size_t i=0;i<4;i++){
  J *journal=json_tokener_parse("{\"role\":\"tool\",\"tool_call_id\":\"one\",\"content\":\"unchanged\"}");
  J *restored=NULL,*a=json_object_new_array(),*b=json_object_new_array();
  json_object_object_add(journal,"_dunlin_observation",json_object_new_string(reasons[i]));
  assert(!json_object_deep_copy(journal,&restored,NULL));
  json_object_object_del(restored,"_dunlin_observation");
  assert(share_message(a,journal)&&share_message(b,restored));
  assert(!strcmp(json_object_to_json_string_ext(a,0),json_object_to_json_string_ext(b,0)));
  assert(!strcmp(str(journal,"_dunlin_observation"),reasons[i]));
  json_object_put(journal);json_object_put(restored);json_object_put(a);json_object_put(b);
 }
 puts("PASS live and reopened tool rows identical, durable observations retained");
}
