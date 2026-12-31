/* Exercise generated resource routes without a live transport. */
#include "../desktop/mcp_tools.c"
#include <assert.h>
dc_mcp_session *fixture_catalog(char aliases[3][64]){
 dc_mcp_session *s=calloc(1,sizeof *s);assert(s);s->rows=json_object_new_array();
 J *config=json_tokener_parse("{\"serverName\":\"fixture\",\"enabled\":true,\"transport\":\"streamable-http\",\"url\":\"https://localhost/mcp\"}");
 J *tools=json_object_new_array();
 assert(dc_mcp_project_catalog(s->rows,config,tools,1)==DC_MCP_PROJECT_OK);
 assert(json_object_array_length(s->rows)==3);
 json_object_put(config);json_object_put(tools);
 for(int i=0;i<3;i++)snprintf(aliases[i],64,"%s",str(json_object_array_get_idx(s->rows,i),"alias"));
 json_object_array_add(s->rows,json_tokener_parse("{\"alias\":\"mcp__resource_list_spoof\"}"));
 /* Production rejects the malformed spoof before publishing a snapshot.
  * Also exercise a valid tool that mimics the prefix but has no resource operation. */
 assert(!dl_tool_catalog_open(DL_TOOL_MCP,s->rows));
 J *spoof=json_object_array_get_idx(s->rows,3);
 json_object_object_add(spoof,"schema",json_tokener_parse("{\"inputSchema\":{\"type\":\"object\"}}"));
 s->catalog=dl_tool_catalog_open(DL_TOOL_MCP,s->rows);
 assert(s->catalog);
 return s;
}
