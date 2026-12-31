/* 直接链接原组件。验证冷恢复复用首请求的规则，不改已发送前缀和原始页。 */
#include "../modules/context/compaction.c"
#include <assert.h>
int main(void){
 J *history=json_object_new_array();
 json_object_array_add(history,message("user","carry 123"));
 J *proof=projection_checkpoint(history,history);
 assert(proof&&gs_add(proof,"nativePageBudgetV1",json_object_new_int(1500)));
 J *assistant=json_tokener_parse("{\"role\":\"assistant\",\"_dunlin_provider\":{\"keep\":true},\"tool_calls\":[{\"id\":\"a\",\"function\":{\"name\":\"read_file\"}}]}");
 json_object_array_add(history,assistant);
 char data[12001];memset(data,'x',12000);data[12000]=0;
 memcpy(data+511,"中",3);memcpy(data+11487,"文",3);
 char hash[65];dc_sha256(data,12000,hash);
 J *page=json_tokener_parse("{\"path\":\"a\",\"offset\":0,\"nextOffset\":12000,\"totalBytes\":12000,\"lineCount\":1,\"truncated\":false}");
 assert(gs_add(page,"sha256",json_object_new_string(hash))&&gs_add(page,"text",json_object_new_string(data)));
 J *receipt=message("tool",json_object_to_json_string_ext(page,JSON_C_TO_STRING_PLAIN));
 json_object_put(page);
 assert(gs_add(receipt,"tool_call_id",json_object_new_string("a")));
 json_object_array_add(history,receipt);
 J *prior=NULL;
 char err[256]={0};
 for(int pass=0;pass<2;pass++){
  dc_compactor c={.budget=pass?6000:1500};
  J *saved=json_tokener_parse(json_object_to_json_string_ext(proof,JSON_C_TO_STRING_PLAIN));
  assert(dc_compactor_restore_projection(&c,saved)&&load_admitted_view(&c,history));
  json_object_put(saved);
  J *out=NULL;
  assert(retain_admitted_view(&c,history,NULL,NULL,&out,err,sizeof err)==DUNLIN_MODEL_OK);
  assert(json_object_array_get_idx(out,1)==assistant);
  J *projected=json_tokener_parse(str(json_object_array_get_idx(out,2),"content"));
  assert(projected&&get(projected,"pageTextCompacted")&&!get(projected,"text"));
  assert(strlen(str(projected,"headText"))==511&&strlen(str(projected,"tailText"))==510);
  assert(json_object_get_int(get(projected,"omittedBytes"))==10979&&!strcmp(str(projected,"sha256"),hash));
  assert(strstr(str(receipt,"content"),data));
  if(prior){assert(json_object_equal(prior,out));json_object_put(prior);}
  prior=out;
  json_object_put(projected);json_object_put(c.admitted_view);json_object_put(c.projection_checkpoint);
 }
 json_object_put(prior);
 dc_compactor changed={.budget=1500};
 assert(dc_compactor_restore_projection(&changed,proof));
 assert(gs_add(json_object_array_get_idx(history,0),"content",json_object_new_string("changed")));
 assert(!load_admitted_view(&changed,history));
 json_object_put(changed.projection_checkpoint);json_object_put(history);json_object_put(proof);
 puts("PASS restored request equal, native capsule and full source intact, UTF-8 edges, changed prefix rejected");
}
