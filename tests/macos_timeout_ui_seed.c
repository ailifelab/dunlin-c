#include <dunlin/desktop.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <json-c/json.h>
static int request(dc_store *s,const char *wire){char *raw=dc_workspace_request(s,wire);if(!raw)return 0;json_object *j=json_tokener_parse(raw),*ok=NULL;int pass=j&&json_object_object_get_ex(j,"ok",&ok)&&json_object_get_boolean(ok);if(!pass)fprintf(stderr,"seed failure: %s\n",raw);json_object_put(j);dc_free(raw);return pass;}
int main(int argc,char **argv){
 if(argc!=4)return 2;dc_store *s=dc_open(argv[1]);if(!s)return 2;
 char wire[4096];snprintf(wire,sizeof wire,"{\"op\":\"config.save\",\"revision\":0,\"providers\":[],\"models\":[{\"id\":\"timeout-local-normal\",\"name\":\"本地 Qwen · 超时验收\",\"endpoint\":\"%s\",\"model\":\"Qwen3-14B-MLX-4bit\",\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":6000,\"enableThinking\":false},{\"id\":\"timeout-local-idle\",\"name\":\"本地 Qwen · 故障注入空闲\",\"endpoint\":\"%s\",\"model\":\"Qwen3-14B-MLX-4bit\",\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":1024,\"enableThinking\":false}]}",argv[2],argv[3]);
 if(!request(s,wire)){dc_close(s);return 1;}
 const char *ids[]={"timeout-local-normal","timeout-local-idle"};
 for(int i=0;i<2;i++){
  if(!dc_add_chat(s,ids[i],i?"空闲错误呈现（故障注入）":"本地模型长回答验收",""))return 1;
  snprintf(wire,sizeof wire,"{\"op\":\"chats.update\",\"id\":\"%s\",\"field\":\"model\",\"value\":\"%s\"}",ids[i],ids[i]);if(!request(s,wire))return 1;
 }
 dc_close(s);puts("PASS isolated local-model normal/fault-injection profiles and chats seeded; no user state or vault writes");return 0;
}
