"""只核对缺失身份时的负向入口。没有真实目标、终端回答、密钥或可运行的模型。"""
import argparse
from collections import Counter
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fixture import BASE, QUEUE, check, digest, isolated

HERE = Path(__file__).resolve().parent
REPORT = BASE / "reports/q21/parity"
CLI = BASE / "dunlin-command/src"
COMMANDS = HERE / "commands.txt"
OPTS = {"--revision": 1, "--stdin": 0, "--chat-permissions": 0, "--terminal-approval": 0, "--ptc-only": 0,
        "--local-knowledge": 0, "--compat-assets": 1, "--persistent-shell": 0,
        "--reference": 2, "--reinclude": 2, "--project-inbox": 0}


def word(args):
    index = 0
    while args[index].startswith("--"):
        index += 1 + OPTS[args[index]]
    check(all(not x.startswith("--") for x in args[index:]), "选项必须置前")
    return args[index]


def examples(body):
    group = None
    seen = set()
    for line in body.splitlines():
        if not line or line.startswith("#"):
            continue
        if line.startswith("[") and line.endswith("]"):
            group = line[1:-1]
            continue
        parts = line.split()
        os_name = parts.pop(0)[1:] if parts[0].startswith("@") else "both"
        cmd = word(parts)
        check(os_name in ("both", "mac", "linux") and group and re.fullmatch("[a-z][-a-z]+", cmd), line)
        check(line not in seen and not {"--desktop-data", "--identity"} & set(parts), line)
        seen.add(line)
        yield (os_name, group, cmd, " ".join(parts))


def groups(registry):
    # 只用于审计顺序与遮蔽。真正的命令参数、身份和服务效果另行运行。
    entries = re.findall(r"\{\{([^}]+)\},\s*cli_(\w+)_help,\s*cli_(\w+)_update\}", registry)
    check(entries and len(entries) == registry.count("_update}"), "无法完整解析分组")
    for names, help_name, fn in entries:
        check(help_name == fn and '#include "desktop_' + fn + '.inc"' in registry, "帮助和分派错组 " + fn)
        yield fn, re.findall(r'"([-a-z]+)"', names)


def dispatch(cmd, group, registry):
    if cmd in ("chat", "attachment-send", "queue-send"):
        return "direct" if cmd == "chat" else "delivery"
    for name, prefixes in groups(registry):
        if any(cmd.startswith(x) and cmd != x if x.endswith("-") else cmd == x for x in prefixes):
            return name
    return group if group in ("task", "edit", "view", "direct") else "unwired"


def help_mentions(help_text, name):
    if name.startswith("preferences-"):
        return ("preferences- is an alias for settings-" in help_text and
                help_mentions(help_text, name.replace("preferences-", "settings-")))
    if name.startswith("knowledge-memory-") and name[17:] in ("get", "read", "search", "remove"):
        if "knowledge-memory-list / -get / -search / -read / -remove" in help_text:
            return True
    return re.search(r"(?<![-a-z])" + re.escape(name) + r"(?![-a-z])", help_text) is not None


def sample(cli, base, entry, help_text, terminal):
    os_name, group, name, spec = entry
    missing = base / "no-desktop"
    # 只接受本脚本刚创建的私有目录中不存在的子路径。即使初始化操作也必须在打开目录时失败。
    check(not os.path.lexists(missing) and base.resolve() == Path.cwd(), "缺失目录前置条件异常")
    values = dict(HASH="a"*64, SHORT="b"*32, GOAL="goal-"+"c"*32, UUID=QUEUE)
    args = [values.get(x, x.replace("ABS", str(base / "absent"))) for x in spec.split()]
    check(word(args) == name, spec)
    argv = [str(cli), "--desktop-data", str(missing), "--identity", "local" if name == "identity-init" else "absent"]
    if name not in ("chat", "owner", "review"):
        argv.append("--json")
    pair = os.openpty() if terminal else None
    try:
        stdin = pair[1] if terminal and "--stdin" not in args else None
        p = subprocess.run(argv + args, timeout=5, stdin=stdin,
                           input=(b"{}" if "--stdin" in args else b"") if stdin is None else None,
                           stdout=subprocess.PIPE, stderr=pair[1] if pair else subprocess.PIPE)
        err = p.stderr
        if pair:
            os.set_blocking(pair[0], False)
            try:
                err = os.read(pair[0], 65536)
            except BlockingIOError:
                err = b""
    finally:
        if pair:
            for fd in pair:
                os.close(fd)
    check(not os.path.lexists(missing), "命令意外创建数据根")
    output = (p.stdout or err).decode()
    check(str(base) not in output, "错误输出包含隔离路径")
    if output.startswith("{"):
        obj = json.loads(output)
        check(obj.get("status") == "error", "预期拒绝")
        note = obj["text"]
    elif output.rstrip() == help_text.rstrip() or output.startswith("Dunlin Command\nUsage:"):
        note = "usage"
    else:
        note = output.strip()
    if p.returncode == 69 and re.search(r"identity|initialization requires", note, re.I):
        state = "identity"
    elif name == "review" and p.returncode == 69 and note.strip() == "Native desktop owner unavailable.":
        state = "owner"
    elif p.returncode == 64 and ("terminal" in note or name == "queue-withdraw" and not terminal):
        state = "terminal"
    else:
        state = "unexpected"
    return dict(exit_code=p.returncode, boundary=state, reason=note[:240])


def run(cli, report, platform_name):
    manifest = COMMANDS.read_text()
    registry = (CLI / "desktop_features.inc").read_text()
    rows = list(examples(manifest))
    with isolated() as base:
        help_text = subprocess.check_output([str(cli), "--help"], timeout=10).decode()
        check("Desktop SDK:" in help_text, "缺少 Desktop SDK")
        report.update(help_sha256=digest(help_text.encode()), help=help_text)
        for entry in rows:
            target, group, name, spec = entry
            if target not in ("both", platform_name):
                continue
            current = dispatch(name, group, registry)
            row = dict(group=group, command=name, spec=spec, route=current,
                       help=help_mentions(help_text, name), status="unverified")
            report["rows"].append(row)
            row["pipe"] = first = sample(cli, base, entry, help_text, False)
            end = first["boundary"]
            # 只改变终端类型，不输入任何确认。无控制终端时，部分命令会继续拒绝。
            if end == "terminal":
                row["pty"] = second = sample(cli, base, entry, help_text, True)
                end = second["boundary"]
            if current != group or not row["help"] or end == "unexpected":
                row["status"] = "fail"
    check(manifest == COMMANDS.read_text() and registry == (CLI / "desktop_features.inc").read_text(),
          "探测期间命令表有变动")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    parser.add_argument("tag")
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)
    check(re.fullmatch("[a-zA-Z0-9_-]+", args.tag) and sys.platform in ("darwin", "linux"), "标签或平台不合法")
    folder = REPORT / "routes"
    check(folder.resolve() == folder, "目录不得有链接")
    folder.mkdir(parents=True, exist_ok=True, mode=0o700)
    report = dict(observed_at=datetime.now(timezone.utc).isoformat(), binary=str(args.cli), system=platform.system(),
                  python=platform.python_version(), machine=platform.machine(), binary_sha256=digest(cli.read_bytes()),
                  inputs={str(f.relative_to(BASE)): digest(f.read_bytes()) for f in
                          [COMMANDS, HERE/"routing.py", HERE/"fixture.py", CLI/"desktop_features.inc",
                           CLI/"main.c", CLI/"desktop_options.inc"]}, rows=[], errors=[])
    with (folder / (args.tag + ".json")).open("x") as stream:
        try:
            run(cli, report, "mac" if sys.platform == "darwin" else "linux")
            check(digest(cli.read_bytes()) == report["binary_sha256"], "二进制变化")
        except Exception as exc:
            report["errors"].append([type(exc).__name__, str(exc)])
        report["counts"] = dict(Counter(r["status"] for r in report["rows"]))
        report["exit_code"] = 2 if report["errors"] else int(bool(report["counts"].get("fail")))
        json.dump(report, stream, ensure_ascii=False, indent=2)
        stream.write("\n")
    print(report["counts"], report["errors"])
    for row in report["rows"]:
        if row["status"] == "fail":
            print(row["command"], row["route"], row["help"], row.get("pty", row["pipe"])["reason"])
    return report["exit_code"]


if __name__ == "__main__":
    sys.exit(main())
