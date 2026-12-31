/* 只重定向编译单元内的 fopen，旧版的调试写入企图仅计数，不触碰实际临时文件。
 * 使用合成的原生续接记录触发重新准入，证明结果与保护检查仍生效。 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
static unsigned file_attempts;
static FILE *capture_file_open(const char *path,const char *mode){
 (void)path;(void)mode;file_attempts++;return NULL;
}
#define fopen capture_file_open
#ifndef MEMORY_COMPONENT
#define MEMORY_COMPONENT "../modules/context/compaction.c"
#endif
#include MEMORY_COMPONENT
#undef fopen
int main(void){
 (void)capture_file_open;
 dc_compactor *c=calloc(1,sizeof *c);
 assert(c);
 c->admitted_guard=json_tokener_parse("[{\"role\":\"assistant\",\"content\":\"old message\"}]");
 c->admitted_rows=1;
 c->admitted_view=json_object_get(c->admitted_guard);
 J *history=json_tokener_parse(
  "[{\"role\":\"user\",\"content\":\"owned private note\"},"
  "{\"role\":\"assistant\",\"_dunlin_provider\":{\"keep\":true},"
  "\"tool_calls\":[{\"id\":\"read-1\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{}\"}}]},"
  "{\"role\":\"tool\",\"tool_call_id\":\"read-1\",\"content\":\"owned receipt\"}]");
 J *tools=json_object_new_array(),*view=NULL;
 assert(history&&tools&&c->admitted_guard);
 assert(active_native_continuation(history,1));
 assert(!admitted_request_view_reanchor(c,history)&&!reanchor_content_tampered(c,history));
 dunlin_protocol_options options={.protocol=DUNLIN_PROTOCOL_ANTHROPIC};
 char err[256]={0};
 assert(project_native(c,NULL,&options,history,tools,NULL,&view,err,sizeof err)==DUNLIN_MODEL_OK);
 assert(json_object_equal(history,view)&&json_object_get_boolean(get(c->projection_checkpoint,"hostView")));
 /* 标识相同的真实回执发生变化时必须拒绝。 */
 assert(gs_add(json_object_array_get_idx(history,2),"content",json_object_new_string("changed receipt")));
 assert(!admitted_request_view_reanchor(c,history)&&reanchor_content_tampered(c,history));
 json_object_put(view);json_object_put(history);json_object_put(tools);dc_compactor_close(c);
 printf("%s structural recovery, changed receipt rejected, file-open attempts %u\n",
    file_attempts?"FAIL":"PASS",file_attempts);
 return file_attempts?1:0;
}
