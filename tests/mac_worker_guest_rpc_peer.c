/* Protocol test peer for the offline Linux test guest. */
#include <sys/socket.h>
#include <linux/vm_sockets.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "worker_guest_transport.h"

static int listen_port(unsigned port)
{
    int fd = socket(AF_VSOCK, SOCK_STREAM, 0);
    struct sockaddr_vm address = {.svm_family = AF_VSOCK, .svm_cid = VMADDR_CID_ANY, .svm_port = port};
    if (fd < 0 || bind(fd, (void *)&address, sizeof address) || listen(fd, 1)) exit(1);
    return fd;
}

int main(void)
{
    int rpc_listener = listen_port(DUNLIN_GUEST_WORKER_RPC_PORT);
    int reverse_listener = listen_port(DUNLIN_GUEST_WORKER_REVERSE_PORT);
    int diagnostics_listener = listen_port(DUNLIN_GUEST_WORKER_DIAGNOSTIC_PORT);
    int rpc_fd = accept(rpc_listener, NULL, NULL);
    int reverse_fd = accept(reverse_listener, NULL, NULL);
    int diagnostics = accept(diagnostics_listener, NULL, NULL);
    if (rpc_fd < 0 || reverse_fd < 0 || diagnostics < 0) return 2;
    close(rpc_listener);
    close(reverse_listener);
    close(diagnostics_listener);
    FILE *rpc = fdopen(rpc_fd, "r+"), *reverse = fdopen(reverse_fd, "r+");
    if (!rpc || !reverse) return 3;
    char nonce[DUNLIN_GUEST_WORKER_NONCE_BYTES + 1] = {0}, line[1024];
    if (fread(nonce, 1, sizeof nonce - 1, rpc) != sizeof nonce - 1) return 4;
    if (strspn(nonce, "0123456789abcdef") != sizeof nonce - 1) return 5;
    fprintf(rpc, "{\"protocol\":\"dunlin.worker\",\"major\":1,"
        "\"nonce\":\"%s\",\"methods\":[\"echo\",\"wrong\",\"stall\",\"flood\"]}\n", nonce);
    fflush(rpc);
    if (!fgets(line, sizeof line, rpc) || !strstr(line, "\"id\":1")) return 6;
    if (strstr(line, "\"method\":\"flood\"")) {
        char block[4096] = {0};
        for (int i = 0; i < 80; ++i) if (write(diagnostics, block, sizeof block) != sizeof block) break;
    } else {
        int wrong = strstr(line, "\"method\":\"wrong\"") != NULL;
        int stall = strstr(line, "\"method\":\"stall\"") != NULL;
        fprintf(reverse, "{\"protocol\":\"dunlin.native.call\",\"major\":1,\"nonce\":\"%s\","
            "\"sequence\":1,\"rpcId\":%d,\"method\":\"fixture.callback\",\"arguments\":{}}\n",
            nonce, wrong ? 2 : 1);
        fflush(reverse);
        if (fgets(line, sizeof line, reverse) && strstr(line, "\"admitted\":true") && !stall) {
            fputs("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":\"guest reply\"}\n", rpc);
            fflush(rpc);
        }
    }
    while (fgetc(rpc) != EOF) {}
    return 0;
}
