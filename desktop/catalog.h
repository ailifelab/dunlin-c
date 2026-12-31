#ifndef DUNLIN_CATALOG_INTERNAL_H
#define DUNLIN_CATALOG_INTERNAL_H
#include "internal.h"
int dc_catalog_schema(dc_store *);
struct json_object *dc_catalog_request(dc_store *,struct json_object *,const dc_hooks *);
/* 只供已核对身份的独立读连接同步调用。借用连接和请求，返回自有 JSON 回执。
 * 只列本地缓存，不建配置、不刷新来源、不加载宿主。 */
struct json_object *dc_catalog_read(dc_store *,struct json_object *);
/* Resolve exact dependency pins from a published Skill receipt. Caller owns
 * the returned JSON array. NULL means missing/invalid receipt or read error.
 * Use the current Desktop owner or its existing scope connection. */
struct json_object *dc_catalog_skill_dependencies(dc_store *,const char *source,const char *package,const char *version);
/* Installed, same-source exact package closure for a verified archive or an
 * optional extension binding. The error string is static. No activation. */
const char *dc_catalog_dependencies_error(dc_store *,const char *source,struct json_object *manifest);
/* Reclaim an owner-managed archive path after its receipt is removed. */
int dc_catalog_collect_archive(dc_store *,const char *path);
/* Locally verified host assets are unaffected. Catalog-backed paths require
 * current source trust and no durable withdrawal for their exact release. */
int dc_catalog_compatibility_assets_available(dc_store *,const char *path);
#endif
