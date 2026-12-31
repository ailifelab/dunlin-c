/* 用原始页验证字节位置、有效 UTF-8 和旧续接证明的兼容性。 */
#include "../modules/context/compaction.c"
#include <assert.h>
int main(void){
 char body[16001],hash[65];memset(body,' ',16000);body[16000]=0;
 memcpy(body+7871,"港",3);memcpy(body+8127,"桥",3);
 const char *line="\nMeasurement = 3aa4c11b\n";
 memcpy(body+6267,line,strlen(line));dc_sha256(body,16000,hash);
 J *page=json_tokener_parse("{\"path\":\"a\",\"offset\":0,\"nextOffset\":16000,\"totalBytes\":16000,\"lineCount\":3,\"truncated\":false}");
 assert(gs_add(page,"text",json_object_new_string(body))&&gs_add(page,"sha256",json_object_new_string(hash)));
 J *a=json_tokener_parse("{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"one\",\"function\":{\"name\":\"read_file\"}}]}");
 J *r=message("tool",json_object_to_json_string_ext(page,JSON_C_TO_STRING_PLAIN));
 assert(gs_add(r,"tool_call_id",json_object_new_string("one")));
 J *old=native_read_excerpt(a,0,r,0),*current=native_read_excerpt(a,0,r,1);
 assert(old&&current&&!strstr(str(old,"content"),"interiorQuotations")&&strstr(str(current,"content"),"3aa4c11b"));
 J *checked=dunlin_json_parse(str(current,"content"),strlen(str(current,"content")));
 assert(checked);
 J *rows=get(checked,"interiorQuotations");
 assert(json_object_array_length(rows)==2);
 for(size_t i=0;i<2;i++){
  J *row=json_object_array_get_idx(rows,i);
  const char *text=str(row,"quote");size_t offset=json_object_get_uint64(get(row,"pageByte"));
  assert(offset+strlen(text)<=16000&&!memcmp(text,body+offset,strlen(text)));
 }
 assert(gs_add(page,"nextOffset",json_object_new_int(123))&&!file_interior(page));
 json_object_put(checked);json_object_put(old);json_object_put(current);
 json_object_put(a);json_object_put(r);json_object_put(page);
 puts("PASS middle field, UTF-8 byte spans, original proof format, invalid cursor rejected");
}
