"""使用 Q22 单场工作进程核实取消、显式零、独立请求限时和整轮起点。"""
from pathlib import Path
import json
import subprocess
import sys
import tempfile

from original import ROOT, LIBS, INPUTS, OUT, candidate, environment, hashes, now, output, save

CASES = ["unset-cancel-sync", "zero-cancel-sync", "limited-cancel-sync", "limited-cancel",
         "zero-proposal", "zero-main", "limited-main", "limited-admission", "limited-start", "limited-returned"]


def run():
    name, *options = sys.argv[1:]
    key, = options or ["mac2"]
    worker = ROOT / "tests/q22-deadline/run.py"
    vfs = ROOT / "tests/q22-timeout/storage_probe.c"
    files = [*candidate(key), *INPUTS, Path(__file__).resolve(), Path(__file__).with_name("original.py"),
             worker, worker.with_name("checks.py"), worker.with_name("drive.py"), vfs, vfs.with_name("observe.py")]
    dest = output(name)
    inputs = dict(start=now(), command=[sys.executable, "-B", *sys.argv], inputs=hashes(files), cases=CASES)
    rows = {}
    with tempfile.TemporaryDirectory(dir=OUT / ".work") as folder:
        tmp = Path(folder)
        probe = tmp / "vfs.dylib"
        cmd = ["/usr/bin/clang", "-std=c11", "-dynamiclib", "-Wall", "-Wextra", "-Werror",
               str(vfs), "-lsqlite3", "-o", str(probe)]
        with (dest / "build.log").open("x") as f:
            print(cmd, file=f, flush=True)
            subprocess.run(cmd, cwd=tmp, env=environment(tmp), stdout=f, stderr=subprocess.STDOUT, check=True)
        save(dest / "inputs.json", dict(**inputs, probe=hashes([probe])))
        for case in CASES:
            sub = dest / case
            sub.mkdir(mode=0o700)
            # 只用原单场入口，所有状态和输出指向本组目录，禁止启动旧批次驱动。
            with tempfile.TemporaryDirectory(dir=tmp) as scratch:
                argv = [sys.executable, "-IB", str(worker), "--worker", case, str(LIBS[key]),
                        str(probe), scratch, str(sub)]
                with (sub / "process.log").open("x") as log:
                    code = subprocess.run(argv, cwd=scratch, env=environment(Path(scratch)),
                                          stdout=log, stderr=subprocess.STDOUT, timeout=50).returncode
            checks = sub / "checks.json"
            result = json.loads(checks.read_bytes()) if checks.exists() else {}
            rows[case] = dict(command=argv, exit=code, at=now(), result=result)
            print(case, code, result.get("status"), result.get("http"), result.get("readIds"), flush=True)
    stable = hashes(files) == inputs["inputs"]
    save(dest / "results.json", dict(end=now(), stable=stable, runs=rows))
    return int(not stable or any(r["exit"] or not r["result"] for r in rows.values()))


if __name__ == "__main__":
    sys.exit(run())
