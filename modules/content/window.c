#include "dunlin/content_window.h"
#include "dunlin/content_hash.h"
#include "dunlin/compact/agent.h"
#include <json-c/json.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static int field(struct json_object *o,const char *key,struct json_object *v){if(!v)return 0;if(json_object_object_add(o,key,v)==0)return 1;json_object_put(v);return 0;}
/* Count ordinary C function definitions in the source snapshot, across
 * preprocessor branches. Ignore comments, literals, directives, aggregate
 * bodies, initializers and prototypes. This is lexical, not a C compiler. */
static int ident(unsigned char ch){
 return (ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||(ch>='0'&&ch<='9')||ch=='_';
}
static size_t c_functions(const char *text,size_t size){
 size_t count=0,depth=0,parens=0;
 int bol=1,name=0,decl=0,closed=0,initializer=0;
 for(size_t i=0;i<size;){
  unsigned char ch=text[i++];
  if(ch=='\n'){bol=1;continue;}
  if(ch==' '||ch=='\r'||ch=='\t'||ch=='\f'||ch=='\v')continue;
  if(ch=='/'&&i<size&&text[i]=='/'){
   while(i<size&&text[i]!='\n')i++;
   continue;
  }
  if(ch=='/'&&i<size&&text[i]=='*'){
   i++;
   while(i+1<size&&(text[i]!='*'||text[i+1]!='/')){if(text[i]=='\n')bol=1;i++;}
   i=i+1<size?i+2:size;
   continue;
  }
  if(bol&&ch=='#'){
   while(i<size){
    if(text[i++]!='\n')continue;
    if(i<2||text[i-2]!='\\')break;
   }
   continue;
  }
  bol=0;
  if(ch=='"'||ch=='\''){
   while(i<size){unsigned char c=text[i++];if(c==ch)break;if(c=='\\'&&i<size)i++;}
   name=0;continue;
  }
  if(depth){if(ch=='{')depth++;else if(ch=='}')depth--;continue;}
  if(ch=='{'){
   if(!parens&&closed&&!initializer)count++;
   depth=1;parens=0;name=decl=closed=initializer=0;continue;
  }
  if(ch=='('){
   if(!parens&&!closed)decl=name&&!initializer;
   parens++;name=0;continue;
  }
  if(ch==')'){
   if(parens&&!--parens&&decl)closed=1;
   name=0;continue;
  }
  if(parens)continue;
  if(ch==';'){name=decl=closed=initializer=0;continue;}
  if(ch=='='||ch=='[')initializer=1;
  name=ident(ch);
  if(name)while(i<size&&ident((unsigned char)text[i]))i++;
 }
 return count;
}
static char *encode(const char *path,const char hash[65],const char *text,size_t requested,size_t offset,size_t end,size_t total,size_t lines,int is_c,size_t functions){
 struct json_object *o=json_object_new_object();if(!o)return NULL;
 int ok=field(o,"path",json_object_new_string(path))&&field(o,"sha256",json_object_new_string(hash))&&field(o,"text",json_object_new_string_len(text+offset,(int)(end-offset)))&&field(o,"offset",json_object_new_int64((int64_t)offset))&&field(o,"nextOffset",json_object_new_int64((int64_t)end))&&field(o,"totalBytes",json_object_new_int64((int64_t)total))&&field(o,"truncated",json_object_new_boolean(end<total));
 if(ok)ok=field(o,"lineCount",json_object_new_int64((int64_t)lines));
 if(ok&&is_c)ok=field(o,"cFunctionDefinitions",json_object_new_int64((int64_t)functions));
 if(ok&&requested!=offset){
  const char *message=requested>total?
   "Requested offset is beyond end of file; this page is empty. Do not retry the original offset. Choose another file or finish.":
   "Requested offset is inside a UTF-8 character; this page starts at the preceding character boundary. Continue from nextOffset only while truncated is true.";
  ok=field(o,"offsetAdjusted",json_object_new_int64((int64_t)offset))&&
   field(o,"requested",json_object_new_int64((int64_t)requested))&&
   field(o,"used",json_object_new_int64((int64_t)offset))&&
   field(o,"error",json_object_new_string("offset_adjusted"))&&
   field(o,"message",json_object_new_string(message));
 }
 const char *raw=ok?json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN):NULL;char *copy=NULL;if(raw){size_t n=strlen(raw);copy=malloc(n+1);if(copy)memcpy(copy,raw,n+1);}json_object_put(o);return copy;
}
char *dc_content_text_page(const char *path,const char *text,size_t size,size_t offset,size_t maximum_bytes,size_t budget,dc_content_window_status *status){
 if(status)*status=DC_CONTENT_WINDOW_INVALID_TEXT;
 if(!path||!text||size>INT_MAX||!ah_utf8_text(path,strlen(path))||!ah_utf8_text(text,size))return NULL;
 if(status)*status=DC_CONTENT_WINDOW_INVALID_RANGE;
 if((uint64_t)offset>INT64_MAX)return NULL;
 size_t requested=offset;
 if(offset>size)offset=size;
 while(offset&&offset<size&&((unsigned char)text[offset]&0xc0)==0x80)offset--;
 size_t lines=size&&text[size-1]!='\n';
 for(size_t i=0;i<size;i++)if(text[i]=='\n')lines++;
 const char *ext=strrchr(path,'.');
 int is_c=ext&&(!strcmp(ext,".c")||!strcmp(ext,".h"));
 size_t functions=is_c?c_functions(text,size):0;
 char hash[65];dc_sha256(text,size,hash);size_t remaining=size-offset,span=maximum_bytes&&maximum_bytes<remaining?maximum_bytes:remaining;if(span>budget)span=budget;
 size_t low=0,high=span,best_end=offset;char *best=NULL;
 while(low<=high){size_t middle=low+(high-low)/2,end=offset+middle;while(end>offset&&end<size&&((unsigned char)text[end]&0xc0)==0x80)end--;
  char *raw=encode(path,hash,text,requested,offset,end,size,lines,is_c,functions);if(!raw){free(best);if(status)*status=DC_CONTENT_WINDOW_MEMORY;return NULL;}
  if(strlen(raw)<=budget){free(best);best=raw;best_end=end;low=middle+1;}else{free(raw);if(!middle)break;high=middle-1;}
 }
 if(!best||(best_end==offset&&offset<size)){free(best);if(status)*status=DC_CONTENT_WINDOW_BUDGET;return NULL;}
 if(status){*status=DC_CONTENT_WINDOW_OK;}
 return best;
}
