#include "dunlin/worker_resources.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    char handle[DC_WORKER_RESOURCE_HANDLE_CAP];
    unsigned char *bytes;
    size_t size;
    uint64_t expiry;
    int active;
} resource_grant;

struct dc_worker_resources {
    char owner[DC_WORKER_RESOURCE_OWNER_MAX + 1];
    uint64_t epoch;
    uint64_t last_time;
    dc_worker_resource_clock clock;
    dc_worker_resource_random random;
    void *user;
    size_t count;
    size_t total;
    resource_grant grants[DC_WORKER_RESOURCE_GRANTS_MAX];
};

dc_worker_resources *dc_worker_resources_create(const char *owner, uint64_t epoch,
    dc_worker_resource_clock clock, dc_worker_resource_random random, void *user)
{
    if (!owner || !*owner || strlen(owner) > DC_WORKER_RESOURCE_OWNER_MAX ||
        !epoch || !clock || !random) return NULL;
    dc_worker_resources *resources = calloc(1, sizeof *resources);
    if (!resources) return NULL;
    strcpy(resources->owner, owner);
    resources->epoch = epoch;
    resources->clock = clock;
    resources->random = random;
    resources->user = user;
    return resources;
}

static void remove_grant(dc_worker_resources *resources, resource_grant *grant)
{
    free(grant->bytes);
    grant->bytes = NULL;
    resources->total -= grant->size;
    grant->size = 0;
    grant->active = 0;
}

void dc_worker_resources_destroy(dc_worker_resources *resources)
{
    if (!resources) return;
    for (size_t i = 0; i < resources->count; i++) free(resources->grants[i].bytes);
    free(resources);
}

static int prune(dc_worker_resources *resources, uint64_t *time)
{
    if (!resources->clock(resources->user, time) || *time < resources->last_time)
        return 0;
    resources->last_time = *time;
    for (size_t i = 0; i < resources->count; i++) {
        resource_grant *grant = &resources->grants[i];
        if (grant->active && *time >= grant->expiry) remove_grant(resources, grant);
    }
    return 1;
}

static void encode_handle(const unsigned char *entropy, char *handle)
{
    const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < (DC_WORKER_RESOURCE_HANDLE_CAP - 1) / 2; i++) {
        handle[i * 2] = digits[entropy[i] >> 4];
        handle[i * 2 + 1] = digits[entropy[i] & 15];
    }
    handle[DC_WORKER_RESOURCE_HANDLE_CAP - 1] = '\0';
}

static resource_grant *find(dc_worker_resources *resources, const char *handle)
{
    for (size_t i = 0; i < resources->count; i++)
        if (!strcmp(resources->grants[i].handle, handle)) return &resources->grants[i];
    return NULL;
}

dc_worker_resource_status dc_worker_resources_grant(dc_worker_resources *resources,
    const void *bytes, size_t size, uint64_t ttl_ms, char handle[DC_WORKER_RESOURCE_HANDLE_CAP])
{
    if (handle) handle[0] = '\0';
    if (!resources || !handle || (size && !bytes) || !ttl_ms ||
        ttl_ms > DC_WORKER_RESOURCE_TTL_MAX_MS) return DC_WORKER_RESOURCE_INVALID;
    uint64_t time;
    if (!prune(resources, &time) || ttl_ms > UINT64_MAX - time)
        return DC_WORKER_RESOURCE_CLOCK;
    if (resources->count == DC_WORKER_RESOURCE_GRANTS_MAX ||
        size > DC_WORKER_RESOURCE_BYTES_MAX - resources->total)
        return DC_WORKER_RESOURCE_LIMIT;

    unsigned char entropy[(DC_WORKER_RESOURCE_HANDLE_CAP - 1) / 2];
    char token[DC_WORKER_RESOURCE_HANDLE_CAP];
    if (!resources->random(resources->user, entropy, sizeof entropy))
        return DC_WORKER_RESOURCE_ENTROPY;
    encode_handle(entropy, token);
    if (find(resources, token)) return DC_WORKER_RESOURCE_ENTROPY;
    unsigned char *copy = size ? malloc(size) : NULL;
    if (size && !copy) return DC_WORKER_RESOURCE_MEMORY;
    if (size) memcpy(copy, bytes, size);

    resource_grant *grant = &resources->grants[resources->count++];
    memcpy(grant->handle, token, sizeof token);
    grant->bytes = copy;
    grant->size = size;
    grant->expiry = time + ttl_ms;
    grant->active = 1;
    resources->total += size;
    memcpy(handle, token, sizeof token);
    return DC_WORKER_RESOURCE_OK;
}

static dc_worker_resource_status lookup(dc_worker_resources *resources,
    const char *owner, uint64_t epoch, const char *handle, resource_grant **result)
{
    if (!resources || !owner || !handle || epoch != resources->epoch ||
        strcmp(owner, resources->owner) || strlen(handle) != DC_WORKER_RESOURCE_HANDLE_CAP - 1)
        return DC_WORKER_RESOURCE_UNAVAILABLE;
    uint64_t time;
    if (!prune(resources, &time)) return DC_WORKER_RESOURCE_CLOCK;
    resource_grant *grant = find(resources, handle);
    if (!grant || !grant->active) return DC_WORKER_RESOURCE_UNAVAILABLE;
    *result = grant;
    return DC_WORKER_RESOURCE_OK;
}

dc_worker_resource_status dc_worker_resources_read(dc_worker_resources *resources,
    const char *owner, uint64_t epoch, const char *handle,
    size_t offset, size_t length, dc_worker_resource_chunk *chunk)
{
    if (!chunk) return DC_WORKER_RESOURCE_INVALID;
    *chunk = (dc_worker_resource_chunk){0};
    if (!length || length > DC_WORKER_RESOURCE_CHUNK_MAX) return DC_WORKER_RESOURCE_RANGE;
    resource_grant *grant;
    dc_worker_resource_status status = lookup(resources, owner, epoch, handle, &grant);
    if (status != DC_WORKER_RESOURCE_OK) return status;
    if (offset > grant->size) return DC_WORKER_RESOURCE_RANGE;
    size_t remaining = grant->size - offset;
    chunk->size = length < remaining ? length : remaining;
    chunk->total = grant->size;
    if (chunk->size) chunk->bytes = grant->bytes + offset;
    return DC_WORKER_RESOURCE_OK;
}

dc_worker_resource_status dc_worker_resources_release(dc_worker_resources *resources,
    const char *owner, uint64_t epoch, const char *handle)
{
    resource_grant *grant;
    dc_worker_resource_status status = lookup(resources, owner, epoch, handle, &grant);
    if (status == DC_WORKER_RESOURCE_OK) remove_grant(resources, grant);
    return status;
}
