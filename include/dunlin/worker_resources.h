#ifndef DUNLIN_WORKER_RESOURCES_H
#define DUNLIN_WORKER_RESOURCES_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DC_WORKER_RESOURCE_HANDLE_CAP 33
#define DC_WORKER_RESOURCE_OWNER_MAX 128
#define DC_WORKER_RESOURCE_GRANTS_MAX 8
#define DC_WORKER_RESOURCE_BYTES_MAX (8u * 1024u * 1024u)
#define DC_WORKER_RESOURCE_CHUNK_MAX (96u * 1024u)
#define DC_WORKER_RESOURCE_TTL_MAX_MS 120000u

typedef struct dc_worker_resources dc_worker_resources;
typedef int (*dc_worker_resource_clock)(void *user, uint64_t *monotonic_ms);
typedef int (*dc_worker_resource_random)(void *user, void *output, size_t size);

typedef enum {
    DC_WORKER_RESOURCE_OK,
    DC_WORKER_RESOURCE_UNAVAILABLE,
    DC_WORKER_RESOURCE_INVALID,
    DC_WORKER_RESOURCE_RANGE,
    DC_WORKER_RESOURCE_LIMIT,
    DC_WORKER_RESOURCE_MEMORY,
    DC_WORKER_RESOURCE_CLOCK,
    DC_WORKER_RESOURCE_ENTROPY
} dc_worker_resource_status;

typedef struct {
    const void *bytes;
    size_t size;
    size_t total;
} dc_worker_resource_chunk;

typedef struct {
    const void *bytes;
    size_t size;
    uint64_t ttl_ms;
} dc_worker_resource_input;

/* Independent C11, with no platform or product dependencies. The host authenticates
 * owner and epoch, allocates one table per bounded exchange, and serializes its use.
 * Both callbacks return nonzero on success and cannot reenter the table. The random
 * callback fills the entire buffer using cryptographically secure randomness.
 * owner is copied. user remains borrowed until destroy. A failed create returns NULL.
 */
dc_worker_resources *dc_worker_resources_create(const char *owner, uint64_t epoch,
    dc_worker_resource_clock clock, dc_worker_resource_random random, void *user);
void dc_worker_resources_destroy(dc_worker_resources *);

/* Only the host creates grants. Copies the snapshot and writes a printable handle.
 * An empty snapshot is valid. Each table issues at most GRANTS_MAX grants in its
 * lifetime, including revoked grants. Failed grants keep the output empty.
 */
dc_worker_resource_status dc_worker_resources_grant(dc_worker_resources *,
    const void *bytes, size_t size, uint64_t ttl_ms,
    char handle[DC_WORKER_RESOURCE_HANDLE_CAP]);

/* Length must be positive and bounded. Reading at exactly the end succeeds with
 * an empty chunk. Bytes are borrowed until the next table operation or destroy.
 * Failure clears the chunk. Unavailable covers unknown, expired, released,
 * wrong-owner and wrong-epoch handles. A second release returns unavailable.
 */
dc_worker_resource_status dc_worker_resources_read(dc_worker_resources *,
    const char *owner, uint64_t epoch, const char *handle,
    size_t offset, size_t length, dc_worker_resource_chunk *);
dc_worker_resource_status dc_worker_resources_release(dc_worker_resources *,
    const char *owner, uint64_t epoch, const char *handle);

#ifdef __cplusplus
}
#endif
#endif
