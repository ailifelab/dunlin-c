#include "dunlin/content_window.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/agent.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
static struct json_object *get(struct json_object *o,const char *key){struct json_object *v=NULL;json_object_object_get_ex(o,key,&v);return v;}
static void source_statistics(void){
 const char source[]=
  "#define SKIP(x) do { x; } while (0)\n"
  "int declaration(void);\n"
  "static const char label[] = \"f(){}\";\n"
  "/* int hidden(void) {} */\n"
  "#if PLATFORM\n"
  "int count(\n"
  "  int (*callback)(int)) { return callback(1); }\n"
  "#else\n"
  "int count(int (*callback)(int)) { return callback(2); }\n"
  "#endif\n"
  "struct data { int number; };";
 size_t size=sizeof source-1,offset=0;
 do{
  char *raw=dc_content_text_page("test.c",source,size,offset,30,512,NULL);
  assert(raw&&strlen(raw)<=512);
  struct json_object *page=json_tokener_parse(raw);
  assert(json_object_get_int(get(page,"lineCount"))==11);
  assert(json_object_get_int(get(page,"cFunctionDefinitions"))==2);
  size_t next=(size_t)json_object_get_int64(get(page,"nextOffset"));
  assert(next>offset&&next<=size);
  offset=next;
  json_object_put(page);free(raw);
 }while(offset<size);
}
static struct json_object *adjusted_page(const char *text,size_t requested,size_t used,size_t maximum,const char *expected){
 dc_content_window_status status;
 char *raw=dc_content_text_page("offset.txt",text,strlen(text),requested,maximum,4096,&status);
 if(!raw)fprintf(stderr,"requested=%zu used=%zu: status=%d, expected a valid adjusted page\n",requested,used,(int)status);
 assert(raw&&status==DC_CONTENT_WINDOW_OK);
 struct json_object *page=json_tokener_parse(raw);assert(page);free(raw);
 assert(!strcmp(json_object_get_string(get(page,"text")),expected));
 assert((size_t)json_object_get_int64(get(page,"offset"))==used);
 assert((size_t)json_object_get_int64(get(page,"nextOffset"))==used+strlen(expected));
 assert((size_t)json_object_get_int64(get(page,"totalBytes"))==strlen(text));
 assert(json_object_get_boolean(get(page,"truncated"))==(used+strlen(expected)<strlen(text)));
 char hash[65];dc_sha256(text,strlen(text),hash);
 assert(!strcmp(json_object_get_string(get(page,"sha256")),hash));
 const char *keys[]={"offsetAdjusted","requested","used","error","message"};
 for(unsigned i=0;i<sizeof keys/sizeof keys[0];i++)assert((get(page,keys[i])!=NULL)==(requested!=used));
 if(requested!=used){
  assert(json_object_is_type(get(page,"offsetAdjusted"),json_type_int));
  assert((size_t)json_object_get_int64(get(page,"offsetAdjusted"))==used);
  assert(json_object_is_type(get(page,"requested"),json_type_int));
  assert((size_t)json_object_get_int64(get(page,"requested"))==requested);
  assert(json_object_is_type(get(page,"used"),json_type_int));
  assert((size_t)json_object_get_int64(get(page,"used"))==used);
  assert(!strcmp(json_object_get_string(get(page,"error")),"offset_adjusted"));
  const char *message=json_object_get_string(get(page,"message"));
  assert(message&&ah_utf8_text(message,strlen(message)));
  assert(strstr(message,requested>strlen(text)?"end of file":"nextOffset"));
 }
 assert(!get(page,"requestedOffset"));return page;
}
static void snapped_offsets(void){
 const char *text="中文😀Z";
 const size_t requested[]={1,2,4,5,7,8,9},used[]={0,0,3,3,6,6,6};
 for(unsigned i=0;i<sizeof requested/sizeof requested[0];i++){
  const char *value=used[i]==0?"中":used[i]==3?"文":"😀";
  struct json_object *page=adjusted_page(text,requested[i],used[i],strlen(value),value);json_object_put(page);
 }
 struct json_object *page=adjusted_page("abc",1,1,1,"b");json_object_put(page);
 page=adjusted_page(text,3,3,3,"文");json_object_put(page);
 puts("PASS UTF8 3/4-byte snap-down, numeric adjustment fields and unchanged byte-one ASCII offset");
}
static void clamped_offsets(void){
 const char *text="中文😀Z";size_t size=strlen(text);
 const size_t requested[]={size,size+1,1048577,(size_t)INT64_MAX};
 for(unsigned i=0;i<sizeof requested/sizeof requested[0];i++){
  struct json_object *page=adjusted_page(text,requested[i],size,0,"");json_object_put(page);
 }
 struct json_object *page=adjusted_page("",0,0,0,"");json_object_put(page);
 page=adjusted_page("",1,0,0,"");json_object_put(page);
 dc_content_window_status status;
#if SIZE_MAX > INT64_MAX
 assert(!dc_content_text_page("x","",0,(size_t)INT64_MAX+1,0,4096,&status)&&status==DC_CONTENT_WINDOW_INVALID_RANGE);
#endif
 (void)status;
 puts("PASS EOF/empty clamp through INT64_MAX, legal totals/cursors and unchanged EOF metadata absence");
}
static void adjusted_budgets(void){
 dc_content_window_status status;const char *text="中文";
 char *raw=dc_content_text_page("budget.txt",text,strlen(text),2,3,4096,&status);assert(raw&&status==DC_CONTENT_WINDOW_OK);
 size_t exact=strlen(raw);free(raw);
 assert(!dc_content_text_page("budget.txt",text,strlen(text),2,3,exact-1,&status)&&status==DC_CONTENT_WINDOW_BUDGET);
 raw=dc_content_text_page("budget.txt",text,strlen(text),2,3,exact,&status);assert(raw&&strlen(raw)==exact&&status==DC_CONTENT_WINDOW_OK);free(raw);
 for(size_t maximum=1;maximum<3;maximum++)assert(!dc_content_text_page("x",text,strlen(text),2,maximum,4096,&status)&&status==DC_CONTENT_WINDOW_BUDGET);
 for(size_t maximum=1;maximum<4;maximum++)assert(!dc_content_text_page("x","😀",4,3,maximum,4096,&status)&&status==DC_CONTENT_WINDOW_BUDGET);
 raw=dc_content_text_page("x","😀",4,3,4,4096,&status);assert(raw&&status==DC_CONTENT_WINDOW_OK);free(raw);
 raw=dc_content_text_page("eof","",0,(size_t)INT64_MAX,0,4096,&status);assert(raw&&status==DC_CONTENT_WINDOW_OK);exact=strlen(raw);free(raw);
 assert(!dc_content_text_page("eof","",0,(size_t)INT64_MAX,0,exact-1,&status)&&status==DC_CONTENT_WINDOW_BUDGET);
 raw=dc_content_text_page("eof","",0,(size_t)INT64_MAX,0,exact,&status);assert(raw&&strlen(raw)==exact&&status==DC_CONTENT_WINDOW_OK);free(raw);
 puts("PASS adjustment metadata exact encoded-budget boundaries and UTF8 minimum-character progress guard");
}
int main(int argc,char **argv){
 if(argc==2){if(!strcmp(argv[1],"snap")){snapped_offsets();return 0;}if(!strcmp(argv[1],"clamp")){clamped_offsets();return 0;}return 2;}
 snapped_offsets();clamped_offsets();adjusted_budgets();
 source_statistics();
 const char *unit="中文😀\"\\\n\r\t/end/";size_t width=strlen(unit),size=width*2000;char *source=malloc(size+1);for(unsigned i=0;i<2000;i++)memcpy(source+i*width,unit,width);source[size]=0;char hash[65];dc_sha256(source,size,hash);
 for(size_t budget=256;budget<=16384;budget*=2){size_t offset=0;char *joined=calloc(size+1,1);do{dc_content_window_status status;char *raw=dc_content_text_page("目录/quoted\"file.md",source,size,offset,127,budget,&status);assert(raw&&status==DC_CONTENT_WINDOW_OK&&strlen(raw)<=budget);struct json_object *page=json_tokener_parse(raw);assert(page);const char *text=json_object_get_string(get(page,"text"));size_t length=strlen(text);assert(length>0&&length<=127&&ah_utf8_text(text,length));assert(!strcmp(json_object_get_string(get(page,"sha256")),hash));assert((size_t)json_object_get_int64(get(page,"offset"))==offset);memcpy(joined+offset,text,length);offset+=length;assert((size_t)json_object_get_int64(get(page,"nextOffset"))==offset);assert(json_object_get_boolean(get(page,"truncated"))==(offset<size));json_object_put(page);free(raw);}while(offset<size);assert(!memcmp(joined,source,size));free(joined);}
 dc_content_window_status status;char *raw=dc_content_text_page("empty","",0,0,0,1024,&status);assert(raw&&status==DC_CONTENT_WINDOW_OK);free(raw);assert(!dc_content_text_page("x",source,size,0,1,1024,&status)&&status==DC_CONTENT_WINDOW_BUDGET);assert(!dc_content_text_page("x",source,size,0,0,1,&status)&&status==DC_CONTENT_WINDOW_BUDGET);assert(!dc_content_text_page("x","\xff",1,0,0,1024,&status)&&status==DC_CONTENT_WINDOW_INVALID_TEXT);assert(!dc_content_text_page("x","a\0b",3,0,0,1024,&status)&&status==DC_CONTENT_WINDOW_INVALID_TEXT);free(source);puts("PASS independent content window: UTF8/emoji boundaries, JSON escaping, byte budgets, exact reconstruction/full hashes, invalid text and no-progress budget guard");return 0;
}
