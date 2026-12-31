"""只读复核 Q21 双向审计。结构检查与产品可用性分开，--strict 对未闭环能力返回 1。"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from evidence import bundle
from artifacts import INDEX, PACK, verify_archive
from routing import BASE, HERE, REPORT, CLI, COMMANDS, check, digest, examples
from source import (Locator, MATRIX, PINNED, chains, command_paths, discover, features_from_tree, gui_calls,
                    matrix, rel, reverse_check, source)

TOPICS = dict(A="身份、会话和项目", B="写者、任务与授权", C="附件、排队、计划、目标和日程",
              D="协作、确认和辅助请求", E="模型、凭据、账号与偏好", F="知识与记忆", G="历史、回执和恢复",
              H="扩展、技能和出站 MCP", I="系统和宿主边界", J="Compact 独立入口", K="通用 SDK")
README = """# Command 与 Copilot 双向差距表

每行先看“差异与边界”，再按“复验”检查用户结果。点击端名下的符号可定位源文件和行号。命令名称对应 [逐参数表](COMMANDS.md)。本表所有结论限定在 [清单](inventory.json) 固定的工作树，历史样例另标批次。B05 的增量及其他并行变动见 [现场补记](LIVE.md)。

- **同链**表示找到了相应服务契约，未替代真实模型、GUI 操作、落盘或部署验收。
- **缺命令**从 GUI 向 Command 查漏。同一行的命令只表示最接近的入口。**命令独有**从反方向指出未找到等价的 GUI 用户控制面。
- **部分**指参数、范围、确认次数、读写时机或结果粒度不同。**分端**要求分开验 Swift 和 GTK。**接线**指单独存在模块但该次构建尚未接入。**分工**保留给对应负责人。
- **原生**为窗口与交互形式。**系统**需要本机授权或设备。**宿主**和 **Compact** 各自独立，**范围外**不进入本轮发布判断。横线表示本次没有确认对应入口。
- 一组动作可共用入口，链接定位代表调用。具体服务字面量、两端直接调用及逐文件位置见清单的 surfaces。事件、标识和基础设施不计用户操作。动态拼接与页面手势以人工追踪为准。

"""


def words(obj):
    return json.dumps(obj, ensure_ascii=False, sort_keys=True, indent=2) + "\n"


def file_hashes(paths):
    return {rel(f): digest(f.read_bytes()) for f in sorted(set(paths))}


def tagged(path, symbol, lineno):
    return "[`" + symbol.replace("|", "／") + "`](../../../" + path + "#L" + str(lineno) + ")"


def links(rows):
    return "<br>".join(tagged(item["file"], item["symbol"], item["line"]) for item in rows) or "—"


def documents(doc):
    out = README
    current = ""
    for code, item in doc["matrix"].items():
        if current != code[0]:
            current = code[0]
            out += "## " + current + "　" + TOPICS[current] + "\n\n"
            out += "| 编号与判断 | 操作与命令 | Swift | GTK | C 服务或边界 | 差异与边界 | 复验 |\n"
            out += "|---|---|---|---|---|---|---|\n"
        cmd = " ".join("`" + s + "`" for s in item["commands"]) or "—"
        refs = item["anchors"]
        out += "| " + " | ".join([code + " " + item["kind"], "**" + item["action"] + "**<br>" + cmd,
                                 links(refs["Swift"]), links(refs["GTK"]), links(refs["共享服务或边界"]),
                                 item["contract"], item["acceptance"]]) + " |\n"
    out += "\n## 需要跨文件复查的参数路径\n\n"
    for code, anchors in doc["chains"].items():
        out += "- " + code + "　" + links(anchors).replace("<br>", " → ") + "\n"
    brief = doc["evidence"]
    cmd = "# 逐参数核对\n\n"
    cmd += "命令来自人工样例和当前分派的双向校对。真机记录为 " + brief["tag"] + "。"
    cmd += "样例用占位符，只用于缺失身份。任何时候都不要把写入或联网样例替换成真实身份批量运行。"
    cmd += "目标 mac 为 macOS，linux 为 Ubuntu 专项，both 表示两端应分别执行。"
    cmd += "identity 与 owner 只代表到达拒绝，terminal 代表仍需前台终端，unexpected 表示边界异常。"
    cmd += "没有运行环境时标未测。\n\n"
    cmd += "入口列指当前路由，实测列来自指定二进制，可能早于源码。"
    cmd += "勾号仅表示该二进制的帮助出现了名称或明确别名。最后一列给同名持锁字段样例数与受阻样例数，不替代本行形态的正向验收。\n\n"
    cmd += "| 操作编号 | 目标 | 参数样例 | 当前入口及来源 | 帮助 | 实测路由与最远拒绝点 | 同名读到／受阻 |\n|---|---|---|---|---|---|---|\n"
    for key, item in doc["commands"].items():
        for case in item["examples"]:
            refs = links(case["code"])
            sample = tagged(rel(COMMANDS), case["spec"], case["line"])
            observed = (case["route_then"] or "—") + " / " + case["observed"]
            count = str(len(item["held"])) + "／" + str(len(item["blocked"]))
            cmd += "| " + " | ".join([" ".join(item["rows"]), case["target"], sample, case["dispatch"] + "<br>" +
                                     refs, {True: "✓", False: "缺", None: "—"}[case["help"]], observed, count]) + " |\n"
    return {"MATRIX.md": out, "COMMANDS.md": cmd}


def assessment(script, tests):
    controls = {}
    for name in ("plans", "collab", "history"):
        file = CLI / ("desktop_" + name + ".inc")
        body = source(file)
        controls[name] = dict(policy_field=bool(re.search(r'(?:->|\.)review_policy\b', body)),
                              terminal_review="desktop_terminal_review" in body)
    old = set(tests)
    now = set(x[3] for x in script)
    return dict(policy=controls, added_examples=sorted(now - old), historical_only=sorted(old - now))


def collect(tag, build, frozen=False):
    PINNED.clear()
    source.cache_clear()
    if frozen:
        pinned = verify_archive(PINNED)
        check(pinned["build"] == build, "复验包与指定批次不同")
    summary, samples, filed = bundle(tag, build)
    compiled = json.loads((REPORT / "inputs" / build / "build.json").read_text())["inputs"]
    if frozen:
        check(all(pinned["files"].get(path) == sha for path, sha in compiled.items()), "归档构建来源不一致")
        check(not summary["inputs_unavailable"], "缺少运行输入")
        summary["sources_changed"] = []
    locator = Locator()
    specs = list(examples(COMMANDS.read_text()))
    registry = source(CLI / "desktop_features.inc")
    pending = discover(source(CLI / "main.c"), source(CLI / "desktop_options.inc"), registry,
                       features_from_tree(), specs)
    rows = matrix(source(MATRIX), specs, locator)
    labels = source(HERE / "surfaces.txt")
    if not frozen:
        labels += "\n" + source(HERE / "surface-delta.txt")
    calls = reverse_check(labels, gui_calls(locator), rows)
    verified = dict(summary["read"])
    verified["held_ok"] = verified["held_ok"] + summary["edges"]["held_ok"]
    if summary["edges"]["provider_exit"] == 69:
        verified["failed"] = verified["failed"] + ["--revision 1 provider-check p"]
    index = command_paths(specs, rows, registry, samples, verified)
    paths = chains()
    markers = assessment([e for e in specs if e[0] in ("both", "mac" if summary["system"] == "Darwin"
                                                       else "linux")], [r["spec"] for r in samples])
    capture = REPORT / "inputs" / build / "evidence.json"
    if capture.is_file():
        saved = json.loads(capture.read_text())
        files = file_hashes(filed + [capture.with_name("build.py")])
        check(saved["tag"] == tag and
              {rel(REPORT / name): sha for name, sha in saved["files"].items()} == files, "归档目录或摘要不一致")
        filed += [capture.with_name("build.py"), capture]
    if frozen:
        filed.extend([INDEX, PACK, REPORT / "related-checks.json"])
    scripts = [p for p in HERE.iterdir() if p.suffix in (".py", ".psv", ".txt")]
    cli_files = {p for p in PINNED if p.parent == CLI and p.name.startswith("desktop_")} if frozen else set(CLI.glob("desktop_*"))
    inputs = set(locator.files) | cli_files | {CLI / "main.c"}
    modules = sorted(rel(p) for p in cli_files if p.suffix == ".inc")
    absent = [key for key in modules if key not in compiled]
    if frozen:
        check(not absent and not pending and not markers["added_examples"] and not markers["historical_only"],
              "固定审计未覆盖全部命令、模块或样例")
    for refs in paths.values():
        inputs.update(BASE / ref["file"] for ref in refs)
    for frontend in locator.front.values():
        inputs.update(frontend.values())
    inputs.update([BASE / "docs/command-copilot-matrix-20261220.md", BASE / "reports/qa20/REPORT.md"])
    inputs = sorted(p for p in inputs if frozen or p.is_file())
    # 哈希以扫描时文本及落盘字节双重核对，拒绝在同一表里拼接一次并发写入的前后两版。
    if frozen:
        versions = {rel(p): digest(PINNED[p]) for p in inputs}
    else:
        for p in inputs:
            check(source(p) == p.read_text(), "扫描期间源码有变动 " + rel(p))
        versions = file_hashes(inputs)
    counts = Counter(r["kind"] for r in rows.values())
    return dict(version=1, baseline="dev a4f3caa + shared tree", parity="unverified", evidence=summary,
                categories=dict(counts), source_only_groups=pending, review=markers, matrix=rows, commands=index,
                modules=modules, uncompiled=absent, surfaces=calls, chains=paths, source_sha256=versions,
                checker_sha256=file_hashes(scripts),
                evidence_sha256=file_hashes(filed))


def verify_saved(folder):
    inventory = folder / "inventory.json"
    check(folder.resolve() == folder and inventory.is_file() and inventory.resolve() == inventory, "无可核验的清单")
    stored = json.loads(inventory.read_text())
    for key in ("evidence_sha256", "checker_sha256"):
        for path, sha in stored[key].items():
            f = BASE / path
            check(f.resolve() == f and BASE in f.parents and ".." not in Path(path).parts and
                  f.is_file() and digest(f.read_bytes()) == sha, "清单输入缺失或变化 " + path)
    for name, text in documents(stored).items():
        check((folder / name).read_text() == text, "人工表与清单不同 " + name)
    return stored


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", default="raw14-a")
    parser.add_argument("--build", default="raw14")
    parser.add_argument("--emit", action="store_true", help="仅首次生成，绝不覆盖已有报告")
    parser.add_argument("--verify", action="store_true", help="从复验包、原始回包和参数表逐项重算已交付清单")
    parser.add_argument("--live", action="store_true", help="校对当前树与清单，列出并行改动，漂移返回 2")
    parser.add_argument("--strict", action="store_true", help="任何未闭环或已知差距均返回 1")
    opt = parser.parse_args()
    check(sum((opt.emit, opt.verify, opt.live)) <= 1, "同时只能选择一种校对模式")
    stored = verify_saved(REPORT) if opt.verify or opt.live else None
    doc = collect(opt.tag, opt.build, frozen=opt.verify or opt.emit)
    if stored is not None:
        if opt.live:
            for path in (INDEX, PACK, REPORT / "related-checks.json"):
                doc["evidence_sha256"][rel(path)] = digest(path.read_bytes())
        if words(stored) != words(doc):
            diff = sorted(k for k in stored.keys() | doc.keys() if stored.get(k) != doc.get(k))
            changes = sorted(k for k in stored["source_sha256"].keys() | doc["source_sha256"].keys()
                             if stored["source_sha256"].get(k) != doc["source_sha256"].get(k))
            raise ValueError("清单已过期或不一致 " + str(diff) + " " + str(changes[:12]))
    if opt.emit:
        reports = {"inventory.json": words(doc), **documents(doc)}
        check(REPORT.resolve() == REPORT and not any((REPORT/n).exists() for n in reports), "已有报告，不覆盖")
        for name, body in reports.items():
            with (REPORT / name).open("x", encoding="utf-8") as handle:
                handle.write(body)
    meta = doc["evidence"]
    print("结构与原始证据一致。产品结论", doc["parity"])
    print("操作", len(doc["matrix"]), "命令词", len(doc["commands"]), "前端标识", len(doc["surfaces"]))
    print("仅源码分组", doc["source_only_groups"], "编译后变化的源码", meta["sources_changed"])
    print("构建证据当前缺失", meta["inputs_unavailable"], "分派", meta["routes"])
    print("持锁受限", meta["read"]["failed"], "无鉴权检查", meta["edges"]["provider_exit"])
    print("独立首查落盘", meta["edges"]["writes"], "图片", meta["edges"]["image_refusal"])
    print("审批字段索引", doc["review"]["policy"])
    return int(opt.strict and doc["parity"] != "pass")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, TypeError, IndexError, KeyError, StopIteration) as exc:
        print("复核失败", type(exc).__name__, exc, file=sys.stderr)
        sys.exit(2)
