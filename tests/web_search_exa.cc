#include "dunlin/web_search_exa.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <json-c/json.h>
#include <string>

namespace {
constexpr char token[] = "exa-test-bearer-unchanged-in-transport";
constexpr char query[] = "C11 \"curl\" — 中文";
constexpr char valid[] = R"json({
    "answer":"The response's unrelated generated answer must not be projected",
    "results":[
        {"url":"https://example.org/first","title":"First","publishedDate":"2026-11-21","highlights":[" \u00a0 ","First snippet","Ignored"]},
        {"url":"https://example.org/no-highlight","highlights":["\t","\u2002"]},
        {"url":"javascript:alert(1)","highlights":["Unsafe URL"]},
        {"url":"https://user:pass@example.org/","highlights":["User info"]},
        {"url":"https://example.org/echo","highlights":["exa-test-bearer-unchanged-in-transport"]},
        {"url":"https://example.org/second?x=2","title":"exa-test-bearer-unchanged-in-transport","highlights":["Second snippet"]},
        {"url":"https://example.org/third","highlights":["Third snippet"]}
    ]
})json";

struct fixture {
    std::string body = valid;
    long http_status = 200;
    dunlin_http_result result = DUNLIN_HTTP_OK;
    bool stop = false;
    bool stop_in_transfer = false;
    unsigned posts = 0;
    unsigned requested = 2;
};

int cancelled(void *raw)
{
    return static_cast<fixture *>(raw)->stop;
}

dunlin_http_result post(void *raw, const dunlin_http_request *request, long *status)
{
    auto &f = *static_cast<fixture *>(raw);
    f.posts++;
    assert(std::strcmp(request->url, "https://api.exa.ai/search") == 0);
    assert(std::strcmp(request->bearer, token) == 0);
    assert(request->timeout_ms == 1500 && !request->stream);
    assert(!std::strstr(request->json, token));
    auto *body = json_tokener_parse(request->json);
    assert(body);
    assert(std::strcmp(json_object_get_string(json_object_object_get(body, "query")), query) == 0);
    assert(std::strcmp(json_object_get_string(json_object_object_get(body, "type")), "auto") == 0);
    assert(json_object_get_int(json_object_object_get(body, "numResults")) == static_cast<int>(f.requested));
    auto *contents = json_object_object_get(body, "contents");
    auto *highlights = json_object_object_get(contents, "highlights");
    assert(json_object_is_type(highlights, json_type_boolean));
    assert(json_object_get_boolean(highlights));
    json_object_put(body);
    *status = f.http_status;
    if (f.stop_in_transfer) {
        f.stop = true;
        assert(request->cancelled(request->user));
        return DUNLIN_HTTP_ABORTED;
    }
    if (f.result != DUNLIN_HTTP_OK)
        return f.result;
    const auto half = f.body.size() / 2;
    return request->body(request->user, f.body.data(), half) &&
           request->body(request->user, f.body.data() + half, f.body.size() - half)
        ? DUNLIN_HTTP_OK : DUNLIN_HTTP_FAILED;
}

void expect_string(json_object *obj, const char *key, const char *expected)
{
    const char *text = json_object_get_string(json_object_object_get(obj, key));
    assert(text && std::strcmp(text, expected) == 0);
}
}

int main()
{
    fixture f;
    dunlin_http_v1 transport{post, &f};
    dl_exa_request request{token, query, 2, 1500, cancelled, &f};
    json_object *result = nullptr;
    long http = -1;
    auto run = [&](dl_exa_status status) {
        assert(dl_exa_search(&transport, &request, &http, &result) == status);
        assert((result != nullptr) == (status == DL_EXA_OK));
    };

    run(DL_EXA_OK);
    assert(http == 200 && f.posts == 1);
    auto *sources = json_object_object_get(result, "sources");
    assert(json_object_array_length(sources) == 2);
    auto *first = json_object_array_get_idx(sources, 0);
    auto *second = json_object_array_get_idx(sources, 1);
    expect_string(first, "url", "https://example.org/first");
    expect_string(first, "title", "First");
    expect_string(first, "snippet", "First snippet");
    expect_string(first, "publishedAt", "2026-11-21");
    expect_string(second, "url", "https://example.org/second?x=2");
    expect_string(second, "snippet", "Second snippet");
    assert(!json_object_object_get(second, "title"));
    assert(json_object_get_boolean(json_object_object_get(result, "truncated")));
    assert(!std::strstr(json_object_to_json_string(result), token));
    assert(!json_object_object_get(result, "content"));
    json_object_put(result);

    f.body = R"({"results":[]})";
    run(DL_EXA_OK);
    assert(!json_object_get_boolean(json_object_object_get(result, "truncated")));
    assert(json_object_array_length(json_object_object_get(result, "sources")) == 0);
    json_object_put(result);

    for (const char *payload : {"[]", "{", R"({"results":{}})", R"({"results":[],"results":[]})",
                                R"({"results":[]} x)", R"({"results":[],"no":"\u0000"})"}) {
        f.body = payload;
        run(DL_EXA_FAILED);
    }
    f.body.assign(DL_EXA_RESPONSE_LIMIT + 1, ' ');
    run(DL_EXA_BUDGET);
    f.body = valid;
    f.http_status = 302;
    run(DL_EXA_FAILED);
    assert(http == 302);
    f.http_status = 429;
    run(DL_EXA_FAILED);
    assert(http == 429);
    f.http_status = 0;
    f.result = DUNLIN_HTTP_EXPIRED;
    run(DL_EXA_TIMEOUT);
    assert(http == 0);
    f.result = DUNLIN_HTTP_OK;
    f.stop_in_transfer = true;
    run(DL_EXA_CANCELLED);
    const unsigned posts = f.posts;
    run(DL_EXA_CANCELLED);
    assert(f.posts == posts && http == 0);
    f.stop = false;
    for (const char *bad : {"", " \n \t", "\xc2\xa0\xe2\x80\x82", "\xc0\xaf", token}) {
        request.query = bad;
        run(DL_EXA_INVALID);
    }
    std::string too_long(DL_EXA_QUERY_LIMIT + 1, 'x');
    request.query = too_long.c_str();
    run(DL_EXA_INVALID);
    request.query = query;
    request.bearer = "key\r\nInjected: yes";
    run(DL_EXA_INVALID);
    request.bearer = nullptr;
    run(DL_EXA_INVALID);
    request.bearer = token;
    request.max_results = DL_EXA_RESULT_LIMIT + 1;
    run(DL_EXA_INVALID);
    assert(f.posts == posts);
    std::puts("PASS Exa C adapter from independent C++ host, wire shape, source bounds, credential isolation and HTTP/cancel failures");
}
