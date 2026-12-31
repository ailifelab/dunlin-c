"""只读核验全量证据，反例仅在内存中变更，不触发 SDK、请求或工具。"""
from copy import deepcopy
import argparse
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/q22-deadline"))
from checks import check_clock, check_flow, matrix, timings
from drive import sha


def read(path):
    return json.loads(path.read_text())


def reject(why, fn, *args):
    try:
        fn(*args)
    except AssertionError:
        print("rejected", why)
        return
    raise AssertionError("漏检 " + why)


def negatives(logs, timers):
    good = logs["unset-proposal"]
    for name, mutate in [
        ("重复 HTTP", lambda r: r["requests"].append(r["requests"][-1])),
        ("把未设置改成零", lambda r: r["config"].update(task_timeout_ms=0)),
        ("自动审批", lambda r: r["approvals"].append("read")),
        ("重复读取", lambda r: r["events"].append(dict(kind="tool.post_execute", value="owned-read-1"))),
        ("未缩小摘要", lambda r: r["requests"][6].update(bytes=r["requests"][5]["bytes"])),
        ("传输类型错误", lambda r: r["requests"][5].update(stream=True)),
    ]:
        bad = deepcopy(good)
        mutate(bad)
        reject(name, check_flow, bad)
    timer = deepcopy(timers["unset-proposal"])
    timer["injected"][0]["delay_ms"] = "1999"
    reject("不符合 2000 ms 的注入", check_clock, good, timer)
    bad = deepcopy(logs["limited-cancel-sync"])
    bad["cancelSignal"] = [0]
    reject("取消未落在同步窗口", check_clock, bad, timers["limited-cancel-sync"])


def audit():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run")
    parser.add_argument("--require-distinct", action="store_true", help="要求三种四回执超时的前台正文可区分")
    args = parser.parse_args()
    root = ROOT / "reports/q22/deadline" / args.run
    assert root.resolve().parent == (ROOT / "reports/q22/deadline").resolve()
    manifest = root / "SHA256SUMS"
    files = {line.split("  ", 1)[1]: line[:64] for line in manifest.read_text().splitlines()}
    assert set(files) == {str(p.relative_to(root)) for p in root.rglob("*") if p.is_file() and p != manifest}
    for name, digest in files.items():
        assert sha((root / name).read_bytes()) == digest, name
    metadata, summary = read(root / "inputs.json"), read(root / "summary.json")
    assert summary["inputsUnchanged"] and set(metadata["cases"]) == set(summary["cases"]) == set(matrix())
    for name, digest in metadata["inputs"].items():
        assert sha((ROOT / name).read_bytes()) == digest, name
    print("SHA256", sha(manifest.read_bytes()), "files", len(files))
    print("case\trequest\ttask\twall\tturn\tsync-delay\thttp\treads\tsummary\tstatus\treason\tverdict")
    logs, timers, failed = {}, {}, []
    for name, spec in matrix().items():
        result = summary["cases"][name]
        if result["verdict"] != "pass":
            failed.append(name)
            print(name, result["verdict"])
            continue
        data = logs[name] = read(root / name / "observed.json")
        timer = timers[name] = timings(root / name / "storage.csv")
        assert data["spec"] == spec == result["spec"] and timer == result["storage"]
        assert result["exit_code"] == 0 and len(result["checks"]) == 5 and set(result["checks"].values()) == {"pass"}
        check_clock(data, timer)
        check_flow(data)
        first, second, third = data["snapshots"]
        assert first == second == third and not first["grants"] and not data["approvals"]
        calls = [record["call"] for record in first["records"] if record["stage"] == "committed"]
        assert calls == result["readIds"] and len(calls) == len(set(calls))
        print(name, spec["request"], spec["task"], result["elapsedMs"], result["turnMs"],
              sum(int(e["wall_us"]) for e in timer["injected"]) / 1000, result["http"], len(calls),
              sum(row["phase"].startswith("summary") for row in data["requests"]),
              result["status"], result["reason"], result["verdict"], sep="\t")
    assert not failed and summary["exit_code"] == 0, failed
    negatives(logs, timers)
    # 同为四次回读后的整轮截止，排除单纯因回执数、运行 ID 不同而误判的改善。
    texts = {}
    for name in ("limited-returned", "limited-main", "limited-base"):
        outcome, = logs[name]["snapshots"][0]["outcomes"]
        text = outcome["text"]
        texts[name] = text
        print(name, outcome["timeoutReason"], outcome["detail"], sha(text.encode()), repr(text))
    print("distinct foreground texts", len(set(texts.values())), "of", len(texts))
    if args.require_distinct:
        start, = logs["limited-start"]["snapshots"][0]["outcomes"]
        assert "依据已有结果" not in start["text"] and "尚未取得工具结果" in start["text"]
        assert len(set(texts.values())) == len(texts), "落盘、主请求、摘要三个截止阶段的正文无法区分"


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("请启用断言。")
    audit()
