"""从人工预期和原始响应反算结果。业务不通过与档案矛盾是两类错误。"""
from collections import Counter
import json
from pathlib import Path
import re
from types import SimpleNamespace
from artifacts import INDEX, inventory

from boundaries import ARCHIVE, COLD, PLAIN, check_batch, check_members, invalid_selections, new_queries, pixel
from cases import FILE, FORBIDDEN, INVALID, OFFLINE, PRIVATE, QUERIES, views
from probe import fields_are, validate_result
from routing import BASE, HERE, REPORT, check, digest, dispatch, examples, help_mentions, word


def matched(obj, expected, who):
    for k, v in expected.items():
        check(type(obj[k]) is type(v) and obj[k] == v, who + " 不符 " + k)


def sha(text):
    check(isinstance(text, str) and re.fullmatch("[a-f0-9]{64}", text), "摘要不合法")
    return text


def boundary(item, cmd, tty):
    code, note = item["exit_code"], item["reason"]
    if code == 69 and re.search(r"identity|initialization requires", note, re.I):
        return "identity"
    if cmd == "review" and code == 69 and note == "Native desktop owner unavailable.":
        return "owner"
    if code == 64 and ("terminal" in note or cmd == "queue-withdraw" and not tty):
        return "terminal"
    return "unexpected"


def verify_routes(log, registry, manifest):
    platform = {"Darwin": "mac", "Linux": "linux"}[log["system"]]
    expected = [e for e in examples(manifest) if e[0] in ("both", platform)]
    check(len(log["rows"]) == len(expected), "路由样例数不符")
    check(digest(log["help"].encode()) == log["help_sha256"], "帮助摘要不符")
    for (_, group, name, spec), row in zip(expected, log["rows"]):
        actual = dispatch(name, group, registry)
        shown = help_mentions(log["help"], name)
        end = boundary(row["pipe"], name, False)
        check(end == row["pipe"]["boundary"] and ("pty" in row) == (end == "terminal"), "拒绝边界不符 " + spec)
        if end == "terminal":
            end = boundary(row["pty"], name, True)
            check(end == row["pty"]["boundary"], "终端分类不符 " + spec)
        state = "fail" if actual != group or not shown or end == "unexpected" else "unverified"
        matched(row, dict(group=group, command=name, spec=spec, route=actual, status=state, help=shown), spec)
    counts = Counter(r["status"] for r in log["rows"])
    matched(log, dict(counts=dict(counts), exit_code=int(bool(counts["fail"])), errors=[]), "分派统计")
    return dict(counts=log["counts"], terminal=Counter(r.get("pty", r["pipe"])["boundary"] for r in log["rows"]),
                calls=len(expected) + sum("pty" in r for r in log["rows"]))


def read_cases(seed):
    regular = views(SimpleNamespace(goal=dict(id=seed["goal"]), reminder=dict(id=seed["reminder"])))
    for prefix in ("goal", "reminder"):
        check(re.fullmatch(("goal" if prefix == "goal" else "schedule") + "-[a-f0-9]{32}", seed[prefix]),
              "夹具动态标识不符")
    for spec, exp in {**regular, **QUERIES}.items():
        yield "held", spec, exp, 0
    for spec, code in INVALID.items():
        yield "held", spec, {}, code
    for spec in OFFLINE:
        yield "held", spec, {}, 69
    for spec in {**regular, **QUERIES}:
        yield "mismatch", spec, {}, 69
    for _ in range(2):
        yield "selection", "project-references proj", {}, 0
    for spec, exp in regular.items():
        yield "cold", spec, exp, 0
    for spec, exp in QUERIES.items():
        yield "exclusive", spec, exp, 0
    for spec in ("draft first", "queue-list buffer", "attachment-list buffer", "plan-draft first",
                 "goal-detail todo", "project-references proj", "schedule-history later", "agent-next proj",
                 "knowledge-get doc", "messages first", "permissions first", "models 0 1"):
        yield "after", spec, regular[spec], 0


def private(row, spec, code):
    sha(row["stdout_sha256"])
    sha(row["stderr_sha256"])
    data = json.dumps(row.get("reply"), ensure_ascii=False).replace("\\n", "\n")
    for token in FORBIDDEN + [v for k, v in PRIVATE.items() if not spec.startswith(k + " ") or code]:
        check(token not in data, "探针发现不应出现的私有值 " + spec)


def verify_reads(log):
    expected = list(read_cases(log["seed"]))
    check(len(log["cases"]) == len(expected), "读探针缺行或重复")
    counts = Counter()
    gates, writes, selection, ok = [], {}, [], []
    for row, (phase, spec, fields, code) in zip(log["cases"], expected):
        identity = "wrong" if phase == "mismatch" else "local"
        gate = phase == "held" and spec in QUERIES and row["exit_code"] == 69
        actual = 69 if gate else code
        state = "fail" if gate else "pass"
        private(row, spec, code)
        matched(row, dict(phase=phase, spec=spec, identity=identity, expected=fields, expected_exit=code,
                          exit_code=actual, status=state), phase + " " + spec)
        if row.get("usage"):
            check(code == 64 and "reply" not in row, "不能用帮助代替响应")
        else:
            validate_result(spec, row["reply"], actual, fields)
            if not actual and spec == "identity-current":
                check(set(row["reply"]) == {"epoch", "identity", "current"} and
                      set(row["reply"]["current"]) == {"id", "name", "kind", "selected", "hidden", "members"},
                      "当前身份投影异常")
        if gate:
            check("writer" in row["reply"]["text"], "与持锁无关的拒绝")
            gates.append(spec)
        if phase == "held" and not actual:
            ok.append(spec)
        if phase == "selection":
            selection.append(row["reply"]["references"])
        if phase == "exclusive" and row["file_changes"]:
            writes[spec] = row["file_changes"]
        counts[phase + "/" + state] += 1
    old = digest(FILE.encode())
    new = digest(("Q21_CHANGED_" + "y"*7000).encode())
    for entries, state, value in zip(selection, ("current", "changed"), (old, new)):
        check(entries == [dict(path="sample.txt", state=state, baselineSHA=old, currentSHA=value)],
              "项目版本未按预期变化")
    ref = log["references"]
    check(ref["before"] == selection[0] and ref["after"] == selection[1] and ref["stale"]["error"]
          and ref["omitted_includes_changed"] == ref["omitted"]["changed_in_input"], "引用验证缺失")
    matched(ref["empty"], dict(sha256=[], changed_in_input=False), "空选择")
    matched(ref["current"], dict(sha256=[new], changed_in_input=True), "当前选择")
    check(ref["current"]["input_bytes"] > ref["empty"]["input_bytes"] > 0, "引用未展开")
    matched(log, dict(counts=dict(counts), errors=[], held_changes=[], cold_changes=[],
                      exit_code=int(bool(gates))), "读取统计")
    return dict(counts=dict(counts), calls=len(expected), failed=gates, writes=writes, held_ok=ok,
                omitted=ref["omitted_includes_changed"])


def verify_edges(log):
    rows = iter(log["rows"])

    def take(phase, spec, codes, identity="local", tty=False, data=b""):
        r = next(rows)
        private(r, spec, r["exit_code"])
        matched(r, dict(phase=phase, identity=identity, spec=spec, expected_exit=codes,
                        input_sha256=digest(data), tty_stderr=tty), "独立验证 " + spec)
        check(r["exit_code"] in codes and (phase == "fresh" or not r["changed"]), "状态或文件异常")
        if r["exit_code"] and not (r["exit_code"] == 64 and r.get("usage")):
            validate_result(spec, r["reply"], r["exit_code"], {})
        return r

    auth = take("held", PLAIN, [69, 0])
    if not auth["exit_code"]:
        fields_are(auth["reply"], {"credential": "not_required", "id": "p"})
    for name, cred in (("web-search-show", "not_checked"), ("web-search-check", "disabled")):
        fields_are(take("held", name, [0])["reply"], {"credential": cred, "engine": "exa", "enabled": False,
                                                    "pending_cleanup": False, "connection": "not_tested"})
        take("held", name, [69], "other")
    version = log.get("schema", 1)
    check(version in (1, 2, 3, 4, 5), "不认识的反例版本")
    queries = new_queries(version, log["system"]) if version >= 2 else {}
    if version >= 2:
        for spec, fields in queries.items():
            data = ARCHIVE if spec.startswith("--stdin") else b""
            reply = take("new", spec, [0], data=data)["reply"]
            fields_are(reply, dict(fields, identity="local"))
            if spec == "sessions 0 10":
                check_members(reply)
            if spec == "session-delete-batch preview":
                check_batch(reply)
            take("new", spec, [69], "other", data=data)
        take("new", "--stdin transcript-preview", [1],
             data=b'{"title":"bad","messages":[{"role":"tool","content":"test"}]}')
    for spec in invalid_selections():
        take("invalid", spec, [64])
    selection = take("image", "attachment-list todo", [0])["reply"]
    fields_are(selection, {"items.0.format": "png", "items.0.sha256": digest(pixel())})
    correct = sha(selection["revision"])
    wrong = ("0" if correct[0] != "0" else "1") + correct[1:]
    prefix = "--stdin attachment-send todo req "
    old = take("image", prefix + wrong, [1], tty=True, data=b"caption")
    empty = take("image", prefix + correct, [64])
    if version >= 2:
        preview = take("image", "attachment-preview todo " + correct, [0], tty=True)
        check(preview["reply"] == selection and all(k in preview["preview"] for k in
              ("sample.png", "1x1", digest(pixel()))), "图片预览异常")
        take("image", "attachment-preview todo " + wrong, [1], tty=True)
        take("image", prefix + correct, [1], data=b"caption")
        blocked = take("image", prefix + correct, [1], tty=True, data=b"caption")
        check(blocked["decision"] == "n" and all(k in blocked["prompt"] for k in
              ("caption", "sample.png", digest(pixel()), "Upload this selection?")), "无独立核对或没有拒绝")
    else:
        blocked = take("image", prefix + correct, [1, 69], tty=True, data=b"caption")
    check("selection" in old["reply"]["text"] and "caption" in empty["reply"]["text"] and
          any(w in blocked["reply"]["text"] for w in ("terminal", "upload")), "图片拒绝原因不符")
    check(take("image", "attachment-list todo", [0])["reply"] == selection, "附件发生变化")
    writes = {}
    for spec in COLD:
        first, second = take("fresh", spec, [0]), take("fresh", spec, [0])
        fields_are(first["reply"], {"identity": "local", "credential": "not_required", "id": "p"} if spec == PLAIN
                   else {"identity": "local", "sources.0.id": "dunlin-common"} if spec == "plugin-community-list"
                   else {"identity": "local", "sources": []})
        check(first["reply"] == second["reply"] and not second["changed"], "重复查询异常")
        if first["changed"]:
            writes[spec] = first["changed"]
    check(next(rows, None) is None, "额外样例")
    matched(log, dict(errors=[], exit_code=int(bool(writes or auth["exit_code"] or
                      version == 1 and "terminal" in blocked["reply"]["text"]))), "独立统计")
    return dict(calls=len(log["rows"]), provider_exit=auth["exit_code"], writes=writes,
                image_refusal=blocked["reply"]["text"], independent_denial=version >= 2,
                held_ok=list(queries) + ["web-search-show", "web-search-check"])


def bundle(tag, build):
    check(all(re.fullmatch(r"[A-Za-z0-9_-]+", x) for x in (tag, build)), "标签不合法")
    folder = REPORT / "inputs" / build
    paths = [REPORT / kind / (tag + ".json") for kind in ("routes", "runs", "edges")]
    build_log = folder / "build.json"
    files = paths + [build_log, folder / "build.log", folder / "desktop_features.inc", folder / "commands.txt"]
    check(all(f.resolve() == f for f in files), "拒绝证据链接")
    routes, reads, edges, meta = [json.loads(f.read_text()) for f in paths + [build_log]]
    expected = {**routes["inputs"]}
    binary = routes["binary"]
    check(binary == ".tmp/q21-parity/" + build + "/dunlin" and
          sha(routes["binary_sha256"]) == meta["outputs"][binary], "二进制与构建不符")
    check(meta["outputs"][str(Path(binary).with_name("build.log"))] == digest(files[4].read_bytes()), "构建日志摘要")
    for evidence in (reads, edges):
        check(evidence["inputs"][:2] == reads["inputs"][:2] and
              evidence["inputs"][0] == {"path": binary, "sha256": routes["binary_sha256"]}, "命令或夹具库混用")
        check(evidence["help_sha256"] == routes["help_sha256"] and evidence["system"] == routes["system"] and
              evidence["machine"] == routes["machine"], "混入其他平台或另一份帮助")
        for rec in evidence["inputs"]:
            check(expected.setdefault(rec["path"], rec["sha256"]) == rec["sha256"], "同路径不同输入")
    check(reads["help"] == routes["help"], "实际帮助不同")
    unavailable = []
    saved_files = inventory()["files"] if INDEX.exists() else {}
    for path, value in expected.items():
        f = BASE / path
        check(not Path(path).is_absolute() and ".." not in Path(path).parts, "路径越界")
        if path.startswith("dunlin-command/src/"):
            check(meta["inputs"].get(path) == value, "分派证据与编译输入错版 " + path)
        backup = folder / f.name
        if backup.is_file() and path.startswith(("tests/", "dunlin-command/")):
            check(backup.resolve() == backup and digest(backup.read_bytes()) == value, "归档输入已变化 " + path)
            files.append(backup)
        elif saved_files.get(path) != value and (not f.is_file() or digest(f.read_bytes()) != value):
            unavailable.append(path)
    current = [path for path, value in meta["inputs"].items() if path.startswith(("dunlin-command/", "include/",
               "desktop/", "modules/")) and (not (BASE / path).is_file() or digest((BASE / path).read_bytes()) != value)]
    check(not [p for p in unavailable if p.startswith("tests/")], "缺少探针输入")
    result = dict(tag=tag, machine=routes["machine"], system=routes["system"], binary=routes["binary_sha256"],
                  library=reads["inputs"][1], sources_changed=current, inputs_unavailable=unavailable,
                  routes=verify_routes(routes, files[5].read_text(), files[6].read_text()),
                  read=verify_reads(reads), edges=verify_edges(edges))
    return result, routes["rows"], files
