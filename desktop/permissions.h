#ifndef DUNLIN_DESKTOP_PERMISSIONS_H
#define DUNLIN_DESKTOP_PERMISSIONS_H
#include "internal.h"
#include "dunlin/compact/runtime.h"
int dc_permissions_schema(dc_store *);
int dc_permissions_shell_enabled(dc_store *,const char *chat);
int dc_permissions_mode(dc_store *,const char *chat,dunlin_permission_mode *);
/* 从当前身份目录只读缺省值，返回静态字符串。聊天覆盖由写者连接在执行前核对。 */
const char *dc_permissions_default(const char *directory);
#ifdef __APPLE__
/* 在调用者独占的 JSON 对象上补齐旧版外观字段，失败须丢弃该对象。 */
int dc_macos_complete_preferences(struct json_object *root);
#endif
int dc_permissions_resolve(dc_store *,const char *chat,const char *fallback,dunlin_permission_mode *);
/* 同步借用写者和聊天 ID，保留调用者的事务。成功返回空指针，失败返回静态错误名。 */
const char *dc_permissions_save_mode(dc_store *,const char *chat,dunlin_permission_mode);
#ifdef __linux__
/* 新聊天事务内同步复制当前身份的 GTK 菜单选择。调用者独占写连接，失败须回滚。 */
int dc_permissions_copy_local_default(dc_store *,const char *chat);
#endif
struct json_object *dc_permissions_request(dc_store *,struct json_object *);
#endif
