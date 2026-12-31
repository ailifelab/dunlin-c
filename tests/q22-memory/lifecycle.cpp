#include <dunlin/compact/kernel.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>

struct Host {
    size_t live{}, calls{}, refuse{}, fired{};
    unsigned started{}, effects{}, stopped{}, unloaded{};
    bool fail{};
    ak_context *ctx{};
};
static void *allocate(void *user, size_t bytes) {
    auto &h=*static_cast<Host *>(user);
    if (++h.calls==h.refuse) return nullptr;
    void *p=std::malloc(bytes);
    if (p) ++h.live;
    return p;
}
static void discard(void *user, void *p) {
    auto &h=*static_cast<Host *>(user);
    assert(p && h.live);
    --h.live;
    std::free(p);
}
static void closed(Host &h) {
    size_t calls=h.calls;
    assert(!ak_begin(h.ctx,AK_EMIT,"active",nullptr,nullptr,nullptr));
    assert(ak_dispatch(h.ctx,AK_EMIT,"active",nullptr,nullptr,nullptr).errors==1);
    assert(calls==h.calls && ak_destroy(h.ctx)==AK_BUSY);
}
static void cleanup(void *user) {
    auto &h=*static_cast<Host *>(user);
    ++h.effects;
    closed(h);
}
static void stop(ak_scope *,void *user) {
    auto &h=*static_cast<Host *>(user);
    ++h.stopped;
    closed(h);
}
static void unload(ak_scope *,void *user) {
    auto &h=*static_cast<Host *>(user);
    ++h.unloaded;
    closed(h);
}
static ak_value listener(void *user,const void *,ak_next *) {
    auto &h=*static_cast<Host *>(user);
    ++h.fired;
    assert(ak_dispatch(h.ctx,AK_EMIT,"nested",nullptr,nullptr,nullptr).errors==0);
    return {};
}
static int start(ak_scope *scope,void *user) {
    auto &h=*static_cast<Host *>(user);
    ++h.started;
    assert(!ak_dispatch(h.ctx,AK_EMIT,"starting",nullptr,nullptr,nullptr).errors);
    assert(ak_effect(scope,cleanup,user) && ak_on(scope,"active",listener,user,0));
    return h.fail;
}
int main() {
    Host h;
    ak_platform host{&h,allocate,discard,nullptr,nullptr};
    const ak_plugin plugin{AK_ABI,"lifecycle",nullptr,nullptr,nullptr,start,stop,unload};
    h.ctx=ak_create(&host);
    assert(h.ctx && h.live==1);
    constexpr unsigned times=12000;
    for (unsigned i=0;i<times;i++) {
        ak_scope *scope=nullptr;
        h.fail=i%4==0;
        assert(ak_install(h.ctx,&plugin,&h,&scope)==(h.fail?AK_CALLBACK:AK_OK));
        assert(scope && ak_status(scope)==(h.fail?AK_FAILED:AK_ACTIVE));
        if (!h.fail) {
            h.refuse=h.calls+1;
            assert(!ak_begin(h.ctx,AK_EMIT,"active",nullptr,nullptr,nullptr));
            ak_event *e=ak_begin(h.ctx,AK_SERIAL,"active",nullptr,nullptr,nullptr);
            assert(e && ak_destroy(h.ctx)==AK_BUSY && ak_remove(scope)==AK_BUSY);
            if (i%2) {
                ak_result result{};
                assert(ak_poll(e,&result)==1 && !result.errors);
            }
            // 覆盖宿主正常完成和取消后放弃等待这两条释放路径。
            ak_event_release(e);
        }
        if (i+1<times) {
            assert(ak_remove(scope)==AK_OK);
            assert(h.live==1 && h.unloaded==i+1);
        }
    }
    assert(ak_destroy(h.ctx)==AK_OK && !h.live);
    assert(h.started==times && h.stopped==times && h.unloaded==times && h.effects==times);
    assert(h.fired==times*3/4);
    std::printf("PASS C++11 starts=%u stops=%u effects=%u unloads=%u events=%zu live=%zu\n",
        h.started,h.stopped,h.effects,h.unloaded,h.fired,h.live);
}
