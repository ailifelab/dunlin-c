#ifndef DUNLIN_PROVIDER_CATALOG_H
#define DUNLIN_PROVIDER_CATALOG_H
#ifdef __cplusplus
extern "C" {
#endif
struct json_object;
enum {DC_CATALOG_MATCH,DC_CATALOG_INVALID,DC_CATALOG_PROVIDER_MISSING,DC_CATALOG_MODEL_MISSING,DC_CATALOG_AMBIGUOUS};
/* Stateless JSON-C component. Borrows arrays and strings; returns a borrowed
 * model row valid until the caller releases its input snapshot. Never mutates
 * input or reads a filesystem, environment, database, network or native vault.
 * Provider: exact id or routeID. Model: exact id, API model ID or unique name. */
int dc_provider_catalog_find(struct json_object *providers,struct json_object *models,const char *provider,const char *model,struct json_object **match);
#ifdef __cplusplus
}
#endif
#endif
