"""在 raw14 不变的条件下复核并行新增入口、原来全部参数及 GUI 调用。"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import sys
import tarfile

ROOT = Path(__file__).resolve().parent
sys.path[:0] = [str(ROOT.parent), str(ROOT)]
from artifacts import verify_archive
from capture import MORE, checks
from check import documents, file_hashes, verify_saved, words
from evidence import verify_routes, verify_edges, verify_reads, boundary
from routing import BASE, CLI, HERE, COMMANDS, REPORT, check, digest, dispatch, examples, help_mentions
from source import (PINNED, MATRIX, Locator, chains, command_paths, discover, entry_path,
                    features_from_tree, gui_calls, matrix, rel, reverse_check, source)

BUILD = "delta6"
FOLDER = REPORT / "inputs" / BUILD
TAG = BUILD + "-a"
CHANGES = ROOT / "changes.psv"
SERVICES = ROOT / "services.txt"
OUTPUT = REPORT / "latest.json"


def read(path):
    return json.loads(path.read_text())


def restore():
    base = verify_archive(PINNED)
    manifest = read(FOLDER / "changed.json")
    keep = manifest["unchanged"]
    check(all(base["files"].get(k) == v for k, v in keep.items()), "基础快照已变化")
    for f in list(PINNED):
        if rel(f) not in keep:
            del PINNED[f]
    pack = FOLDER / "changed.tar.xz"
    check(digest(pack.read_bytes()) == manifest["sha256"], "差异包摘要不符")
    seen = {}
    with tarfile.open(pack, "r|xz") as t:
        for item in t:
            k = item.name
            check(k not in seen and k not in keep and item.isfile() and k in manifest["additional"]
                  and not Path(k).is_absolute() and ".." not in Path(k).parts, "异常成员")
            data = t.extractfile(item).read()
            seen[k] = digest(data)
            if not k.startswith(".tmp/") and Path(k).suffix in (".md", ".inc", ".c", ".h", ".m", ".swift"):
                PINNED[BASE / k] = data
    check(seen == manifest["additional"], "差异包内容不一致")
    return {**keep, **seen}


def extra(data, registry, routing):
    check(not data["errors"] and all(data[k] == routing[k] for k in ("help_sha256", "machine", "system")),
          "增量运行未完成或平台不一致")
    system = data["system"]
    specs = [x for x in examples(MORE.read_text()) if x[0] in ("both", "mac" if system == "Darwin" else "linux")]
    check(len(data["routes"]) == len(specs), "增量入口数量异常")
    notes, observed = [], []
    for item, (_, group, name, spec) in zip(data["routes"], specs):
        check(item["spec"] == spec and help_mentions(routing["help"], name) and
              dispatch(name, group, registry) == group, "帮助、入口或参数不一致 " + spec)
        terminal = name in ("helper-run", "helper-cancel", "profile-pricing-refresh")
        check(("pty" in item) == terminal, "缺少独立终端观察")
        first = item["pipe"]
        check(first["boundary"] == boundary(first, name, False), "首次拒绝归类不符")
        if terminal:
            check(first["exit_code"] == 64, "非终端未拒绝")
            if first["boundary"] != "terminal":
                check(name in ("helper-run", "helper-cancel") and "helper-run|helper-cancel" in first["reason"],
                      "未知非终端拒绝")
                notes.append(name)
        last = item.get("pty", first)
        check(boundary(last, name, terminal) == last["boundary"] == "identity", "未达身份核对 " + spec)
        observed.append(dict(item, help=True, group=group, command=name, route=group, status="unverified"))
    expected = list(checks(system))
    check(len(data["cases"]) == len(expected), "增量回包缺失")
    positive = []
    for row, (spec, identity, tty, code, fields) in zip(data["cases"], expected):
        check((row["spec"], row["identity"], row["tty"], row["exit_code"]) == (spec, identity, tty, code)
              and row["changes"] == [], "参数、终端、状态或文件不符 " + spec)
        obj = row["reply"]
        check(digest((json.dumps(obj, ensure_ascii=False, separators=(",", ":"))+"\n").encode())
              == row["stdout_sha256"], "增量回包摘要异常 " + spec)
        if code:
            check(set(obj) == {"status", "text"} and obj["status"] == "error" and fields in obj["text"],
                  "未按预期拒绝 " + spec)
        else:
            positive.append(spec)
            if fields is None:
                local = obj["local"]
                good = local["available"] is True and local["reason"] is None and obj["backend"] == "local"
                bad = local["available"] is False and obj["backend"] == "unavailable" and local["reason"] in (
                    "helper_unavailable", "signature_invalid", "unsupported_host")
                check((good or bad) and set(local) == {"available", "reason"}, "执行环境信息异常")
                fields = dict(local=local, backend=obj["backend"])
            check(words(obj) == words(dict(fields, identity=identity)), "增量字段、类型或隐私异常 " + spec)
    return dict(calls=len(expected)+len(specs)+sum("pty" in r for r in observed), reads=positive,
                missing_terminal_reason=notes), observed


def tables():
    additions = {line[:3]: line for line in CHANGES.read_text().splitlines()}
    check(set(additions) == {"B05","B09","C08","D07","E06","F05","I02"}, "增量差距行有缺失")
    labels = "\n".join(p.read_text() for p in [HERE/"surfaces.txt", HERE/"surface-delta.txt", SERVICES])
    if PINNED:
        # 归档模式用两个批次的人工词表反向定位，现场模式仍从服务端扫描。
        PINNED[HERE/"surfaces.txt"] = labels.encode()
    source.cache_clear()
    loc = Locator()
    old = list(examples(COMMANDS.read_text()))
    new = list(examples(MORE.read_text()))
    registry = source(CLI / "desktop_features.inc")
    check(not discover(source(CLI/"main.c"), source(CLI/"desktop_options.inc"), registry,
                       features_from_tree(), old + new), "存在未注册的命令分组")
    lines = [additions.get(x[:3], x) for x in MATRIX.read_text().splitlines()]
    rows = matrix("\n".join(lines), old + new, loc)
    surfaces = reverse_check(labels, gui_calls(loc), rows)
    return rows, surfaces, registry, old, new


def collect():
    verify_saved(REPORT)
    sources = restore()
    build = read(FOLDER / "build.json")
    for k, v in build["inputs"].items():
        check(sources.get(k) == v, "编译输入不符 " + k)
    for k, v in build["outputs"].items():
        if k.endswith("/build.log"):
            check(digest((FOLDER / "build.log").read_bytes()) == v, "编译日志变化")
        else:
            check(sources.get(k) == v, "实测产物变化")
    items = [REPORT / name / (TAG + ".json") for name in ("routes", "runs", "edges", "extra")]
    routes, runs, edges, more = [read(p) for p in items]
    saved = read(FOLDER / "evidence.json")
    for k, v in saved["files"].items():
        check(digest((REPORT / k).read_bytes()) == v, "归档记录变化 " + k)
    check(routes["binary_sha256"] == sources[routes["binary"]] == runs["inputs"][0]["sha256"]
          and runs["inputs"][0]["path"] == routes["binary"] and runs["help"] == routes["help"], "命令版本不一致")
    expected = dict(routes["inputs"])
    for data in (runs, edges, more):
        check(all(data[k] == routes[k] for k in ("system", "machine", "help_sha256")) and
              data["inputs"][:2] == runs["inputs"][:2], "跨平台或混合批次")
        for obj in data["inputs"]:
            check(expected.setdefault(obj["path"], obj["sha256"]) == obj["sha256"], "运行输入版本不同")
    for k, v in expected.items():
        if k.startswith("tests/q21-parity/"):
            check((BASE / k).resolve() == (BASE / k) and digest((BASE / k).read_bytes()) == v, "探针变化 " + k)
        else:
            check(sources.get(k) == v, "命令或测试库错版 " + k)
    rows, surfaces, registry, old, new = tables()
    r = verify_routes(routes, registry, COMMANDS.read_text())
    read_only, controls = verify_reads(runs), verify_edges(edges)
    fresh, records = extra(more, registry, routes)
    observed = {r["spec"]:r for r in records}
    bars = {s.split(" ", 1)[1] if s.startswith("@") else s:i for i,s in
            enumerate(MORE.read_text().splitlines(), 1)}
    held = read_only["held_ok"] + controls["held_ok"] + fresh["reads"]
    fails = read_only["failed"] + (["--revision 1 provider-check p"] if controls["provider_exit"] else [])
    commands = command_paths(old, rows, registry, routes["rows"], dict(held_ok=held, failed=fails))
    for target, group, name, spec in new:
        check(name not in {e[2] for e in old}, "新增词与基线重复")
        row = observed.get(spec)
        commands.setdefault(name, dict(rows=[k for k,v in rows.items() if name in v["commands"]],
                                        examples=[], held=[s for s in held if s.split()[0]==name], blocked=[]))
        commands[name]["examples"].append(dict(spec=spec, group=group, target=target, dispatch=group,
            code=entry_path(group, name), line=bars[spec], observed=row.get("pty",row["pipe"])["boundary"] if row else "未测",
            help=row["help"] if row else None, route_then=group if row else None, state="unverified", supplement=rel(MORE)))
    inputs = items + [p for p in FOLDER.iterdir() if p.is_file()] + [p for p in ROOT.iterdir() if p.is_file()]
    inputs += [REPORT / "inventory.json"]
    return dict(version=2, parity="unverified", source_sha256=sources, input_sha256=file_hashes(inputs),
                categories=dict(Counter(r["kind"] for r in rows.values())), chains=chains(), matrix=rows,
                surfaces=surfaces, commands=dict(sorted(commands.items())), evidence=dict(tag=TAG, routes=r,
                read=read_only, edges=controls, extra=fresh, calls=r["calls"]+read_only["calls"]+controls["calls"]+
                fresh["calls"], held_ok=len(held), blocked=fails, binary=routes["binary_sha256"],
                library=runs["inputs"][1], system=runs["system"], machine=runs["machine"]))


def render(doc):
    pages = documents(doc)
    front = pages["MATRIX.md"].replace("COMMANDS.md", "PARAMETERS.md").replace("inventory.json", "latest.json")
    front = front.replace("B05 的增量及其他并行变动", "本表为 delta6。早期快照与当前验证边界")
    commands = pages["COMMANDS.md"]
    for row in doc["commands"].values():
        for case in row["examples"]:
            if "supplement" in case:
                start = "[`" + case["spec"] + "`](../../../"
                commands = commands.replace(start + rel(COMMANDS) + "#L", start + rel(MORE) + "#L")
    return {OUTPUT: words(doc), REPORT / "LATEST.md":front, REPORT / "PARAMETERS.md":commands}


def main():
    arg = argparse.ArgumentParser(description=__doc__)
    group = arg.add_mutually_exclusive_group()
    group.add_argument("--emit", action="store_true")
    group.add_argument("--live", action="store_true")
    group.add_argument("--tag", help="在保存原产物的本机复算新标签，需另跑 replay.py")
    arg.add_argument("--strict", action="store_true")
    opt = arg.parse_args()
    if opt.tag:
        check(re.fullmatch("[A-Za-z0-9_-]+", opt.tag), "标签无效")
        rows, calls, registry, old, new = tables()
        routes, data = [read(REPORT / k / (opt.tag + ".json")) for k in ("routes","extra")]
        check(data["inputs"][0]["sha256"] == routes["binary_sha256"] and
              data["inputs"][:2] == read(REPORT / "runs" / (opt.tag + ".json"))["inputs"][:2], "不同实测产物")
        for f in data["inputs"]:
            check(digest((BASE / f["path"]).read_bytes()) == f["sha256"], "增量输入变化")
        result = extra(data, registry, routes)[0]
        print(result)
        return int(bool(result["missing_terminal_reason"]) or opt.strict)
    doc = collect()
    results = render(doc)
    if opt.emit:
        check(not any(p.exists() for p in results), "已有报告，拒绝覆盖")
        for p, body in results.items():
            with p.open("x") as handle:
                handle.write(body)
    else:
        for p, body in results.items():
            check(p.read_text() == body, "交付表或证据变化 " + rel(p))
    e = doc["evidence"]
    print("批次", TAG, "操作", len(doc["matrix"]), "命令词", len(doc["commands"]), "形态",
          sum(len(r["examples"]) for r in doc["commands"].values()), "前端标识",len(doc["surfaces"]))
    print("真实调用", e["calls"], "持锁正向", e["held_ok"], "持锁限制", e["blocked"])
    print("未提示终端要求", e["extra"]["missing_terminal_reason"], "产品", doc["parity"])
    if opt.live:
        PINNED.clear()
        source.cache_clear()
        rows, calls, registry, old, new = tables()
        changed = [k for k,v in doc["source_sha256"].items() if not k.startswith((".tmp/","build/"))
                   and (not (BASE/k).is_file() or digest((BASE/k).read_bytes()) != v)]
        check(not changed and rows == doc["matrix"] and calls == doc["surfaces"],
              "工作树已有后续变动 " + str(changed))
    return int(opt.strict and doc["parity"] != "pass")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, KeyError, OSError, TypeError, IndexError, StopIteration) as ex:
        print("增量复核失败", type(ex).__name__, ex, file=sys.stderr)
        sys.exit(2)
