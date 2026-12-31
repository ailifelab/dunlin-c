"""只读核对 Q23 既有回执、主线构建指纹和证据引用，绝不派发工具。"""
import hashlib
import json
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[2]
repo = root / "reports/q23"
proof = repo / "permissions"
assert sys.flags.isolated and __debug__


def read(name):
    return (proof / name).read_text()


def entries(file, prefix):
    return [json.loads(line[len(prefix):]) for line in read(file).splitlines() if line.startswith(prefix)]


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def historical():
    # 独立复核当时断言与实际回包的差别，不能把未收集到的批准来源补写到旧回执。
    old = "ui3-shell_deny.log"
    calls = entries(old, "POST ")
    assert len(calls) == 2 and calls[0][2]["role"] == "user" and calls[1][2]["role"] == "tool"
    assert "shell_session_run" in calls[0][1] and "SHELL DENIAL completed 0" in read(old)
    data = json.loads(calls[1][2]["content"])
    assert (data["state"], data["exit_code"], data["output"]) == ("completed", 0, "q23")
    assert "Precondition failed" in read(old)
    assert read("ui3b-shell_request_deny.log").count("SHELL DENIAL denied 1") == 2
    forced = "ui3-shell_bundle.log"
    requests = [args for args, *_ in entries(forced, "CLI ") if "followup" in args]
    assert len(requests) == 1 and "--terminal-approval" in requests[0]
    assert entries(forced, "JOURNAL ")[0][1]["state"] == "denied"
    print("PASS archived GUI and owner difference, request refused twice, original failure retained", sha(proof / old))


def current():
    for name, expected in (("modes-owner-mac2w.log", [("request", False), ("agent", False), ("agent", True)]),
                           ("modes-gui-mac2wb.log", [("request", False), ("agent", False)]),
                           ("modes-task-mac2w.log", [("request", True), ("agent", True)])):
        rows = entries(name, "RESULT ")
        assert [(r[1], r[2]) for r in rows] == expected
        for _, mode, forced, snapshot, risk, grant in rows:
            assert snapshot == [mode, 1 if forced else None]
            approved = mode == "agent" and not forced
            assert grant["allowed"] is approved and grant["active"] is False
            assert risk == (["builtin-action", "host_policy", "allow", ""] if approved else
                            ["builtin-action", "host_envelope", "mode-policy", ""])
            assert grant["executionStatus"] == ("failed" if approved else "denied")
            print("PASS", name, mode, forced, risk[1:3], grant["executionStatus"])
        assert "shell_session_run\\r\\n" not in read(name)
    audit, duration, roles = entries("mac2-timeout.log", "EXPIRED ")[0]
    assert audit["state"] == "expired" and 119 <= duration < 141 and roles == ["user"]
    assert "ROTATION preserved false cleared true" in read("gui-rotation-mac2.log")
    for route, count in {"locked": 1, "rotation": 1, "accounts": 3, "batch": 1,
                         "speech": 0, "rollback": 0}.items():
        log = "auth-" + route + "-mac2fix.log"
        assert len(entries(log, "LOCAL TLS POST ")) == count
        assert "PASS HIDDEN " + route + " visible windows 0" in read(log) and "Traceback" not in read(log)
    assert "ROTATION preserved true cleared false" in read("auth-rotation-mac2fix.log")
    assert "CLEANUP ok reads [true, false] writes [true, false] clears 1" in read("auth-accounts-mac2fix.log")
    assert "CLEANUP locked reads [true, false] writes [true] clears 0" in read("auth-locked-mac2fix.log")
    assert read("auth-rollback-mac2fix.log").count("PASS ROLLBACK ") == 5
    print("PASS deadline", duration, "and six isolated Swift cases")


def inputs():
    lead = repo / "lead"
    left, right = [json.loads((lead / ("mac2-" + label + ".json")).read_text()) for label in ("before", "after")]
    differences = [p for p in sorted(set(left) | set(right)) if left.get(p) != right.get(p)]
    print("Snapshot difference", differences)
    assert not [p for p in differences if not p.startswith("tests/")]
    entry = "dunlin-copilot/macos/Sources/DunlinApp/Agent/GrantStore.swift"
    for source in ("desktop/permissions.c", "modules/native_task_service/service.c",
                   "modules/native_task_service/owner.h", "dunlin-command/src/desktop_grants.inc",
                   "dunlin-command/src/main.c", entry):
        assert left[source] == right[source]
        print("mac2 inputs", source, left[source])
    assert left[entry] + " " + entry in read("compile-m2g.log")
    print("GrantStore compiled after mac2", next(l for l in read("compile-m2grant.log").splitlines() if l.endswith(entry)))
    stamped = [line.split()[0] for line in (lead / "mac2.ready").read_text().splitlines() if "  " in line and len(line.split()[0]) == 64]
    assert len(stamped) == 4 and all(read("mac2-fingerprints.log").count(value) >= 2 for value in stamped)
    for filename in ("rows.json", "rows-source-mac2fix.json"):
        rows = json.loads(read(filename))
        assert [row["id"] for row in rows] == ["B07", "B09", "B10", "B11"]
        for row in rows:
            assert set(row) == {"id", "cli", "gui", "status", "evidence", "limits"}
            assert row["status"] in {"pass", "fail", "unverified", "not_applicable"}
            assert row["evidence"] and all((root / p).is_file() and (root / p).stat().st_size for p in row["evidence"])
        print("PASS references", filename, [(r["id"], r["status"]) for r in rows])


historical()
current()
inputs()
