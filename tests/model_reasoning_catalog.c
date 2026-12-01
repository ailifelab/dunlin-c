#include "dunlin/model_reasoning.h"
#include "dunlin/provider_endpoint.h"
#include <assert.h>
#include <stdio.h>
static int caps(struct json_object *o){struct json_object *v=NULL;return json_object_object_get_ex(o,"reasoningCapabilities",&v)?(int)json_object_array_length(v):-1;}
int main(void){
 struct json_object *a=json_object_new_object();
 dc_catalog_kimi_api(a,"https://api.moonshot.cn/v1","kimi-k3.1-pro");assert(caps(a)==3);json_object_put(a);
 const char *hosts[]={"https://api.moonshot.cn.evil/v1","http://127.0.0.1:1234/v1","https://proxy.example/v1"};
 for(unsigned i=0;i<3;i++){a=json_object_new_object();dc_catalog_kimi_api(a,hosts[i],"kimi-k3.1-pro");assert(caps(a)==-1);json_object_put(a);}
 a=json_object_new_object();dc_catalog_kimi_api(a,"https://api.moonshot.cn/v1","kimi-k3.1-pro-unknown");assert(caps(a)==-1);json_object_put(a);
 struct json_object *row=json_tokener_parse("{\"model_type\":\"vlm\",\"input_modalities\":[\"text\"],\"thinking_default\":false}");a=json_object_new_object();dc_catalog_inputs(a,row,1);
 struct json_object *inputs=NULL,*toggle=NULL;assert(json_object_object_get_ex(a,"inputModalities",&inputs)&&json_object_array_length(inputs)==1);assert(json_object_object_get_ex(a,"thinkingToggleSupported",&toggle)&&json_object_get_boolean(toggle));json_object_put(a);json_object_put(row);
 row=json_tokener_parse("{\"model_type\":\"vlm\\u0000invalid\"}");a=json_object_new_object();dc_catalog_inputs(a,row,1);assert(!json_object_object_get_ex(a,"inputModalities",&inputs));json_object_put(a);json_object_put(row);
 char base[2080];assert(dc_provider_base("https://api.example/proxy/v1/chat/completions/","chat",base,sizeof base)&&!strcmp(base,"https://api.example/proxy/v1"));
 assert(dc_provider_base("https://chat/completions","chat",base,sizeof base)&&!strcmp(base,"https://chat/completions"));
 assert(dc_provider_base("https://api.example/custom/responses","chat",base,sizeof base)&&!strcmp(base,"https://api.example/custom/responses"));
 assert(dc_provider_base("https://api.example/v1/chat/completions?custom=1","chat",base,sizeof base)&&!strcmp(base,"https://api.example/v1/chat/completions?custom=1"));
 puts("PASS exact official Kimi API capability fallback, foreign-origin/unknown-model negatives, proxy prefix and authority/query/protocol preservation");return 0;
}
