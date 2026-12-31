#ifndef DUNLIN_WORKSPACE_SNAPSHOT_H
#define DUNLIN_WORKSPACE_SNAPSHOT_H

#include <stddef.h>
#include <stdint.h>

/* Internal POSIX platform interface. All descriptors are borrowed. The caller
 * holds the workspace operation and registration gate, supplies the open
 * peer roots, and owns an empty private destination outside the source tree.
 * The caller discards the destination on failure. No writes reach the source.
 * The optional cancellation callback runs synchronously on the caller thread.
 * A successful copy may still race external editors. Publishing must validate
 * the baseline against the live workspace under the operation lock. */
typedef struct {
    uint64_t bytes;
    size_t entries;
    size_t depth;
    int (*cancelled)(void *context);
    void *context;
} workspace_snapshot_limits;

/* Returns 0 on success or -1 with errno. Limits use EFBIG, cancellation uses
 * ECANCELED, and source identity or timestamp changes use ESTALE. */
int workspace_snapshot_copy(int source, int destination, const int *peers,
                            size_t peer_count, const workspace_snapshot_limits *limits);
#ifdef __APPLE__
#define WORKSPACE_INPUT_COUNT 64
/* 本地命令在落盘前先核算累计用量。借用参数和返回值同普通快照，
 * 预检和复制在同一线程执行，复制仍独立检查限额及文件变化。 */
/* 同步借用以 NULL 结尾的最多 WORKSPACE_INPUT_COUNT 个相对路径，NULL 表示完整项目，空数组表示空工作树。 */
int workspace_snapshot_copy_inputs(int source, int destination, const int *peers,
    size_t peer_count, const workspace_snapshot_limits *limits, const char *const *inputs);
int workspace_snapshot_copy_checked(int source, int destination, const int *peers,
    size_t peer_count, const workspace_snapshot_limits *limits);
/* 过滤项目输入时逐项同步调用借用的名称判定，跳过链接和特殊文件。
 * 目录描述符、限额与错误约定同普通快照，调用方负责丢弃未完成的副本。 */
int workspace_snapshot_copy_filtered(int source, int destination, const int *peers,
    size_t peer_count, const workspace_snapshot_limits *limits, int (*include_name)(const char *));
#endif

#endif
