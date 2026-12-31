#ifndef DUNLIN_COMMAND_DESKTOP_PROVIDERS_H
#define DUNLIN_COMMAND_DESKTOP_PROVIDERS_H
#include <stddef.h>
#include <stdint.h>
struct json_object;
struct dc_identity_catalog;
struct dc_store;
/* expected 只能核对桌面已经选择的身份，禁止用它切换目录或推导授权。 */
typedef struct {
    const char *root,*expected;
    /* 仅显式保存草稿时提供，核对身份后、持有写租约前读取一次，结果由调用方释放。 */
    char *(*read_draft)(void);
    /* 仅显式创建或编辑目标时读取一次正文，取得写租约前读取，返回值由调用方释放。 */
    char *(*read_goal)(void);
    /* 只借用 argv 到本次发送结束，下一轮和恢复任务不继承选择。 */
    const char *paths[24],*hashes[24],*digests[32];
    size_t path_count,digest_count;
    int64_t record;
    int inbox;
    /* 仅独立执行的目标、协作、恢复命令读取，未指定时遵循原聊天的审批策略。 */
    int review_policy;
#ifdef __APPLE__
    /* 仅本次显式运行借用。不得用参数自动启用兼容环境或切换已有授权。 */
    const char *compat_assets;
#endif
} cli_desktop_target;

/* 模块只接收自己的子命令。帮助和分派共用同一清单，末尾为空项。
 * 成功返回调用方释放的公开对象。错误提示只引用静态文案，不回显私有参数。 */
typedef struct {
    const char *prefix[32];
    const char *(*help)(void);
    struct json_object *(*update)(const cli_desktop_target *,const char *,int,char **,int64_t,int,int *,const char **);
} cli_desktop_group;
const cli_desktop_group *cli_desktop_groups(void);
/* 终端接收需要人决定的动作与每次强制复审是两种不同意图。 */
enum {CLI_REVIEW_HOST=0,CLI_REVIEW_EACH,CLI_REVIEW_CHAT};
/* 在当前单写者同步调用。引用、目录和写入内容仅在调用期间借用。
 * 读取成功时缺项返回空指针，否则由调用者擦除并释放。写入 NULL 仅供
 * 回收本轮新建且确定未提交的项，或在远端确认撤销并核对本地代次后清理
 * 本身份授权专用的 OAuth 项，后者须先排除与模型引用共享。宿主不可访问时返回 0。 */
int cli_model_vault_load(const char *directory,const char *reference,char **value);
int cli_model_vault_save(const char *directory,const char *reference,const char *value);
#ifdef __APPLE__
/* 仅显式终端确认后调用。同步借用引用，不读取其他条目。失败为 0。 */
int cli_macos_model_migrate(const char *reference);
int cli_macos_model_delete(const char *reference);
#endif
/* 仅用于已保存的本身份路由，调用者持有写租约。返回敏感内容需擦除并释放。
 * 失败返回 NULL，免密返回自有空串。所有输入借用至同步返回。 */
char *cli_desktop_load_credential(const char *directory,const char *authentication,
                                  const char *reference,int64_t revision);
struct json_object *cli_desktop_probe(const cli_desktop_target *,const char *command,
                                       const char *id,const char *model,int64_t revision,
                                       int *code,const char **error);
/* 仅用于显式管道输入。同步读取至 EOF，失败返回 NULL，成功由调用方释放。 */
char *cli_desktop_input(size_t limit);
/* 核对版本后提交一次。参数借用至返回，非空答复由调用方释放。 */
struct json_object *cli_desktop_delivery(const cli_desktop_target *,int queue,int count,char **args,
    int from_stdin,int terminal,int ptc,int persistent,int *code,const char **error);

/* 返回的 JSON 由调用者释放。请求及参数只在同步调用期间借用。 */
int64_t cli_desktop_number(const char *text,int64_t maximum);
int cli_desktop_id(const char *id);
/* 仅目录和用量允许显式选择独立模型，普通 ID 始终指向服务商。 */
int cli_inventory_model(const char *selector);
int cli_key_separate(struct json_object *,const char *,const char *,const char *);
struct json_object *cli_desktop_identity(const cli_desktop_target *);
struct json_object *cli_desktop_view(const cli_desktop_target *,const char *command,
                                    const char *id,const char *selector,int64_t offset,int limit,int *code);
/* 先取得身份租约，再核对预览用的快照，最后尝试打开对应写宿主。
 * 即使打开失败也需释放非空 catalog。成功时先关闭 store，再关闭 catalog。 */
struct dc_store *cli_desktop_acquire(const cli_desktop_target *,struct json_object *snapshot,
                                    struct dc_identity_catalog **catalog);
struct json_object *cli_desktop_update(const cli_desktop_target *,const char *command,
                                      int count,char **arguments,int64_t revision,int *code,const char **error);
struct json_object *cli_desktop_catalog(struct json_object *registry,struct json_object *projects);
struct json_object *cli_desktop_command(const cli_desktop_target *,const char *operation,
                                      struct json_object *arguments);
/* 仅轮询同一身份、同一连接。超时返回 124 和错误摘要，不改变任务。 */
struct json_object *cli_desktop_wait(const cli_desktop_target *,const char *task,unsigned seconds,int *code);
int cli_desktop_review(const cli_desktop_target *,const char *task);
/* 同步核对已保存的服务商并读取远端目录。失败不输出部分目录，非空返回值由调用方释放。 */
struct json_object *cli_desktop_discover(const cli_desktop_target *,const char *id,int64_t revision,
                                         int *code,const char **error);
int cli_desktop_owner(const cli_desktop_target *,const char *compat_assets,int local_knowledge);
/* 由当前身份单写者同步调用。目录仅借用到返回，恢复失败返回 0。 */
int cli_desktop_restore_compatibility(struct dc_store *,const char *assets);
/* 对话借用同一个本地宿主。会话线程只走命令协议，调用线程负责唯一写连接。
 * 借用上下文至返回，不能并发启动两个前台宿主。返回客户端退出码，启动失败为 69。 */
int cli_desktop_foreground(const cli_desktop_target *,int (*client)(void *),void *context);
int cli_desktop_chat(const cli_desktop_target *,const char *chat,int force_review);
/* 持有写租约时同步解析刚核对过的目标模型，输入借用至返回。
 * 失败或目录已改变时返回 NULL。成功时调用方释放配置。 */
#if defined(__APPLE__)
/* 目录来自调用方已核验的当前身份，不能从模型、工作区或进程 HOME 推断。 */
#define CLI_OWNER_DIRECTORY(path) , path
/* 仅借用已核验的模型和偏好，同步生成与发送相同的策略。调用方释放返回值，无效时返回 NULL。 */
struct json_object *cli_owner_preview_policy(struct json_object *model,struct json_object *prefs);
#else
#define CLI_OWNER_DIRECTORY(path)
#endif
struct json_object *cli_plans_model_settings(struct dc_store *store,const char *model,int64_t revision
                                             CLI_OWNER_DIRECTORY(const char *directory));
#endif
