#ifndef DUNLIN_WORKSPACE_GUEST_COMMAND_H
#define DUNLIN_WORKSPACE_GUEST_COMMAND_H

#ifdef __cplusplus
extern "C" {
#endif

enum { workspace_guest_job_id_size = 16, workspace_guest_arg_limit = 256,
       workspace_guest_arg_bytes = 65536 };

typedef struct {
    unsigned char job[workspace_guest_job_id_size];
    int merge_output;
    char *argv[workspace_guest_arg_limit + 1];
    char *storage;
} workspace_guest_request;

typedef struct {
    int signalled;
    unsigned code;
} workspace_guest_result;

/* Use new regular files owned by the trusted host or guest supervisor.
 * All descriptor parameters are borrowed. Reads don't change their offset.
 * request_read initializes an empty output on failure. After success call
 * request_free once; argv entries borrow storage from the request. */
int workspace_guest_request_write(int fd, const unsigned char job[workspace_guest_job_id_size],
                                  const char *const argv[]);
/* Merged requests use a distinct wire version so old guests fail closed. */
int workspace_guest_request_write_merged(int fd, const unsigned char job[workspace_guest_job_id_size],
                                         const char *const argv[]);
int workspace_guest_request_read(int fd, workspace_guest_request *request);
void workspace_guest_request_free(workspace_guest_request *request);
int workspace_guest_result_write(int fd, const unsigned char job[workspace_guest_job_id_size],
                                 workspace_guest_result result);
/* Only use the trusted supervisor's result channel after verified shutdown.
 * A matching job ID correlates output. It does not authorize publishing it. */
int workspace_guest_result_read(int fd, const unsigned char job[workspace_guest_job_id_size],
                                workspace_guest_result *result);

#ifdef __cplusplus
}
#endif
#endif
