"""串行批次的单次墙钟、CPU 与重开后的结果，不以耗时均值代替失败。"""
import json
import sys
from check import CASES, OUT, SCRIPTS, events, read, verify_clock, verify_flow, verify_history
from diagnostics import check_progress
from cancel import CASES as EXTRA


def one(group):
    path = OUT / (group + "-matrix")
    inputs, results = read(path / "inputs.json"), read(path / "results.json")
    assert results["stable"] and inputs["selected"] == list(results["runs"]) == CASES
    observed = {}
    print(group, inputs["start"], results["end"], file=sys.stderr)
    for name, run in results["runs"].items():
        data = read(path / name / "observation.json")
        rows = events(path / name / "timeline.csv")
        count, reads, skipped = verify_flow(name, data, run["exit"], rows)
        wall, turn, sync, lock, backoff, tick, beat, gap, post, callback, cpu = verify_clock(data, rows)
        progress = check_progress(data, rows)
        # 进程 CPU 从调用前采样到 Python 取得结果。在多线程进程中单核等效占用可能超过百分之百。
        sample = data["pythonReturnUs"] - data["entryNs"] / 1000
        assert sample > 0 and cpu > 0
        pressure = len(data.get("commitsNs", []))
        print(group, name, run["exit"], data["result"]["status"], count, reads, skipped,
              *(f"{v / 1000:.3f}" for v in (wall, turn, sample, cpu)), f"{cpu*100/sample:.2f}",
              *(f"{v / 1000:.3f}" for v in (tick, beat, gap, post, callback, sync, lock, backoff)),
              pressure, sep="\t")
        current = data["snapshots"][0]
        observed[name] = (run["exit"], data["result"]["status"], data["result"]["text"],
                          [r["phase"] for r in data["requests"]], reads, skipped, progress[:1],
                          [(r["call"], r["outcome"], r["stage"]) for r in current["records"]],
                          [(r["status"], r["timeoutReason"], r["canContinue"]) for r in current["outcomes"]])
    assert sum(x[0] for x in observed.values()) == 10
    return inputs["start"], results["end"], observed


def extras(group):
    folder = OUT / (group + "-original")
    original = read(folder / "manifest.json")
    assert original["stable"] and [r["exit"] for r in original["results"]] == [0, 0]
    ledger = {}
    for i, name in enumerate(SCRIPTS):
        lines = (folder / (name + ".log")).read_text().splitlines()
        cases = [json.loads(line) for line in lines if line.startswith("{")]
        assert len(cases) == i + 3
        for case in cases:
            print(group, name, case["case"], case["elapsedMs"], "ms", file=sys.stderr)
            ledger[case["case"]] = (case["status"], case["phases"], case["requestMs"], case["taskMs"])
    folder = OUT / (group + "-cancel")
    results = read(folder / "results.json")
    assert results["stable"] and list(results["runs"]) == EXTRA
    for case, row in results["runs"].items():
        assert row["exit"] == 0
        r = row["result"]
        assert r == read(folder / case / "checks.json")
        assert len(r["checks"]) == 5 and set(r["checks"].values()) == {"pass"}
        assert r["approvals"] == r["grants"] == 0 and r["reopened"] == 2
        detail = read(folder / case / "observed.json")
        assert detail["snapshots"].count(detail["snapshots"][0]) == 3
        if case.endswith("cancel-sync"):
            timer, = r["storage"]["injected"]
            start = int(timer["start_us"])
            assert start < detail["cancelSignal"][0] < start + int(timer["wall_us"]) <= detail["cancelledAt"][0]
        if "cancel" in case:
            assert r["status"] == "cancelled" and r["reason"] is None
        if case == "limited-start":
            text = detail["snapshots"][0]["outcomes"][0]["text"]
            assert "整轮时限" in text and " ms" not in text and "主模型" not in text
        print(group, case, r["elapsedMs"], "ms", r["reason"], file=sys.stderr)
        ledger[case] = (r["status"], r["reason"], r["phases"], r["stages"], r["readIds"])
    return ledger


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin":
        raise SystemExit("需要 macOS 并启用断言。")
    verify_history()
    print("group\tcase\trawExit\tstatus\thttp\treads\tskipped\tC_ms\tturn_ms\tcpuWindow_ms\tprocessCPU_ms"
          "\toneCorePct\tnativeTickMax_ms\tpythonTickMax_ms\treturnGap_ms\tpost_ms\tcallbackMax_ms"
          "\tsyncMax_ms\tlockMax_ms\tbackoff_ms\tloadCommits")
    reference = last = None
    for batch in sys.argv[1:]:
        started, ended, results = one(batch)
        assert not last or last < started
        last = ended
        result = results, extras(batch)
        if reference is None:
            reference = result
        assert reference == result, batch
    assert reference
    print("PASS", sys.argv[1:], "32 matrix + 7 original + 10 additional each", file=sys.stderr)
