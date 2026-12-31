/* Independent host for the C worker port. No Dunlin desktop or process launcher. */
#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "dunlin/plugin_port.h"
#ifdef DUNLIN_DESKTOP_H
#error Worker port must remain independent of desktop services
#endif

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
    int live, cancelled, threaded, cancel_poll;
    size_t received;
    pthread_t thread;
    const char *mode;
    char nonce[65];
} fixture;

static const char early[] = "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":\"premature\"}\n";

/* The compact input fits comfortably. JSON-C escapes each slash on the wire. */
static char *params_for_wire_size(size_t bytes)
{
    const char frame[] = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"echo\",\"params\":[\"\"]}\n";
    size_t extra = bytes - (sizeof frame - 1);
    char *p = malloc(extra / 2 + 6);
    assert(p);
    memcpy(p, "[\"", 2);
    memset(p + 2, '/', extra / 2);
    size_t used = 2 + extra / 2;
    if (extra % 2) p[used++] = 'x';
    memcpy(p + used, "\"]", 3);
    return p;
}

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
                     "\"nonce\":\"%s\",\"methods\":[\"%s\"]}\n",
                !strcmp(f->mode, "nonce") ? "wrong" : f->nonce,
                !strcmp(f->mode, "nul") ? "echo\\u0000other" : "echo");
        fflush(rpc);
        if (!strcmp(f->mode, "partial-early")) {
            assert(fgetc(rpc) == '{');
            assert(write(f->peer, early, sizeof early - 1) == sizeof early - 1);
            f->received = 1;
            while (fgetc(rpc) != EOF) ++f->received;
        }
        if (!strcmp(f->mode, "outgoing")) {
            char chunk[8192];
            size_t n = 0;
            while (fgets(chunk, sizeof chunk, rpc)) {
                n += strlen(chunk);
                if (strchr(chunk, '\n')) {
                    f->received = n;
                    assert(fputs("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":true}\n", rpc) >= 0);
                    assert(!fflush(rpc));
                    break;
                }
            }
        }
        if (!strcmp(f->mode, "exact") || !strcmp(f->mode, "oversize") || !strcmp(f->mode, "disconnect") ||
            !strcmp(f->mode, "hang")) {
            char line[1024];
            assert(fgets(line, sizeof line, rpc) && strstr(line, "\"method\":\"echo\""));
            if (!strcmp(f->mode, "disconnect")) {
                fclose(rpc);
                return NULL;
            }
            if (!strcmp(f->mode, "exact")) {
                const char tail[] = "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":\"observed\"}\n";
                size_t padding = 1048576 - (sizeof tail - 1);
                char spaces[4093];
                memset(spaces, ' ', sizeof spaces);
                while (padding) {
                    size_t n = padding < sizeof spaces ? padding : sizeof spaces;
                    assert(fwrite(spaces, 1, n, rpc) == n);
                    padding -= n;
                }
                assert(fputs(tail, rpc) >= 0 && !fflush(rpc));
            }
            if (!strcmp(f->mode, "oversize")) {
                char chunk[4096];
                memset(chunk, 'x', sizeof chunk);
                for (int i = 0; i < 256; ++i)
                    assert(fwrite(chunk, 1, sizeof chunk, rpc) == sizeof chunk);
                assert(!fflush(rpc));
            }
        }
        int wake = !strcmp(f->mode, "wake");
        if (wake || !strcmp(f->mode, "callback") || !strcmp(f->mode, "wrong-rpc")) {
            char line[1024];
            assert(fgets(line, sizeof line, rpc) && strstr(line, "\"method\":\"echo\""));
            FILE *reverse = fdopen(dup(f->reverse), "r+");
            assert(reverse);
            if (wake) {
                fprintf(reverse, "{\"protocol\":\"dunlin.native.wake\",\"major\":1,"
                                 "\"nonce\":\"%s\",\"sequence\":1,\"rpcId\":0}\n", f->nonce);
                assert(!fflush(reverse) && fgets(line, sizeof line, reverse));
                assert(strstr(line, "\"dunlin.native.ready\"") && strstr(line, f->nonce));
                assert(strstr(line, "\"sequence\":1") && strstr(line, "\"rpcId\":1"));
            }
            if (!strcmp(f->mode, "callback")) {
                char spaces[8193];
                memset(spaces, ' ', sizeof spaces);
                assert(fwrite(spaces, 1, sizeof spaces, reverse) == sizeof spaces);
            }
            fprintf(reverse, "{\"protocol\":\"dunlin.native.call\",\"major\":1,"
                             "\"nonce\":\"%s\",\"sequence\":%d,\"rpcId\":%d,"
                             "\"method\":\"fixture.callback\",\"arguments\":{}}\n", f->nonce,
                    wake ? 2 : 1, !strcmp(f->mode, "wrong-rpc") ? 2 : 1);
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
    if (!strcmp(f->mode, "partial-early")) {
        int limit = 8192;
        assert(!setsockopt(*rpc, SOL_SOCKET, SO_SNDBUF, &limit, sizeof limit));
    }
    if (!strcmp(f->mode, "buffered") || !strcmp(f->mode, "queued") ||
        !strcmp(f->mode, "boundary")) {
        char frame[512];
        int n = snprintf(frame, sizeof frame,
            "{\"protocol\":\"dunlin.worker\",\"major\":1,\"nonce\":\"%s\",\"methods\":[\"echo\"]}\n%s",
            nonce, !strcmp(f->mode, "buffered") ? early : "");
        assert(n > 0 && (size_t)n < sizeof frame && write(f->peer, frame, (size_t)n) == n);
        return 1;
    }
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
    if (!strcmp(f->mode, "wake") || !strcmp(f->mode, "callback") || !strcmp(f->mode, "wrong-rpc")) {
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
static int cancelled(void *raw)
{
    fixture *f = raw;
    if (f->cancel_poll && !--f->cancel_poll) f->cancelled = 1;
    return f->cancelled;
}

static void stop(void *raw)
{
    fixture *f = raw;
    assert(f->starts == 1 && f->stops == 0);
    assert(fcntl(f->host, F_GETFD) == -1 && errno == EBADF);
    ++f->stops;
    if (!strcmp(f->mode, "boundary")) {
        char bytes[256];
        ssize_t n;
        while ((n = read(f->peer, bytes, sizeof bytes)) > 0) f->received += (size_t)n;
        assert(!n);
    }
    if (!strcmp(f->mode, "buffered") || !strcmp(f->mode, "queued")) {
        char byte;
        ssize_t n = recv(f->peer, &byte, 1, MSG_DONTWAIT);
        assert(!n || (n < 0 && errno == ECONNRESET));
    }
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

/* Arm cancellation only after the handshake. The peer counts actual bytes
 * after close, independently of the transport's effect classification. */
static void send_boundary(int cancel_poll)
{
    fixture f = {.mode = "boundary", .live = 1, .reverse = -1, .diagnostic = -1};
    dc_worker_transport transport = {&f, start, alive, stop};
    dc_hooks hooks = {.user = &f, .cancelled = cancelled};
    dc_worker *w = dc_worker_open_transport(&transport, 150, &hooks, NULL);
    assert(w);
    if (!cancel_poll) assert(!shutdown(f.peer, SHUT_WR));
    f.cancel_poll = cancel_poll;
    char *out = dc_worker_call_native(w, "echo", "{}", &hooks, callback, &f);
    fprintf(stderr, "send poll=%d received=%zu callbacks=%d stops=%d %s\n",
            cancel_poll, f.received, f.callbacks, f.stops, out ? out : "(none)");
    assert(out && f.starts == 1 && f.stops == 1 && !f.callbacks && !dc_worker_alive(w));
    assert(strstr(out, cancel_poll ? "cancelled" : "worker_disconnected"));
    if (cancel_poll == 4)
        assert(f.received && strstr(out, "\"effectState\":\"unknown\""));
    else
        assert(!f.received && strstr(out, "\"effectState\":\"not_started\""));
    free(out);
    dc_worker_close(w);
    assert(f.stops == 1);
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
    char *blocked = dc_worker_call(w, "undeclared", "{}", &hooks);
    assert(blocked && strstr(blocked, "worker_method_not_declared") &&
           strstr(blocked, "not_started") && !f.callbacks && !f.stops);
    free(blocked);
    if (!strcmp(mode, "partial-early")) {
        char *params = params_for_wire_size(1048576);
        char *out = dc_worker_call(w, "echo", params, &hooks);
        assert(out && strstr(out, "worker_response_mismatch") && strstr(out, "\"unknown\""));
        assert(!strstr(out, "premature") && !dc_worker_alive(w));
        free(params);
        free(out);
        dc_worker_close(w);
        assert(f.stops == 1 && f.received && f.received < 1048576);
        return;
    }
    if (!strcmp(mode, "buffered") || !strcmp(mode, "queued")) {
        if (!strcmp(mode, "queued"))
            assert(write(f.peer, early, sizeof early - 1) == sizeof early - 1);
        char *out = dc_worker_call(w, "echo", "{}", &hooks);
        fprintf(stderr, "%s response: %s\n", mode, out ? out : "(none)");
        assert(out && strstr(out, "worker_response_mismatch") && strstr(out, "not_started"));
        assert(!strstr(out, "premature") && !dc_worker_alive(w));
        free(out);
        dc_worker_close(w);
        assert(f.stops == 1 && !f.callbacks);
        return;
    }
    if (!strcmp(mode, "outgoing")) {
        char *params = params_for_wire_size(1048577);
        char *out = dc_worker_call(w, "echo", params, &hooks);
        fprintf(stderr, "outgoing response: %s\n", out ? out : "(none)");
        assert(out && strstr(out, "worker_frame_exceeds_limit") && strstr(out, "not_started"));
        assert(dc_worker_alive(w) && !f.stops);
        free(params);
        free(out);
        params = params_for_wire_size(1048576);
        out = dc_worker_call(w, "echo", params, &hooks);
        assert(out && strstr(out, "\"ok\":true"));
        free(params);
        free(out);
        dc_worker_close(w);
        assert(f.received == 1048576 && f.stops == 1);
        return;
    }
    char *result = dc_worker_call_native(w, "echo", "{}", &hooks, callback, &f);
    if (!strcmp(mode, "exact")) {
        assert(result && strstr(result, "\"observed\"") && !f.callbacks && !f.stops);
        free(result);
        dc_worker_close(w);
        assert(f.stops == 1);
        return;
    }
    const char *failure = !strcmp(mode, "oversize") ? "worker_frame_exceeds_limit" :
                          !strcmp(mode, "disconnect") ? "worker_disconnected" :
                          !strcmp(mode, "hang") ? "timeout" : NULL;
    if (failure) {
        assert(result && strstr(result, failure) && strstr(result, "\"unknown\""));
        free(result);
        assert(!dc_worker_alive(w) && f.stops == 1 && !f.callbacks);
        result = dc_worker_call(w, "echo", "{}", &hooks);
        assert(result && strstr(result, "worker_unavailable") && strstr(result, "not_started"));
        free(result);
        dc_worker_close(w);
        assert(f.starts == 1 && f.stops == 1);
        return;
    }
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
    exercise("exact", NULL);
    exercise("oversize", NULL);
    exercise("disconnect", NULL);
    exercise("hang", NULL);
    exercise("callback", NULL);
    exercise("partial", "worker_transport_start_failed");
    exercise("duplicate", "invalid_worker_transport");
    exercise("cancel", "cancelled");
    exercise("timeout", "timeout");
    exercise("reverse-eof", "native_channel_disconnected");
    exercise("early-reverse-data", "native_callback_outside_call");
    exercise("nul", "worker_invalid_json");
    exercise("nonce", "worker_handshake_mismatch");
    exercise("flood", "worker_diagnostic_flood");
    exercise("outgoing", NULL);
    exercise("buffered", NULL);
    exercise("queued", NULL);
    exercise("partial-early", NULL);
    exercise("wake", NULL);
    send_boundary(4); /* first response wait, after the request */
    send_boundary(2); /* before polling for writability */
    send_boundary(3); /* after poll, before sendmsg */
    send_boundary(0); /* EOF while still idle */
    puts("PASS injected transport handshake, reverse callback, cancellation, limits and ownership");
    return 0;
}
