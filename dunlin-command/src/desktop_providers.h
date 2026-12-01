#ifndef DUNLIN_COMMAND_DESKTOP_PROVIDERS_H
#define DUNLIN_COMMAND_DESKTOP_PROVIDERS_H
struct json_object;
struct json_object *cli_desktop_providers(const char *root);
struct json_object *cli_desktop_command(const char *root,const char *operation,
                                      struct json_object *arguments);
int cli_desktop_review(const char *root,const char *task);
/* Owned selected identity snapshot. */
struct json_object *cli_desktop_identity(const char *root);
int cli_desktop_owner(const char *root,const char *compat_assets,int local_knowledge);
#endif
