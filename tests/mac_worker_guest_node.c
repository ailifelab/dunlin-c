#include "worker_guest_macos.h"
#include "dunlin/workflow_worker.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *admit(void *context, const char *frame, const dc_hooks *hooks)
{
    (void)hooks;
    ++*(unsigned *)context;
    if (strstr(frame, "ptc.invoke")) {
        assert(strstr(frame, "lookup") && strstr(frame, "fixture"));
        return strdup("{\"ok\":true,\"data\":{\"status\":\"completed\",\"result\":{\"value\":19}}}");
    }
    if (strstr(frame, "workflow.startChild")) {
        assert(strstr(frame, "fixture"));
        return strdup("{\"ok\":true,\"data\":{\"callId\":1,\"childId\":\"fixture-child\"}}");
    }
    if (strstr(frame, "workflow.childResult"))
        return strdup("{\"ok\":true,\"data\":{\"stopReason\":\"completed\",\"output\":[{\"type\":\"text\",\"text\":\"fixture-result\"}]}}");
    assert(strstr(frame, "workflow.disposeChild") || strstr(frame, "workflow.progress"));
    return strdup("{\"ok\":true,\"data\":null}");
}

static int cancelled(void *context)
{
    return *(unsigned *)context != 0;
}

int main(int argc, char **argv)
{
    assert(argc == 3 || argc == 4);
    int ptc = atoi(argv[2]);
    char *failure = NULL;
    dc_worker *worker = dc_worker_guest_open_script_macos(argv[1], ptc, 15000, NULL, &failure);
    if (argc == 4 && !strcmp(argv[3], "missing")) {
        assert(!worker && failure && !strcmp(failure, "workflow_guest_assets_unavailable"));
        free(failure);
        dc_worker_guest_close_macos(worker, argv[1]);
        return 0;
    }
    if (!worker) fprintf(stderr, "Launch failed: %s\n", failure);
    assert(worker && !failure);
    assert(dc_script_worker_matches(worker, ptc) && !dc_script_worker_matches(worker, !ptc));
    const char *data = ptc ?
        "{\"code\":\"await tools.lookup({key:'fixture'}); return 19\",\"tools\":[{\"name\":\"lookup\",\"description\":\"fixture\",\"parameters\":{\"type\":\"object\"}}],\"limits\":{\"maxCalls\":3,\"maxOutputBytes\":4096,\"syncTimeoutMs\":800}}" :
        "{\"meta\":{},\"body\":\"return await agent('fixture')\",\"args\":{},\"limits\":{\"maxConcurrentAgents\":1,\"maxTotalAgents\":1,\"maxItemsPerCall\":1,\"syncTimeoutMs\":800}}";
    unsigned count = 0;
    dc_hooks hooks = {.user = &count, .cancelled = cancelled};
    int interrupt = argc == 4;
    char *reply = dc_worker_call_native(worker, ptc ? "ptc.run" : "workflow.run", data,
        interrupt ? &hooks : NULL, admit, &count);
    if (interrupt) {
        assert(reply && strstr(reply, "cancelled") && count == 1 && !dc_worker_alive(worker));
        free(reply);
        dc_worker_guest_close_macos(worker, argv[1]);
        assert(access(argv[1], F_OK) != 0);
        puts("PASS cancellation after first reverse call closes guest and prevents further dispatch");
        return 0;
    }
    printf("Worker %s reply: %s\n", argv[2], reply ? reply : "(null)");
    fflush(stdout);
    assert(reply && strstr(reply, "\"ok\":true") && strstr(reply, "\"stopReason\":\"completed\""));
    assert(ptc ? count == 1 : (count >= 3 && strstr(reply, "fixture-result")));
    unsigned prior = count;
    free(reply);
    reply = dc_worker_call_native(worker, ptc ? "ptc.run" : "workflow.run", data, NULL, admit, &count);
    assert(reply && strstr(reply, "worker_method_error") && prior == count);
    free(reply);
    dc_worker_guest_close_macos(worker, argv[1]);
    assert(access(argv[1], F_OK) != 0);
    return 0;
}
