"""只读核对 mac3、sdk5 的原位指纹、离屏宿主、两端审计回执及历史失败。"""
import hashlib
import json
from pathlib import Path
import sys

tests = Path(__file__).resolve().parent
sys.path.insert(0, str(tests))
from binaries import verify

assert __debug__ and sys.flags.isolated
root = tests.parents[1]
lead = root / "reports/q23/lead"
group = lead.parent / "permissions"
out = group / "mac3"
cli, debug, sdk = map(Path, sys.argv[1:])
engine = cli.parents[1] / "Helpers/Dunlin Command.app/Contents/MacOS/dunlin"


def sha(p):
    with p.open("rb") as s:
        return hashlib.file_digest(s, "sha256").hexdigest()


def lines(text, tag):
    return [json.loads(s[len(tag) + 1:]) for s in text.splitlines() if s.startswith(tag + " [")]


def inputs():
    assert debug == cli.with_name("Dunlin Copilot.debug.dylib") and sdk == root / "build/q23-e/libdunlin-test.dylib"
    for lib in (debug, sdk):
        verify(cli, lib)
    for item in ("mac3.ready", "sdk5.ready"):
        assert (out / item).read_bytes() == (lead / item).read_bytes()
    files = [lead / ("mac3-" + k + ".json") for k in ("before", "after")]
    a, b = [json.loads(p.read_text()) for p in files]
    changed = sorted(k for k in set(a) | set(b) if a.get(k) != b.get(k))
    assert changed == ["tests/q23-timeout/progress_audit.py"]
    assert all(sha(p) in (out / "fingerprints.log").read_text() for p in files)
    print("Build difference", changed)
    for p in ("desktop/permissions.c", "modules/native_task_service/service.c", "modules/native_task_service/owner.h",
              "dunlin-command/src/desktop_grants.inc", "dunlin-command/src/desktop_providers.c",
              "dunlin-command/src/main.c", "tests/cli_desktop_grants.py"):
        assert a[p] == b[p]
        print("Build input", a[p], p)
    for kind in ("m3g", "m3s"):
        source = (out / ("compile-" + kind + ".log")).read_text()
        swift = [line.split(" ", 1) for line in source.splitlines() if line[64:].startswith(" dunlin-copilot/")]
        assert len(swift) >= 10 and all(a[path] == digest == b[path] for digest, path in swift)
        entry = "dunlin-copilot/macos/Sources/DunlinApp/Agent/GrantStore.swift"
        assert a[entry] + " " + entry in source and a[entry].startswith("d00bcd2c")
        assert sha(tests / "Host.swift") + " tests/q23-permissions/Host.swift" in source
        print("Swift", kind, len(swift), "matching production inputs", a[entry], entry)
    print("PASS in-place bundle and independent SDK", sha(debug), sha(sdk))


def snapshots(text, cases):
    receipts = lines(text, "RESULT")
    assert [(r[1], r[2]) for r in receipts] == cases
    runs = lines(text, "RUNS")
    assert len(runs) == len(cases)
    for i, ((chat, mode, forced, snap, risk, grant), (all_runs, new)) in enumerate(zip(receipts, runs)):
        assert len(all_runs) == i + 1 and len(new) == 1 and new[0][1:] == [chat, *snap]
        assert snap == [mode, 1 if forced else None]
        allowed = mode == "agent" and not forced
        assert grant["allowed"] is allowed and not grant["active"]
        assert risk == ["builtin-action", "host_policy", "allow", ""] if allowed else (
            risk == ["builtin-action", "host_envelope", "mode-policy", ""])
        assert grant["executionStatus"] == ("failed" if allowed else "denied")
    assert "shell_session_run\\r\\n" not in text


def grants(logs):
    expected = {"rotation": [("rotate", 200)], "locked": [("locked", 200)], "rollback": [], "speech": [],
                "accounts": [("retry", 503), ("manual", 403), ("ok", 200)], "batch": [("batch", 503)]}
    expected["command"] = expected["accounts"] + expected["rotation"]
    for part, calls in expected.items():
        assert lines(logs[part], "LOCAL TLS POST") == [[k, v, "verified synthetic body"] for k, v in calls]
        if part != "command":
            assert "PASS HIDDEN " + part + " visible windows 0" in logs[part]
    assert "ROTATION preserved true cleared false" in logs["rotation"]
    for name, route in [("rotate", "rotation"), ("locked", "locked")]:
        assert "CLEANUP " + name + " reads [true, false] writes [true] clears 0" in logs[route]
    assert "CLEANUP ok reads [true, false] writes [true, false] clears 1" in logs["accounts"]
    assert logs["rollback"].count("PASS ROLLBACK ") == 5
    for k in ("rotate", "locked", "unicode"):
        assert "PASS ROLLBACK " + k + " reads [false] writes [true] cleared false" in logs["rollback"]
    assert "PASS ROLLBACK same reads [false] writes [true, false] cleared true" in logs["rollback"]
    assert "PASS ROLLBACK save-failed reads [] writes [true] cleared false" in logs["rollback"]
    batch = lines(logs["batch_limits"], "GRANT")
    assert [step[1] for step in batch] == [64, 64, 1, 0, 0, 0, 0]
    assert batch[3][4].count("to confirm [cancel]") == 50
    assert len(json.loads(batch[3][3])["results"]) == 50 and not json.loads(batch[-1][3])["attempts"]
    assert "PASS altered lease and selected identity" in logs["edges"] and "PASS exact IPC" in logs["edges"]
    print("B11", {part: len(calls) for part, calls in expected.items()}, "50 local-only, 51st unchanged")


def run(label, lib, host):
    logs = {}
    build = (out / ("compile-" + host + ".log")).read_text()
    sign = (out / ("sign-" + host + ".log")).read_text()
    command = (out / ("compile-" + label + "-command.log")).read_text()
    assert sha(lib) in build and sha(lib) in command and sha(tests / "account.c") in command
    checks = {str(p): sha(p) for p in (cli, engine, lib, tests / "permissions.py")}
    for p in sorted(out.glob(label + "*-*.log")):
        tag, name = p.stem.split("-", 1)
        if name == "batch_limits-binding":
            continue
        reruns = {"owner", "task", "gui", "batch_limits"} if label == "mac3" else {"gui"}
        if tag != label + ("b" if name in reruns else ""):
            continue
        text = p.read_text()
        assert all(s not in text for s in ("Traceback", "Precondition failed", "AssertionError", "UNVERIFIED")), p
        first = text.splitlines()[0].split(" ", 1)
        assert first[0] in ("BEGIN", "INPUT") and "\nPASS " in text, p
        args, digests, *suffix = json.loads(first[1])
        assert args[1:3] == [str(cli), str(lib)] and digests == checks, p
        if name != "contract":
            assert args[3:] == [name]
        if Path(args[0]).name == "permissions.py":
            assert lines(text, "END")[0][0] == checks and lines(text, "PASS") == [[name]]
        elif suffix:
            assert suffix == [sha(root / "tests/cli_desktop_grants.py" if name == "edges" else Path(args[0]))]
        for argv, fingerprint in lines(text, "SWIFT"):
            assert host in Path(argv[0]).parts and (fingerprint in build or fingerprint in sign)
            assert argv[1] != "shell-deny" and "PASS HIDDEN " + argv[1] + " visible windows 0" in text
        logs[name] = text
    assert lines(logs["command"], "C PROBE")[0][1] in command
    want = set(("accounts active baseline batch batch_limits buttons cancel command contract deadline disconnect "
                "early_no edges existing gui idle locked lost native owner projections ptc rollback rotation shell "
                "shell_ui speech surface task tasks terminal").split())
    if label == "mac3":
        want.update(("code", "timeout"))
        row, duration, roles = lines(logs["timeout"], "EXPIRED")[0]
        assert row["state"] == "expired" and 119 <= duration < 141 and roles == ["user"]
        print("B07 timeout", duration, row["state"])
        all_runs, new = lines(logs["owner"], "RUNS")[-1]
        prior = max(r for r in all_runs if r[1] == "agent")
        print("B09 lexical lookup vs exact new run", prior, new[0])
    assert set(logs) == want, set(logs) ^ want
    for name, expected in dict(deadline="expired", idle="expired", lost="disconnected",
                               early_no="denied", cancel="cancelled").items():
        case, _, status, audit = lines(logs[name], "B07 review end")[0]
        assert case == name and status == audit["state"] == expected
    assert "PASS B07 real NSButton.performClick" in logs["buttons"]
    assert "SETTLED interrupted not_executed" in logs["tasks"]
    assert lines(logs["active"], "REOPEN")[0][1:] == ["test-owned", "prevent.txt absent"]
    assert "PASS real owner IPC" in logs["native"]
    for part in ("ptc", "code") if label == "mac3" else ("ptc",):
        pair = lines(logs[part], "PTC READBACK")[0][1]
        assert pair[0][1]["text"] == "owned" and pair[1] == ["code-deny", "denied"]
    saved = [("request", False), ("agent", False)]
    snapshots(logs["gui"], saved)
    snapshots(logs["owner"], saved + [("agent", True)])
    snapshots(logs["task"], [("request", True), ("agent", True)])
    grants(logs)
    print("PASS", label, len(logs), *sorted(logs))


def history():
    snapshot = group / "mac2-snapshot"
    manifest = (snapshot / "mac2-evidence.sha256").read_text()
    assert manifest == (group / "mac2-evidence.sha256").read_text()
    for line in manifest.splitlines():
        digest, name = line.split("  ", 1)
        assert sha(snapshot / name) == digest, name
        if name.endswith(".log"):
            assert sha(root / name) == digest, name
    assert "ROTATION preserved false cleared true" in (group / "gui-rotation-mac2.log").read_text()
    assert (group / "ui3b-shell_request_deny.log").read_text().count("SHELL DENIAL denied 1") == 2
    assert "PASS archived GUI and owner difference" in (out / "history-check.log").read_text()
    assert "AssertionError" in (out / "mac3-owner.log").read_text()
    assert sha(out / "modes-first.py.txt") in (out / "mac3-owner.log").read_text()
    assert sha(out / "batch_limits-first.py.txt") in (out / "mac3-batch_limits.log").read_text()
    print("PASS history", len(manifest.splitlines()), "unchanged, first fixture failures retained")
    rows = json.loads((group / "rows.json").read_text())
    assert [r["id"] for r in rows] == ["B07", "B09", "B10", "B11"]
    for row in rows:
        assert set(row) == set("id cli gui status evidence limits".split()) and row["status"] == "pass"
        for path in row["evidence"]:
            assert not Path(path).is_absolute() and (root / path).resolve().is_relative_to(group)
            assert (root / path).is_file() and (root / path).stat().st_size > 0
        print("PASS references", row["id"], len(row["evidence"]))


inputs()
run("mac3", debug, "m3g")
run("sdk5", sdk, "m3s")
history()
