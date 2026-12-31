"""编译桌面子代理进入调度前的原生凭据分支。只运行本地解析，不审批或调用任何模型。"""
import argparse
import hashlib
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("sdk", type=Path)
parser.add_argument("out", type=Path)
parser.add_argument("--json-c", type=Path)
parser.add_argument("--sanitized", action="store_true")
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(mode=0o700, parents=True, exist_ok=False)
source = (root / "desktop/agents.c").read_text()
start = source.index("        const char *auth=", source.index("cfg=delegate_settings(s,"))
end = source.index("\n    }\n    if(!failure&&", start)
branch = source[start:end]
print("desktop/agents.c", hashlib.sha256(source.encode()).hexdigest(), flush=True)
main = out / "child.c"
main.write_text(r"""
#define _POSIX_C_SOURCE 200809L
#include "desktop/internal.h"
#include "modules/json_fields.h"
#include "dunlin/account_credentials.h"
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <string.h>
typedef struct json_object J;
typedef struct { const dc_model_vault *vault; } budget;
typedef struct { budget *budget; } delivery;
static int reads, state;
static int load(void *user, const char *id, char **out) {
    (void)user;
    ++reads;
    assert(!strcmp(id, "child-reference"));
    *out = state > 0 ? strdup("synthetic-only") : NULL;
    return state >= 0;
}
static int save(void *user, const char *id, const char *value) {
    (void)user; (void)id; (void)value;
    abort();
}
static int check(int writable, const char *mode, int revision, int available, int expected) {
    dc_model_vault vault = {.load = load, .save = writable ? save : NULL};
    budget b = {.vault=&vault};
    delivery child = {&b}, *d = &child;
    dc_store store = {0}, *s = &store;
    const char *profile = "child", *failure = NULL, *settings = NULL;
    char *secret = NULL;
    J *cfg = json_object_new_object();
    json_object_object_add(cfg, "desktop_auth", json_object_new_string(mode));
    json_object_object_add(cfg, "desktop_credential_id", json_object_new_string("child-reference"));
    json_object_object_add(cfg, "desktop_credential_revision", json_object_new_int(revision));
    reads = 0;
    state = available;
""" + branch + r"""
    int pass = expected ? (!failure && settings && secret &&
        !strcmp(secret, available > 0 && strcmp(mode,"none") ? "synthetic-only" : "")) :
        (failure && !settings);
    pass = pass && reads == (strcmp(mode, "none") != 0);
    printf("%s writable=%d mode=%s revision=%d available=%d admitted=%d reads=%d\n",
           pass ? "PASS" : "FAIL", writable, mode, revision, available, !failure, reads);
    free(secret);
    json_object_put(cfg);
    return pass;
}
int main(void) {
    int ok = 1;
    for (int write = 0; write <= 1; ++write) {
        ok &= check(write,"auto",4,0,0);
        ok &= check(write,"auto",4,-1,0);
        ok &= check(write,"auto",4,1,1);
        ok &= check(write,"auto",0,0,1);
        ok &= check(write,"none",4,1,1);
        ok &= check(write,"bearer",0,0,0);
        ok &= check(write,"bearer",4,1,1);
    }
    return !ok;
}
""")
binary = out / "child"
command = ["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(root),
           "-I" + str(root / "include")]
if args.json_c:
    command.extend(["-I" + str(args.json_c / "include"), "-L" + str(args.json_c / "lib")])
if args.sanitized:
    command.extend(["-g", "-O1", "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all"])
subprocess.run(command + [str(main), str(args.sdk.resolve(strict=True)), "-ljson-c", "-o", str(binary)], check=True)
print("binary", hashlib.sha256(binary.read_bytes()).hexdigest(), flush=True)
raise SystemExit(subprocess.run([str(binary)]).returncode)
