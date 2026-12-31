#include <assert.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dunlin/compact/json.h"
typedef struct json_object J;
static const char *str(J *o,const char *k){
 J *v=NULL;
 return o&&json_object_object_get_ex(o,k,&v)&&json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
}
#include "../modules/context/memory_extract.inc"
static void check_paragraph(void){
 char line[8192];
 const char *task="保持原始优先级。核对两张台账，不重做已完成的操作。";
 int n=snprintf(line,sizeof line,"%s%s%s%s%s%s%s接口名为 berth_fit，参数依次为 dock_id 和 draft_cm。待办 TIDE-916。",
                task,task,task,task,task,task,task);
 assert(n>=384&&n<1000);
 char *s=dc_memory_extract(line);
 assert(s&&strstr(s,"保持原始优先级")&&strstr(s,"berth_fit")&&strstr(s,"draft_cm")&&strstr(s,"TIDE-916"));
 free(s);
 char input[16384];
 snprintf(input,sizeof input,"密码为 PRIVATE_A。%s\n%s密钥 PRIVATE_B。\n```\n%s\n```\n正文结束",line,line,line);
 s=dc_memory_extract(input);
 assert(s&&!strcmp(s,"正文结束"));
 free(s);
 snprintf(input,sizeof input,"{\"path\":\"main.c\",\"text\":\"%s\"}",line);
 s=dc_memory_extract(input);
 assert(s&&!strcmp(s,"main.c"));
 free(s);
 snprintf(input,sizeof input,"{\"path\":\"notes.md\",\"text\":\"%s\"}",line);
 s=dc_memory_extract(input);
 assert(s&&strstr(s,"保持原始优先级")&&!strstr(s,"berth_fit"));
 free(s);
 snprintf(input,sizeof input,"%s return dump_private();\n%s\n%s\n%s\n%s\n%s\n%s\n%s\n%s",line,line,line,line,line,line,line,line,line);
 s=dc_memory_extract(input);
 assert(s&&strlen(s)<4096&&!strstr(s,"dump_private")&&strstr(s,"berth_fit"));
 free(s);
 snprintf(input,sizeof input,"%s ¿Qué falta? Falta la revisión REVISAR-481",line);
 s=dc_memory_extract(input);
 assert(s&&strstr(s,"¿Qué falta?")&&strstr(s,"REVISAR-481"));
 free(s);
 snprintf(input,sizeof input,"%s末句无句号，接口名为 pilot_entry",line);
 s=dc_memory_extract(input);
 assert(s&&strstr(s,"pilot_entry"));
 free(s);
 /* 逐字节跨过短行和摘录上限，检查末句及超长无边界内容。 */
 const size_t limits[]={383,384,385,4094,4095,4096,4097};
 for(size_t i=0;i<sizeof limits/sizeof *limits;i++){
  size_t length=limits[i];
  memset(input,' ',length);
  memcpy(input,"First.",6);
  memcpy(input+length-4,"Tail",5);
  s=dc_memory_extract(input);
  assert(s&&strstr(s,"First.")&&(!!strstr(s,"Tail")== (length<4096)));
  free(s);
 }
 memset(line,'x',sizeof line-1);
 line[sizeof line-1]=0;
 s=dc_memory_extract(line);
 assert(s&&!*s);
 free(s);
 puts("PASS bounded paragraph, sensitive lines, fences, code and document isolation");
}
int main(void){
 check_paragraph();
 char *s=dc_memory_extract("{\"path\":\"src/probe.c\",\"content\":\"/// 读取温度，成功返回零\\nint measure(\\n int channel, int *out) {\\n if (channel) log_private();\\n return 97231;\\n}\\nconst char *api_key = xyz;\"}");
 assert(s&&strstr(s,"src/probe.c")&&strstr(s,"读取温度")&&strstr(s,"int measure(")&&strstr(s,"int *out)")&&!strstr(s,"97231")&&!strstr(s,"log_private")&&!strstr(s,"xyz"));
 puts(s);free(s);
 s=dc_memory_extract("{\"path\":\"probe.swift\",\"text\":\"func read(id: Int) -> String { hidden() }\"}");
 assert(s&&strstr(s,"func read(id: Int) -> String")&&!strstr(s,"hidden"));puts(s);free(s);
 s=dc_memory_extract("部署要求。\n密码为 9988\n```python\ndef scale(x: int) -> int:\n    return x * 123\n```");
 assert(s&&strstr(s,"部署要求")&&strstr(s,"scale(x: int) -> int")&&!strstr(s,"9988")&&!strstr(s,"123"));puts(s);free(s);
 s=dc_memory_extract("{\"path\":\"src/orchid.h\",\"text\":\"#include <garden/types.h>\\n#include <../private.h>\\n"
    "/// @brief 模块用途为读取湿度。\\n/// @param samples 接收结果。\\n"
    "/// @return 成功返回零。\\n/// 调用方式 measure(channel, samples)\\n"
    "int measure(int channel, int *samples) { return 88531; }\\n\"}");
 assert(s&&strstr(s,"dependency: garden/types.h")&&!strstr(s,"private.h")&&strstr(s,"模块用途")&&
    strstr(s,"@param samples")&&strstr(s,"@return 成功返回零")&&strstr(s,"调用方式 measure(channel, samples)")&&
    strstr(s,"int measure(int channel, int *samples)")&&!strstr(s,"88531"));
 puts(s);free(s);
 char hit[513];
 const char *doc="开头\n````c\n~~~\nHIDDEN_CODE_LINE\n~~~\n````\n密码 HIDDEN_CREDENTIAL\n文末的兰花索引。";
 assert(memory_document_path("guide.MARKDOWN")&&!memory_document_path("guide.md.hidden"));
 assert(!memory_document_hit(doc,"HIDDEN_CODE_LINE",hit)&&!memory_document_hit(doc,"HIDDEN_CREDENTIAL",hit));
 assert(memory_document_hit(doc,"兰花索引",hit)&&!strcmp(hit,"文末的兰花索引。"));
 s=dc_memory_extract("{\"path\":\"guide.md\",\"text\":\"````python\\n~~~\\nHIDDEN_CODE_LINE\\n~~~\\n````\\n有效结论\"}");
 assert(s&&strstr(s,"有效结论")&&!strstr(s,"HIDDEN_CODE_LINE"));
 puts(s);free(s);
}
