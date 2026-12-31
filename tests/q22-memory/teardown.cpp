#include "dunlin/compact/kernel.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>

struct Host {
    ak_context *ctx{};
    ak_event *late{};
    unsigned callbacks{}, live{};
};
static void *allocate(void *user, size_t bytes) {
    void *p=std::malloc(bytes);
    if(p) ++static_cast<Host *>(user)->live;
    return p;
}
static void discard(void *user, void *p) {
    auto *host=static_cast<Host *>(user);
    assert(host->live);
    --host->live;
    std::free(p);
}
static void cleanup(void *user) {
    auto *host=static_cast<Host *>(user);
    ++host->callbacks;
    // 清理时宿主仍然有效，内核不能交付一个比所属上下文活得更久的异步句柄。
    host->late=ak_begin(host->ctx,AK_SERIAL,"shutdown",nullptr,nullptr,nullptr);
}
int main() {
    Host host;
    ak_platform platform{&host,allocate,discard,nullptr,nullptr};
    host.ctx=ak_create(&platform);
    assert(host.ctx && ak_effect(ak_root(host.ctx),cleanup,&host));
    assert(ak_destroy(host.ctx)==AK_OK && host.callbacks==1);
    std::fprintf(stderr,"late=%d outstanding=%u\n",host.late!=nullptr,host.live);
    if(host.late) ak_event_release(host.late);
    assert(!host.late && !host.live);
}
