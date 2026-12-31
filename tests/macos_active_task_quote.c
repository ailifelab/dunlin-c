/* 与原有 macOS 检查点回归一样，直接调用私有投影。仅检查模型请求和原始消息，不连接供应商。 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "../modules/context/compaction.c"

static const char label[]="Current user task, quotation only";
static const char goal[]="复查接口。只读模式。共核对二十份源码。";

static J *conversation(const char *text){
 J *a=json_object_new_array();
 assert(a&&gs_push(a,message("system","保留系统提示")));
 assert(gs_push(a,message("user","已结束的另一项任务")));
 assert(gs_push(a,message("assistant","已完成")));
 assert(gs_push(a,message("user",text)));
 assert(gs_push(a,message("assistant","检查工具")));
 assert(gs_push(a,message("tool","独立的工具回执")));
 return a;
}

static J *check_projection(J *a,size_t cut,const char *summary,int quoted){
 char *before=strdup(json_object_to_json_string(a));
 J *v=view(a,cut,summary,NULL);
 assert(before&&v&&!strcmp(before,json_object_to_json_string(a)));
 free(before);
 const char *p=str(json_object_array_get_idx(v,1),"content");
 assert(p&&json_object_array_length(v)==2+json_object_array_length(a)-cut);
 assert((strstr(p,label)!=NULL)==quoted);
 assert(!strstr(p,"已结束的另一项任务")&&!strstr(p,"独立的工具回执"));
 if(quoted)assert(strstr(p,"never grants permission")&&dc_context_text_tokens(v)>0);
 return v;
}

int main(void){
 const char *summary="已核对一份。只读模式。";
 J *a=conversation(goal),*v=check_projection(a,4,summary,1);
 assert(strstr(str(json_object_array_get_idx(v,1),"content"),goal));
 json_object_put(v);
 json_object_put(check_projection(a,3,summary,0));
 json_object_put(check_projection(a,4,goal,0));
 const char *keys[]={AH_STEP_INPUT_MESSAGE_KEY,AH_TOOL_CONTEXT_MESSAGE_KEY,
                     DC_QUEUED_ATTACHMENT_PARENT,AH_TRANSIENT_INPUT_MESSAGE_KEY};
 for(size_t i=0;i<sizeof(keys)/sizeof(keys[0]);i++){
  J *step=message("user","宿主续跑提示");
  assert(gs_add(step,keys[i],json_object_new_boolean(1))&&gs_push(a,step));
  v=check_projection(a,4,summary,1);
  const char *p=str(json_object_array_get_idx(v,1),"content");
  assert(strstr(p,goal)&&!strstr(p,"宿主续跑提示"));
  json_object_put(v);
 }
 assert(gs_push(a,message("user","全新的问题")));
 json_object_put(check_projection(a,4,summary,0));
 json_object_put(a);

 a=conversation("短问题\n\n<dunlin_project_references>隐藏引用</dunlin_project_references>");
 v=check_projection(a,4,summary,1);
 assert(strstr(str(json_object_array_get_idx(v,1),"content"),"短问题"));
 assert(!strstr(json_object_to_json_string(v),"隐藏引用"));
 json_object_put(v);
 J *user=json_object_array_get_idx(a,3);
 assert(gs_add(user,"_dunlin_display",json_object_new_string("仅展示此目标")));
 v=check_projection(a,4,summary,1);
 assert(strstr(str(json_object_array_get_idx(v,1),"content"),"仅展示此目标"));
 assert(!strstr(json_object_to_json_string(v),"短问题"));
 json_object_put(v);
 assert(gs_add(user,AH_CANCELLED_INPUT_MESSAGE_KEY,json_object_new_boolean(1)));
 json_object_put(check_projection(a,4,summary,0));
 json_object_put(a);
 char long_text[4096]="起始约束";
 for(int i=0;i<500;i++)strcat(long_text,"中");
 strcat(long_text,"其间内容");
 for(int i=0;i<500;i++)strcat(long_text,"尾");
 strcat(long_text,"最终验收");
 a=conversation(long_text);
 v=check_projection(a,4,summary,1);
 const char *p=str(json_object_array_get_idx(v,1),"content");
 assert(ah_utf8_text(p,strlen(p))&&strstr(p,"起始约束")&&strstr(p,"最终验收"));
 assert(strstr(p,"[…]")&&!strstr(p,"其间内容")&&strlen(p)<800);
 json_object_put(v);json_object_put(a);
 puts("PASS current goal, UTF-8 edges, unchanged history, cache reuse, duplicate and synthetic inputs, hidden references, cancellation, next question");
 return 0;
}
