#ifndef DUNLIN_INPUT_JOURNAL_H
#define DUNLIN_INPUT_JOURNAL_H
#include <dunlin/compact/runtime.h>
#ifdef __cplusplus
extern "C" {
#endif

/* 仅供受信的事务存储适配器。宿主独占文件根及对应库，串行使用，不重入。
 * open、stage、ack 均在原文件写租约下同步调用，输入仅借用，不得修改。
 * id 是派生存储键，owner、conversation 是身份和公开会话标识（最长 64 字节，
 * 以 NUL 结束，无绑定时为空）。open 校验旧快照或已发布副本，成功返回 0，
 * 非空 pending 须为此前提交的完整检查点，所有权转给运行时。
 * stage 仅在新输入首次保存时执行，source 为 messages 一基序号，返回 0 普通保存，
 * 1 已原子提交待发布，负数拒绝保存。ack 在文件持久化后清理暂存，成功返回 0。
 * clean 仅在无待恢复检查点时返回 1，错误返回 0，阻止读取旧视图或清理文件。 */
typedef struct {
    unsigned abi_version;
    size_t struct_size;
    int (*open)(void *,const char *id,struct json_object *prior,struct json_object **pending);
    int (*stage)(void *,const char *id,const char *owner,const char *conversation,
                 struct json_object *state,size_t source);
    int (*ack)(void *,const char *id);
    int (*clean)(void *);
    void (*destroy)(void *);
    void *user;
} dunlin_input_journal_v1;
/* ABI 1，struct_size 至少为本表大小。空闲内置运行时只绑定一次。成功返回 1，
 * 表和 user 须存活至运行时关闭，由 destroy(user) 收尾一次。失败返回 0 不接管。 */
int dunlin_bind_input_journal_v1(dunlin_runtime *,const dunlin_input_journal_v1 *);
#ifdef __cplusplus
}
#endif
#endif
