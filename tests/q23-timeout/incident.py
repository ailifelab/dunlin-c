"""独立核对 sdk3 的非注入现场，逐行报告，保留整批失败退出码。"""
import json
import sys
from check import OUT, events, read, select, peak, verify_clock, verify_flow, verify_history
from compare import extras
from diagnostics import check_progress
from run import CASES


def audit():
    verify_history()
    assert extras("mac2") == extras("sdk3")
    path = OUT / "sdk3-matrix"
    result = read(path / "results.json")
    assert result["stable"] and list(result["runs"]) == CASES
    bad = []
    print("case\tverdict\trawExit\tHTTP\ttoolReturns\tC_ms\tturn_ms\tCPU_ms\toneCorePct"
          "\tnativeTickMax_ms\tpythonTickMax_ms\tsyncMax_ms\twriteMax_ms\tlockMax_ms\tstage")
    for name, run in result["runs"].items():
        folder = path / name
        d = read(folder / "observation.json")
        rows = events(folder / "timeline.csv")
        begin, = select(rows, "turn.start")
        end, = select(rows, "turn.end")
        wall = select(rows, "mark")[-1]["start_us"]
        turn = end["start_us"] - begin["start_us"]
        beat = max(b-a for a, b in zip(d["heartbeats"], d["heartbeats"][1:]))
        sample = d["pythonReturnUs"] - d["entryNs"] / 1000
        cpu = d["cpuNs"] / 1000
        active = [e for e in rows if e["stage"] < 99 and e["start_us"] < wall]
        if name == "aux-control-limited":
            # 已归档的旧采集器缺失零请求快照。绝不推造 requests、partial、重开或通过结果。
            assert run["exit"] == 1 and d["fault"] == "control" and not d["injected"]
            assert not d["handlers"] and "snapshots" not in d and not any(r["delay_ms"] for r in rows)
            assert d["config"]["timeout_ms"] == 5000 and d["config"]["task_timeout_ms"] == 1500
            assert d["result"]["status"] == "timeout" and d["assertion"]["file"] == "desktop_chat_aux_summary.py"
            assert not select(rows, "model.request", "model.response", "context.model.request",
                              "tool.start", "tool.post_execute", "approval.denied")
            assert [r["stage"] for r in select(rows, "mark")] == [0, 99]
            assert turn >= 1500000 and all(e["rc"] == 0 for e in select(rows, "cancel.poll"))
            raw = (folder / "process.log").read_text().splitlines()
            timing = json.loads(raw[0])
            assert raw[-1] == "AssertionError: []" and timing["phases"] == []
            assert [e[1] for e in timing["segments"]["traceMs"]] == ["turn.start", "source.committed", "turn.end"]
            print("incident", name, "cancel polls", len(select(rows, "cancel.poll")),
                  "max sql sleep us", peak(active, "sqlite.sleep"), file=sys.stderr)
            bad.append(name)
            stage, calls, reads = "unverified", 0, 0
        else:
            calls, reads, skipped = verify_flow(name, d, run["exit"], rows)
            verify_clock(d, rows)
            metrics = check_progress(d, rows)
            stage = metrics[0] if metrics else "-"
            prior = read(OUT / "mac2-matrix" / name / "observation.json")
            assert prior["result"]["status"] == d["result"]["status"]
            assert [r["phase"] for r in prior["requests"]] == [r["phase"] for r in d["requests"]]
            assert [r["stage"] for r in prior["snapshots"][0]["records"]] == [
                r["stage"] for r in d["snapshots"][0]["records"]]
        print(name, "fail" if name in bad else "pass", run["exit"], calls, reads, f"{wall/1000:.3f}",
              f"{turn/1000:.3f}", f"{cpu/1000:.3f}", f"{cpu*100/sample:.2f}",
              *(f"{us/1000:.3f}" for us in (peak(active, "native.tick"), beat, peak(active, "sync"),
                                           peak(active, "write"), peak(active, "lock", "shm"))), stage, sep="\t")
    print("independent checks", len(CASES)-len(bad), "failed", bad, file=sys.stderr)
    return int(bool(bad))


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin":
        raise SystemExit("需要 macOS 并启用断言。")
    sys.exit(audit())
