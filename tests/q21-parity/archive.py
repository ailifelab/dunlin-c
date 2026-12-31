"""按构建标签只追加可复验输入，发生变化的源码绝不标记为该次构建。"""
import argparse
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from routing import BASE, REPORT, check, digest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build")
    parser.add_argument("tag")
    opt = parser.parse_args()
    check(all(re.fullmatch(r"[A-Za-z0-9_-]+", name) for name in (opt.build, opt.tag)), "异常标签")
    src = BASE / ".tmp/q21-parity" / opt.build
    out = REPORT / "inputs" / opt.build
    check(src.resolve() == src and out.resolve() == out, "目录不能是链接")
    routes, runs, edges = [(REPORT / name / (opt.tag + ".json")) for name in ("routes", "runs", "edges")]
    inputs = [routes, runs, edges, src / "build.json", src / "build.log"]
    meta = json.loads(inputs[3].read_text())
    expected = {}
    for file in (routes, runs, edges):
        data = json.loads(file.read_text())["inputs"]
        for key, sha in (data.items() if isinstance(data, dict) else ((it["path"], it["sha256"]) for it in data)):
            check(expected.setdefault(key, sha) == sha, "证据对应不同输入 " + key)
    for key, sha in {**expected, **meta["outputs"]}.items():
        f = src / "dispatch" / Path(key).name if key.startswith("dunlin-command/src/") else BASE / key
        check(f.resolve() == f and BASE in f.parents and digest(f.read_bytes()) == sha, "输入已变化 " + key)
        if key.startswith(("tests/q21-parity/", "dunlin-command/src/")):
            inputs.append(f)
    inputs.append(Path(__file__).with_name("build.py"))
    out.mkdir(mode=0o700, parents=True)
    checksums = {}
    for f in inputs:
        if f.parent not in [x.parent for x in (routes, runs, edges)]:
            data = f.read_bytes()
            f = out / f.name
            with f.open("xb") as handle:
                handle.write(data)
        checksums[str(f.relative_to(REPORT))] = digest(f.read_bytes())
    with (out / "evidence.json").open("x") as handle:
        json.dump(dict(tag=opt.tag, files=checksums), handle, indent=2)
        handle.write("\n")
    print(out, len(checksums))


if __name__ == "__main__":
    main()
