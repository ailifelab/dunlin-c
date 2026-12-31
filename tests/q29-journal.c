/* 仅在内存中还原工具结果对应的分段视图，输入不落盘，输出只含计数。 */
#include "../dunlin-compact/plugins/agent/loop.c"
#include <assert.h>
int main(void){
 char *raw=NULL;size_t size=0;
 assert(getline(&raw,&size,stdin)>0);
 J *journal=json_tokener_parse(raw);free(raw);
 assert(json_object_is_type(journal,json_type_array));
 J *live=json_object_new_array(),*cold=json_object_new_array();
 size_t observations=0;
 for(size_t i=0;i<count(journal);i++){
  J *row=json_object_array_get_idx(journal,i),*restored=NULL;
  assert(!json_object_deep_copy(row,&restored,NULL));
  if(get(row,"_dunlin_observation"))observations++;
  json_object_object_del(restored,"_dunlin_observation");
  assert(share_message(live,row)&&share_message(cold,restored));
  json_object_put(restored);
 }
 int equal=!strcmp(json_object_to_json_string_ext(live,0),json_object_to_json_string_ext(cold,0));
 printf("tool rows %zu observations %zu identical %d\n",count(journal),observations,equal);
 assert(count(journal)==30&&observations==3);
 json_object_put(journal);json_object_put(live);json_object_put(cold);
 return equal?0:1;
}
