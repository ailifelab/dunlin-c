"""只编译独立测试宿主，读主线标记的 SDK。所有输出追加至新批次目录。"""
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = ROOT / "reports/q23/meter-audit"
READY = ROOT / "reports/q23/lead/sdk5.ready"
SDK = ROOT / "build/q23-e/libdunlin-test.dylib"
NATIVE = ROOT / "build/native-deps/macos26/include"
SET = {
    "original": [("target_meter", "tests/target_meter.c", []),
                 ("assembly", "tests/desktop_context_assembly.c", ["scratch"]),
                 ("envelope", "tests/desktop_target_envelope.c", ["scratch"]),
                 ("envelope-stream", "tests/desktop_target_envelope.c", ["scratch", "--stream"])],
    "meter": [("meter", HERE / "meter.c", ["scratch"])],
    "wait": [("wait", HERE / "wait.c", ["scratch"])],
}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def stamp():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def main(label, suite):
    if sys.platform != "darwin" or not __debug__ or suite not in SET or not label.replace("-", "").isalnum():
        raise SystemExit("仅限 macOS、启用断言及新批名。")
    os.umask(0o077)
    dest = OUT / label
    dest.mkdir(mode=0o700)
    assert sha(SDK) + "  " + str(SDK.relative_to(ROOT)) in READY.read_text().splitlines()
    inputs = [SDK, READY, Path(__file__).resolve(), ROOT / "build/q23-e/inputs.json",
              *(ROOT / f for _,f,_ in SET[suite])]
    inputs += [ROOT / k for k in ["desktop/context_assembly.h", "desktop/target_envelope.h",
               "include/dunlin/target_meter.h", "include/dunlin/context_budget.h",
               "include/dunlin/compact/agent.h", "include/dunlin/compact/model.h",
               "desktop/compaction.h", "desktop/internal.h", "modules/context/token_estimate.h"]]
    sdk_hashes = {r["path"]:r["sha256"] for r in json.loads(inputs[3].read_bytes())["inputs"]}
    def hashes():
        return {str(p.relative_to(ROOT)):sha(p) for p in inputs}
    before = hashes()
    for k,v in before.items():
        if k in sdk_hashes:
            assert sdk_hashes[k] == v, k
    meta = dict(command=[sys.executable, "-B", *sys.argv], start=stamp(), inputs=before,
                platform=platform.platform(), arch=platform.machine(), cpus=os.cpu_count(), runs={})
    with (dest / "inputs.json").open("x") as out:
        json.dump(meta,out,indent=2)
    errors = []
    for name, source, args in SET[suite]:
        with tempfile.TemporaryDirectory(dir=dest) as tmp:
            cwd = Path(tmp)
            env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", LC_ALL="en_US.UTF-8")
            for key in ("HOME","XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_CACHE_HOME","XDG_STATE_HOME",
                        "TMPDIR","CLANG_MODULE_CACHE_PATH"):
                field = cwd / key.lower()
                field.mkdir(mode=0o700)
                env[key] = str(field)
            env.update(CFFIXED_USER_HOME=env["HOME"],SQLITE_TMPDIR=env["TMPDIR"])
            scratch = cwd / "scratch"
            scratch.mkdir(mode=0o700)
            # 只链接 SDK 的导出符号，不重编桌面或任何产品单元。
            exe = cwd / name
            cmd = ["/usr/bin/clang","-std=c11","-O2","-g0","-Wall","-Wextra","-Werror",
                   "-D_DARWIN_C_SOURCE","-I",str(ROOT),"-I",str(ROOT/"include"),"-I",str(NATIVE),
                   str(ROOT/source),str(SDK),"-lsqlite3","-o",str(exe)]
            with (dest / (name+".build.log")).open("x") as log:
                built = subprocess.run(cmd,cwd=cwd,env=env,stdout=log,stderr=subprocess.STDOUT,timeout=30)
            run = meta["runs"][name] = dict(build=cmd,buildExit=built.returncode)
            if not built.returncode:
                argv = [str(exe), *args]
                run.update(host=sha(exe),argv=argv,start=stamp())
                tick = time.monotonic_ns()
                with (dest/(name+".log")).open("x") as log:
                    result = subprocess.run(argv,cwd=cwd,env=env,stdout=log,stderr=subprocess.STDOUT,timeout=75)
                run.update(exit=result.returncode,elapsedMs=(time.monotonic_ns()-tick)/1e6,
                           scratchEmpty=not any(scratch.iterdir()))
            print(name, "build",built.returncode,"raw",run.get("exit"),run.get("elapsedMs"),flush=True)
            if built.returncode or run["exit"] or not run["scratchEmpty"]:
                errors.append(name)
    meta.update(failures=errors,stable=before==hashes(),end=stamp())
    with (dest / "results.json").open("x") as out:
        json.dump(meta,out,indent=2)
    return int(bool(errors) or not meta["stable"])


if __name__=="__main__":
    sys.exit(main(*sys.argv[1:]))
