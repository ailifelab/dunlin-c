"""在新的隔离宿主里原位加载标记库，验证公开呈现函数的零执行和未知效果分支。"""
from pathlib import Path
import subprocess
import sys
import tempfile

from original import LIBS, OUT, ROOT, candidate, environment, hashes, now, output, save


def run(name, key):
    here = Path(__file__).resolve()
    source = here.with_name("receipt_probe.c")
    files = [*candidate(key), here, source, here.with_name("original.py"),
             ROOT / "include/dunlin/agent_presentation.h", ROOT / "include/dunlin/compact/agent.h",
             ROOT / "include/dunlin/compact/model.h"]
    before = hashes(files)
    dest = output(name)
    meta = dict(start=now(), library=key, inputs=before, command=[sys.executable, "-B", *sys.argv])
    with tempfile.TemporaryDirectory(dir=OUT / ".work") as tmp:
        cwd = Path(tmp)
        env = environment(cwd)
        exe = cwd / "receipt-probe"
        build = ["/usr/bin/clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "include"),
                 str(source), "-o", str(exe)]
        with (dest / "build.log").open("x") as log:
            print(build, file=log, flush=True)
            subprocess.run(build, cwd=cwd, env=env, check=True, stdout=log, stderr=subprocess.STDOUT)
        cmd = [str(exe), str(LIBS[key])]
        with (dest / "outcomes.tsv").open("x") as table, (dest / "process.log").open("x") as log:
            proc = subprocess.run(cmd, cwd=cwd, env=env, stdout=table, stderr=log, timeout=30)
        meta.update(compiler=build, host=hashes([exe]), argv=cmd, exit=proc.returncode,
                    end=now(), stable=before == hashes(files))
    save(dest / "manifest.json", meta)
    rows = [line.split("\t", 2) for line in (dest / "outcomes.tsv").read_text().splitlines()]
    assert meta["stable"] and len(rows) == len({row[0] for row in rows}) == 15
    failed = [row[0] for row in rows if row[1] == "fail"]
    assert all(row[1] in ("pass", "fail") for row in rows) and proc.returncode == int(bool(failed))
    print(key, "verified", len(rows), "failures", failed)
    return proc.returncode


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin":
        raise SystemExit("需要 macOS 并启用断言。")
    sys.exit(run(*sys.argv[1:]))
