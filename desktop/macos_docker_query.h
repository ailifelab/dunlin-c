#ifndef DC_MACOS_DOCKER_QUERY_H
#define DC_MACOS_DOCKER_QUERY_H
#include <json-c/json.h>
#include <string.h>

/* 两种代理共用只读子命令语法。调用方负责校验程序、目标及本机 Compose 计划。
 * start 指向子命令，参数数组只在调用期间借用。 */
static inline int dc_docker_query(struct json_object *words,size_t start){
 size_t count=json_object_array_length(words);
 if(start>=count)return 0;
 size_t n=count-start;
 const char *first=json_object_get_string(json_object_array_get_idx(words,start));
 if(!first)return 0;
 if(n==1)return !strcmp(first,"ps")||!strcmp(first,"images")||
   !strcmp(first,"version")||!strcmp(first,"--version");
 const char *second=json_object_get_string(json_object_array_get_idx(words,start+1));
 const char *third=json_object_get_string(json_object_array_get_idx(words,start+2));
 const char *fourth=json_object_get_string(json_object_array_get_idx(words,start+3));
 if(!second)return 0;
 if((!strcmp(first,"ps")||!strcmp(first,"images"))&&n==2)
  return !strcmp(second,"-a")||!strcmp(second,"--all")||!strcmp(second,"-q")||
         !strcmp(second,"--quiet")||!strcmp(second,"-aq")||!strcmp(second,"-qa");
 if(!strcmp(first,"system")&&!strcmp(second,"df"))return n==2;
 if(!strcmp(second,"ls")&&(!strcmp(first,"container")||!strcmp(first,"image")||!strcmp(first,"volume")))
  return n==2||(n==3&&third&&(!strcmp(third,"-q")||!strcmp(third,"--quiet")||
      (strcmp(first,"volume")&&(!strcmp(third,"-a")||!strcmp(third,"--all")))));
 if(!strcmp(first,"network")&&!strcmp(second,"ls"))
  return n==2||(n==4&&third&&fourth&&!strcmp(third,"--format")&&!strcmp(fourth,"{{.Name}}"));
 if(strcmp(first,"compose"))return 0;
 if(!strcmp(second,"ps")){
  enum {all=1,quiet=2,full=4,json=8};
  unsigned seen=0;
  for(size_t i=2;i<n;i++){
   const char *arg=json_object_get_string(json_object_array_get_idx(words,start+i));
   unsigned flag;
   if(!arg)return 0;
   if(!strcmp(arg,"-a")||!strcmp(arg,"--all"))flag=all;
   else if(!strcmp(arg,"-q")||!strcmp(arg,"--quiet"))flag=quiet;
   else if(!strcmp(arg,"-aq")||!strcmp(arg,"-qa"))flag=all|quiet;
   else if(!strcmp(arg,"--no-trunc"))flag=full;
   else if(!strcmp(arg,"--format=json"))flag=json;
   else if(!strcmp(arg,"--format")&&i+1<n){
    const char *value=json_object_get_string(json_object_array_get_idx(words,start+(++i)));
    if(!value||strcmp(value,"json"))return 0;
    flag=json;
   }else return 0;
   if(seen&flag)return 0;
   seen|=flag;
  }
  return (seen&(quiet|json))!=(quiet|json);
 }
 return 0;
}
#endif
