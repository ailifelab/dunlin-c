"""离线检查公证规则。--replay 指向本地 reports 目录，原始日志只读。"""
import argparse
from collections import Counter
from contextlib import redirect_stdout
from copy import deepcopy
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import macos_notary as gate
from macos_release_dmg import checksum


def reject(reason, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except ValueError as exc:
        assert reason in str(exc), (reason, exc)
        return str(exc)
    raise AssertionError(f"未拒绝异常输入 {reason}")


def fixture(dmg=False):
    # 独立合成数据只用于边界测试。不改动真实回执，也不将其裁剪成成功样本。
    name = "fixture.dmg" if dmg else "fixture.zip"
    job = "abcdef12-2222-4333-8444-00000000000" + str(int(dmg))
    entries = []
    for i in range(18):
        item = dict(path=f"{name}/Dunlin Copilot.app/Contents/test-{i}", digestAlgorithm="SHA-256",
                    cdhash=f"{i % 15:040x}", arch="arm64")
        entries.append(item)
        if i < 10:
            entries.append(dict(item))
    if dmg:
        entries.append(dict(path=name, cdhash="f" * 40, digestAlgorithm="SHA-256"))
    stamp = hashlib.sha256(name.encode()).hexdigest()
    return (dict(id=job, name=name, sha256=stamp),
            dict(logFormatVersion=1, jobId=job, status="Accepted", statusCode=0,
                 statusSummary="Ready for distribution", archiveFilename=name, sha256=stamp,
                 uploadDate="2026-12-31T00:00:00Z", ticketContents=entries, issues=[] if dmg else None))


def invalid_logs():
    submission, log = fixture()
    gate.check_log(submission, log)
    for name in log:
        broken = dict(log)
        del broken[name]
        reject("", gate.check_log, submission, broken)
    for field, value in (("jobId", fixture(True)[0]["id"]), ("sha256", "9" * 64),
                         ("archiveFilename", "other.zip"), ("status", "Invalid"),
                         ("status", "In Progress"), ("statusCode", False), ("statusCode", 1),
                         ("statusSummary", "Invalid"), ("ticketContents", []),
                         ("logFormatVersion", True), ("issues", False), ("issues", {}),
                         ("issues", ""), ("issues", [None])):
        reject("", gate.check_log, submission, {**log, field: value})
    for severity in ("warning", "error", "unknown"):
        issue = dict(severity=severity, path="other.gz", message="new diagnostic")
        reject(f"{severity} other.gz new diagnostic", gate.check_log, submission, dict(log, issues=[issue]))
    for value in ("2026-12-31T00:00:00", "2026-02-30T00:00:00.8Z", "2026-12-31T00:00:00.Z",
                  "2026-12-31T00:00:00.1.2Z", "2026-12-31T00:00:00.01+00:60", None):
        reject("上传时间", gate.check_log, submission, dict(log, uploadDate=value))
    for field, value in (("jobId", "{" + log["jobId"] + "}"), ("jobId", log["jobId"].replace("-", "")),
                         ("sha256", log["sha256"] + " "), ("sha256", "G" * 64),
                         ("archiveFilename", log["archiveFilename"].upper())):
        reject("", gate.check_log, submission, {**log, field: value})
    print("PASS 缺字段、状态异常、身份错配、空票据、问题类型错误和未知警告均阻断")


def write_pair(folder, submission, log):
    raw = json.dumps(log).encode()
    folder.mkdir(exist_ok=True)
    (folder / "apple-log.json").write_bytes(raw)
    (folder / "submission.json").write_text(json.dumps(dict(submission, log_sha256=hashlib.sha256(raw).hexdigest())))


def format_checks(root):
    app, dmg = root / "mixed-app", root / "mixed-dmg"
    a, d = fixture(), fixture(True)
    for fraction in ("", ".1", ".12", ".123", ".1234", ".123456", ".123456789"):
        for zone in ("Z", "+00:00", "-08:00"):
            gate.check_log(a[0], dict(a[1], uploadDate="2026-12-31T12:30:59" + fraction + zone))
    for folder, (submission, log) in ((app, a), (dmg, d)):
        if folder == app:
            log["jobId"] = log["jobId"].upper()
            log["sha256"] = log["sha256"].upper()
        else:
            submission = dict(submission, id=submission["id"].upper(), sha256=submission["sha256"].upper())
        for row in log["ticketContents"][::2]:
            row["cdhash"] = row["cdhash"].upper()
        write_pair(folder, submission, log)
        path = folder / "submission.json"
        saved = json.loads(path.read_bytes())
        path.write_text(json.dumps(dict(saved, log_sha256=saved["log_sha256"].upper())))
    with patch.object(gate, "cdhash", return_value="f" * 40), redirect_stdout(io.StringIO()):
        assert gate.match_image(None, app, dmg).job == a[0]["id"]
    # 同一提交不能靠改变大小写同时充当应用和镜像的凭证。
    write_pair(dmg, dict(d[0], id=a[0]["id"]), dict(d[1], jobId=a[0]["id"]))
    reject("内层票据", gate.match_image, None, app, dmg)
    with patch.object(subprocess, "run") as run:
        run.return_value.stderr = "CDHash=" + "ABCDEF09" * 5 + "\n"
        assert gate.cdhash(None) == "abcdef09" * 5
        run.return_value.stderr *= 2
        reject("无法确定", gate.cdhash, None)
    print("PASS 仅规范化十六进制大小写和小数秒精度，重复提交、非法时间和文件名变动仍阻断")


def fixture_checks(root):
    app, dmg = root / "app", root / "dmg"
    a, d = fixture(), fixture(True)
    write_pair(app, *a)
    write_pair(dmg, *d)
    reject("提交类型", gate.read_receipt, app, True)
    reject("提交类型", gate.read_receipt, dmg)
    reject("缺少公证目录", gate.read_receipt, root / "missing")
    reject("未完整覆盖", gate.tickets, dict(a[1], ticketContents=a[1]["ticketContents"][:-1]), False)
    with patch.object(gate, "cdhash", return_value="f" * 40), redirect_stdout(io.StringIO()):
        assert gate.match_image(None, app, dmg) == gate.read_receipt(app)
    with patch.object(gate, "cdhash", return_value="e" * 40):
        reject("外层票据", gate.match_image, None, app, dmg)
    for field, value in (("path", "unrelated.app"), ("arch", "x86_64"),
                         ("digestAlgorithm", "SHA-1"), ("cdhash", "x" * 40)):
        bad = deepcopy(d[1])
        bad["ticketContents"][0][field] = value
        reject("票据", gate.tickets, bad, True)
    for delta in (-1, 1):
        bad = deepcopy(d[1])
        rows = bad["ticketContents"]
        if delta < 0:
            rows.pop()
        else:
            rows.append(dict(rows[-1]))
        reject("外层票据", gate.tickets, bad, True)
    bad = deepcopy(d[1])
    rows = bad["ticketContents"]
    rows[0] = dict(rows[2])
    write_pair(dmg, d[0], bad)
    reject("出现次数", gate.match_image, None, app, dmg)
    write_pair(dmg, d[0], dict(d[1], jobId=a[0]["id"]))
    reject("提交编号", gate.match_image, None, app, dmg)
    write_pair(dmg, dict(d[0], id=a[0]["id"]), dict(d[1], jobId=a[0]["id"]))
    reject("内层票据", gate.match_image, None, app, dmg)
    write_pair(dmg, *d)
    raw = app / "apple-log.json"
    raw.write_bytes(raw.read_bytes() + b"\n")
    reject("留档摘要", gate.read_receipt, app)
    raw.write_text('{"issues": [{"severity":"error"}], "issues":null}')
    reject("重复字段", gate.read_receipt, app)
    raw.write_text('{"issues": NaN}')
    reject("非法 JSON", gate.read_receipt, app)
    raw.unlink()
    reject("缺少原始文件", gate.read_receipt, app)
    print("PASS 合成双回执、外层签名、内层记录次数、归档类型、原始日志缺失及修改")


def upload_input(name):
    upload = Mock(spec=Path)
    upload.name = name
    upload.suffix = Path(name).suffix
    upload.is_file.return_value = True
    upload.is_symlink.return_value = False
    upload.stat.return_value.st_nlink = 1
    upload.open.side_effect = lambda mode: io.BytesIO(upload.name.encode())
    return upload


def download_checks():
    # 模拟镜像和校验文件的读取。命令行参数允许大写，同名校验文件仍要逐字节核对。
    record, _ = fixture(True)
    upload = upload_input(record["name"])
    expected = record["sha256"]
    sidecar = upload.with_suffix.return_value
    sidecar.is_file.return_value = True
    sidecar.is_symlink.return_value = False
    raw = f"{expected}  {upload.name}\n".encode()
    sidecar.stat.return_value.st_size = len(raw)
    sidecar.read_bytes.return_value = raw
    assert checksum(upload, expected.upper()) == expected
    reject("最终 SHA-256", checksum, upload, "0" * 64)
    sidecar.read_bytes.return_value = raw.upper()
    reject("校验文件", checksum, upload, expected)
    print("PASS 最终镜像摘要大小写兼容，错误值与校验文件变动仍阻断")


def collection_checks(root):
    # 只替代网络、签名展示和上传文件的读取边界，真实执行收集、留档和双回执检查。
    app, dest = root / "app", root / "capture"
    write_pair(app, *fixture())
    submission, response = fixture(True)
    upload = upload_input(submission["name"])
    job = submission["id"]
    raw = json.dumps(response).encode()
    with patch.object(subprocess, "run") as run, patch.object(gate, "cdhash", return_value="f" * 40):
        run.return_value = subprocess.CompletedProcess([], 0, raw)
        with redirect_stdout(io.StringIO()):
            gate.collect(upload, job, "test", dest, app_notary=app)
        run.assert_called_once_with(["/usr/bin/xcrun", "notarytool", "log", job, "--keychain-profile", "test"],
                                    stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, timeout=180, check=True)
        assert (dest / "apple-log.json").read_bytes() == raw
        assert gate.read_receipt(dest, True).job == job
        try:
            gate.collect(upload, job, "test", dest, app_notary=app)
        except FileExistsError:
            assert run.call_count == 1
        else:
            raise AssertionError("重复取回不得覆盖旧证据")
        run.reset_mock()
        warning = dict(response, issues=[dict(severity="warning", path="opaque", message="unrecognized")])
        run.return_value = subprocess.CompletedProcess([], 0, json.dumps(warning).encode())
        reject("unrecognized", gate.collect, upload, job, "test", root / "warning",
               app_notary=app, staple=True)
        assert run.call_count == 1 and run.call_args[0][0][2] == "log"
        assert (root / "warning/apple-log.json").read_bytes() == run.return_value.stdout
        upload.open.side_effect = [io.BytesIO(upload.name.encode()), io.BytesIO(b"changed")]
        reject("上传文件已改变", gate.collect, upload, job, "test", root / "changed", app_notary=app)
        assert not (root / "changed/submission.json").exists()
    print("PASS 只查询指定提交，阻断未知警告和上传文件漂移，不覆盖旧证据")


def staple_checks(root):
    # 测试调用顺序，不访问账号，不产生 ZIP、DMG 或应用副本。
    write_pair(root / "app", *fixture())
    for dmg in (False, True):
        record, response = fixture(dmg)
        upload = upload_input(record["name"])
        target = upload if dmg else root / "Dunlin Copilot.app"
        kwargs = {"app_notary": root / "app"} if dmg else {"app": target}
        with patch.object(subprocess, "run") as run, patch.object(gate, "cdhash", return_value="f" * 40), \
                patch.object(gate, "match_app") as match, redirect_stdout(io.StringIO()):
            issue = dict(severity="warning", message="could not be unpacked", path="worker-guest-base.gz")
            blocked = dict(response, issues=[issue])
            run.return_value = subprocess.CompletedProcess([], 0, json.dumps(blocked).encode())
            reject("无法解包", gate.collect, upload, record["id"], "test",
                   root / ("blocked-" + str(dmg)), staple=True, **kwargs)
            assert run.call_count == 1 and run.call_args[0][0][2] == "log"
            match.assert_not_called()
            run.reset_mock()
            run.return_value = subprocess.CompletedProcess([], 0, json.dumps(response).encode())
            gate.collect(upload, record["id"], "test", root / ("ok-" + str(dmg)), staple=True, **kwargs)
            log, verify, staple = [call[0][0] for call in run.call_args_list]
            assert log[1:4] == ["notarytool", "log", record["id"]]
            assert verify[:3] == ["/usr/bin/codesign", "--verify", "--strict"] and verify[-1] == target
            assert ("--deep" in verify) == (not dmg)
            assert match.call_count == int(not dmg)
            assert staple == ["/usr/bin/xcrun", "stapler", "staple", target]
            run.reset_mock()
            upload.open.side_effect = [io.BytesIO(upload.name.encode()), io.BytesIO(upload.name.encode()),
                                       io.BytesIO(b"changed after verification")]
            reject("装订前上传文件已改变", gate.collect, upload, record["id"], "test",
                   root / ("changed-late-" + str(dmg)), staple=True, **kwargs)
            assert run.call_count == 2 and run.call_args[0][0][0] == "/usr/bin/codesign"
    print("PASS 离线验收两阶段装订顺序，解包警告后无装订调用")


def complete_controls(app, dmg, tickets):
    # 正例使用独立的测试编号、上传内容和空问题清单。签名取自本地清单，历史票据只提供重复次数和对照值。
    inventory = json.loads((app / "cdhash.json").read_bytes())
    outer = json.loads((dmg / "signed.json").read_bytes())["cdhash"]
    local = {}
    for item in inventory:
        assert item["arch"] == "arm64"
        path = "Dunlin Copilot.app/" + item["path"]
        local[path] = item["cdhash"]
        if item["identifier"] in {"org.dunlin.desktop", "org.dunlin.command", "org.dunlin.desktop.project-command"}:
            local[path.rsplit("/Contents/MacOS/", 1)[0]] = item["cdhash"]
    assert len(inventory) == 15 and len(local) == 18
    original = json.loads((app / "apple-log.json").read_bytes())
    counts = Counter(row["path"].split("/", 1)[1] for row in original["ticketContents"])
    assert counts.keys() == local.keys() and sum(counts.values()) == 28
    with tempfile.TemporaryDirectory(prefix="dunlin-offline-") as folder:
        dirs = [Path(folder) / "app", Path(folder) / "disk"]
        for empty_app, empty_dmg in ((None, None), (None, []), ([], None), ([], [])):
            for disk, empty in enumerate((empty_app, empty_dmg)):
                record, log = fixture(bool(disk))
                name = record["name"]
                rows = [dict(path=name + "/" + path, cdhash=local[path], arch="arm64", digestAlgorithm="SHA-256")
                        for path in counts.elements()]
                if disk:
                    rows.reverse()
                    rows.insert(1, dict(path=name, cdhash=outer, digestAlgorithm="SHA-256"))
                write_pair(dirs[disk], record, dict(log, ticketContents=rows, issues=empty, offlineFixture=True))
                assert gate.read_receipt(dirs[disk], bool(disk)).entries == tickets[disk].entries
            with patch.object(gate, "cdhash", return_value=outer), redirect_stdout(io.StringIO()):
                assert gate.match_image(None, *dirs).entries == tickets[0].entries
    print("PASS 离线完整正例，28/29 条，空数组与 null 四种组合", app.name, dmg.name)


def replay(reports):
    prior = reports / "mac-upgrade-20261231"
    pairs = [(reports / "mac-notary-20261231", reports / "mac-dmg-20261231")]
    pairs += [(prior / ("notary" + n), prior / ("dmg" + n)) for n in ("", "8", "9")]
    jobs = set()
    previous = None
    for app, dmg in pairs:
        errors = reject("无法解包", gate.match_image, None, app, dmg)
        assert errors.count("could not be unpacked") == 2
        tickets = []
        for folder in (app, dmg):
            raw, _ = gate.document(folder / "apple-log.json")
            assert raw["status"] == "Accepted" and raw["statusCode"] == 0
            issue, = raw["issues"]
            assert issue["severity"] == "warning" and issue["path"].endswith("/worker-guest-base.gz")
            assert raw["jobId"] in errors and issue["path"] in errors and issue["message"] in errors
            jobs.add(raw["jobId"])
            tickets.append(gate.tickets(raw, folder == dmg))
        assert tickets[0].entries == tickets[1].entries
        assert tickets[1].outer == gate.document(dmg / "signed.json")[0]["cdhash"]
        complete_controls(app, dmg, tickets)
        if previous:
            reject("内层票据", gate.match_image_tickets, None, previous, tickets[1])
        previous = tickets[0]
        print("PASS 两份 Accepted 回执均因解包警告受阻", tickets[0].job, tickets[1].job)
    guest = reports / "mac-guest-format-20261231"
    for i in (1, 2):
        submission, _ = gate.document(guest / f"p{i}-submission.json")
        log, _ = gate.document(guest / f"p{i}-apple.json")
        jobs.add(log["jobId"])
        submission["name"] = submission["file"]
        if i == 1:
            errors = reject("无法解包", gate.check_log, submission, log)
            assert errors.count("could not be unpacked") == 2
            assert "/original/" in errors and "/tail-padded/" in errors
        else:
            gate.check_log(submission, log)
            assert log["issues"] is None
            reason = reject("非应用路径", gate.tickets, log, False)
            assert "dunlin-worker-guest-helper" in reason and len(log["ticketContents"]) == 1
    assert len(jobs) == 10
    print("PASS 真实诊断回执的两条警告全部检出，零问题回执通过日志检查但不能代替整包")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--replay", type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error("回归测试需要启用断言")
    invalid_logs()
    download_checks()
    with tempfile.TemporaryDirectory(prefix="dunlin-notary-") as tmp:
        fixture_checks(Path(tmp))
        format_checks(Path(tmp))
        collection_checks(Path(tmp))
        staple_checks(Path(tmp))
    if args.replay:
        replay(args.replay)
