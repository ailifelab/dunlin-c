#ifndef DUNLIN_NATIVE_VAULT_LINUX_H
#define DUNLIN_NATIVE_VAULT_LINUX_H
#ifdef __cplusplus
extern "C" {
#endif
/* Optional Secret Service host adapter; service namespace and identity root
 * are injected. Generic credential components do not link libsecret/GLib. */
typedef struct {const char *service,*directory;long status;} dc_linux_vault;
int dc_linux_vault_load(void *,const char *,char **);
/* Search unlocked items only, with no unlock request or prompt. */
int dc_linux_vault_load_unlocked(void *,const char *,char **);
/* Update only an existing, unambiguous, unlocked item. Never creates or
 * clears items. Used for account refresh within a non-interactive owner. */
int dc_linux_vault_save_unlocked(void *,const char *,const char *);
int dc_linux_vault_save(void *,const char *,const char *);
#ifdef __cplusplus
}
#endif
#endif
