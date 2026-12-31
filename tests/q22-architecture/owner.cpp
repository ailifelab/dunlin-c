/* 独立桌面调用方。只在私有空目录验证写租约、控制引用及公开根的生命周期。 */
#include <dunlin/native_owner_macos.h>
#include <dunlin/desktop.h>
#include <dunlin/identity.h>
#include <dunlin/knowledge.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void wake(void *ctx) {
    ++*static_cast<unsigned *>(ctx);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    auto *catalog = dc_identity_open(argv[1]);
    auto *owner = dc_open(argv[1]);
    assert(catalog && owner && dc_bind_identity(owner, "local"));
    assert(!dc_open(argv[1]));
    char *snapshot = dc_identity_snapshot(argv[1]);
    assert(snapshot && std::strstr(snapshot, "local"));
    std::free(snapshot);
    auto *worker = dc_open_agent_worker(owner);
    assert(worker && !dc_owner_take_helper(nullptr));
    unsigned wakes = 0;
    assert(!dc_owner_root_attach(worker, wake, &wakes));
    dc_owner_root_detach(nullptr);
    for (int i = 0; i < 2; ++i) {
        auto *control = dl_grant_cancellation_open();
        assert(control && dc_set_grant_cancellation(worker, control));
        // 工作连接持有自己的引用。解除绑定前禁止替换控制和释放上下文。
        dl_grant_cancellation_close(control);
        assert(!dc_owner_root_attach(worker, nullptr, &wakes));
        auto *root = dc_owner_root_attach(worker, wake, &wakes);
        assert(root && !dc_owner_root_attach(worker, wake, &wakes));
        dc_owner_root_detach(root);
        assert(dc_set_grant_cancellation(worker, nullptr));
        assert(!dc_owner_root_attach(worker, wake, &wakes));
    }
    assert(!wakes);
    dc_close(worker);
    dc_close(owner);
    owner = dc_open(argv[1]);
    assert(owner && dc_bind_identity(owner, "local"));
    dc_close(owner);
    dc_identity_close(catalog);
    std::puts("PASS owner lifecycle, single writer, read snapshot, retained control, two roots, zero wakes");
}
