"""在持有实测二进制和源码的宿主重算任一新标签，无需本机编译或既有归档。"""
import argparse
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from evidence import verify_edges, verify_reads, verify_routes
from routing import BASE, CLI, COMMANDS, REPORT, check, digest


def audit(tag):
    check(re.fullmatch("[a-zA-Z0-9_-]+", tag), "标签异常")
    logs = []
    for name in ("routes", "runs", "edges"):
        file = REPORT / name / (tag + ".json")
        check(file.resolve() == file, "非独立报告路径")
        data = json.loads(file.read_text())
        check(not data["errors"], name + " 运行未完成 " + str(data["errors"][:2]))
        logs.append(data)
    routes, runs, edges = logs
    meta = ("machine", "system", "help_sha256")
    for log in logs:
        check(all(log[key] == routes[key] for key in meta), "平台或帮助不一致")
    binary = Path(routes["binary"]).resolve(strict=True)
    check(digest(binary.read_bytes()) == routes["binary_sha256"], "二进制已变更")
    for file, sha in routes["inputs"].items():
        check(file.startswith(("tests/q21-parity/", "dunlin-command/src/")) and ".." not in Path(file).parts and
              digest((BASE / file).read_bytes()) == sha, "路由输入变化 " + file)
    check(runs["inputs"][:2] == edges["inputs"][:2], "二进制或夹具库不一致")
    for log in (runs, edges):
        check((BASE / log["inputs"][0]["path"]).resolve() == binary, "不同的实测文件")
        for item in log["inputs"]:
            file = BASE / item["path"]
            check(file.is_file() and digest(file.read_bytes()) == item["sha256"], "探针输入变化 " + str(file))
    check(routes["help"] == runs["help"], "帮助内容不一致")
    summary = verify_routes(routes, (CLI / "desktop_features.inc").read_text(), COMMANDS.read_text())
    reads = verify_reads(runs)
    examples = verify_edges(edges)
    result = dict(tag=tag, platform=routes["system"], machine=routes["machine"], routes=summary, reads=reads,
                  edges=examples, parity="unverified", exit_code=max(item["exit_code"] for item in logs))
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return result["exit_code"]


if __name__ == "__main__":
    arg = argparse.ArgumentParser(description=__doc__)
    arg.add_argument("tag")
    try:
        sys.exit(audit(arg.parse_args().tag))
    except (OSError, ValueError, TypeError, IndexError, KeyError, StopIteration) as exc:
        print("无法复算", type(exc).__name__, exc, file=sys.stderr)
        sys.exit(2)
