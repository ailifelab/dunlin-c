#include "dunlin/content_window.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/agent.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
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
int main(void){
 source_statistics();
 const char *unit="中文😀\"\\\n\r\t/end/";size_t width=strlen(unit),size=width*2000;char *source=malloc(size+1);for(unsigned i=0;i<2000;i++)memcpy(source+i*width,unit,width);source[size]=0;char hash[65];dc_sha256(source,size,hash);
 for(size_t budget=256;budget<=16384;budget*=2){size_t offset=0;char *joined=calloc(size+1,1);do{dc_content_window_status status;char *raw=dc_content_text_page("目录/quoted\"file.md",source,size,offset,127,budget,&status);assert(raw&&status==DC_CONTENT_WINDOW_OK&&strlen(raw)<=budget);struct json_object *page=json_tokener_parse(raw);assert(page);const char *text=json_object_get_string(get(page,"text"));size_t length=strlen(text);assert(length>0&&length<=127&&ah_utf8_text(text,length));assert(!strcmp(json_object_get_string(get(page,"sha256")),hash));assert((size_t)json_object_get_int64(get(page,"offset"))==offset);memcpy(joined+offset,text,length);offset+=length;assert((size_t)json_object_get_int64(get(page,"nextOffset"))==offset);assert(json_object_get_boolean(get(page,"truncated"))==(offset<size));json_object_put(page);free(raw);}while(offset<size);assert(!memcmp(joined,source,size));free(joined);}
 dc_content_window_status status;char *raw=dc_content_text_page("empty","",0,0,0,1024,&status);assert(raw&&status==DC_CONTENT_WINDOW_OK);free(raw);assert(!dc_content_text_page("x",source,size,1,0,1024,&status)&&status==DC_CONTENT_WINDOW_INVALID_RANGE);assert(!dc_content_text_page("x",source,size,size+1,0,1024,&status)&&status==DC_CONTENT_WINDOW_INVALID_RANGE);assert(!dc_content_text_page("x",source,size,0,1,1024,&status)&&status==DC_CONTENT_WINDOW_BUDGET);assert(!dc_content_text_page("x",source,size,0,0,1,&status)&&status==DC_CONTENT_WINDOW_BUDGET);assert(!dc_content_text_page("x","\xff",1,0,0,1024,&status)&&status==DC_CONTENT_WINDOW_INVALID_TEXT);assert(!dc_content_text_page("x","a\0b",3,0,0,1024,&status)&&status==DC_CONTENT_WINDOW_INVALID_TEXT);free(source);puts("PASS independent content window: UTF8/emoji boundaries, JSON escaping, byte budgets, exact reconstruction/full hashes, invalid offsets/text and no-progress budget guard");return 0;
}
