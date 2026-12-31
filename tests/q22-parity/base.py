"""仅限 macOS 的双向核查。复用 Q21 只读夹具，不调用旧采集器的主程序。"""
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OLD = HERE.parent / "q21-parity"
OUT = ROOT / "reports/q22/parity"
TEMP = ROOT / ".tmp/q22-parity"
CMD = ROOT / "dunlin-command/src"
APP = ROOT / "dunlin-copilot/macos/Sources/DunlinApp"
sys.path[:0] = [str(OLD), str(OLD / "delta")]
import fixture
from fixture import Seed, check, digest, isolated
import routing
import probe
import cases
import source

fixture.SCRATCH = TEMP
FIRST = ROOT / "reports/q21/mac/fx12-extra.log"
PRIOR = ROOT / "reports/q21/parity/latest.json"
LABELS = [OLD / "surfaces.txt", OLD / "surface-delta.txt", OLD / "delta/services.txt"]
ADDED = HERE / "forms.txt"


def relative(p):
    return str(p.relative_to(ROOT)) if p.is_relative_to(ROOT) else str(p)


def sha(p):
    with p.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def read(p):
    return json.loads(p.read_text())


def timestamp():
    return dt.datetime.now(dt.timezone.utc).isoformat(timespec="seconds")


def owned(folder):
    check(sys.platform == "darwin", "仅在 macOS 运行")
    check(folder.is_relative_to(OUT) and folder.resolve() == folder, "输出目录越界")
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    return folder


def save(path, data):
    check(path.parent.resolve() == path.parent and path.is_relative_to(OUT), "输出路径异常")
    with path.open("x", encoding="utf8") as stream:
        if isinstance(data, str):
            stream.write(data)
        else:
            json.dump(data, stream, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
            stream.write("\n")


def tag(value):
    check(re.fullmatch(r"[a-zA-Z0-9_-]{1,40}", value), "无效批号")
    return OUT / value


def executables(cli, sdk):
    # 包内入口可能只是启动器，固定主程序、实际实现及签名命令助手的字节。
    pairs = [x.split(" ", 1) for x in FIRST.read_text().splitlines()[:2]]
    tools = []
    for value, (expected, name) in zip([cli, sdk], pairs):
        path = (Path(value) if value else ROOT / name).resolve(strict=True)
        check(value or sha(path) == expected, "FX12 对照已变化，请显式指定本轮 --cli 和 --sdk")
        tools.append(path)
    host = tools[0].parent
    optional = [host / "Dunlin Copilot.debug.dylib", host / "Dunlin Copilot",
                host.parent / "Helpers/Dunlin Command.app/Contents/MacOS/dunlin"]
    return tools + [p for p in optional if p.is_file()]


def specs(new=True):
    inputs = [OLD / "commands.txt", OLD / "delta/more.txt"] + ([ADDED] if new else [])
    rows = list(routing.examples("\n".join(p.read_text() for p in inputs)))
    return [r for r in rows if r[0] in ("both", "mac")]


def trace(rows):
    return {relative(f): sha(f) for f in sorted(set(rows))}


def dependencies():
    return [OLD / p for p in ("commands.txt", "delta/more.txt", "fixture.py", "routing.py", "probe.py",
                              "references.py", "cases.py", "delta/capture.py", "boundaries.py", "source.py",
                              "matrix.psv", "delta/changes.psv")] + LABELS + [FIRST, PRIOR, HERE / "base.py", ADDED]


def entry(inputs):
    return dict(start=timestamp(), system=platform.system(), kernel=platform.release(),
                arch=platform.machine(), python=platform.python_version(), argv=sys.argv, inputs=trace(inputs))
