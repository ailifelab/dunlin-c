/* Exercise generated resource routes without a live transport. */
#include "../desktop/mcp_tools.c"
#include <assert.h>
dc_mcp_session *fixture_catalog(char aliases[3][64]){
 dc_mcp_session *s=calloc(1,sizeof *s);assert(s);s->rows=json_object_new_array();
 server cfg={.config=json_tokener_parse("{\"serverName\":\"fixture\"}"),.hash="fixture"};
 assert(add_resource_tools(s,&cfg,65536));json_object_put(cfg.config);
 for(int i=0;i<3;i++)snprintf(aliases[i],64,"%s",str(json_object_array_get_idx(s->rows,i),"alias"));
 json_object_array_add(s->rows,json_tokener_parse("{\"alias\":\"mcp__resource_list_spoof\"}"));
 return s;
}
