/* Independent host for the C worker port. No Dunlin desktop or process launcher. */
#include "dunlin/plugin_port.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    int peer, reverse, diagnostic, host, starts, stops, callbacks;
    int live, cancelled, threaded;
    pthread_t thread;
    const char *mode;
    char nonce[65];
} fixture;

static void *peer_main(void *raw)
{
    fixture *f = raw;
    FILE *rpc = fdopen(f->peer, "r+");
    assert(rpc);
    if (!strcmp(f->mode, "flood")) {
        char bytes[4096] = {0};
        for (unsigned i = 0; i < 257; ++i)
            if (write(f->diagnostic, bytes, sizeof bytes) <= 0) break;
    } else {
        fprintf(rpc, "{\"protocol\":\"dunlin.worker\",\"major\":1,"
                     "\"nonce\":\"%s\",\"methods\":[\"echo\"]}\n",
                !strcmp(f->mode, "nonce") ? "wrong" : f->nonce);
        fflush(rpc);
        if (!strcmp(f->mode, "callback") || !strcmp(f->mode, "wrong-rpc")) {
            char line[1024];
            assert(fgets(line, sizeof line, rpc) && strstr(line, "\"method\":\"echo\""));
            FILE *reverse = fdopen(dup(f->reverse), "r+");
            assert(reverse);
            fprintf(reverse, "{\"protocol\":\"dunlin.native.call\",\"major\":1,"
                             "\"nonce\":\"%s\",\"sequence\":1,\"rpcId\":%d,"
                             "\"method\":\"fixture.callback\",\"arguments\":{}}\n", f->nonce,
                    !strcmp(f->mode, "wrong-rpc") ? 2 : 1);
            fflush(reverse);
            if (!strcmp(f->mode, "wrong-rpc")) {
                assert(!fgets(line, sizeof line, reverse));
                fclose(reverse);
                fclose(rpc);
                return NULL;
            }
            assert(fgets(line, sizeof line, reverse) && strstr(line, "\"fixture\":true"));
            fclose(reverse);
            fputs("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":\"observed\"}\n", rpc);
            fflush(rpc);
        }
    }
    while (fgetc(rpc) != EOF) {}
    fclose(rpc);
    return NULL;
}

static int start(void *raw, const char *nonce, uint64_t deadline, const dc_hooks *hooks,
                 int *rpc, int *reverse, int *diagnostic)
{
    fixture *f = raw;
    assert(deadline && strlen(nonce) == 64 && *rpc == -1 && *reverse == -1 && *diagnostic == -1);
    f->starts++;
    memcpy(f->nonce, nonce, sizeof f->nonce);
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    *rpc = f->host = pair[0];
    f->peer = pair[1];
    if (!strcmp(f->mode, "partial")) return 0;
    if (!strcmp(f->mode, "duplicate")) { *reverse = *rpc; return 1; }
    if (!strcmp(f->mode, "cancel")) { f->cancelled = 1; assert(hooks->cancelled(raw)); return 0; }
    if (!strcmp(f->mode, "timeout")) return 1;
    if (!strcmp(f->mode, "reverse-eof") || !strcmp(f->mode, "early-reverse-data")) {
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
        *reverse = pair[0];
        f->reverse = pair[1];
        if (!strcmp(f->mode, "early-reverse-data"))
            assert(write(f->reverse, "{", 1) == 1);
        assert(!shutdown(f->reverse, SHUT_WR));
        return 1;
    }
    if (!strcmp(f->mode, "callback") || !strcmp(f->mode, "wrong-rpc")) {
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
        *reverse = pair[0];
        f->reverse = pair[1];
    }
    if (!strcmp(f->mode, "flood")) {
        assert(!pipe(pair));
        *diagnostic = pair[0];
        f->diagnostic = pair[1];
    }
    f->threaded = 1;
    assert(!pthread_create(&f->thread, NULL, peer_main, f));
    return 1;
}

static int alive(void *raw) { return ((fixture *)raw)->live; }
static int cancelled(void *raw) { return ((fixture *)raw)->cancelled; }

static void stop(void *raw)
{
    fixture *f = raw;
    assert(f->starts == 1 && f->stops == 0);
    assert(fcntl(f->host, F_GETFD) == -1 && errno == EBADF);
    ++f->stops;
    if (f->threaded) assert(!pthread_join(f->thread, NULL));
    else assert(!close(f->peer));
    if (f->reverse >= 0) assert(!close(f->reverse));
    if (f->diagnostic >= 0) assert(!close(f->diagnostic));
}

static char *callback(void *raw, const char *request, const dc_hooks *hooks)
{
    fixture *f = raw;
    assert(hooks && strstr(request, "\"method\":\"fixture.callback\""));
    ++f->callbacks;
    return strdup("{\"fixture\":true}");
}

static void exercise(const char *mode, const char *expected)
{
    fixture f = {.mode = mode, .live = 1, .reverse = -1, .diagnostic = -1};
    dc_worker_transport transport = {&f, start, alive, stop};
    dc_hooks hooks = {.user = &f, .cancelled = cancelled};
    char *error = NULL;
    dc_worker *w = dc_worker_open_transport(&transport, 150, &hooks, &error);
    if (expected) {
        if (!error || strcmp(error, expected))
            fprintf(stderr, "%s: expected %s, observed %s\n", mode, expected, error ? error : "(none)");
        assert(!w && error && !strcmp(error, expected));
        assert(f.starts == 1 && f.stops == 1 && f.callbacks == 0);
        free(error);
        return;
    }
    assert(w && !error && dc_worker_alive(w));
    assert((fcntl(f.host, F_GETFD) & FD_CLOEXEC) != 0);
    assert((fcntl(f.host, F_GETFL) & O_NONBLOCK) != 0);
    if (!strcmp(mode, "dead")) {
        f.live = 0;
        assert(!dc_worker_alive(w));
        dc_worker_close(w);
        assert(f.stops == 1);
        return;
    }
    char *result = dc_worker_call_native(w, "echo", "{}", &hooks, callback, &f);
    int callbacks = strcmp(mode, "wrong-rpc") != 0;
    assert(result && f.callbacks == callbacks);
    if (callbacks) assert(strstr(result, "\"observed\""));
    else assert(strstr(result, "native_request_mismatch") && strstr(result, "\"unknown\""));
    free(result);
    f.cancelled = 1;
    result = dc_worker_call(w, "echo", "{}", &hooks);
    assert(result && strstr(result, "\"not_started\"") && f.callbacks == callbacks && f.stops == !callbacks);
    free(result);
    assert(dc_worker_alive(w) == callbacks);
    dc_worker_close(w);
    assert(f.stops == 1);
}

int main(void)
{
    assert(signal(SIGPIPE, SIG_IGN) != SIG_ERR);
    exercise("callback", NULL);
    exercise("wrong-rpc", NULL);
    exercise("dead", NULL);
    exercise("partial", "worker_transport_start_failed");
    exercise("duplicate", "invalid_worker_transport");
    exercise("cancel", "cancelled");
    exercise("timeout", "timeout");
    exercise("reverse-eof", "native_channel_disconnected");
    exercise("early-reverse-data", "native_callback_outside_call");
    exercise("nonce", "worker_handshake_mismatch");
    exercise("flood", "worker_diagnostic_flood");
    puts("PASS injected transport handshake, reverse callback, cancellation, limits and ownership");
    return 0;
}
