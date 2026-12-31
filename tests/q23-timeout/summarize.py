"""从两批已封存的日志汇总验收与单次耗时。只读运行，输出成功仅表示证据一致。"""
import csv
import hashlib
import json
import sys
from pathlib import Path

from check import OUT, EARLY, events, peak, read, select
from run import CASES, INPUT_CASES


def pinned(group, inputs):
    # 只读当时的构建通知与按字节保留的输入，不能用重建后的应用补证旧运行。
    marker = OUT / (group + ".ready")
    lines = marker.read_text().splitlines()
    hashes = []
    for name, digest in inputs.items():
        if name.startswith(("build/", "/")):
            label = "MacOS/" + Path(name).name if name.startswith("/") else name
            assert digest + "  " + label in lines
            if name.endswith(".dylib"):
                hashes.append(digest)
        else:
            paths = [OUT / ("archive-" + k) / name for k in ("mac2", "sdk3", "input")]
            if name == "reports/q23/lead/" + marker.name:
                paths = [marker]
            assert any(p.is_file() and hashlib.sha256(p.read_bytes()).hexdigest() == digest for p in paths), name
    only, = hashes
    return only


def group_data(group):
    libraries = set()
    for name in ("original/manifest", "matrix/inputs", "cancel/inputs", "compat-open/manifest",
                 "cold/manifest", "input/inputs"):
        meta = read(OUT / (group + "-" + name + ".json"))
        libraries.add(pinned(group, meta["inputs"]))
        if name.endswith("manifest"):
            assert meta["stable"]
    library, = libraries
    original = OUT / (group + "-original")
    assert [item["exit"] for item in read(original / "manifest.json")["results"]] == [0, 0]
    elapsed = {row["case"]: row["elapsedMs"] for path in sorted(original.glob("*.log"))
               for line in path.read_text().splitlines() if line.startswith("{") for row in [json.loads(line)]}
    assert len(elapsed) == 7
    folder = OUT / (group + "-matrix")
    matrix = read(folder / "results.json")
    runs = matrix["runs"]
    assert matrix["stable"] and list(runs) == CASES
    expected = [n for n in runs if n.endswith("-limited") and n.split("-")[1] in EARLY]
    assert len(expected) == 10 and all(runs[n]["exit"] == 1 for n in expected)
    failed = [n for n in runs if runs[n]["exit"] and n not in expected]
    assert all(row["exit"] in (0, 1) for row in runs.values())
    table = OUT / ("mac2-cpu.tsv" if group == "mac2" else "sdk3-all.tsv")
    with table.open() as stream:
        samples = [r for r in csv.DictReader(stream, delimiter="\t") if r.get("group", group) == group]
    assert [r["case"] for r in samples] == CASES
    assert [r["case"] for r in samples if r.get("verdict") == "fail"] == failed
    assert all(int(r["rawExit"]) == runs[r["case"]]["exit"] for r in samples)
    percentages = [float(r["oneCorePct"]) for r in samples]
    cancel = read(OUT / (group + "-cancel/results.json"))
    assert cancel["stable"] and len(cancel["runs"]) == 10
    assert all(item["exit"] == 0 for item in cancel["runs"].values())
    compat = OUT / (group + "-compat-open")
    assert read(compat / "manifest.json")["exit"] == 0 and len(read(compat / "observations.json")) == 12
    cold = OUT / (group + "-cold")
    stages = read(cold / "stages.json")
    missing = [s["stage"] for s in stages if not s["ok"]]
    assert len(stages) == 8 and read(cold / "manifest.json")["exit"] == int(bool(missing))
    batch = read(OUT / (group + "-input/results.json"))
    assert batch["stable"] and list(batch["runs"]) == INPUT_CASES
    assert [row["exit"] for row in batch["runs"].values()] == [1, 0, 1, 0]
    assert "PASS ['mac2-input', 'sdk3-input']" in (OUT / "input.audit.log").read_text()
    tails = []
    for case in ("aux-wire-limited", "aux-lock-limited", "aux-sync-limited"):
        first, second = read(folder / case / "observation.json")["snapshots"]
        assert first == second
        outcome, = first["outcomes"]
        assert "已保存 0 次工具结果" in outcome["text"]
        if "依据已有结果继续" in outcome["text"]:
            tails.append(case)
    return dict(sha256=library, originalMs=elapsed, matrix=dict(
        start=read(folder / "inputs.json")["start"], end=matrix["end"],
        rawExit0=sum(row["exit"] == 0 for row in runs.values()), rawExit1=sum(row["exit"] for row in runs.values()),
        expectedAssertionFailures=len(expected), independentPass=len(runs)-len(failed), failures=failed,
        processOneCorePct=[min(percentages), max(percentages)], samples=table.name),
        cancelAndLimitsPass=len(cancel["runs"]), projectionsPass=12, inputPass=len(batch["runs"]),
        coldFailures=missing, zeroResultTailFailures=tails)


def incident():
    folder = OUT / "sdk3-matrix/aux-control-limited"
    d = read(folder / "observation.json")
    lines = events(folder / "timeline.csv")
    wall = select(lines, "mark")[-1]["start_us"]
    active = [r for r in lines if r["stage"] < 99 and r["start_us"] < wall]
    polls = select(active, "cancel.poll")
    assert all(r["rc"] == 0 for r in polls)
    assert not d["handlers"] and not d["injected"] and "snapshots" not in d
    assert not select(active, "model.request", "tool.start", "tool.post_execute")
    points = {op: select(active, op)[0]["start_us"] for op in ("turn.start", "chat.commit", "turn.end")}
    return dict(case=folder.name, status=d["result"]["status"], http=0, toolReturns=0, reopen="unverified",
                cUs=wall, cpuUs=d["cpuNs"] // 1000, eventUs=points, turnUs=points["turn.end"]-points["turn.start"],
                cancelPolls=len(polls), maxPollGapUs=max(b["start_us"]-a["start_us"] for a,b in zip(polls, polls[1:])),
                syncCount=len(select(active, "sync")), syncSumUs=sum(r["wall_us"] for r in select(active, "sync")),
                syncMaxUs=peak(active, "sync"), writeMaxUs=peak(active, "write"), lockMaxUs=peak(active, "lock", "shm"),
                physicalCause="unverified")


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin":
        raise SystemExit("需要 macOS 并启用断言。")
    groups = {name: group_data(name) for name in ("mac2", "sdk3")}
    assert groups["mac2"]["matrix"]["end"] < groups["sdk3"]["matrix"]["start"]
    assert groups["sdk3"]["matrix"]["failures"] == ["aux-control-limited"]
    failed = any(g["matrix"]["failures"] or g["coldFailures"] or g["zeroResultTailFailures"] for g in groups.values())
    print(json.dumps(dict(requirement="Q23-TIME", status="fail" if failed else "pass",
                          gui=False, cli=False, groups=groups, incident=incident()), ensure_ascii=False, indent=2))
