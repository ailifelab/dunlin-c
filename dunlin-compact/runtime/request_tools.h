#ifndef DUNLIN_RUNTIME_REQUEST_TOOLS_H
#define DUNLIN_RUNTIME_REQUEST_TOOLS_H

#ifdef __APPLE__
struct json_object;

#ifdef __cplusplus
extern "C" {
#endif

/* 预览和正式请求共用本次工具上限。调用方保证输入在调用期间只读且不跨线程修改。
 * 成功返回自持有的数组，未改动的条目共用引用。调用方用 json_object_put 释放。
 * 参数错误或内存不足返回 NULL，不能回退到未收紧的目录。 */
struct json_object *dunlin_request_tools(struct json_object *tools, unsigned timeout_ms);

#ifdef __cplusplus
}
#endif
#endif
#endif
