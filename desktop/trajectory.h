#ifndef DUNLIN_DESKTOP_TRAJECTORY_H
#define DUNLIN_DESKTOP_TRAJECTORY_H
#include "internal.h"
struct json_object *dc_trajectory_request(dc_store *,struct json_object *);
int dc_trajectory_schema(dc_store *);
char *dc_trajectory_chat_key(dc_store *,const char *);
dl_trace_span *dc_trajectory_begin(dc_store *,const char *,const char *,const char *,const char *,long long,const char *);
/* 仅借用入参，将已验证字段写入调用方的私有对象。失败时必须丢弃整个输出。 */
extern const char *const dc_trajectory_states[];
int dc_trajectory_segment(struct json_object *out,struct json_object *row,int metadata);
int dc_trajectory_event(struct json_object *out,struct json_object *row);
int dc_trajectory_summary(struct json_object *out,struct json_object *data,const char *chat,const char *segment);
#endif
