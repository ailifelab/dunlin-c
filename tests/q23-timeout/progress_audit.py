"""逐场复核已存证的诊断。缺少重开快照时保留该场失败，继续检查其他场次。"""
from copy import deepcopy
import json
import sys

from check import OUT, events, read, verify_clock, verify_flow
from diagnostics import check_progress
from run import CASES


def reject_mutations(data, rows):
    # 仅改变内存副本。两个快照同时变更，避免把重开不一致误当作对错误提示的检出。
    kinds = ("extra", "run", "duplicate", "stage", "budget", "elapsed", "reason", "skipped")
    for kind in kinds:
        bad = deepcopy(data)
        item, = bad["progress"]
        if kind == "extra":
            item["body"]["extra"] = "synthetic"
        elif kind == "run":
            item["run"] = "other"
        elif kind == "duplicate":
            bad["progress"].append(item)
        elif kind == "stage":
            item["body"]["stage"] = "other"
        elif kind == "budget":
            item["body"]["taskMs"] = 5000
        elif kind == "elapsed":
            item["body"]["elapsedMs"] = 1499
        else:
            for snapshot in bad["snapshots"]:
                outcome, = snapshot["outcomes"]
                if kind == "reason":
                    outcome["timeoutReason"] = "model_request_timeout"
                else:
                    phrase = "本轮有已保存但未执行的工具提案"
                    text = outcome["text"]
                    outcome["text"] = text.replace(phrase, "") if phrase in text else phrase + text
            assert bad["snapshots"][0] == bad["snapshots"][1]
        try:
            check_progress(bad, rows)
        except AssertionError:
            continue
        raise AssertionError(kind)
    return len(kinds)


def audit(group):
    folder = OUT / (group + "-matrix")
    result = read(folder / "results.json")
    assert result["stable"] and list(result["runs"]) == read(folder / "inputs.json")["selected"] == CASES
    failures, counts = [], {}
    for case, run in result["runs"].items():
        path = folder / case
        data = read(path / "observation.json")
        if "snapshots" not in data:
            print(group, case, "fail", "missing snapshots")
            failures.append(case)
            continue
        rows = events(path / "timeline.csv")
        calls, _, _ = verify_flow(case, data, run["exit"], rows)
        verify_clock(data, rows)
        metrics = check_progress(data, rows)
        if run["exit"]:
            log = (path / "process.log").read_text().splitlines()
            trace = json.loads(log[0])["segments"]
            assert not trace["traceMore"]
            assert trace["traceMs"] == [[r["ms"], r["kind"], r["attempt"]] for r in data["trace"]]
            assert log[-1] == "AssertionError: " + repr(["read"] * calls)
        counts[case] = reject_mutations(data, rows) if metrics else 0
        print(group, case, "pass", metrics[0] if metrics else "-", counts[case])
    print(group, "verified", len(counts), "failed", failures, "progress", sum(bool(n) for n in counts.values()),
          "rejected", sum(counts.values()), flush=True)
    return bool(failures)


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin" or len(sys.argv) < 2:
        raise SystemExit("需要 macOS、启用断言和指定批名。")
    sys.exit(int(any([audit(name) for name in sys.argv[1:]])))
