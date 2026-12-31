"""只采样本脚本新建的超时夹具子进程。无注入、不改变原预算、原断言或测试库。"""
from pathlib import Path
import csv
import json
import os
import subprocess
import sys
import tempfile
import time

root = Path.cwd()
here = root / "tests/q23-timeout"
sys.path.insert(0, str(here))
from original import OUT, environment, hashes, candidate, save, now


def run():
    assert __debug__ and sys.platform == "darwin"
    tag, key, count = sys.argv[1:]
    assert tag.isalnum() and key in ("mac3", "sdk5", "mac4", "sdk6") and 0 < int(count) <= 24
    out = root / "reports/q23/lead" / tag
    out.mkdir(mode=0o700)
    inputs = [*candidate(key), here/"trial.py", here/"probe.c", Path(__file__)]
    first = hashes(inputs)
    save(out / "inputs.json", first)
    failed = []
    with tempfile.TemporaryDirectory(dir=OUT / ".work") as tmp:
        base=Path(tmp)
        env=environment(base)
        probe=base / "probe.dylib"
        subprocess.run(["/usr/bin/clang","-std=c11","-Wall","-Wextra","-Werror","-dynamiclib",
                        "-I",root/"include",here/"probe.c","-lsqlite3","-o",probe],cwd=base,env=env,check=True)
        for i in range(int(count)):
            fixture=("aux","context")[i%2]
            dst = out / (fixture+"-"+str(i))
            dst.mkdir(mode=0o700)
            with tempfile.TemporaryDirectory(dir=base) as td, (dst/"process.log").open("x") as log:
                work=Path(td)
                cmd=[sys.executable,"-B",here/"trial.py",dst,probe,key,fixture,"control","limited"]
                with subprocess.Popen(cmd,cwd=work,env=environment(work),stdin=subprocess.DEVNULL,
                                      stdout=log,stderr=subprocess.STDOUT) as p:
                    # 仅向刚创建且仍在运行的子进程请求原生堆栈，保留采样开销和失败。
                    time.sleep(.12)
                    assert p.poll() is None
                    with (dst/"sampler.log").open("x") as sample:
                        s=subprocess.run(["/usr/bin/sample",str(p.pid),"1","3","-mayDie","-file",dst/"stacks.txt"],
                            stdout=sample,stderr=subprocess.STDOUT,stdin=subprocess.DEVNULL,cwd=work,env=env,timeout=18)
                    rc=p.wait(timeout=38)
                    if s.returncode or not (dst/"stacks.txt").exists():
                        raise RuntimeError("当前系统未允许采样，原测试结果保留")
            r=json.loads((dst/"observation.json").read_text())
            with (dst/"timeline.csv").open() as f: timeline=list(csv.DictReader(f))
            points=[(x["operation"], float(x["start_us"])/1000) for x in timeline
                    if x["operation"] in ("chat.commit","model.request","turn.start","turn.end","tool.start")]
            print(dst.name,now(),"load",os.getloadavg()[0],"exit",rc,"http",len(r.get("requests",[])),
                  "captured",r.get("captured"),points,flush=True)
            if rc or not r.get("captured"):
                failed.append(dst.name)
    assert first==hashes(inputs)
    print("FAILED",failed,flush=True)
    return int(bool(failed))


if __name__=="__main__":
    sys.exit(run())
