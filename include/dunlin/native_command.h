#ifndef DUNLIN_NATIVE_COMMAND_H
#define DUNLIN_NATIVE_COMMAND_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Stateless native-command protocol adapter, separate from MCP tool exposure.
 * No store, process, network, UI or credential access. The host is responsible
 * for same-user transport, authoritative execution, redaction and approvals.
 * call() borrows operation/arguments and returns malloc-owned public JSON. */
typedef struct {void *user;char *(*call)(void *,const char *operation,const char *arguments);} dc_command_host_v1;
char *dc_command_handle(const dc_command_host_v1 *,const char *request,size_t length);
int dc_command_request(const char *request,size_t length);
#ifdef __cplusplus
}
#endif
#endif
