#ifndef DUNLIN_NATIVE_TASK_SERVICE_H
#define DUNLIN_NATIVE_TASK_SERVICE_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Optional desktop service, not a model runner. Only the native host which
 * already owns this identity may start it and consume work. This API never
 * opens a desktop store, resolves a credential, approves a tool or runs a model.
 * Peer access is same-uid Unix IPC. The stdio bridge holds no credentials. */
typedef struct dc_native_service dc_native_service;
dc_native_service *dc_native_service_open(const char *private_identity_directory);
/* Dedicated command API is separate from MCP exposure. Host dispatch stays
 * authoritative; enabling command must not implicitly enable MCP tools. */
dc_native_service *dc_native_service_open_modes(const char *,int enable_mcp,int enable_command);
typedef struct {const char *journal_name,*runtime_namespace;int enable_mcp,enable_command;} dc_native_service_options_v1;
/* Host-provided names/data root; journal path is one private child directory.
 * Names are borrowed only during open. No global product data path is used. */
dc_native_service *dc_native_service_open_with_options(const char *,const dc_native_service_options_v1 *);
void dc_native_service_close(dc_native_service *);
/* 仅 Command 可使用的宿主收件箱。须在发布目录前注册一次，owner 与回调借至
 * close 返回。服务串行线程调用，传入借用的根目录描述符及只在本次调用有效的 JSON。
 * 回调须使用独立连接，不得重入服务、执行模型或代替审批。结果由服务 free。
 * 注册线程安全。重复注册、缺失参数或未开启 Command 时返回 0。 */
struct dc_store;
typedef char *(*dc_native_inbox_fn)(struct dc_store *owner,int root_fd,const char *request);
int dc_native_service_set_inbox(dc_native_service *,struct dc_store *owner,dc_native_inbox_fn);
/* 前台宿主退出前停止接纳新任务和续跑。已有任务仍可取走、复审、查询和取消。
 * 线程安全，借用服务至返回。空指针无操作，可重复调用，只能重开服务才能恢复接单。 */
void dc_native_service_drain(dc_native_service *);
/* Borrowed immutable path, valid until close. File contains no credentials. */
const char *dc_native_service_descriptor(dc_native_service *);
/* Native main queue only: take an accepted start/continue exactly once after
 * its dispatch checkpoint is durable. Returned JSON uses free()/dc_free(). */
char *dc_native_service_take(dc_native_service *);
/* 线程安全。宿主借出以零结尾的公开 JSON 至调用返回，最多 4 MiB。
 * 必需 models、projects 数组分别最多 1000、4096 行，providers 可选，最多 256 行。
 * 只保留 id、name、项目 available 及 Command 的 routeID、providerID、model。
 * 返回 1 表示已接收，ready 为零或存储故障时不接纳新任务。返回 0 会撤销旧目录，
 * 已取任务仍可取消、收尾。目录大小不会扩大 IPC 帧，Command 可分节分页读取。 */
int dc_native_service_catalog(dc_native_service *,const char *public_catalog,int ready);
int dc_native_service_bind(dc_native_service *,const char *task,const char *chat,
                      const char *model,const char *project);
/* For taken work, waiting_credential denotes pre-inference authorization.
 * Persist running before model execution and stop if it fails. The execution
 * checkpoint survives retries and does not change the no-replay fence. */
int dc_native_service_progress(dc_native_service *,const char *task,const char *phase);
int dc_native_service_cancelled(dc_native_service *,const char *task);
/* Terminal-only review for an opted-in Command task. Exact arguments are
 * copied and visible only to the claiming connection. Host polls while
 * alive: -1 waiting, 0 deny/expired/disconnected, 1 accepted once. A nonzero
 * cancelled parameter revokes the pending review. The host still commits
 * its own per-effect grant before executing. Timeout is 1..120000 ms. */
int dc_native_service_review_begin(dc_native_service *,const char *task,const char *tool,
                                   const char *exact_arguments,unsigned timeout_ms);
int dc_native_service_review_poll(dc_native_service *,const char *task,int cancelled);
/* state: completed, waiting_budget, failed, cancelled, unknown.
 * Only sanitized public text may be supplied. Native host must redact its
 * borrowed credential before this boundary. Raw provider failure text stays
 * native. Completion describes the turn, not proof of effects or goal success. */
int dc_native_service_finish(dc_native_service *,const char *task,const char *state,
                        const char *text,size_t length,int redacted);
/* 线程安全，借用参数至返回。与 finish 的返回值和文本脱敏约束相同。仅 Command 的
 * failed 任务接受同一回合返回的 turnDiagnostic 字符串，缺失或无效只省略诊断。
 * 查询结果不包含原始轨迹，事件标志不能证明授权、实际副作用或允许重试。 */
int dc_native_service_finish_with_diagnostic(dc_native_service *,const char *task,const char *state,
                        const char *text,size_t length,int redacted,const char *diagnostic);
#ifdef __cplusplus
}
#endif
#endif
