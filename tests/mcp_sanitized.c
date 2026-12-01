#define _POSIX_C_SOURCE 200809L
#include "dunlin/mcp.h"
#include "dunlin/mcp_host.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static uint64_t now(void *unused){(void)unused;struct timespec t;assert(!clock_gettime(CLOCK_MONOTONIC,&t));return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static int cancelled(void *unused){(void)unused;return 0;}
int main(int argc,char **argv){
 assert(argc==3);const char *modes[]={"normal","disconnect","delay"};
 for(size_t i=0;i<3;i++){
  char directory[]="/tmp/dunlin-mcp-sanitized-XXXXXX";assert(mkdtemp(directory));
  const char *args[]={argv[1],argv[2],"--peer",modes[i],NULL},*env[]={"PATH=/usr/bin:/bin","LANG=C.UTF-8",NULL};dc_mcp_io io;
  assert(dc_mcp_stdio_io(argv[1],args,env,directory,&io));dc_mcp *client=dc_mcp_open(&io,NULL);assert(client);
  dc_mcp_control c={NULL,now,cancelled,now(NULL)+5000};assert(dc_mcp_initialize(client,&c)==DC_MCP_OK);char *tools=NULL;assert(dc_mcp_tools(client,&c,&tools)==DC_MCP_OK);assert(tools&&strstr(tools,"owned_effect"));free(tools);
  c.deadline_ms=now(NULL)+(i==2?150:5000);char *result=NULL;dc_mcp_status rc=dc_mcp_call(client,"owned_effect","{}",&c,&result);assert(rc==(i?DC_MCP_UNKNOWN:DC_MCP_OK));free(result);dc_mcp_close(client);
  char path[512];snprintf(path,sizeof path,"%s/effects.txt",directory);FILE *file=fopen(path,"r");assert(file);char text[64]={0};assert(fread(text,1,sizeof text-1,file)==7&&!strcmp(text,"effect\n"));fclose(file);assert(!unlink(path));snprintf(path,sizeof path,"%s/pids.json",directory);assert(!unlink(path));snprintf(path,sizeof path,"%s/descendant-ready",directory);assert(!unlink(path));assert(!rmdir(directory));
 }
 puts("PASS ASan/UBSan C MCP stdio lifecycle, discovery, actual effects, unknown timeout/disconnect and cleanup");return 0;
}
