#ifndef DUNLIN_OUR_FREE_MODEL_H
#define DUNLIN_OUR_FREE_MODEL_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DC_OFM_OK, DC_OFM_FILE, DC_OFM_FORMAT, DC_OFM_NO_KEY, DC_OFM_DISABLED,
    DC_OFM_ADDRESS_NEEDED, DC_OFM_ADDRESS_INVALID, DC_OFM_MEMORY
} dc_ofm_result;

/* Native user-selected settings file reader for POSIX hosts. Arguments are
 * borrowed for this synchronous call. Only a private regular file owned by
 * the process user is accepted. On success both outputs are allocated.
 * Release endpoint with dc_free/free and the bearer with dc_ofm_free_key.
 * Failure clears both outputs. The optional address overrides a DSH
 * listener's requested port with its displayed live loopback API URL. */
dc_ofm_result dc_ofm_read_settings(const char *path,const char *address,
    char **endpoint,char **bearer);
void dc_ofm_free_key(char *bearer);
/* The upstream local forwarding token and exact loopback API URL shapes. */
int dc_ofm_is_forward_key(const char *value);
int dc_ofm_is_loopback_url(const char *value);

#ifdef __cplusplus
}
#endif
#endif
