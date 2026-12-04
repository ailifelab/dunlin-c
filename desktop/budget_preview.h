#ifndef DUNLIN_DESKTOP_BUDGET_PREVIEW_H
#define DUNLIN_DESKTOP_BUDGET_PREVIEW_H
#include "internal.h"
/* Native chat/draft preparation over the initialized serialized host. Reads
 * one query-only snapshot; never admits a turn, calls a tool/provider, looks up
 * credentials or starts external hosts. Returned RPC object is caller-owned. */
struct json_object *dc_budget_preview_request(dc_store *,struct json_object *);
#endif
