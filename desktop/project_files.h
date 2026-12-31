#ifndef DUNLIN_PROJECT_FILES_H
#define DUNLIN_PROJECT_FILES_H
#include "dunlin/compact/tools.h"
#include "dunlin/compact/runtime.h"
#include "dunlin/file_journal.h"
#include "project_image.h"
#include "web_search.h"
/* Serialized C file tools. Root fd is held for lifetime. No symlink traversal.
 * Empty root publishes only workspace-independent tools. Policy is
 * ask/readOnly/noTools; every write/command is still Loop-approved. */
int dc_project_tools_open(ah_tool_service *,const char *root,const char *policy);
#if defined(__APPLE__) || defined(__linux__)
/* 同步借用工作区与最终参数，返回需释放的元数据。Linux 仅为项目文件写入生成结果。 */
struct json_object *dc_project_authorization_risk(const ah_tool_service *,const char *,struct json_object *);
/* 宿主在派发前设置本次回合的消息上限，供读取和搜索结果分页。 */
void dc_project_tools_message_limit(ah_tool_service *,size_t,int default_page);
#endif
#ifdef __APPLE__
/* 只读核对受限根中的当前文件，绝不向索引传递文件正文。参数及服务仅在本次调用内借用。
 * 匹配返回 AH_DONE，版本失效或已不可读返回 AH_READ_FAILED，忙或取消则沿用工具状态。 */
ah_status dc_project_memory_current(const ah_tool_service *,const char *device,const char *inode,
    const char *path,const char *digest,const ah_hooks *);
/* 父任务拥有，工作线程各借用独立项目服务，全部退出后关闭。 */
typedef struct dc_project_pair dc_project_pair;
dc_project_pair *dc_project_pair_open(void);
void dc_project_pair_close(dc_project_pair *);
ah_status dc_project_pair_call(dc_project_pair *,const ah_tool_service *,const char *,
    struct json_object *,const ah_hooks *,size_t,unsigned,char **);
/* 仅供已配置签名命令路由的受管组。每个线程独占自己的项目服务，同步借用
 * 参数与并发组，调用者释放非空回执。此入口不能授予审批或执行远程命令。 */
ah_status dc_project_pair_shell(dc_project_pair *,const ah_tool_service *,struct json_object *,
    const ah_hooks *,size_t,unsigned,char **);
/* 在同一批内独占执行一次已准入的未知范围动作。同步借用参数，等待时可取消，
 * 剩余毫秒预算传给回调；此入口既不授权，也不代替平台执行器的工作区锁。 */
typedef ah_status (*dc_pair_action)(void *,unsigned);
ah_status dc_project_pair_exclusive(dc_project_pair *,const ah_hooks *,unsigned,dc_pair_action,void *);
int dc_project_open_relative(int,const char *,int);
/* 同步借用完整参数序列，含程序名。敏感目标需独立确认。 */
int dc_sensitive_arguments(const char *program,struct json_object *argv);
#define DC_NODE_SNAPSHOT_RULE "signed-node-input-snapshot"
/* 逐分量检查脚本可见的项目输入，借用名称，仅在同步复制时使用。 */
int dc_project_script_input_allowed(const char *name);
int dc_project_keeps_command(const ah_tool_service *,const char *,struct json_object *);
ah_status dc_project_node_snapshot(const ah_tool_service *,const char *,struct json_object *,const ah_hooks *,size_t,unsigned,char **);
/* Host safety policy, independent of the general permission mode. Dangerous
 * commands and uninspectable shell text require individual human review. */
int dc_local_command_requires_review(const char *tool,const char *arguments);
#endif
/* Enable first-page compatibility on a desktop model route. The borrowed,
 * thread-safe lookup returns 0 only for a known unissued byte-one cursor. */
void dc_project_tools_page_cursor(ah_tool_service *,void *,
    int (*lookup)(void *,const char *path,const char *sha256));
/* The owner and its workers share this in-memory registry. Tool runs borrow
 * it from their store and release task grants when their route is closed. */
typedef struct dc_temporary_paths dc_temporary_paths;
dc_temporary_paths *dc_temporary_paths_open(void);
dc_temporary_paths *dc_temporary_paths_retain(dc_temporary_paths *);
void dc_temporary_paths_close(dc_temporary_paths *);
int dc_temporary_paths_revoke(dc_temporary_paths *,const char *chat);
/* Configure before publishing the tool route. Review returns 0 (deny),
 * 1 (task) or 2 (chat until revoke or store close). The callback and context
 * are borrowed until close. A NULL review permits only the default workspace. */
int dc_project_tools_temporary(ah_tool_service *,dc_temporary_paths *,const char *chat,
    const char *data_directory,int (*review)(void *,const char *,const char *),void *user);
#ifdef __APPLE__
/* Borrowed until tools close. Opening creates only the chat's private default
 * workspace using the temporary-path walker. The caller closes a returned fd. */
const char *dc_project_default_path(const ah_tool_service *);
int dc_project_default_open(const ah_tool_service *);
#endif
/* Enable the canonical spelling of the pinned root for read-only paths. */
int dc_project_tools_bound_reads(ah_tool_service *,const char *canonical_root);
/* 收敛默认面设置：1 拒绝旧封装文件/网络/执行工具的准入（DSH legacy 与只读/无工作区
 * 配置不设置）。仅影响 check/call，旧工具记录仍可读、已结算动作不重放。 */
void dc_project_tools_converged_surface(ah_tool_service *,int converged);
/* 只有 0 表示宿主已核验本机组件，旧路由值和未知值均拒绝执行。 */
void dc_project_tools_require_isolated_commands(ah_tool_service *,int route);
#ifdef __APPLE__
/* 仅供理解 AH_TOOL_SEARCH_MISS 的 Agent 宿主在发布服务前启用。借用服务，
 * 不与调用并发，忽略非项目服务。未启用的调用者继续收到原始非零退出状态。 */
void dc_project_tools_search_outcomes(ah_tool_service *);
#endif
/* Configure before publishing. Probe execution borrows the pinned workspace
 * and literal argv; input is NULL for version-only or a validated relative
 * syntax input. The host MUST grant only a private input snapshot, never
 * publish changes, and enforce cancellation/output limits. Owned JSON receipt:
 * exit_code, actual absolute cwd, output. No model-supplied inventory is used.
 * Historical programs must come only from committed successful inventory
 * tool records in this chat. Both callbacks/settings are borrowed until close. */
typedef ah_status (*dc_project_probe_runner)(void *,int,const char *const [],const char *,
    const ah_hooks *,size_t,unsigned,char **);
void dc_project_tools_probes(ah_tool_service *,void *,dc_project_probe_runner,struct json_object *programs);
#ifdef __APPLE__
/* 免审批但需要隔离执行器的 shell/exec 由宿主注入执行回调；保留原始参数
 * （含 workspace_inputs）供工作树选区使用。context 借用期与 tools 相同。 */
typedef ah_status (*dc_project_command_runner)(void *,const char *,struct json_object *,
    const ah_hooks *,size_t,unsigned,char **);
void dc_project_tools_command_runner(ah_tool_service *,void *,dc_project_command_runner);
#endif
/* Select before publishing the schema or invoking check/call. Serialized. */
void dc_project_tools_enable_dsh_mutations(ah_tool_service *);
void dc_project_tools_enable_web_fetch(ah_tool_service *,int admit_http_errors,int report_redirect);
void dc_project_tools_web_search(ah_tool_service *,const dc_web_search_context *);
/* Request-only DSH web presentation. The cap and next projector are
 * borrowed for the synchronous turn. The stored history stays structured. */
typedef struct {
 const dunlin_context_projector_v1 *next;
 size_t cap;
 int fetch,search;
} dc_web_projection;
dunlin_model_status dc_web_project(void *,const dunlin_model_config *,
    const dunlin_protocol_options *,struct json_object *,struct json_object *,
    const dunlin_model_events *,struct json_object **,char *,size_t);
/* Configure before exposing a new tool service to any caller. */
void dc_project_tools_enable_dsh_glob_sampling(ah_tool_service *);
/* Optional serialized host callback for complete search overflow.
 * The response and *text are borrowed unless the callback takes the text by
 * clearing *text. A callback unable to stage must leave the response intact. */
typedef void (*dc_project_search_sink)(void *,const char *name,struct json_object *,
                                     char **text,size_t size,size_t result_budget);
void dc_project_tools_search_sink(ah_tool_service *,void *,dc_project_search_sink);
/* Callback may take ownership by clearing *bytes. On success *result is
 * owned by the caller. Installed before schema publication; serialized. */
typedef ah_status (*dc_project_image_reader)(void *,const char *path,unsigned char **bytes,
                                            size_t size,const dc_project_image_source *,
                                            size_t result_budget,char **result);
void dc_project_tools_images(ah_tool_service *,void *,dc_project_image_reader);
/* Checks both held file and command roots; no reopening/dispatch. */
int dc_project_tools_identity(const ah_tool_service *,const char *device,const char *inode);
#ifdef __APPLE__
/* Native direct mkdir raw receipt capacity, excluding NUL, or zero when the
 * exact service, pinned workspace and current arguments lack that proof.
 * Synchronous, no I/O beyond checking held root identities. It does not grant
 * permission, attest a wrapping service or measure the paired model input. */
size_t dc_project_tools_mkdir_receipt_bound(const ah_tool_service *,const char *device,
    const char *inode,const struct json_object *arguments);
#endif
/* Route an approved process from this project service after its policy check.
 * Executor arguments are borrowed as in ah_posix_approved_process. */
ah_status dc_project_tools_approved_process(const ah_tool_service *,const char *operation_id,
    const char *name,struct json_object *,const ah_hooks *,size_t,unsigned,
    ah_workspace_command_executor,void *,char **result);
void dc_project_tools_close(ah_tool_service *);
void dc_project_tools_skills(ah_tool_service *,const char *data_directory,struct json_object *resolved);
void dc_project_tools_journal(ah_tool_service *,const dc_file_journal_v1 *);
/* 借用查询仅用于未写入的版本冲突。正值表示写入已核验，零表示普通冲突，
 * 负值表示中断批次缺少匹配证据，必须停止自动纠错。 */
void dc_project_tools_saved_writes(ah_tool_service *,void *,
    int (*matches)(void *,const char *path,const char *digest,const char *device,const char *inode));
/* One coordinator-held workspace lease for a group of native local reads.
 * The outer route remains authoritative for check, dispatch and output limits. */
typedef struct {
 const ah_tool_service *project,*route;
 void *held;
} dc_project_read_group;
ah_parallel_tools_v1 dc_project_parallel_reads(dc_project_read_group *);
/* Host-only explicit restore path, not registered as a model tool. Request
 * path/expected_sha256, text or remove=true; journal is mandatory. */
ah_status dc_project_file_restore(const char *root,struct json_object *,const dc_file_journal_v1 *,char **);
/* 1 readable UTF-8 regular <=1 MiB, 0 safely observed absent, -1 unsafe/unreadable. */
int dc_project_file_digest(const char *root,const char *path,char sha256[65]);
/* Remove only a verified owned deterministic staging prefix; missing is clean.
 * Returns 1 clean, 0 pending/unsafe. Never removes the user's target file. */
int dc_project_file_discard_stage(const char *root,const char *path,const char *operation_id,const char *intended);
struct json_object *dc_project_file_query(const char *root,struct json_object *request);
struct json_object *dc_project_file_query_bound(const char *root,const char *device,const char *inode,struct json_object *request);
#endif
