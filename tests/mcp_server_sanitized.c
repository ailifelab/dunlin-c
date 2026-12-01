#define _POSIX_C_SOURCE 200809L
#include "dunlin/mcp_local.h"
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
static void line(FILE *f,const char *text,int reply){assert(fputs(text,f)>=0&&fputc('\n',f)!=EOF&&!fflush(f));if(reply){char buffer[1048576];assert(fgets(buffer,sizeof buffer,f));struct json_object *v=dunlin_json_parse(buffer,strlen(buffer));assert(v);json_object_put(v);}}
int main(int argc,char **argv){
 assert(argc==2);dc_mcp_local *host=dc_mcp_local_open(argv[1]);assert(host);
 assert(dc_mcp_local_catalog(host,"{\"models\":[],\"projects\":[]}",1));
 FILE *descriptor=fopen(dc_mcp_local_descriptor(host),"r");assert(descriptor);char buffer[4096];size_t n=fread(buffer,1,sizeof buffer,descriptor);assert(!ferror(descriptor));fclose(descriptor);
 struct json_object *record=dunlin_json_parse(buffer,n),*path=NULL;assert(record&&json_object_object_get_ex(record,"socket",&path));
 int fd=socket(AF_UNIX,SOCK_STREAM,0);assert(fd>=0);struct sockaddr_un address;memset(&address,0,sizeof address);address.sun_family=AF_UNIX;assert(strlen(json_object_get_string(path))<sizeof address.sun_path);strcpy(address.sun_path,json_object_get_string(path));json_object_put(record);assert(!connect(fd,(struct sockaddr*)&address,sizeof address));FILE *peer=fdopen(fd,"r+");assert(peer);
 line(peer,"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{},\"clientInfo\":{\"name\":\"owned-sanitized\",\"version\":\"1\"}}}",1);
 line(peer,"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}",0);
 line(peer,"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}",1);
 const char *invalid[]={"null","[]","{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":null}","{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"dunlin_start_task\",\"arguments\":{\"request_id\":\"owned\",\"prompt\":\"x\",\"tools\":null}}}"};
 for(size_t i=0;i<sizeof invalid/sizeof invalid[0];i++)line(peer,invalid[i],1);
 line(peer,"{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"dunlin_start_task\",\"arguments\":{\"request_id\":\"owned\",\"prompt\":\"Owned task\"}}}",1);
 char *work=dc_mcp_local_take(host);assert(work);record=dunlin_json_parse(work,strlen(work));free(work);struct json_object *id=NULL;assert(json_object_object_get_ex(record,"id",&id));assert(dc_mcp_local_bind(host,json_object_get_string(id),"owned-chat","owned-model",""));assert(dc_mcp_local_progress(host,json_object_get_string(id),"waiting_approval"));assert(dc_mcp_local_finish(host,json_object_get_string(id),"completed","Owned",5,0));json_object_put(record);assert(!dc_mcp_local_take(host));fclose(peer);dc_mcp_local_close(host);
 host=dc_mcp_local_open(argv[1]);assert(host&&!dc_mcp_local_take(host));dc_mcp_local_close(host);puts("PASS actual C socket/session/journal ownership and malformed input under sanitizers");return 0;
}
