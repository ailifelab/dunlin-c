"""补测并行新增的入口。合成身份下永不接受确认，刷新只给不支持的虚拟模型。"""
import argparse
import datetime
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from fixture import Seed, check, digest, isolated
from routing import REPORT, examples, sample
from probe import diff, fingerprint, snapshot
from cases import FORBIDDEN

MORE = HERE / "more.txt"
ID = "b"*32
NODE = dict(id="doc", kind="document", revision=1, scope="global", scopeID="")
CHUNK = dict(NODE, id="doc:chunk:0", kind="chunk")
PART = dict(type="partOf", hasMore=False, hostLimit=100, hostLimitReached=False)
READS = {
    "knowledge-graph-get doc": NODE,
    "knowledge-graph-get doc:chunk:0": CHUNK,
    "knowledge-graph-neighbors doc:chunk:0 partOf": dict(CHUNK, rows=[NODE], **PART),
    "knowledge-graph-neighbors doc:chunk:0 partOf 1": dict(CHUNK, rows=[NODE], **PART),
    "knowledge-graph-neighbors doc partOf 1": dict(NODE, rows=[], **PART),
    "helper-list": {"helpers": []},
    "command-environment-status": None,
}


def checks(system):
    for spec, expected in READS.items():
        if system != "Darwin" and spec.startswith("command-"):
            continue
        yield spec, "local", False, 0, expected
        yield spec, "other", False, 69, "identity"
    yield "knowledge-graph-get absent", "local", False, 1, "knowledge"
    yield "knowledge-graph-neighbors doc partOf 101", "local", False, 64, "invalid"
    yield "knowledge-graph-neighbors doc:chunk:0 partOf 1 " + "a"*64, "local", False, 1, "cursor"
    yield "helper-show " + ID, "local", False, 1, "helper"
    for action in ("helper-run", "helper-cancel"):
        yield "--revision 1 " + action + " " + ID, "local", True, 1, "helper"
    if system == "Darwin":
        yield "profile-pricing-refresh m", "local", False, 64, "revision"
        yield "--revision 1 profile-pricing-refresh m", "local", False, 64, "terminal"
        yield "--revision 1 profile-pricing-refresh m", "local", True, 1, "unavailable"


def capture(cli, lib, data):
    system = data["system"]
    with isolated() as base:
        help_text = subprocess.check_output([str(cli), "--help"], timeout=5).decode()
        data["help_sha256"] = digest(help_text.encode())
        for entry in examples(MORE.read_text()):
            target, group, cmd, spec = entry
            if target not in ("both", "mac" if system == "Darwin" else "linux"):
                continue
            row = dict(spec=spec, pipe=sample(cli, base, entry, help_text, False))
            # 此三项有显式终端条件。即使第一次只有用法提示，仍须保留原拒绝再独立核对终端。
            if cmd in ("helper-run", "helper-cancel", "profile-pricing-refresh"):
                row["pty"] = sample(cli, base, entry, help_text, True)
            data["routes"].append(row)
        seed = Seed(base, lib)
        with seed.writer():
            for spec, identity, tty, _, _ in checks(system):
                before = snapshot(base)
                args = [str(cli), "--json", "--desktop-data", str(seed.root), "--identity", identity, *spec.split()]
                pair = os.openpty() if tty else None
                try:
                    proc = subprocess.run(args, stdout=subprocess.PIPE, timeout=6,
                                          stdin=pair[1] if tty else subprocess.DEVNULL,
                                          stderr=pair[1] if tty else subprocess.PIPE)
                    if tty:
                        os.set_blocking(pair[0], False)
                        try:
                            err = os.read(pair[0], 16384)
                        except BlockingIOError:
                            err = b""
                    else:
                        err = proc.stderr
                finally:
                    if pair:
                        for fd in pair:
                            os.close(fd)
                check(not err and proc.stdout.count(b"\n") == 1, "输出通道异常 " + spec)
                raw = proc.stdout.decode()
                value = json.loads(raw)
                check(not any(k in raw or k in json.dumps(value, ensure_ascii=False)
                              for k in FORBIDDEN + [str(base)]), "越界输出 " + spec)
                data["cases"].append(dict(spec=spec, identity=identity, tty=tty, reply=value,
                                          exit_code=proc.returncode, stdout_sha256=digest(proc.stdout),
                                          changes=diff(before, snapshot(base))))


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("cli", type=Path)
    args.add_argument("library", type=Path)
    args.add_argument("tag")
    opt = args.parse_args()
    cli, lib = opt.cli.resolve(strict=True), opt.library.resolve(strict=True)
    check(re.fullmatch("[A-Za-z0-9_-]+", opt.tag), "标签错误")
    out = REPORT / "extra" / (opt.tag + ".json")
    check(out.resolve() == out, "拒绝链接")
    out.parent.mkdir(mode=0o700, exist_ok=True)
    inputs = [cli, lib, HERE/"capture.py", MORE]
    with out.open("x") as stream:
        data = dict(system=platform.system(), machine=platform.machine(), inputs=list(map(fingerprint, inputs)),
                    observed=datetime.datetime.now(datetime.timezone.utc).isoformat(), cases=[], routes=[], errors=[])
        try:
            capture(cli, lib, data)
            check(data["inputs"] == list(map(fingerprint, inputs)), "测试中输入变化")
        except Exception as exc:
            data["errors"].append([type(exc).__name__, str(exc)])
        json.dump(data, stream, ensure_ascii=False, indent=2)
    print(out, len(data["routes"]), len(data["cases"]), data["errors"])
    return 2 if data["errors"] else 0


if __name__ == "__main__":
    sys.exit(main())
