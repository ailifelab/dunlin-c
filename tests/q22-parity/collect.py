"""按真实二进制核验参数路由与隔离库回包。没有模型、可用账号或授权回答。"""
import argparse
from collections import Counter
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from base import (HERE, Seed, check, dependencies, digest, entry, executables,
                  isolated, owned, probe, routing, save, specs, tag, timestamp, trace)


def routes(cli, report):
    with isolated() as root:
        help_text = subprocess.check_output([str(cli), "--help"], timeout=8).decode()
        check("Desktop SDK:" in help_text, "不是桌面版")
        report["help"] = help_text
        report["help_sha256"] = digest(help_text.encode())
        for row in specs():
            _, group, word, spec = row
            item = dict(group=group, command=word, spec=spec)
            report["rows"].append(item)
            item["pipe"] = first = routing.sample(cli, root, row, help_text, False)
            if first["boundary"] == "terminal" or word in ("helper-run", "helper-cancel", "profile-pricing-refresh"):
                item["pty"] = routing.sample(cli, root, row, help_text, True)
    report["ends"] = dict(Counter(r.get("pty", r["pipe"])["boundary"] for r in report["rows"]))


def collect(mode, folder, paths):
    inputs = paths + dependencies() + [HERE / "collect.py"]
    if mode == "more":
        inputs.append(HERE / "extra.py")
    data = dict(entry(inputs), rows=[], cases=[], errors=[])
    target = folder / (mode + ".json")
    check(not target.exists(), "旧证据受保护")
    try:
        if mode == "routes":
            routes(paths[0], data)
        elif mode == "reads":
            with isolated() as root:
                probe.run(paths[0], Seed(root, paths[1]), data)
        elif mode == "more":
            from extra import capture
            capture(paths[0], paths[1], data)
        check(data["inputs"] == trace(inputs), "运行期间程序、SDK 或采集输入有变")
    except Exception as error:
        data["errors"].append([type(error).__name__, str(error)[:300]])
    failed = [c["spec"] for c in data["cases"] if c.get("status") == "fail"]
    failed += [r["spec"] for r in data["rows"] if r.get("pty", r["pipe"])["boundary"] == "unexpected"]
    data.update(end=timestamp(), failed=failed, exit=2 if data["errors"] else int(bool(failed)))
    save(target, data)
    print(mode, len(data["rows"]), len(data["cases"]), data.get("ends"), failed[:12], data["errors"][:4])
    return data["exit"]


if __name__ == "__main__":
    a = argparse.ArgumentParser(description=__doc__)
    a.add_argument("tag")
    a.add_argument("mode", choices=["routes", "reads", "more"])
    a.add_argument("--cli")
    a.add_argument("--sdk")
    args = a.parse_args()
    raise SystemExit(collect(args.mode, owned(tag(args.tag)), executables(args.cli, args.sdk)))
