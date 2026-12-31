"""在全新子进程和独立临时目录内跑内存检查。ASan 与系统 leaks 分开测量。"""
from pathlib import Path
import hashlib
import http.server
import json
import os
import platform
import subprocess
import sys
import tempfile
import threading
import time


class Catalog(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        assert not self.headers.get("Authorization") and self.path == "/v1/models"
        self.server.calls += 1
        body = json.dumps({"data":[{"id":"fixture-1"},{"id":"fixture-2"}]}).encode()
        self.send_response(200)
        self.send_header("Content-Length",str(len(body)))
        self.send_header("Content-Type","application/json")
        self.end_headers()
        self.wfile.write(body)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(case, mode, lib, server, folder, dest):
    data = folder / case
    data.mkdir(mode=0o700)
    exe = folder / (case + ".bin")
    src = Path("tests") / (case + ".c")
    options = ["-O1","-fno-omit-frame-pointer","-fsanitize=address,undefined","-fno-sanitize-recover=all"] if mode=="asan" else ["-O2"]
    cmd = ["xcrun","clang","-std=c11","-D_DARWIN_C_SOURCE","-g","-Iinclude","-Ibuild/native-deps/macos26/include",
           "-mmacosx-version-min=26.0",*options,src,lib,"-lsqlite3","-o",exe]
    args = [data]
    if case == "provider_sanitized":
        args += ["http://127.0.0.1:%d/v1" % server.server_port]
    if case == "mcp_sanitized":
        args = [Path(sys.executable).resolve(),Path("tests/mcp_stdio.py").resolve()]
    env = dict(os.environ,HOME=str(folder),CFFIXED_USER_HOME=str(folder),TMPDIR=str(folder)+"/",
               XDG_DATA_HOME=str(folder),XDG_CONFIG_HOME=str(folder),no_proxy="127.0.0.1",NO_PROXY="127.0.0.1")
    if mode=="asan":
        env.update(ASAN_OPTIONS="halt_on_error=1:abort_on_error=1", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
    prefix = ["/usr/bin/leaks","--quiet","--atExit","--"] if mode=="leaks" else []
    log=dest/(case+".log")
    with log.open("xb") as f:
        print("SOURCE",src,digest(src),flush=True)
        for argv in (cmd, [*prefix,exe,*args]):
            print(subprocess.list2cmdline(argv),file=sys.stdout,flush=True)
            result=subprocess.run(argv,stdout=f,stderr=subprocess.STDOUT,env=env,stdin=subprocess.DEVNULL,timeout=120)
            if result.returncode:
                return result.returncode
    body=log.read_bytes()
    assert b"PASS " in body
    assert all(x not in body for x in [b"ERROR: AddressSanitizer",b"runtime error:",b"SUMMARY: UndefinedBehaviorSanitizer"])
    if mode=="leaks":
        assert b"0 leaks for 0 total leaked bytes" in body
    return 0


if __name__=="__main__":
    assert __debug__ and sys.platform=="darwin"
    mode, filename, target=sys.argv[1:]
    assert mode in ("leaks","asan")
    lib=Path(filename).resolve(strict=True)
    assert lib.parent.parent==Path("build").resolve() and lib.name=="libdunlin-test.dylib"
    dest=Path(target).resolve()
    dest.mkdir(mode=0o700)
    before=digest(lib)
    print(platform.platform(),mode,lib,before,time.asctime())
    failed=[]
    with tempfile.TemporaryDirectory(prefix="q23m",dir="/private/tmp") as tmp, http.server.HTTPServer(("127.0.0.1",0),Catalog) as server:
        folder=Path(tmp)
        server.calls=0
        thread=threading.Thread(target=server.serve_forever,daemon=True)
        thread.start()
        for case in ("mcp_server_sanitized","provider_sanitized","mcp_sanitized","native_command_catalog_stress"):
            try:
                code=run(case,mode,lib,server,folder,dest)
                if code:failed.append(case)
                print("RESULT",case,code,flush=True)
            except Exception as exc:
                import traceback
                traceback.print_exc()
                failed.append(case)
        server.shutdown()
        thread.join(4)
        print("GETS", server.calls, "FAILED",failed)
        assert before==digest(lib) and server.calls==1 and not failed
