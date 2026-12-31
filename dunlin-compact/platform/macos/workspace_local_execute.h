#ifndef DUNLIN_MACOS_WORKSPACE_LOCAL_HOST_EXECUTE_H
#define DUNLIN_MACOS_WORKSPACE_LOCAL_HOST_EXECUTE_H

#include "dunlin/compact/tools.h"
#include "../workspace_snapshot.h"

typedef struct {
    int tasks, journal, registry;
    int scoped;
    const char *inputs[WORKSPACE_INPUT_COUNT + 1];
} workspace_local_host_store;

/* 调用方持有私有目录描述符，串行使用，派发返回后关闭。 */
void workspace_local_host_store_close(workspace_local_host_store *);
int workspace_local_host_store_open(workspace_local_host_store *, const char *state);
ah_status workspace_local_host_execute(void *, int workspace_fd, const char *operation,
    const char *const argv[], int include_status, const ah_hooks *, size_t cap,
    unsigned timeout_ms, char **result);
/* Host-classified version/syntax probe. The authenticated App Sandbox helper
 * receives ONLY a private input snapshot, never a grant for workspace_fd.
 * input is NULL or a relative syntax file; only it and ancestor package.json
 * files are copied. Borrowed synchronous inputs, owned bounded JSON result:
 * exit_code, actual cwd and output. No publication or effect reservation. */
ah_status workspace_local_host_probe(const workspace_local_host_store *,int workspace_fd,
    const char *const argv[],const char *input,const ah_hooks *,size_t,unsigned,char **);

/* Same signed helper and existing snapshot limits; always retain a filtered
 * project snapshot for readonly discovery, never grant HOME or publish writes. */
ah_status workspace_local_host_discovery(const workspace_local_host_store *,int,
 const char *const [],const char *,const ah_hooks *,size_t,unsigned,char **);
/* 只在过滤后的项目副本运行，调用期间借用参数与同步过滤器，输出由调用方释放。
 * 复制或认证失败时返回错误，禁止回落到原工作区。 */
ah_status workspace_local_host_project_probe(const workspace_local_host_store *,int,
    const char *const [],int (*include_name)(const char *),const ah_hooks *,size_t,unsigned,char **);
#endif
