#include "dunlin/agent_policy.h"
#include <string.h>
static int rank(const char *v){if(!v)return 0;if(!strcmp(v,"ask"))return 1;if(!strcmp(v,"readOnly"))return 2;if(!strcmp(v,"noTools"))return 3;return -1;}
const char *dc_agent_tool_policy(const char *workspace,const char *requested){int a=rank(workspace),b=rank(requested);if(a<0||b<0)return NULL;int chosen=a>b?a:b;return chosen==1?"ask":chosen==2?"readOnly":"noTools";}
