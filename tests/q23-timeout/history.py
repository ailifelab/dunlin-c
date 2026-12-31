"""只读检查旧日志、原失败位置和输入，保留文件时间的有限用途。"""
import json
import sys
from original import ROOT, hashes


def incident(folder, title, case, phases, elapsed, neighboring):
    path = ROOT / "reports" / folder
    manifest = path / "results.json"
    meta = json.loads(manifest.read_bytes())
    assert meta["stable"]
    entries = {r["test"]: r for r in meta["tests"]}
    failed = entries[title]
    assert failed["exit"] == 1
    files = [manifest]
    logs = {}
    # 文件起止时间仅用于标注可能同时打开的日志。换机复制后不可替代原始事件时间。
    end = (path / failed["log"]).stat().st_mtime
    for name in dict.fromkeys(("chat_aux_summary", "context_summary_timeout", *neighboring)):
        row = entries[name]
        log = path / row["log"]
        files.append(log)
        assert row["log_sha256"] in hashes([log]).values()
        times = log.stat()
        logs[name] = dict(exit=row["exit"], wallSeconds=row["seconds"],
                          birthRelativeSeconds=round(times.st_birthtime - end, 6),
                          lastWriteRelativeSeconds=round(times.st_mtime - end, 6))
    lines = (path / failed["log"]).read_text().splitlines()
    error = next(s for s in lines if s.startswith("AssertionError:"))
    source, = [s.strip() for s in lines if s.strip().startswith("assert phases[:6]")]
    row, = [json.loads(s) for s in lines if s.startswith("{") and json.loads(s)["case"] == case]
    assert row["phases"] == ["read"] * phases and row["elapsedMs"] == elapsed
    assert row["requestMs"] == 5000 and row["taskMs"] == 1500 and row["status"] == "timeout"
    assert error == "AssertionError: " + repr(row["phases"])
    arrival = row.get("arrivedMs")
    return dict(folder=folder, sdk=meta["sdk"], sdkSHA256=meta["sdk_sha256"],
                input=failed, observation=row, assertion=source, error=error, fileWindows=logs,
                arrivalToReturnMs=elapsed - arrival[-1] if arrival else None, hashes=hashes(files))


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__:
        raise SystemExit("需要 macOS 并启用断言。")
    sources = ["q21/accept.py", "q22/integration/timed.log", "q22/0/REPORT.md", "q22/0/inputs.sha256",
               "q22/0/send.log", "q22/0/repro.log", "q22/timeout/base.log", "q22/timeout/explicit-sync-delay.log",
               "q22/deadline/REPORT.md", "q22/deadline/old-01/summary.json", "q22/deadline/int-d/summary.json"]
    evidence = dict(
        fx11R=incident("q21/mac/fx11R", "context_summary_timeout", "task", 3, 2365,
                       ["context_deadline", "credential_route"]),
        core=incident("q22/integration/core", "chat_aux_summary", "task-deadline", 1, 1955, ["budget_preview"]),
        references=hashes([ROOT / "reports" / p for p in sources]))
    print(json.dumps(evidence, ensure_ascii=False, indent=2))
