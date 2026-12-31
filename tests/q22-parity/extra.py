"""在自有身份上复核正反向差距。固定空服务商，不写入账号、密钥或模型任务。"""
import ctypes as C
import json
import os
import subprocess
from base import Seed, cases, check, digest, isolated, probe
from boundaries import ARCHIVE, check_batch, check_members, new_queries
from capture import READS


def wire(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


class Alone(Seed):
    def prepare(self):
        model = dict(endpoint="http://127.0.0.1:9/Q21_ROUTE", authentication="none", protocolName="chat",
                     id="solo", name="合成独立配置", providerID="", model="independent", maxOutput=256)
        saved = self.call("config.save", revision=0, providers=[], models=[model])
        check(not saved["providers"] and len(saved["models"]) == 1 and saved["revision"] == 1, "独立配置建立失败")


def more_cases():
    return {**new_queries(5, "Darwin"), **READS,
            "session-migration": {"kind": "initial_format", "version": 1, "backup": "",
                                  "backupExists": False, "backupBytes": 0},
            "--revision 1 provider-check p": {"revision": 1, "id": "p", "credential": "not_required"}}


def compare_state(lib, root, op):
    read = lib.dc_read_identity_view
    read.argtypes = [C.c_char_p] * 3
    read.restype = C.c_void_p
    raw = read(bytes(root), b"local", wire(dict(op=op, chat="later")))
    check(raw, "共享读视图无结果")
    try:
        data = json.loads(C.string_at(raw))
        check(data.get("ok") and "next" not in data["data"], "定时任务单页异常")
        return [{k: row[k] for k in ("id", "revision", "state", "targetMs")} for row in data["data"]["items"]]
    finally:
        lib.dc_free(raw)


def capture(cli, library, report):
    def invoke(spec, expected=None, code=0, person="local", body=b"", change=False):
        before = probe.snapshot(seed.base)
        p = subprocess.run([str(cli), "--json", "--desktop-data", str(seed.root),
                            "--identity", person, *spec.split()], input=body, capture_output=True, timeout=8)
        changes = probe.diff(before, probe.snapshot(seed.base))
        row = dict(phase=phase, spec=spec, identity=person, expected=expected or {}, expected_exit=code,
                   exit_code=p.returncode, input_sha256=digest(body), stdout_sha256=digest(p.stdout),
                   stderr_sha256=digest(p.stderr), changes=changes, status="fail")
        report["cases"].append(row)
        if spec == "permissions first request active-run":
            help_raw = subprocess.check_output([str(cli), "--help"], timeout=5)
            check(code == p.returncode == 64 and not p.stdout and not changes and
                  p.stderr.rstrip() == help_raw.rstrip(), "多余运行号没有被用法拒绝")
            row.update(status="pass", usage=True)
            return {}
        check(p.stdout.count(b"\n") == 1 and not p.stderr, "输出通道不符 " + spec)
        data = json.loads(p.stdout)
        check(not any(m in p.stdout.decode() or m in json.dumps(data, ensure_ascii=False)
                      for m in cases.FORBIDDEN + list(cases.PRIVATE.values()) + [str(seed.base), "PRIVATE_"]),
              "输出泄露 " + spec)
        row["reply"] = data
        check(p.returncode == code and (change or not changes), (spec, p.returncode, changes))
        probe.validate_result(spec, data, code, expected or {})
        if code:
            probe.fields_are(data, expected or {})
        row["status"] = "pass"
        return data

    with isolated() as base:
        seed = Alone(base, library)
        with seed.writer():
            # 只调用静态能力分类器，未给出凭据，也不调用发请求的接口。
            support = seed.lib.dc_provider_usage_supported
            support.argtypes, support.restype = [C.c_char_p] * 2, C.c_int
            report["route_support"] = [support(b"bearer", b"https://api.moonshot.cn/v1"),
                                       support(b"none", b"http://127.0.0.1:9/Q21_ROUTE")]
            check(report["route_support"] == [1, 0], "用量路由分类发生变化")
        phase = "solo"
        invoke("model solo", {"profile.id":"solo", "profile.providerID":"", "revision":1})
        for command in ["provider-check", "provider-usage", "provider-test"]:
            invoke("--revision 1 " + command + " solo", {"text": "provider unavailable or invalid"}, 1)
        invoke("--revision 1 discover solo", {"text":"saved provider unavailable"}, 69)

    with isolated() as base:
        seed = Seed(base, library)
        with seed.writer():
            phase = "held"
            for spec, expected in more_cases().items():
                body = ARCHIVE if spec == "--stdin transcript-preview" else b""
                obj = invoke(spec, expected, body=body)
                if spec == "sessions 0 10":
                    check_members(obj)
                if spec == "session-delete-batch preview":
                    check_batch(obj)
                if spec == "command-environment-status":
                    local = obj["local"]
                    check((local["available"] is True and obj["backend"] == "local" and local["reason"] is None) or
                          (local["available"] is False and obj["backend"] == "unavailable" and
                           local["reason"] in ("unsupported_host","signature_invalid","helper_unavailable")),
                          "命令助手回执不明确")
                if spec == "session-migration":
                    check(obj["created"] > 0, "没有初始化时间")
                invoke(spec, code=69, person="other", body=body)
            for cmd in ("knowledge-index-quota 8192", "knowledge-index-sweep", "knowledge-index-rebuild",
                        "session-migration first", "--revision 1 session-migration",
                        "plan-mode first on active-run", "permissions first request active-run",
                        "queue-list buffer text", "history-tool first 1 text"):
                invoke(cmd, code=64)
            for cmd in ("helper-run", "helper-cancel"):
                error = invoke("--revision 1 " + cmd + " " + "b"*32, code=64)
                check("terminal" in error["text"], "辅助请求管道提示不明确")
            ids = seed.reminder
            p = "%s %s" % (ids["id"], ids["targetMs"])
            invoke("--revision 1 schedule-pause later " + p, code=69)
            report["active_before"] = compare_state(seed.lib, seed.root, "schedule.listPage")
            check(report["active_before"] == [{k:ids[k] for k in ("id", "revision", "state", "targetMs")}],
                  "原活动页缺失")
            report["queued"] = [dict(id=r["id"], version=r["version"], text_sha256=digest(r["text"].encode()))
                                for r in seed.call("chat.followups.list", chat="buffer")["items"]]
        phase = "pause"
        expected = {"schedule.state":"paused", "schedule.revision":2,
                    "schedule.id":ids["id"], "schedule.targetMs":ids["targetMs"]}
        invoke("--revision 1 schedule-pause later " + p, expected, change=True)
        invoke("--revision 1 schedule-pause later " + p, code=69)
        invoke("--revision 2 schedule-enable later " + p, code=64)
        invoke("schedules later", {"schedules": [], "has_more":False})
        invoke("schedule-paused later", {"schedules.0.id":ids["id"],"schedules.0.revision":2,
                                         "schedules.0.state":"paused", "schedules.0.targetMs":ids["targetMs"]})
        invoke("schedule-history later", {"receipts":[], "has_more":False})
        for key, op in [("active_after", "schedule.listPage"), ("paused_after", "schedule.pausedPage")]:
            report[key] = compare_state(seed.lib, seed.root, op)
        check(not report["active_after"] and report["paused_after"] == [
            dict(report["active_before"][0], state="paused", revision=2)], "活动页和暂停页不一致")

    with isolated() as base:
        seed = Seed(base, library)
        phase = "offline-index"
        with seed.writer():
            method = seed.lib.dc_catalog_call
            method.argtypes, method.restype = [C.c_void_p, C.c_char_p, C.c_void_p], C.c_void_p
            request = dict(op="catalog.community.add", id="owned", title="PRIVATE_TITLE",
                           url="https://example.invalid/index")
            seed.data(method(seed.db, wire(request), None), request["op"])
            invoke("plugin-community-list", {"sources.2.id":"owned","sources.2.entries":[]})
        raw = wire(dict(format=1, plugins=[dict(name="owned-q22",title="PRIVATE_TITLE",
                   repository={"url":"https://example.invalid/data"}, install="PRIVATE_ACTION")]))
        spec = "--stdin plugin-community-import owned " + digest(raw) + " confirm-index"
        invoke(spec, code=69, person="other", body=raw)
        invoke(spec, code=64, body=b"{}")
        expected = {"sources.0.id":"owned","sources.0.entries":["owned-q22"]}
        result = invoke(spec, expected, body=raw, change=True)
        check(result["sources"][0]["updatedAt"] > 0, "导入无回执")
        invoke("plugin-community-list", {"sources.2": result["sources"][0]})
        invoke("plugin-list", {"plugins":[]})
