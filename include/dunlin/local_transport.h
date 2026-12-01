#ifndef DUNLIN_LOCAL_TRANSPORT_H
#define DUNLIN_LOCAL_TRANSPORT_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {DC_LOCAL_OK,DC_LOCAL_INVALID,DC_LOCAL_UNAVAILABLE,DC_LOCAL_PEER,DC_LOCAL_TIMEOUT,DC_LOCAL_LIMIT,DC_LOCAL_PROTOCOL};
/* POSIX host adapter: private owned descriptor -> same-uid Unix socket.
 * No application paths, credentials or protocol dispatch. Caller closes fd.
 * The connected fd is blocking; request() temporarily uses nonblocking IO.
 * A failed exchange must not be automatically replayed or reuse the fd. */
int dc_local_peer_is_current_user(int fd);
int dc_local_connect(const char *descriptor,const char *protocol,unsigned timeout_ms,int *error);
char *dc_local_request(int fd,const char *request,size_t length,unsigned timeout_ms,int *error);
#ifdef __cplusplus
}
#endif
#endif
