#ifndef DUNLIN_NATIVE_VAULT_MACOS_H
#define DUNLIN_NATIVE_VAULT_MACOS_H
#ifdef __cplusplus
extern "C" {
#endif
/* 每个同步调用独占一个选项对象，服务名和上下文借用至返回。普通读写和删除
 * 只接受 allow_interaction=0 及禁止交互的 LAContext。仅显式导入的源可以为 1。
 * 文件访问串行保护交互开关，等待迁移授权时拒绝并发文件请求。失败返回 0 并
 * 记录系统状态。成功读取的非空值由调用方释放。 */
typedef struct {const char *service;long status;int allow_interaction;const void *authentication_context;} dc_macos_vault;
int dc_macos_vault_load(void *,const char *reference,char **value);
int dc_macos_vault_save(void *,const char *reference,const char *value);
/* Match the current process's signed team and exact access group for a
 * host-supplied suffix. Return a malloc-owned UTF-8 group or NULL. Thread-safe. */
char *dc_macos_vault_copy_access_group(const char *suffix);
/* Return the current process's exact signed application identifier as an
 * owned private access group for the supplied bundle ID, or NULL. Security
 * still validates its provisioning when an item is accessed. */
char *dc_macos_vault_copy_application_group(const char *bundle_identifier);
/* Use the Data Protection Keychain with an explicit, provisioned access
 * group. The host supplies a noninteractive LAContext for silent operations.
 * No operation falls back to the file Keychain. Borrow all inputs during the
 * synchronous call. Use one options object per concurrent call. A successful
 * load gives the caller a malloc-owned string or NULL when the item is absent.
 * Save with a NULL or empty value to delete the exact item. Security status is
 * recorded in the options object. These functions are available on macOS. */
int dc_macos_data_vault_load(dc_macos_vault *,const char *access_group,
                            const char *reference,char **value);
int dc_macos_data_vault_save(dc_macos_vault *,const char *access_group,
                            const char *reference,const char *value);
/* Remove the file item, then the shared item when access_group is non-NULL.
 * Missing items are accepted. A shared deletion failure leaves the file
 * item deleted; retrying is safe. Borrow inputs and serialize with import. */
int dc_macos_vault_delete_migrated(dc_macos_vault *,const char *access_group,
                                  const char *reference);
/* After explicit user consent, copy one legacy item into the specified
 * Data Protection access group. The source allows interaction and the
 * destination supplies a silent context. Source and destination options
 * are distinct, borrowed for this synchronous operation. The caller must
 * serialize migration with rotation and deletion of the same reference.
 * A matching destination makes retry safe. A conflict reports duplicate
 * item. Neither item is overwritten or deleted. Returns 1 only after
 * verifying the matching destination, and records status in destination. */
int dc_macos_data_vault_import(dc_macos_vault *source,dc_macos_vault *destination,
                              const char *access_group,const char *reference);
#ifdef __cplusplus
}
#endif
#endif
