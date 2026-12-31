/* 独立宿主把引用计数和回调分开计数，避免仅凭进程最终内存判断对象寿命。
 * userdata 属于宿主。非空根与子容器都只能在最后一次归还时通知一次。 */
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ticket {
    unsigned calls;
    void *owned;
};

static void observe(struct json_object *value, void *data)
{
    struct ticket *t = (struct ticket *)data;
    assert(t && json_object_get_userdata(value) == data);
    t->calls++;
    assert(t->calls == 1);
    free(t->owned);
    t->owned = NULL;
}

static unsigned count_only;

static void count_release(struct json_object *value, void *data)
{
    assert(value && !data);
    count_only++;
}

static struct json_object *parse(const char *text)
{
    struct json_object *value = dunlin_json_parse(text, strlen(text));
    assert(value);
    return value;
}

static void check_root(const char *text, int mode)
{
    struct json_object *root = parse(text);
    struct ticket t = {0, malloc(32)};
    assert(t.owned);
    if (mode == 0)
        json_object_set_userdata(root, &t, observe);
    else if (mode == 1)
        json_object_set_serializer(root, NULL, &t, observe);
    else
        json_object_set_userdata(root, &t, NULL);
    assert(json_object_get(root) == root);
    assert(json_object_put(root) == 0);
    assert(!t.calls && json_object_get_userdata(root) == &t);
    json_object_put(root);
    if (mode == 2) {
        assert(!t.calls && t.owned);
        free(t.owned);
    } else {
        assert(t.calls == 1 && !t.owned);
    }
}

static void check_nested(void)
{
    /* 同一子对象放入两个位置，再由调用者保留一份。释放根不得提前回收它。 */
    struct json_object *root = parse("{\"nested\":[{\"leaf\":1}]}");
    struct json_object *array = json_object_object_get(root, "nested");
    struct json_object *leaf = json_object_array_get_idx(array, 0);
    struct ticket r = {0, malloc(32)}, a = {0, malloc(32)}, l = {0, malloc(32)};
    assert(leaf && r.owned && a.owned && l.owned);
    json_object_set_userdata(root, &r, observe);
    json_object_set_userdata(array, &a, observe);
    json_object_set_userdata(leaf, &l, observe);
    assert(json_object_array_add(array, json_object_get(leaf)) == 0);
    json_object_get(leaf);
    json_object_put(root);
    assert(r.calls == 1 && a.calls == 1 && l.calls == 0 && l.owned);
    assert(json_object_get_int(json_object_object_get(leaf, "leaf")) == 1);
    json_object_put(leaf);
    assert(l.calls == 1 && !l.owned);
}

int main(void)
{
    const char *cases[] = {"[1]", "{\"a\":[1]}", "[]", "{}"};
    /* 先用空用户数据核验普通回调次数，失败时不再尝试带资源的路径。 */
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        struct json_object *root = parse(cases[i]);
        count_only = 0;
        json_object_set_userdata(root, NULL, count_release);
        json_object_put(root);
        if (count_only != 1) {
            fprintf(stderr, "FAIL case=%zu expected=1 actual=%u\n", i, count_only);
            return 1;
        }
    }
    for (int repeat = 0; repeat < 1000; repeat++) {
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
            for (int mode = 0; mode < 3; mode++)
                check_root(cases[i], mode);
        check_nested();
    }
    puts("PASS 1000 cycles, shared and nested references, owned/borrowed data, serializer and exact callbacks");
    return 0;
}
