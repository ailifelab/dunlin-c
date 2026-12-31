"""独立判定原断言复现、实际副作用与注入命中。只读证据，不调用模型。"""
import ast
import csv
import json
import sys
from pathlib import Path

from original import ROOT, OUT, SCRIPTS, hashes
from run import CASES
sys.path.insert(0, str(ROOT / "tests"))
from desktop_provider_context_recovery import ANSWER

EARLY = {"sync", "lock", "wire", "gil", "callback"}


def read(path):
    return json.loads(path.read_bytes())


def events(path):
    with path.open() as f:
        return [{k: v if k == "operation" else int(v) for k, v in event.items()} for event in csv.DictReader(f)]


def select(rows, *ops):
    return [row for row in rows if row["operation"] in ops]


def peak(rows, *ops):
    return max((row["wall_us"] for row in select(rows, *ops)), default=0)


def verify_history():
    for script in SCRIPTS:
        path = "tests/" + script + ".py"
        old, new = OUT / "before" / Path(path).name, ROOT / path
        assertions = lambda p: [ast.dump(n) for n in ast.walk(ast.parse(p.read_text())) if isinstance(n, ast.Assert)]
        assert assertions(old) == assertions(new), path
        print("preserved", path, len(assertions(old)), "assertions", file=sys.stderr)


def verify_flow(name, data, code, rows):
    fixture, fault, policy = name.split("-")
    stop = 3 if fixture == "context" else 1
    limited = policy == "limited"
    early = limited and fault in EARLY
    received = stop if early else 6 if limited else 10
    reads = stop - int(fault != "callback") if early else 4
    assert data["captured"] and not data["errors"] and not data["partial"] and data["filesUnchanged"]
    assert [data[k] for k in ("fixture", "fault", "policy", "target")] == [fixture, fault, policy, stop]
    cfg = data["config"]
    assert cfg["timeout_ms"] == 5000 and cfg["desktop_tools"] == "readOnly"
    assert (cfg.get("task_timeout_ms") == 1500 if limited else "task_timeout_ms" not in cfg)
    assert code == int(early), (name, code)
    if early:
        failure = data["assertion"]
        assert failure["file"] == SCRIPTS[0 if fixture == "context" else 1] + ".py"
        end = '"summary-timeout"' if fixture == "context" else "fault"
        assert failure["source"] == 'assert phases[:6] == ["read"] * 4 + ["overflow", ' + end + '], phases'
    else:
        assert "assertion" not in data
    requests = data["requests"]
    phases = ["read"] * 4 + ["overflow", "summary-timeout"] + ["summary"] * 3 + ["final"]
    assert [r["phase"] for r in requests] == phases[:received]
    assert len(data["handlers"]) == data["httpBefore"] == received
    assert [r["index"] for r in data["handlers"]] == list(range(1, received+1))
    for i, row in enumerate(requests, 1):
        assert row["stream"] == (i <= 5 or i == 10)
        assert row["prefix"] == (i == 6)
        delayed = early and fault in ("wire", "gil") and i == stop
        assert row["sent"] == (i != 6 and not delayed), (name, i, row)
        assert row["wireUs"]["received"] <= row["wireUs"]["ready"]
        if 7 <= i <= 9:
            assert row["bytes"] <= 16000
    assert data["replyCount"] == min(received - 1, 4)
    first, second = data["snapshots"]
    assert first == second and first["stateSHA256"] == data["savedSHA256"]
    assert first["httpCount"] == received and not first["grants"] and not first["active"]
    assert not select(rows, "approval.denied")
    (run, status), = first["runs"]
    expected = "timeout" if limited else "completed"
    assert first["segmentStatus"] == status == data["result"]["status"] == expected
    for stage in ("tool.start", "tool.post_execute", "tool.finalized", "tool.result"):
        assert [-10 - e["kind"] for e in select(rows, stage)] == list(range(1, reads + 1)), stage
    committed = first["records"]
    skipped = int(early and fault in ("sync", "lock"))
    assert [row["stage"] for row in committed] == ["committed"] * reads + ["not_executed"] * skipped
    for i, item in enumerate(committed, 1):
        assert item["run"] == run and item["call"] == f"owned-read-{i}"
        assert item["outcome"] == ("completed" if i <= reads else None)
        assert item["resultSHA256"] and item["sequence"] == 2*i
    trace = data["trace"]
    assert not any(row["kind"].startswith("model.retry.") for row in trace)
    for types in [("model.request", "context.model.request"), ("model.metrics", "context.model.metrics"),
                  ("model.request.end", "context.model.end")]:
        attempts = [r for r in trace if r["kind"] in types]
        assert [r["attempt"] for r in attempts] == list(range(1, received+1))
        assert [r["kind"] for r in attempts] == [types[int(not r["stream"])] for r in requests]
    assert sum(r["kind"] == "tool.post_execute" for r in trace) == reads
    answers = [m["content"] for m in first["messages"] if m["role"] == "assistant" and m.get("content")]
    if limited:
        outcome, = first["outcomes"]
        assert not answers and outcome["timeoutReason"] == "turn_timeout" and outcome["status"] == 7
        assert outcome["detail"] == first["detail"] == data["result"]["text"]
        assert f"已保存 {reads} 次工具结果" in outcome["text"]
        if skipped:
            assert "1 次未执行" in outcome["text"]
        if early and fault in ("wire", "gil"):
            assert not attempts[-1]["body"]["accepted"]
        elif early:
            assert attempts[-1]["body"]["accepted"]
        else:
            assert not attempts[-1]["body"]["accepted"]
    else:
        assert data["result"]["text"] == ANSWER and answers == [ANSWER] and not first["outcomes"]
        assert set(data["covered"]) == {f"owned-read-{i}" for i in range(1, 4)}
        assert attempts[5]["body"]["status"] == 5 and all(e["body"]["accepted"] for e in attempts[6:])
    return received, reads, skipped


def verify_clock(data, rows):
    fault = data["fault"]
    limited = data["policy"] == "limited"
    target = data["target"]
    origin = data["originUs"]
    marks = select(rows, "mark")
    assert [e["stage"] for e in marks] == list(range(len(data["requests"])+1)) + [99]
    assert marks[0]["start_us"] == 0
    duration = marks[-1]["start_us"]
    start, = select(rows, "turn.start")
    end, = select(rows, "turn.end")
    assert 0 <= start["start_us"] < end["start_us"] <= duration
    # SDK 入口比内部任务时钟更早。毫秒取整只影响边界一毫秒。
    assert duration >= (1499000 if limited else 4999000)
    assert data["entryNs"] <= origin*1000+1000
    py_gap = data["pythonReturnUs"] - origin - duration
    post = data["wrapperReturnUs"] - data["pythonReturnUs"]
    assert py_gap >= 0 and post >= 0
    beats = data["heartbeats"]
    py_tick = max(b - a for a, b in zip(beats, beats[1:]))
    ticks = select(rows, "native.tick")
    assert ticks
    injected = [e for e in rows if e["delay_ms"]]
    if fault in ("sync", "callback"):
        assert len(injected) == 1, injected
        row, = injected
        assert row["operation"] == ("sync" if fault == "sync" else "tool.post_execute")
        assert row["stage"] == target and row["delay_ms"] == 2000 and row["rc"] == 0
        assert row["wall_us"] >= 2000000
        if fault == "sync":
            assert row["kind"] == 1
        if limited:
            assert row["start_us"] < start["start_us"] + 1500000 < row["start_us"] + row["wall_us"]
    else:
        assert not injected
    stage = [e for e in rows if e["stage"] == target]
    shm = select(stage, "lock", "shm", "sqlite.sleep")
    if fault == "lock":
        mark, = data["injected"]
        low = mark["acquiredNs"] // 1000 - origin
        high = data["releasedNs"] // 1000 - origin
        assert high - low >= 1999999 and marks[target]["start_us"] <= low
        overlap = sum(max(0, min(e["start_us"] + e["wall_us"], high) - max(e["start_us"], low)) for e in shm)
        assert overlap > 1500000, overlap
    elif fault in ("wire", "gil"):
        mark, = data["injected"]
        assert mark["index"] == target and mark["endUs"] - mark["beginUs"] >= 1999999
        if limited:
            assert mark.get("eof") and data["handlers"][target-1]["closed"] == "Closed"
        if fault == "gil":
            holder, = select(rows, "gil.holder")
            ready, = select(rows, "gil.server")
            end_ready = ready["start_us"] + ready["wall_us"]
            assert holder["start_us"] <= end_ready < holder["start_us"] + holder["wall_us"]
            assert holder["wall_us"] >= 2000000 and py_tick >= 1500000
            assert any(end_ready < e["start_us"] < holder["start_us"] + holder["wall_us"] for e in ticks)
        else:
            assert any(mark["beginUs"] < b < mark["endUs"] for b in beats)
    elif fault == "measure":
        assert post >= 2000000
    elif fault == "pressure":
        assert 0 < len(data["commitsNs"]) <= 600
        assert any(origin*1000 < b < (origin+duration)*1000 for _, b in data["commitsNs"])
    return [duration, end["start_us"] - start["start_us"], peak(stage, "sync"),
            peak(stage, "shm", "lock"), sum(e["wall_us"] for e in select(stage, "sqlite.sleep")),
            peak(rows, "native.tick"), py_tick, py_gap, post, max(e["wall_us"] for e in rows if e["kind"] <= -10),
            data["cpuNs"] // 1000]


def audit(path):
    inputs, outcomes = read(path / "inputs.json"), read(path / "results.json")
    assert outcomes["stable"] and list(outcomes["runs"]) == inputs["selected"]
    assert hashes([ROOT / p for p in inputs["inputs"]]) == inputs["inputs"]
    assert set(outcomes["runs"]) <= set(CASES)
    print("case\trawExit\tstatus\thttp\treads\tskipped\tC_ms\tturn_ms\tsyncMax_ms\tlockMax_ms\tbackoff_ms"
          "\tnativeTick_ms\tpythonTick_ms\treturnGap_ms\tpost_ms\tcallbackMax_ms\tcpu_ms\tloadCommits")
    failures = []
    for name, entry in outcomes["runs"].items():
        try:
            data = read(path / name / "observation.json")
            rows = events(path / name / "timeline.csv")
            flow = verify_flow(name, data, entry["exit"], rows)
            times = verify_clock(data, rows)
            print(name, entry["exit"], data["result"]["status"], *flow,
                  *(f"{v / 1000:.3f}" for v in times), len(data.get("commitsNs", [])), sep="\t")
        except Exception:
            import traceback
            failures.append(name)
            traceback.print_exc()
    assert not failures, failures
    print("verified", len(outcomes["runs"]), "raw failures retained",
          sum(r["exit"] != 0 for r in outcomes["runs"].values()), file=sys.stderr)


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("必须启用断言。")
    verify_history()
    audit(OUT / sys.argv[1])
