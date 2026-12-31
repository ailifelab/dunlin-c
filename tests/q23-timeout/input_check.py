"""检查真实提交通知暂停的独立对照，不用于改判任何自然失败。"""
import sys
from check import OUT, events, read, select, verify_flow
from run import INPUT_CASES


def check(path):
    results = read(path / "results.json")
    assert results["stable"] and list(results["runs"]) == INPUT_CASES
    for case, proc in results["runs"].items():
        folder = path / case
        d = read(folder / "observation.json")
        rows = events(folder / "timeline.csv")
        assert d["captured"] and not d["errors"] and d["filesUnchanged"] and not d["partial"]
        assert not d["progress"] and not select(rows, "approval.denied")
        first, second = d["snapshots"]
        assert first == second and not first["grants"] and first["stateSHA256"] == d["savedSHA256"]
        delayed, = [r for r in rows if r["delay_ms"]]
        assert delayed["operation"] == "chat.commit" and delayed["stage"] == 0
        assert delayed["delay_ms"] == 2000 and delayed["wall_us"] >= 2000000
        start, = select(rows, "turn.start")
        end, = select(rows, "turn.end")
        stop = delayed["start_us"] + delayed["wall_us"]
        assert start["start_us"] < delayed["start_us"] < stop <= end["start_us"]
        assert d["config"]["timeout_ms"] == 5000 and d["config"]["desktop_tools"] == "readOnly"
        if case.endswith("limited"):
            assert delayed["start_us"] < start["start_us"] + 1500000 < stop
            assert d["config"]["task_timeout_ms"] == 1500
            assert proc["exit"] == 1 and d["assertion"]["source"].startswith("assert phases[:6]")
            assert (folder / "process.log").read_text().rstrip().endswith("AssertionError: []")
            assert not d["handlers"] and not d["requests"] and d["httpBefore"] == first["httpCount"] == 0
            assert not first["records"] and not select(rows, "model.request", "tool.start", "tool.post_execute")
            assert [r["role"] for r in first["messages"]] == ["user"]
            assert d["result"]["status"] == first["segmentStatus"] == "timeout"
            outcome, = first["outcomes"]
            assert outcome["timeoutReason"] == "turn_timeout" and "尚未取得工具结果" in outcome["text"]
            assert "主模型" not in outcome["text"] and " ms" not in outcome["text"]
        else:
            assert select(rows, "model.request")[0]["start_us"] >= stop
            assert verify_flow(case, d, proc["exit"], rows) == (10, 4, 0)
        wall = select(rows, "mark")[-1]["start_us"]
        print(path.name, case, proc["exit"], d["result"]["status"], len(d["requests"]),
              len(select(rows, "tool.post_execute")), f"{delayed['wall_us']/1000:.3f}",
              f"{wall/1000:.3f}", f"{d['cpuNs']/1e6:.3f}", sep="\t")


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__ or not sys.argv[1:]:
        raise SystemExit("需要 macOS、启用断言且指定批次名。")
    print("group\tcase\trawExit\tstatus\tHTTP\treads\tcallback_ms\tC_ms\tCPU_ms")
    for name in sys.argv[1:]:
        check(OUT / name)
    print("PASS", sys.argv[1:], file=sys.stderr)
