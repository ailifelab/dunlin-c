#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/json.h"
#include "dunlin/context_excerpt.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
#include "../modules/context/grounded_summary.h"
static void test(J *source,const char *reply,unsigned want_kept,unsigned want_dropped,int want_fallback){
 unsigned kept,dropped;int fallback;char *s=grounded_summary(source,reply,&kept,&dropped,&fallback);assert(s);assert(kept==want_kept&&dropped==want_dropped&&fallback==want_fallback);J *out=dunlin_json_parse(s,strlen(s));assert(out);J *quotes=gs_get(out,"originalSourceQuotations");
 for(size_t i=0;i<json_object_array_length(quotes);i++){J *q=json_object_array_get_idx(quotes,i);size_t index=json_object_get_uint64(gs_get(q,"source")),start=json_object_get_uint64(gs_get(q,"start")),end=json_object_get_uint64(gs_get(q,"end"));const char *original=gs_text(gs_get(json_object_array_get_idx(source,index),"content")),*text=gs_text(gs_get(q,"text"));assert(original&&text&&end<=strlen(original)&&strlen(text)==end-start&&!memcmp(text,original+start,end-start));char hash[65];dc_sha256(original,strlen(original),hash);assert(!strcmp(hash,gs_text(gs_get(q,"sha256"))));}
 assert(!strstr(s,"HALLUCINATION"));printf("PASS kept=%u dropped=%u fallback=%d exact-source-quotes=%zu\n",kept,dropped,fallback,json_object_array_length(quotes));free(s);json_object_put(out);
}
int main(void){
 const char *input="[{\"role\":\"user\",\"content\":\"Original task says FAKE=999\"},{\"role\":\"tool\",\"tool_call_id\":\"one\",\"content\":\"ALPHA=9247; path=/owned/a.txt\"},{\"role\":\"tool\",\"tool_call_id\":\"two\",\"content\":\"BRAVO=3301; REFERENCE=203\"}]";J *source=dunlin_json_parse(input,strlen(input));assert(source);
 test(source,"{\"facts\":[{\"label\":\"ALPHA\",\"value\":\"9247\"},{\"label\":\"REFERENCE\",\"value\":\"203\"},{\"label\":\"LATEST_BASELINE\",\"value\":\"203\"}]}",2,1,0);
 test(source,"{\"facts\":[{\"label\":\"ALPHA\",\"value\":\"3301\"},{\"label\":\"FAKE\",\"value\":\"999\"},{\"label\":\"HALLUCINATION\",\"value\":\"0\"}]}",0,3,1);
 test(source,"{\"facts\":[{\"label\":\"ALPHA\",\"value\":\"9247\"}],\"extra\":true}",0,1,1);
 test(source,"{\"facts\":[{\"label\":\"ALPHA\",\"value\":\"9247\",\"extra\":true}]}",0,1,1);
 test(source,"{\"facts\":[{\"label\":\"ALPHA\\u0000wrong\",\"value\":\"9247\"}]}",0,1,1);
 test(source,"{\"facts\":[{\"label\":\"ALPHA\",\"value\":\"924\"},{\"label\":\"ALP\",\"value\":\"9247\"}]}",0,2,1);
 test(source,"{\"facts\":[]}",0,0,1);test(source,"HALLUCINATION prose",0,1,1);test(source,"{\"name\":\"read\",\"arguments\":{}}",0,1,1);test(source,NULL,0,1,1);
 json_object_put(source);return 0;
}
