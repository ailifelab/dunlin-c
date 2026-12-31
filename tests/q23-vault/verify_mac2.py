"""先对照主线程给定的原包和 SDK 指纹，路径不匹配时拒绝执行。"""
import hashlib
import json
import os
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[2]
lead = root/"reports/q23/lead"
app = Path(os.environ["APP"])/"Contents"
cli = Path(os.environ["CLI"])
sdk = Path(os.environ["SDK"])
debug = app/"MacOS/Dunlin Copilot.debug.dylib"
work = root/"reports/q23/vault/.work"
assert __debug__ and sys.platform == "darwin" and work == Path(os.environ["VWORK"]).resolve()
assert Path(os.environ["HOME"]).resolve() == work/"home" and Path(os.environ["TMPDIR"]).resolve() == work/"tmp"
assert sdk == root/"build/q23-c/libdunlin-test.dylib" and cli == app/"MacOS/dunlin"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify():
    for name, base, count in [("mac2", app, 4), ("sdk3", root, 1)]:
        ready = (lead/(name+".ready")).read_text()
        entries = re.findall(r"^([0-9a-f]{64})  (.+)$", ready, re.M)
        assert len(entries) == count
        for expected, filename in entries:
            path = base/filename
            assert path.is_relative_to(base) and digest(path) == expected, path
            print("PASS", expected, path)
    before, after = (lead/"mac2-before.json"), (lead/"mac2-after.json")
    inputs = json.loads(before.read_text())
    # 构建后清单单独多出一份其他组测试。精确锁定此差异，原 3219 项必须逐项一致。
    addition = {"tests/q23-timeout/compat.py": "3384fe5fa9cc6c1bcb63f58d6075858eb9c1abebd7949cbfbb529ad9d2f21999"}
    assert len(inputs) == 3219 and not (inputs.keys() & addition.keys())
    assert dict(inputs, **addition) == json.loads(after.read_text())
    print("DIFF exact addition only", addition)
    print("PASS mac2 before/after", len(inputs), digest(before), digest(after))
    paths = [s.split("  ",1)[1] for s in (root/"reports/q23/vault/fix/start.sha256").read_text().splitlines()]
    paths += [s for s in (root/"reports/q23/vault/inputs.sha256").read_text().splitlines()
              if "dunlin-command/" in s or "modules/" in s or "desktop/" in s or "dunlin-copilot/" in s]
    for filename in sorted({s.split("  ")[-1] for s in paths}):
        if filename.startswith(("tests/","build/")):
            continue
        actual = digest(root/filename)
        print("INPUT", filename, actual, "pinned" if inputs.get(filename) == actual else "not in pin or changed")
        if filename in inputs:
            assert inputs[filename] == actual, filename


if __name__ == "__main__":
    verify()
