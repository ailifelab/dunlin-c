#include "dunlin/compact/model.h"
#include "dunlin/compact/http.h"
#include <json-c/json.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
static dunlin_http_result denied(void *unused,const dunlin_http_request *r,long *status){(void)unused;(void)r;*status=403;return DUNLIN_HTTP_FAILED;}
int main(void){
 const char *urls[]={"https://api.kimi.com/coding/v1","https://api.kimi.ai/coding/v1","https://api.kimi.com.evil/coding/v1","https://api.kimi.com/coding.evil/v1","http://127.0.0.1:1234/v1"};
 dunlin_http_v1 http={denied,NULL};struct json_object *messages=json_tokener_parse("[{\"role\":\"user\",\"content\":\"owned\"}]");
 for(int stream=0;stream<2;stream++)for(size_t i=0;i<sizeof urls/sizeof urls[0];i++)for(int known=0;known<2;known++){
  dunlin_model_config cfg={urls[i],known?"kimi-for-coding-highspeed":"unrelated",NULL,1000,stream,8192,&http};struct json_object *assistant=NULL;char error[256];
  assert(dunlin_chat_completion(&cfg,messages,NULL,NULL,&assistant,error,sizeof error)==DUNLIN_MODEL_HTTP);assert(!assistant);assert((strstr(error,"Kimi Highspeed access denied")!=NULL)==(i<2&&known));assert(!strstr(error,"https://")&&!strstr(error,"127.0.0.1"));
 }json_object_put(messages);puts("PASS actual model adapter403 fixed access hint for exact official coding origins/models only; stream/plain and foreign/model negatives; no response body or URL disclosure");
}
