"""对原始副本做负向回放。只在内存中变异，绝不修改源文件、旧哈希或证据。"""
from copy import deepcopy
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from evidence import bundle, verify_edges, verify_reads, verify_routes
from artifacts import verify_archive
from routing import COMMANDS, HERE, REPORT, check, digest, examples, groups
from source import Locator, MATRIX, PINNED, gui_calls, matrix, reverse_check


def main():
    root = REPORT / "inputs/raw4"
    files = json.loads((root / "evidence.json").read_text())["files"]
    for f, sha in files.items():
        check(digest((REPORT / f).read_bytes()) == sha, "测试基线变化 " + f)
    reg = (root / "desktop_features.inc").read_text()
    lines = (root / "commands.txt").read_text()
    routes, reads, edges = [json.loads((REPORT / d / "raw4-a.json").read_text()) for d in ("routes", "runs", "edges")]
    bundle("raw4-a", "raw4")
    verify_archive(PINNED)
    probes = list(examples(COMMANDS.read_text()))
    loc = Locator()
    data = MATRIX.read_text()
    rows = matrix(data, probes, loc)
    surfaces = (HERE / "surfaces.txt").read_text()
    symbols = gui_calls(loc)
    reverse_check(surfaces, symbols, rows)
    done = []

    def reject(name, action):
        try:
            action()
        except (ValueError, KeyError, IndexError, StopIteration):
            done.append(name)
        else:
            raise ValueError("错误放行 " + name)

    reject("表中删去命令", lambda: matrix(data.replace("identity-current ", "", 1), probes, loc))
    reject("丢失 Swift 入口", lambda: matrix(data.replace("IdentityStore@", "MissingView@", 1), probes, loc))
    reject("错误 GTK 符号", lambda: matrix(data.replace("main@dc_identity_open", "main@undefined_q21", 1), probes, loc))
    reject("服务错绑", lambda: matrix(data.replace("|dc_identity_snapshot|", "|dc_q21_missing|", 1), probes, loc))
    reject("绕过产品验收", lambda: matrix(data.replace("|同链|", "|pass|", 1), probes, loc))
    reject("未知前端动作", lambda: reverse_check(surfaces, dict(symbols, dc_extra={}), rows))
    reject("删前端动作", lambda: reverse_check(surfaces.replace(" grants.list", "", 1), symbols, rows))
    reject("帮助与分派错组", lambda: list(groups(reg.replace("cli_prefs_help", "cli_tools_help", 1))))
    reject("删除参数样例", lambda: verify_routes(routes, reg, lines.replace("model m\n", "", 1)))
    reject("删除同名写入", lambda: verify_routes(routes, reg, lines.replace("permissions first request\n", "")))
    reject("分组遮蔽", lambda: verify_routes(routes, reg.replace('{"identity-"}', '{"identity-","queue-"}', 1), lines))
    r = deepcopy(routes)
    r["rows"][0]["status"] = "pass"
    reject("把拒绝充作成功", lambda: verify_routes(r, reg, lines))
    r = deepcopy(routes)
    r["help"] = r["help"].replace("settings-show", "no-such-action")
    r["help_sha256"] = digest(r["help"].encode())
    reject("删除别名目标", lambda: verify_routes(r, reg, lines))
    r = deepcopy(routes)
    next(x for x in r["rows"] if "pty" in x).pop("pty")
    reject("省略终端复查", lambda: verify_routes(r, reg, lines))
    r = deepcopy(routes)
    first = r["rows"][0]["pipe"]
    first.update(exit_code=0, reason="success")
    reject("错误身份未拒", lambda: verify_routes(r, reg, lines))
    r = deepcopy(reads)
    next(x for x in r["cases"] if x["status"] == "fail")["status"] = "pass"
    reject("持锁失败被涂绿", lambda: verify_reads(r))
    r = deepcopy(reads)
    r["cases"][0]["reply"]["current"]["epoch"] = True
    reject("注入未声明身份字段", lambda: verify_reads(r))
    r = deepcopy(reads)
    r["cases"][0]["reply"]["epoch"] = True
    reject("布尔冒充整数", lambda: verify_reads(r))
    r = deepcopy(reads)
    item = next(x for x in r["cases"] if x["phase"] == "mismatch")
    item.update(exit_code=0, expected_exit=0)
    reject("改写错误身份预期", lambda: verify_reads(r))
    r = deepcopy(reads)
    r["cases"].pop()
    reject("缺写后核对", lambda: verify_reads(r))
    r = deepcopy(reads)
    r["references"]["empty"]["changed_in_input"] = True
    reject("空选却附带正文", lambda: verify_reads(r))
    r = deepcopy(reads)
    r["cases"][0]["reply"]["note"] = "Q21_SYSTEM"
    reject("泄露私密字段", lambda: verify_reads(r))
    r = deepcopy(reads)
    r["cold_changes"] = ["desktop/new"]
    reject("冷读落盘", lambda: verify_reads(r))
    r = deepcopy(edges)
    r["rows"][-1]["changed"] = ["config"]
    reject("第二次查询又写盘", lambda: verify_edges(r))
    r = deepcopy(edges)
    next(x for x in r["rows"] if x["phase"] == "image" and x["exit_code"] == 64)["exit_code"] = 0
    reject("空标题异常接受", lambda: verify_edges(r))
    r = deepcopy(edges)
    next(x for x in r["rows"] if x["spec"] == "web-search-show")["reply"]["enabled"] = True
    reject("搜索服务状态不符", lambda: verify_edges(r))
    latest = json.loads((REPORT / "edges/raw14-a.json").read_text())
    verify_edges(latest)
    for name, spec, key, value in (
        ("用量冒充参考价", "profile-pricing m", "actualUsage", True),
        ("归档漏掉问答", "--stdin transcript-preview", "messages", 0),
        ("漏计协作会话", "session-delete-batch preview", "sessions", 5),
        ("泄露远程主机", "remote-host-list 0 1", "total", 1),
    ):
        r = deepcopy(latest)
        next(x for x in r["rows"] if x["spec"] == spec)["reply"][key] = value
        reject(name, lambda: verify_edges(r))
    r = deepcopy(latest)
    next(x for x in r["rows"] if "prompt" in x)["prompt"] = "Upload this selection?"
    reject("确认未展示对应附件", lambda: verify_edges(r))
    r = deepcopy(latest)
    next(x for x in r["rows"] if "decision" in x)["decision"] = "missing"
    reject("无明确拒绝", lambda: verify_edges(r))
    print("原件保持不变，已拦截", len(done), "个负向回放")
    print("、".join(done))


if __name__ == "__main__":
    main()
