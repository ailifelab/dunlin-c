#ifndef DUNLIN_GTK_APPROVAL_H
#define DUNLIN_GTK_APPROVAL_H
#include "client.h"
/* GTK host adapter, not a portable C component. Call from a worker; the GTK main
 * context must remain running until it returns. Borrows c/tool/args/user until
 * return. cancelled, if present, must be thread-safe. Never auto-accepts. */
int copilot_tool_approval(LinuxClient *,const char *,const char *,int (*cancelled)(void *),void *user);
#endif
