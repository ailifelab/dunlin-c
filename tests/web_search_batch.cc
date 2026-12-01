#include "dunlin/web_search.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <json-c/json.h>
#include <thread>

namespace {
struct fixture {
    std::atomic<unsigned> started{0};
    std::atomic<unsigned> settled{0};
    std::thread::id coordinator = std::this_thread::get_id();
    bool fail = false;
};

int owner_cancelled(void *raw)
{
    auto &f = *static_cast<fixture *>(raw);
    assert(std::this_thread::get_id() == f.coordinator);
    return 0;
}

dunlin_http_result mock_post(void *raw, const dunlin_http_request *request, long *status)
{
    auto &f = *static_cast<fixture *>(raw);
    assert(std::this_thread::get_id() != f.coordinator);
    auto *body = json_tokener_parse(request->json);
    const char *query = json_object_get_string(json_object_object_get(body, "query"));
    const bool first = std::strcmp(query, "first") == 0;
    assert(first || std::strcmp(query, "second") == 0);
    json_object_put(body);
    ++f.started;
    auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (f.started != 2) {
        assert(std::chrono::steady_clock::now() < limit);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (f.fail) {
        if (first) {
            *status = 429;
            ++f.settled;
            return DUNLIN_HTTP_FAILED;
        }
        while (!request->cancelled(request->user)) {
            assert(std::chrono::steady_clock::now() < limit);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ++f.settled;
        return DUNLIN_HTTP_ABORTED;
    }

    const char *response = first
        ? R"({"results":[{"url":"https://example.org/a","highlights":["first"]}
                         ,{"url":"https://example.org/c","highlights":["third"]}]})"
        : R"({"results":[{"url":"https://example.org/b","highlights":["second"]}
                         ,{"url":"https://example.org/c","highlights":["duplicate"]}]})";
    *status = 200;
    assert(request->body(request->user, response, std::strlen(response)));
    ++f.settled;
    return DUNLIN_HTTP_OK;
}
}

int main()
{
    dl_web_queries queries{};
    for (const char *invalid : {
            R"({"queries":[]})", R"({"queries":["a","a","a","a","a"]})",
            R"({"queries":[1]})", R"({"queries":["a\u0000b"]})",
            R"({"queries":["\u3000\t"]})", R"({"queries":["a"],"other":true})"}) {
        auto *args = json_tokener_parse(invalid);
        assert(args && !dl_web_queries_parse(args, &queries) && !queries.count);
        json_object_put(args);
    }
    auto *args = json_tokener_parse(R"({"queries":["first","second","first"]})");
    assert(args && dl_web_queries_parse(args, &queries) && queries.count == 2);
    fixture f;
    dunlin_http_v1 http{mock_post, &f};
    json_object *result = nullptr;
    assert(dl_web_search_exa_batch(&http, &queries, "test-fixture-token", 2200,
        owner_cancelled, &f, &result) == DL_EXA_OK);
    assert(f.started == 2 && f.settled == 2);
    auto *sources = json_object_object_get(result, "sources");
    assert(json_object_array_length(sources) == 3);
    for (size_t i = 0; i < 3; i++) {
        auto *source = json_object_array_get_idx(sources, i);
        const char *snippet = json_object_get_string(json_object_object_get(source, "snippet"));
        assert(std::strcmp(snippet, i == 0 ? "first" : i == 1 ? "second" : "third") == 0);
    }
    json_object_put(result);
    f.started = f.settled = 0;
    f.fail = true;
    assert(dl_web_search_exa_batch(&http, &queries, "test-fixture-token", 2200,
        owner_cancelled, &f, &result) == DL_EXA_FAILED);
    assert(!result && f.started == 2 && f.settled == 2);
    json_object_put(args);
    std::puts("PASS independent POSIX search batch: concurrent requests, deterministic merge, cancellation and settlement");
}
