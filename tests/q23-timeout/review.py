"""离线复核已保留的 mac1 和 sdk1 数据。既不启动产品也不重发输入。"""
from pathlib import Path
import json
import sys

from cancel import CASES as EXTRA
from check import CASES, OUT, SCRIPTS, events, read, select, verify_clock, verify_flow, verify_history
from original import hashes


def pinned(meta, key):
    # 对照本组当时保存的构建通知。原位应用后来可能已更新，不能拿新二进制解释旧日志。
    ready = OUT / (key + ".ready")
    lines = ready.read_text().splitlines()
    inputs = meta["inputs"]
    assert inputs["reports/q23/lead/" + ready.name] in hashes([ready]).values()
    paths = [p for p in inputs if p.startswith(("build/", "/"))]
    assert len(paths) == (3 if key == "mac1" else 1)
    for path in paths:
        label = "MacOS/" + Path(path).name if key == "mac1" else path
        assert inputs[path] + "  " + label in lines


def originals(key):
    path = OUT / (key + "-original")
    info = read(path / "manifest.json")
    pinned(info, key)
    assert info["stable"] and [r["exit"] for r in info["results"]] == [0, 0]
    for i, script in enumerate(SCRIPTS):
        lines = (path / (script + ".log")).read_text().splitlines()
        cases = {d["case"]: d for d in (json.loads(s) for s in lines if s.startswith("{"))}
        assert len(cases) == 3 + i
        for case, request, task, expect in (
            (("task", "task-deadline")[i], 5000, 1500, "timeout"),
            (("request", "request-timeout")[i], 600, 8000, "completed"),
        ):
            data = cases[case]
            assert (data["requestMs"], data["taskMs"], data["status"]) == (request, task, expect)
            assert len(data["phases"]) == (6 if task == 1500 else 10)
            assert "prefix" in data["segments"]["wireMs"][5]
            print(key, case, data["elapsedMs"], "ms", data["status"])


def observe(folder, case):
    return read(folder / case / "observation.json"), events(folder / case / "timeline.csv")


def matrix(folder, key):
    meta = read(folder / "inputs.json")
    pinned(meta, key)
    results = read(folder / "results.json")
    assert results["stable"] and list(results["runs"]) == meta["selected"]
    if key == "mac1":
        assert meta["selected"] == CASES
    else:
        assert len(set(meta["selected"])) == 8 and set(meta["selected"]) <= set(CASES)
    request_ms, turn_us = [], []
    for case, proc in results["runs"].items():
        data, rows = observe(folder, case)
        count, reads, skipped = verify_flow(case, data, proc["exit"], rows)
        duration, turn, *_ = verify_clock(data, rows)
        log = (folder / case / "process.log").read_text()
        if key == "sdk1":
            ref, _ = observe(OUT / "mac1-matrix", case)
            assert ref["result"]["status"] == data["result"]["status"]
            assert [r["phase"] for r in ref["requests"]] == [r["phase"] for r in data["requests"]]
            assert ref["snapshots"][0]["outcomes"][0]["text"] == data["snapshots"][0]["outcomes"][0]["text"] \
                if data["policy"] == "limited" else ref["result"]["text"] == data["result"]["text"]
        if data["policy"] == "default":
            start = select(rows, "context.model.request")[0]["start_us"]
            finish = select(rows, "context.model.end")[0]["start_us"]
            assert finish - start >= 4999000
            request_ms.append((finish - start) / 1000)
        else:
            assert duration >= turn >= 1499000
            turn_us.append(turn)
            report = json.loads(log.splitlines()[0])
            assert len(report["phases"]) == count and len(report["segments"]["wireMs"]) == count
            if proc["exit"]:
                assert log.rstrip().endswith("AssertionError: " + repr(["read"] * count))
                segment = report["segments"]
                assert not segment["traceMore"] and "traceError" not in segment
                assert segment["traceMs"] == [[r["ms"], r["kind"], r["attempt"]] for r in data["trace"]]
            else:
                assert "Traceback" not in log
    print(key, "cases", len(results["runs"]), "min explicit turn ms", min(turn_us) / 1000,
          "first summary ms", min(request_ms), max(request_ms))


def cancellation():
    folder = OUT / "mac1-cancel"
    meta = read(folder / "inputs.json")
    pinned(meta, "mac1")
    runs = read(folder / "results.json")
    assert runs["stable"] and meta["cases"] == EXTRA == list(runs["runs"])
    for name, row in runs["runs"].items():
        data = read(folder / name / "observed.json")
        r = row["result"]
        assert not row["exit"] and r == read(folder / name / "checks.json")
        assert len(r["checks"]) == 5 and set(r["checks"].values()) == {"pass"}
        assert not r["approvals"] and not r["grants"] and r["reopened"] == 2
        assert not any(e["kind"].startswith("model.retry.") for e in data["trace"])
        assert r["http"] == len(data["requests"]) and data["snapshots"].count(data["snapshots"][0]) == 3
        if name.endswith("cancel-sync"):
            delay, = r["storage"]["injected"]
            begin = int(delay["start_us"])
            assert begin < data["cancelSignal"][0] < begin + int(delay["wall_us"]) <= data["cancelledAt"][0]
            assert r["stages"] == ["committed"] * 2 + ["not_executed"]
        if "cancel" in name:
            assert r["status"] == "cancelled" and r["reason"] is None
        elif name == "zero-proposal":
            assert r["status"] == "completed" and not r["spec"]["task"] and r["elapsedMs"] >= 7000
        else:
            assert r["reason"] == ("model_request_timeout" if name == "zero-main" else "turn_timeout")
        print(name, r["status"], r["http"], len(r["readIds"]), r["reason"], r["elapsedMs"], "ms")


def reject(case, description, change, exit_code=1):
    # 每次只改内存中重新解析的一个样本，原始证据始终保持只读。
    data, rows = observe(OUT / "mac1-matrix", case)
    change(data, rows)
    try:
        verify_flow(case, data, exit_code, rows)
        verify_clock(data, rows)
    except AssertionError:
        print("rejected", description)
        return
    raise AssertionError(description)


def negatives():
    case = "context-lock-limited"
    reject(case, "隐藏退出码", lambda d, r: None, 0)
    reject(case, "换错原断言", lambda d, r: d["assertion"].update(source="assert False"))
    reject(case, "重复请求", lambda d, r: d["requests"].append(d["requests"][-1]))
    reject(case, "重复工具", lambda d, r: r.append(select(r, "tool.post_execute")[0]))
    reject(case, "锁证据不匹配", lambda d, r: d.update(releasedNs=d["injected"][0]["acquiredNs"]))
    reject(case, "重开发生变化", lambda d, r: d["snapshots"][1].update(active=True))
    reject(case, "擅自授予", lambda d, r: [s.update(grants=1) for s in d["snapshots"]])
    reject(case, "改掉预算", lambda d, r: d["config"].update(task_timeout_ms=0))
    reject("aux-sync-limited", "同步延迟缺失", lambda d, r: [e.update(delay_ms=0) for e in r])
    reject("aux-gil-limited", "解释器无长间隔", lambda d, r: d.update(heartbeats=[1, 2]))
    reject("aux-wire-limited", "错误宣称已写出响应", lambda d, r: d["requests"][0].update(sent=True))
    reject("context-sync-default", "答复丢失", lambda d, r: d["result"].update(text=""), 0)


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__:
        raise SystemExit("需要 macOS 且必须启用断言。")
    verify_history()
    for key, group in (("mac1", "mac1-matrix"), ("sdk1", "sdk1-target")):
        originals(key)
        matrix(OUT / group, key)
    cancellation()
    negatives()
    print("PASS")
