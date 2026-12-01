#include "dunlin/worker_resources.h"

#include <array>
#include <cassert>
#include <cstring>
#include <iostream>
#include <vector>

struct services {
    uint64_t time = 100;
    unsigned char next = 0;
    bool clock_ready = true;
    bool entropy_ready = true;
};

extern "C" int fixture_clock(void *user, uint64_t *time) {
    auto &host = *static_cast<services *>(user);
    *time = host.time;
    return host.clock_ready;
}

extern "C" int fixture_entropy(void *user, void *data, size_t size) {
    auto &host = *static_cast<services *>(user);
    std::memset(data, ++host.next, size);
    return host.entropy_ready;
}

int main() {
    services host;
    const char *owner = "host.fixture";
    auto *resources = dc_worker_resources_create(owner, 7, fixture_clock, fixture_entropy, &host);
    assert(resources);
    std::vector<unsigned char> bytes(DC_WORKER_RESOURCE_BYTES_MAX, 51);
    bytes[1] = 0;
    bytes[2] = 255;
    std::array<char, DC_WORKER_RESOURCE_HANDLE_CAP> handle{}, empty{};
    assert(dc_worker_resources_grant(resources, bytes.data(), bytes.size(), 100, handle.data()) ==
           DC_WORKER_RESOURCE_OK);
    assert(dc_worker_resources_grant(resources, bytes.data(), 1, 100, empty.data()) ==
           DC_WORKER_RESOURCE_LIMIT);
    assert(empty.front() == 0);
    assert(dc_worker_resources_grant(resources, nullptr, 0, 80, empty.data()) ==
           DC_WORKER_RESOURCE_OK);

    bytes[1] = 64;
    dc_worker_resource_chunk chunk;
    auto read = [&](const char *package, uint64_t epoch, size_t offset, size_t length) {
        return dc_worker_resources_read(resources, package, epoch, handle.data(), offset, length, &chunk);
    };
    assert(read(owner, 7, 1, 2) == DC_WORKER_RESOURCE_OK);
    assert(chunk.size == 2 && chunk.total == bytes.size());
    const unsigned char original[] = {0, 255};
    assert(std::memcmp(chunk.bytes, original, sizeof original) == 0);
    assert(read("other", 7, 1, 2) == DC_WORKER_RESOURCE_UNAVAILABLE);
    assert(!chunk.bytes && !chunk.size && !chunk.total);
    assert(read(owner, 8, 1, 2) == DC_WORKER_RESOURCE_UNAVAILABLE);
    assert(read(owner, 7, 0, DC_WORKER_RESOURCE_CHUNK_MAX + 1) == DC_WORKER_RESOURCE_RANGE);
    assert(read(owner, 7, SIZE_MAX, 1) == DC_WORKER_RESOURCE_RANGE);
    assert(read(owner, 7, bytes.size() - 1, 5) == DC_WORKER_RESOURCE_OK);
    assert(chunk.size == 1 && *static_cast<const unsigned char *>(chunk.bytes) == 51);
    assert(read(owner, 7, bytes.size(), 5) == DC_WORKER_RESOURCE_OK);
    assert(chunk.size == 0 && !chunk.bytes && chunk.total == bytes.size());

    host.time = 101;
    assert(read(owner, 7, 0, 1) == DC_WORKER_RESOURCE_OK);
    host.time = 100;
    assert(read(owner, 7, 0, 1) == DC_WORKER_RESOURCE_CLOCK);
    host.time = 180;
    assert(dc_worker_resources_read(resources, owner, 7, empty.data(), 0, 1, &chunk) ==
           DC_WORKER_RESOURCE_UNAVAILABLE);
    assert(dc_worker_resources_release(resources, owner, 7, handle.data()) == DC_WORKER_RESOURCE_OK);
    assert(dc_worker_resources_release(resources, owner, 7, handle.data()) == DC_WORKER_RESOURCE_UNAVAILABLE);
    host.next = 0;
    assert(dc_worker_resources_grant(resources, nullptr, 0, 20, empty.data()) ==
           DC_WORKER_RESOURCE_ENTROPY);
    host.next = 2;
    host.entropy_ready = false;
    assert(dc_worker_resources_grant(resources, nullptr, 0, 20, empty.data()) ==
           DC_WORKER_RESOURCE_ENTROPY);
    host.entropy_ready = true;
    for (size_t i = 2; i < DC_WORKER_RESOURCE_GRANTS_MAX; i++)
        assert(dc_worker_resources_grant(resources, nullptr, 0, 20, empty.data()) ==
               DC_WORKER_RESOURCE_OK);
    assert(dc_worker_resources_grant(resources, nullptr, 0, 20, empty.data()) ==
           DC_WORKER_RESOURCE_LIMIT);
    host.time = 200;
    assert(read(owner, 7, 0, 1) == DC_WORKER_RESOURCE_UNAVAILABLE);
    dc_worker_resources_destroy(resources);

    assert(!dc_worker_resources_create(owner, 0, fixture_clock, fixture_entropy, &host));
    resources = dc_worker_resources_create(owner, 8, fixture_clock, fixture_entropy, &host);
    assert(resources);
    host.time = UINT64_MAX - 2;
    assert(dc_worker_resources_grant(resources, nullptr, 0, 3, empty.data()) == DC_WORKER_RESOURCE_CLOCK);
    host.clock_ready = false;
    assert(dc_worker_resources_grant(resources, nullptr, 0, 1, empty.data()) == DC_WORKER_RESOURCE_CLOCK);
    dc_worker_resources_destroy(resources);
    std::cout << "PASS independent C++17 host: owned bytes, owner/epoch, expiry, clock, entropy and bounded grants\n";
}
