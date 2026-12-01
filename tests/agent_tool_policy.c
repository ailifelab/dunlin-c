#include "dunlin/agent_policy.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
int main(void){const char *policies[]={NULL,"ask","readOnly","noTools"};for(int a=0;a<4;a++)for(int b=0;b<4;b++){const char *actual=dc_agent_tool_policy(policies[a],policies[b]);int rank=a>b?a:b;assert(actual&&!strcmp(actual,rank==1?"ask":rank==2?"readOnly":"noTools"));}assert(!dc_agent_tool_policy("invalid","ask"));assert(!dc_agent_tool_policy("ask","invalid"));puts("PASS reusable Agent policy intersection matrix: neither host nor workspace expands restrictions; invalid fails closed");}
