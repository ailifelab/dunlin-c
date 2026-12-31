"""用主线全量重编的 Xcode 原位库或 SDK 串行执行独立故障对照。"""
import argparse
import itertools
import json
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
from original import ROOT, OUT, LIBS, INPUTS, candidate, environment, hashes, now, output, save

HERE = Path(__file__).resolve().parent
CASES = ["-".join(row) for row in itertools.product(
    ("context", "aux"), ("control", "sync", "lock", "wire", "gil", "callback", "measure", "pressure"),
    ("limited", "default"))]
INPUT_CASES = [fixture + "-input-" + policy for fixture in ("context", "aux") for policy in ("limited", "default")]


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name")
    parser.add_argument("--library", choices=LIBS, default="mac2")
    parser.add_argument("--case", choices=CASES + INPUT_CASES, action="append")
    args = parser.parse_args()
    selected = args.case or CASES
    assert len(set(selected)) == len(selected)
    inputs = [*candidate(args.library), *INPUTS, HERE / "probe.c", HERE / "trial.py", HERE / "original.py", HERE / "run.py",
              ROOT / "tests/q22-timeout/storage_probe.c", ROOT / "tests/q22-deadline/drive.py",
              ROOT / "include/dunlin/hooks.h"]
    dest = output(args.name)
    manifest = dict(start=now(), library=args.library, inputs=hashes(inputs), python=sys.version,
                    platform=platform.platform(), command=[sys.executable, "-B", *sys.argv], selected=selected)
    runs = {}
    with tempfile.TemporaryDirectory(dir=OUT / ".work") as directory:
        folder = Path(directory)
        env = environment(folder)
        probe = folder / "probe.dylib"
        cmd = ["/usr/bin/clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-dynamiclib", "-I",
               str(ROOT / "include"), str(HERE / "probe.c"), "-lsqlite3", "-o", str(probe)]
        with (dest / "build.log").open("x") as log:
            print(cmd, file=log, flush=True)
            for command in (["/usr/bin/clang", "--version"], cmd):
                subprocess.run(command, env=env, cwd=folder, stdout=log, stderr=subprocess.STDOUT, check=True)
        manifest["probe"] = hashes([probe])
        save(dest / "inputs.json", manifest)
        for case in selected:
            out = dest / case
            out.mkdir(mode=0o700)
            with tempfile.TemporaryDirectory(dir=folder) as scratch:
                cwd = Path(scratch)
                argv = [sys.executable, "-B", str(HERE / "trial.py"), str(out), str(probe),
                        args.library, *case.split("-")]
                with (out / "process.log").open("x") as stream:
                    code = subprocess.run(argv, cwd=cwd, env=environment(cwd), stdout=stream,
                                          stderr=subprocess.STDOUT, timeout=50).returncode
            runs[case] = dict(command=argv, exit=code, observed=now())
            path = out / "observation.json"
            obs = json.loads(path.read_text()) if path.exists() else {}
            print(case, "raw exit", code, obs.get("result", {}).get("status"), "HTTP", len(obs.get("requests", [])),
                  "captured", obs.get("captured"), flush=True)
    stable = hashes(inputs) == manifest["inputs"]
    save(dest / "results.json", dict(stable=stable, runs=runs, end=now()))
    return int(not stable or any(row["exit"] for row in runs.values()))


if __name__ == "__main__":
    sys.exit(run())
