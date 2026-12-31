"""对同一轮的超时进度、已保存提案、用户提示和独立计时逐项核对。"""
from copy import deepcopy
import json
import sys

from check import OUT, events, read, select, verify_clock, verify_flow

NUMBERS = ["taskMs", "elapsedMs", "requestMs", "beginMaxMs", "commitMaxMs", "callbackMaxMs"]


def check_progress(d, rows):
    first, second = d["snapshots"]
    assert first == second
    if d["policy"] == "default":
        assert not d["progress"] and not first["outcomes"]
        return []
    assert len(d["progress"]) == 1
    record, = d["progress"]
    assert record["run"] == first["runs"][0][0]
    p = record["body"]
    assert set(p) == set(NUMBERS) | {"stage"}
    assert all(type(p[k]) is int and p[k] >= 0 for k in NUMBERS)
    assert p["taskMs"] == 1500 and p["elapsedMs"] >= p["taskMs"]
    assert all(p[k] <= p["elapsedMs"] for k in NUMBERS[2:])
    assert p["elapsedMs"] * 1000 <= select(rows, "mark")[-1]["start_us"] + 1000
    outcome, = first["outcomes"]
    assert outcome["timeoutReason"] == "turn_timeout"
    text = outcome["text"].splitlines()[0]
    assert "整轮时限" in text and f"整轮限时 {p['taskMs']} ms" in text
    assert f"返回时已用 {p['elapsedMs']} ms" in text
    assert not any(s in text for s in ("锁竞争", "磁盘故障", "网络故障", "127.0.0.1", "owned-read-", "data-"))
    fault = d["fault"]
    expected = {"lock": "response", "sync": "response", "callback": "receipt",
                "gil": "model", "wire": "model"}.get(fault, "summary")
    assert p["stage"] == expected
    phrases = {"response": "已收到主模型响应", "receipt": "最近一步是收到工具结果",
               "model": "最近一步是向主模型发送请求", "summary": "最近一步是请求压缩上下文"}
    assert [k for k, v in phrases.items() if v in text] == [expected]
    skipped = [r for r in first["records"] if r["run"] == record["run"] and r["stage"] == "not_executed"]
    assert len(skipped) == int(expected == "response")
    assert ("本轮有已保存但未执行的工具提案" in text) == bool(skipped)
    labels = ["最近一次主请求到响应" if expected == "response" else "最近一次请求阶段",
              "开启事务最长耗时", "提交事务最长耗时", "模型统计或工具返回回调最长耗时"]
    for key, label in zip(NUMBERS[2:], labels):
        assert (label in text) == bool(p[key])
        if p[key]:
            assert f"{label} {p[key]} ms" in text
    target = [r for r in rows if r["stage"] == d["target"]]
    if expected in ("response", "model", "receipt"):
        assert bool(select(target, "model.response")) == (expected in ("response", "receipt"))
    if fault == "lock":
        assert p["beginMaxMs"] >= 1500 and max(r["wall_us"] for r in select(target, "shm")) >= 1500000
    if fault == "sync":
        assert p["commitMaxMs"] >= 2000 and max(r["wall_us"] for r in select(target, "sync")) >= 2000000
    if fault == "callback":
        assert p["callbackMaxMs"] >= 2000
    if fault == "gil" and d["fixture"] == "aux":
        metrics, = select(target, "model.metrics")
        assert p["callbackMaxMs"] * 1000 + 1000 >= metrics["wall_us"]
    if fault == "measure":
        assert (d["wrapperReturnUs"] - d["originUs"]) / 1000 - p["elapsedMs"] >= 1999
    return [p["stage"], *(p[k] for k in NUMBERS)]


def verify(path):
    manifest = read(path / "inputs.json")
    result = read(path / "results.json")
    assert result["stable"] and manifest["selected"] == list(result["runs"])
    print("case", "rawExit", "http", "reads", "skipped", "stage", *NUMBERS, sep="\t")
    negatives = 0
    for name, row in result["runs"].items():
        data = read(path / name / "observation.json")
        timeline = events(path / name / "timeline.csv")
        flow = verify_flow(name, data, row["exit"], timeline)
        verify_clock(data, timeline)
        metrics = check_progress(data, timeline)
        print(name, row["exit"], *flow, *(metrics or ["-"] * 7), sep="\t")
        if metrics:
            log = (path / name / "process.log").read_text()
            if row["exit"]:
                diagnostic = json.loads(log.splitlines()[0])["segments"]
                assert not diagnostic["traceMore"]
                assert diagnostic["traceMs"] == [[e["ms"], e["kind"], e["attempt"]] for e in data["trace"]]
                assert log.rstrip().endswith("AssertionError: " + repr(["read"] * flow[0]))
            # 仅污染内存副本，验证额外参数、串轮、重复落库与错误阶段都能被发现。
            for field in ("sensitive", "run", "duplicate", "stage"):
                bad = deepcopy(data)
                item = bad["progress"][0]
                if field == "sensitive":
                    item["body"]["extra"] = "synthetic"
                elif field == "run":
                    item["run"] = "other"
                elif field == "duplicate":
                    bad["progress"].append(item)
                else:
                    item["body"]["stage"] = "other"
                try:
                    check_progress(bad, timeline)
                except AssertionError:
                    negatives += 1
                else:
                    raise AssertionError(field)
    print("PASS", path.name, len(result["runs"]), "negative checks", negatives, file=sys.stderr)


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin":
        raise SystemExit("需要 macOS 并启用断言。")
    verify(OUT / sys.argv[1])
