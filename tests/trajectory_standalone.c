#define _XOPEN_SOURCE 700
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "dunlin/trajectory.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
typedef struct json_object J;
static J *field(J *o,const char *key){J *v=NULL;assert(json_object_object_get_ex(o,key,&v));return v;}
static J *request(dl_trajectory *t,const char *text){J *r=json_tokener_parse(text);assert(r);J *out=dl_trajectory_request(t,r);json_object_put(r);assert(out);assert(json_object_get_boolean(field(out,"ok")));return out;}
static void event(dl_trace_span *span, const char *kind, const char *body) {
 dl_trajectory_event(span,kind,body,strlen(body));
}
static void tokens(J *usage,int64_t input,int64_t output,int64_t total,int partial) {
 assert(json_object_get_int64(field(usage,"inputTokens"))==input);
 assert(json_object_get_int64(field(usage,"outputTokens"))==output);
 assert(json_object_get_int64(field(usage,"totalTokens"))==total);
 assert(json_object_get_boolean(field(usage,"partial"))==partial);
}
int main(void){
 char directory[]="/tmp/dunlin-trajectory-standalone-XXXXXX";assert(mkdtemp(directory));
 dl_trajectory *t=dl_trajectory_open(directory);assert(t);assert(!dl_trajectory_open(directory));
 const char secret[]="owned-test-key";
 dl_trace_span *span=dl_trajectory_begin(t,"chat","run","fixture","chat",0,secret);assert(span);
 const char *input="{\"messages\":[{\"role\":\"user\",\"content\":\"owned-test-key\"}],\"_dunlin_provider\":{\"encrypted_content\":\"private-opaque\"}}";
 dl_trajectory_event(span,"model.request",input,strlen(input));
 dl_trajectory *reader=dl_trajectory_open_reader(directory);assert(reader);
 J *out=request(reader,"{\"op\":\"trace.segments\",\"chat\":\"chat\"}");
 J *segment=json_object_array_get_idx(field(field(out,"data"),"items"),0);assert(segment);assert(!strcmp(json_object_get_string(field(segment,"status")),"recording"));
 J *usage=NULL;assert(!json_object_object_get_ex(segment,"usage",&usage));
 char id[33];snprintf(id,sizeof id,"%s",json_object_get_string(field(segment,"id")));json_object_put(out);dl_trajectory_close(reader);
 event(span,"model.metrics","{\"input_tokens\":1,\"output_tokens\":2,\"total_tokens\":3}");
 event(span,"model.metrics","{\"input_tokens\":10,\"output_tokens\":3,\"total_tokens\":15,\"cached_input_tokens\":4,\"reasoning_tokens\":2}");
 event(span,"model.request.end","{\"accepted\":true}");
 event(span,"context.model.request","{}");
 event(span,"context.model.metrics","{\"input_tokens\":5,\"output_tokens\":1}");
 out=request(t,"{\"op\":\"trace.segments\",\"chat\":\"chat\"}");
 segment=json_object_array_get_idx(field(field(out,"data"),"items"),0);
 tokens(field(segment,"usage"),15,4,21,1);
 json_object_put(out);
 event(span,"context.model.end","{}");
 dl_trajectory_finish(span,"completed",2);
 dl_trajectory_close(t);
 t=dl_trajectory_open_reader(directory);assert(t);
 char query[256];snprintf(query,sizeof query,"{\"op\":\"trace.export\",\"chat\":\"chat\",\"segment\":\"%s\"}",id);out=request(t,query);
 J *metadata=field(field(out,"data"),"metadata");
 const char *raw=json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN);assert(strstr(raw,"[REDACTED]"));assert(!strstr(raw,secret));assert(!strstr(raw,"private-opaque"));assert(!strcmp(json_object_get_string(field(metadata,"status")),"completed"));
 tokens(field(metadata,"usage"),15,4,21,0);json_object_put(out);
 dl_trajectory_close(t);

 t=dl_trajectory_open(directory);assert(t);
 span=dl_trajectory_begin(t,"chat","incomplete","fixture","chat",2,NULL);assert(span);
 event(span,"model.request","{}");
 event(span,"model.metrics","{\"output_tokens\":0,\"cached_input_tokens\":20}");
 event(span,"model.request.end","{}");
 event(span,"model.request","{}");
 event(span,"model.metrics","{\"usage_present\":0}");
 event(span,"model.request.end","{}");
 dl_trajectory_finish(span,"completed",3);
 out=request(t,"{\"op\":\"trace.segments\",\"chat\":\"chat\",\"run\":\"incomplete\"}");
 segment=json_object_array_get_idx(field(field(out,"data"),"items"),0);assert(segment);
 usage=field(segment,"usage");
 assert(json_object_get_int64(field(usage,"outputTokens"))==0);
 assert(json_object_get_boolean(field(usage,"partial")));
 assert(!json_object_object_get_ex(usage,"inputTokens",NULL));
 assert(!json_object_object_get_ex(usage,"totalTokens",NULL));
 json_object_put(out);

 out=request(t,"{\"op\":\"trace.config\",\"capture\":false}");json_object_put(out);
 span=dl_trajectory_begin(t,"chat","without-details","fixture","chat",3,NULL);assert(span);
 event(span,"model.request",input);
 event(span,"model.metrics","{\"input_tokens\":3,\"output_tokens\":4,\"total_tokens\":7}");
 event(span,"model.request.end","{}");
 dl_trajectory_finish(span,"completed",4);
 out=request(t,"{\"op\":\"trace.segments\",\"chat\":\"chat\",\"run\":\"without-details\"}");
 segment=json_object_array_get_idx(field(field(out,"data"),"items"),0);assert(segment);
 assert(json_object_get_boolean(field(segment,"partial")));
 tokens(field(segment,"usage"),3,4,7,0);
 json_object_put(out);
 dl_trajectory_close(t);
 const char *names[]={"trajectory.sqlite","trajectory.sqlite-wal","trajectory.sqlite-shm","trajectory.lock"};
 for(size_t i=0;i<sizeof names/sizeof *names;i++){char path[512];snprintf(path,sizeof path,"%s/%s",directory,names[i]);unlink(path);}assert(!rmdir(directory));
 puts("PASS standalone C trajectory links and runs independently, with live reader, redacted export and provider token totals across requests after reopening");return 0;
}
