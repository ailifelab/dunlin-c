"""隔离只读实验。退出 1 保留持锁读不到的项目，退出 2 表示断言或探测环境异常。"""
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
from fixture import BASE, Seed, check, digest, isolated
from cases import FORBIDDEN, INVALID, OFFLINE, PRIVATE, QUERIES, views
from references import compare


def fields_are(data, expected):
    for key, wanted in expected.items():
        value = data
        for part in key.split("."):
            value = value[int(part)] if isinstance(value, list) else value[part]
        check(type(value) is type(wanted) and value == wanted, "字段不符 " + key)


def snapshot(root):
    # SQLite 读者会更新共享锁位。排除临时共享内存，保留数据库、WAL、项目文件和其它持久物。
    return {str(p.relative_to(root)): digest(p.read_bytes()) for p in sorted(root.rglob("*"))
            if p.is_file() and not p.name.endswith("-shm")}


def diff(a, b):
    return sorted(k for k in a.keys() | b.keys() if a.get(k) != b.get(k))


def validate_result(spec, reply, code, expected):
    if code:
        check(reply.get("status") == "error" and reply.get("text"), "缺错误信息")
        return
    check(reply.get("identity") == "local", "错误身份")
    fields_are(reply, expected)
    if spec.startswith("draft "):
        check(re.fullmatch("[0-9a-f]{64}", reply["etag"]), "草稿摘要无效")
    if spec.startswith("attachment-list "):
        check(reply["singleID"] == reply["items"][0]["id"] and
              re.fullmatch("[0-9a-f]{64}", reply["revision"]), "附件版本无效")
    if spec.startswith("queue-list buffer"):
        check(set(reply["items"][0]) == {"id", "receipt", "version", "attachmentCount", "bytes"}, "队列越界")
    if spec.startswith("account-status "):
        check(reply["providerID"] == spec.split()[1] + "-account", "账号路由异常")
    if spec in QUERIES and "measure" in expected:
        check(reply["toolCount"] >= 0 and reply["protectedInput"] > 0, "未返回预算试算")


def run(cli, seed, report):
    base = seed.base
    cases = report["cases"]
    errors = report["errors"]
    phase = "held"

    def invoke(spec, expected=None, code=0, identity="local", gate=False):
        args = spec.split()
        proc = subprocess.run([str(cli), "--json", "--desktop-data", str(seed.root), "--identity", identity, *args],
                              input=b"harbour" if "--stdin" in args else b"", capture_output=True, timeout=12)
        row = dict(phase=phase, spec=spec, identity=identity, exit_code=proc.returncode, expected_exit=code,
                   expected=expected or {}, status="pass", stdout_sha256=digest(proc.stdout),
                   stderr_sha256=digest(proc.stderr))
        cases.append(row)
        try:
            raw = (proc.stdout + proc.stderr).decode()
            check(str(base) not in raw, "输出含隔离路径")
            # 普通用法错误会在 stderr 打印帮助，先校验它与本二进制 --help 完全一致。
            if not proc.stdout and code == 64 and proc.returncode == 64:
                check(proc.stderr.rstrip() == help_bytes.rstrip(), "未返回完整用法")
                row["usage"] = True
                return {}
            check(proc.stdout.count(b"\n") == 1 and not proc.stderr, "JSON 帧或错误流异常")
            reply = json.loads(proc.stdout)
            decoded = json.dumps(reply, ensure_ascii=False)
            for marker in FORBIDDEN + [v for k, v in PRIVATE.items() if not spec.startswith(k + " ") or code]:
                check(marker not in raw and marker not in decoded and
                      marker not in json.dumps(reply, ensure_ascii=False).replace("\\n", "\n"), "越界输出")
            row["reply"] = reply
            if gate and proc.returncode == 69:
                validate_result(spec, reply, 69, {})
                check("writer" in reply["text"], "预期写者提示")
                row.update(status="fail", reason="持有双租约时只读查询需要写者")
            else:
                check(proc.returncode == code, "退出码不符")
                validate_result(spec, reply, code, expected or {})
            return reply
        except (ValueError, TypeError, KeyError, IndexError) as exc:
            row.update(status="fail", reason=str(exc))
            errors.append([phase, spec, str(exc)])
            return {}

    help_bytes = subprocess.check_output([str(cli), "--help"], timeout=12)
    check(help_bytes.startswith(b"Dunlin Command") and b"Desktop SDK:" in help_bytes, "并非桌面版命令")
    report["help_sha256"] = digest(help_bytes)
    report["help"] = help_bytes.decode()
    report["version"] = subprocess.check_output([str(cli), "version"], timeout=12).decode().strip()
    with seed.writer():
        regular = views(seed)
        report["seed"] = {"goal": seed.goal["id"], "reminder": seed.reminder["id"]}
        start = snapshot(base)
        for spec, fields in {**regular, **QUERIES}.items():
            invoke(spec, fields, gate=spec in QUERIES)
        for spec, code in INVALID.items():
            invoke(spec, code=code)
        for spec in OFFLINE:
            invoke(spec, code=69)
        phase = "mismatch"
        for spec in {**regular, **QUERIES}:
            invoke(spec, identity="wrong", code=69)
        phase = "selection"
        report["references"] = compare(seed, invoke)
        check(seed.call("config.list") == seed.config, "模型配置变化")
        check(not (seed.root / "command-server.json").exists(), "发现未请求的命令服务")
        after = snapshot(base)
        report["held_changes"] = diff(start, after)
        if report["held_changes"]:
            errors.append(["held", "持久文件变化", report["held_changes"]])
    phase = "cold"
    before = snapshot(base)
    for spec, fields in regular.items():
        invoke(spec, fields)
    changes = diff(before, snapshot(base))
    report["cold_changes"] = changes
    if changes:
        errors.append(["cold", "持久文件变化", changes])
    # 下列查询可能在内部打开独占宿主。单独记录其文件变化，不把没有发请求等同于没有落盘。
    phase = "exclusive"
    for spec, fields in QUERIES.items():
        before = snapshot(base)
        invoke(spec, fields)
        cases[-1]["file_changes"] = diff(before, snapshot(base))
    phase = "after"
    for spec in ("draft first", "queue-list buffer", "attachment-list buffer", "plan-draft first",
                 "goal-detail todo", "project-references proj", "schedule-history later", "agent-next proj",
                 "knowledge-get doc", "messages first", "permissions first", "models 0 1"):
        invoke(spec, regular[spec])
    check(not (seed.root / "command-server.json").exists(), "冷读启动了宿主")


def fingerprint(path):
    try:
        name = str(path.relative_to(BASE))
    except ValueError:
        name = str(path)
    return {"path": name, "sha256": digest(path.read_bytes())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("tag", help="新证据标签，仅限字母、数字、下划线和连字符")
    args = parser.parse_args()
    cli, sdk = [p.resolve(strict=True) for p in (args.cli, args.sdk)]
    check(re.fullmatch("[A-Za-z0-9_-]{1,48}", args.tag), "标签不合法")
    folder = BASE / "reports/q21/parity/runs"
    check(folder.resolve() == folder, "证据目录不能是链接")
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    inputs = [cli, sdk] + [Path(__file__).with_name(n) for n in
                          ("fixture.py", "cases.py", "references.py", "probe.py")]
    report = dict(observed_at=datetime.now(timezone.utc).isoformat(), inputs=list(map(fingerprint, inputs)),
                  system=platform.system(), release=platform.release(), machine=platform.machine(),
                  python=platform.python_version(), command=["python3.12", "-IB", "tests/q21-parity/probe.py",
                  str(args.cli), str(args.sdk), args.tag], cases=[], errors=[])
    with (folder / (args.tag + ".json")).open("x", encoding="utf-8") as stream:
        try:
            with isolated() as base:
                run(cli, Seed(base, sdk), report)
            check(report["inputs"] == list(map(fingerprint, inputs)), "探测期间输入变化")
        except Exception as exc:
            report["errors"].append([type(exc).__name__, str(exc)])
        report["counts"] = dict(Counter(row["phase"] + "/" + row["status"] for row in report["cases"]))
        report["exit_code"] = 2 if report["errors"] else int(any(x["status"] == "fail" for x in report["cases"]))
        json.dump(report, stream, ensure_ascii=False, indent=2)
        stream.write("\n")
    print(report["counts"], report["errors"], "exit", report["exit_code"])
    return report["exit_code"]


if __name__ == "__main__":
    sys.exit(main())
