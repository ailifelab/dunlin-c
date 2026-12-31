"""离线比对原包、SDK 与私有候选。保留真实执行、未执行和未知效果的差别。"""
import sys
from check import OUT, events, read, verify_clock, verify_flow, verify_history
from compare import extras
from diagnostics import check_progress


def summaries(key):
    target = OUT / (key + "-receipts")
    manifest = read(target / "manifest.json")
    rows = [line.split("\t", 2) for line in (target / "outcomes.tsv").read_text().splitlines()]
    assert manifest["stable"] and len(rows) == 15
    failed = [name for name, result, _ in rows if result != "pass"]
    assert manifest["exit"] == int(bool(failed))
    return {name: text for name, _, text in rows}, failed


def facts(group, name):
    folder = OUT / (group + "-matrix")
    result = read(folder / "results.json")
    assert result["stable"]
    run = result["runs"][name]
    data = read(folder / name / "observation.json")
    rows = events(folder / name / "timeline.csv")
    counts = verify_flow(name, data, run["exit"], rows)
    verify_clock(data, rows)
    stage = check_progress(data, rows)[:1]
    first, second = data["snapshots"]
    assert first == second and not first["grants"]
    body = []
    fields = {}
    if first["outcomes"]:
        item, = first["outcomes"]
        run_id = first["runs"][0][0]
        assert item["retryRun"] == data["result"]["retryRun"] == run_id
        assert item["id"] == f"{run_id}:{item['message']}:{item['through']}"
        fields = {k:v for k,v in item.items() if k not in ("text", "id", "retryRun")}
        body = item["text"].splitlines()[1:]
    records = [(r["call"], r["outcome"], r["stage"], r["sequence"], r["resultSHA256"]) for r in first["records"]]
    return (counts, data["result"]["status"], data["result"]["text"], stage, records, fields), body


def compare(candidate):
    verify_history()
    old, failed = summaries("mac3")
    assert (old, failed) == summaries("sdk5") and failed == ["skipped", "two-skipped"]
    current, remaining = summaries(candidate)
    assert not remaining and current.keys() == old.keys()
    assert [k for k in old if current[k] != old[k]] == failed
    for key in failed:
        assert old[key].rsplit("|", 1)[0] == current[key].rsplit("|", 1)[0]
    print("15 presentation cases, 13 identical, repaired", failed)
    assert extras("mac3") == extras("sdk5") == extras(candidate)
    print("7 original + 10 cancellation and budget cases identical")
    manifest = read(OUT / (candidate + "-matrix/inputs.json"))
    required = {"aux-lock-limited", "aux-sync-limited"}
    assert len(manifest["selected"]) >= 12 and required <= set(manifest["selected"])
    changed = set()
    for name in manifest["selected"]:
        result, body = facts("mac3", name)
        assert (result, body) == facts("sdk5", name)
        new, lines = facts(candidate, name)
        assert result == new, name
        if lines != body:
            assert lines[:-1] == body[:-1] and "依据已有结果继续" in body[-1]
            assert lines[-1] == "尚未取得工具结果。请核对时限后再继续。"
            assert result[0] == (1, 0, 1)
            changed.add(name)
        print(name, "HTTP/reads/skipped", *result[0], "permissions and receipts identical",
              "tail changed" if name in changed else "unchanged")
    assert changed == required
    print("PASS", candidate, len(manifest["selected"]), "matrix cases, changed", sorted(changed))


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin" or len(sys.argv) != 2:
        raise SystemExit("需要 macOS、启用断言与候选名。")
    compare(sys.argv[1])
