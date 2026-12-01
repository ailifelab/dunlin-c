#ifndef DUNLIN_NATIVE_VAULT_OPTIONAL_H
#define DUNLIN_NATIVE_VAULT_OPTIONAL_H

#include <gio/gio.h>
#include "dunlin/native_vault_linux.h"

/* Success with NULL means the reference is absent. A locked entry, duplicate,
 * cancelled request or unavailable service fails without requesting unlock.
 * The caller owns a non-NULL returned value and releases it with free(). */
int dc_linux_vault_load_optional_unlocked(dc_linux_vault *vault, const char *reference,
                                          char **value, GCancellable *cancel);

#endif
