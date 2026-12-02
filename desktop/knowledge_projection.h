#ifndef DUNLIN_KNOWLEDGE_PROJECTION_H
#define DUNLIN_KNOWLEDGE_PROJECTION_H
#include "dunlin/desktop.h"
#include "dunlin/compact/runtime.h"
typedef struct dc_knowledge_authority {
 dc_store *store;
 const char *chat;
 struct json_object *snapshot; /* Borrowed for the duration of the run. */
 int revoked;
} dc_knowledge_authority;
int dc_knowledge_authority_current(dc_knowledge_authority *);
const char *dc_knowledge_authority_detail(void);
typedef struct {
 dunlin_context_projector_v1 service;
 const dunlin_context_projector_v1 *next;
 dc_knowledge_authority *authority;
 const ah_limits *limits;
 const dc_hooks *hooks;
} dc_knowledge_projection;
const dunlin_context_projector_v1 *dc_knowledge_projector(dc_knowledge_projection *,dc_knowledge_authority *,const dunlin_context_projector_v1 *,const ah_limits *,const dc_hooks *);
#endif
