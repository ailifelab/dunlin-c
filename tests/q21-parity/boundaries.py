"""独立新库复验懒初始化、无鉴权只读、本轮文件和附件的拒绝边界。无真实写者服务。"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import re
import select
import struct
import subprocess
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fixture import BASE, Seed, check, digest, isolated
from probe import diff, fields_are, fingerprint, snapshot
from cases import FORBIDDEN, PRIVATE

PLAIN = "--revision 1 provider-check p"
COLD = ("skill-catalog", "plugin-catalog", "plugin-community-list", PLAIN)
ARCHIVE = json.dumps(dict(title="Q21 本地归档", messages=[
    dict(role="user", content="Q21_PRIVATE_DOCUMENT"), dict(role="assistant", content="Q21_ATTACHMENT_纯文本")
]), ensure_ascii=False, separators=(",", ":")).encode()
NEW = {
    "grant-list first active": {"chat": "first", "grants": [], "has_more": False},
    "grant-list @all history": {"grants": [], "has_more": False},
    "grant-platform first": {"chat": "first", "leases": [], "has_more": False},
    "permission-path-audit first": {"chat": "first", "grants": [], "has_more": False},
    "shell-status first": {"chat": "first", "enabled": False},
    "--stdin transcript-preview": {"messages": 2, "title": "Q21 本地归档", "bytes": len(ARCHIVE),
                                    "sha256": digest(ARCHIVE)},
}


def new_queries(schema, system):
    out = dict(NEW)
    if schema == 3:
        out["session-delete-batch preview"] = {"command": "session-delete-batch", "sessions": 5, "archived": 1}
        if system == "Darwin":
            out["remote-host-list 0 1"] = {"hosts": [], "total": 0, "has_more": False}
    elif schema >= 4:
        # desktop/agents.c 为没有 existing 的任务建立独立聊天。先核对全部来源，再核对清理预览。
        out["sessions 0 10"] = {"has_more": False}
        # 协作列表已给出关联关系，绝不为批量预览读取私密任务正文。
        out["agent-list proj"] = {"jobs.0.id": "job", "jobs.0.chat": "agent-job", "jobs.0.state": "queued"}
        out["session-delete-batch preview"] = {"command": "session-delete-batch", "sessions": 6, "archived": 1}
        if system == "Darwin":
            out["remote-host-list 0 1"] = {"hosts": [], "total": 0, "has_more": False}
    if schema >= 5:
        out["profile-pricing m"] = {"profileID": "m", "kind": "input-price-reference",
                                    "actualUsage": False, "available": False}
    return out


def check_members(reply):
    chats = reply["chats"]
    explicit = {"first", "archived", "todo", "later", "buffer"}
    check(len(chats) == 6 and {c["id"] for c in chats} == explicit | {"agent-job"}, "显式或任务聊天缺失")
    check({c["id"] for c in chats if c["archived"]} == {"archived"}, "归档范围错误")


def check_batch(reply):
    check(all(type(reply[k]) is int and 0 <= reply[k] <= reply["sessions"] for k in ("protected", "eligible"))
          and reply["protected"] + reply["eligible"] == reply["sessions"] and re.fullmatch("[0-9a-f]{64}", reply["digest"]),
          "清理预览计数或摘要不完整")


def deny_upload(argv, data, pair):
    # 只在明确的上传提示出现后输入 n。任一异常都终止本进程创建的测试子进程。
    with subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=pair[1]) as child:
        try:
            child.stdin.write(data)
            child.stdin.close()
            child.stdin = None
            shown = bytearray()
            while b"Upload this selection?" not in shown:
                check(len(shown) <= 8192 and select.select([pair[0]], [], [], 3)[0], "缺独立终端提示")
                shown.extend(os.read(pair[0], 8192))
            check(b"caption" in shown and b"sample.png" in shown and digest(pixel()).encode() in shown,
                  "上传提示未绑定标题、文件名或摘要")
            os.write(pair[0], b"n\n")
            stdout, _ = child.communicate(timeout=5)
            return subprocess.CompletedProcess(argv, child.returncode, stdout, None), bytes(shown)
        finally:
            if child.poll() is None:
                child.kill()


def pixel():
    # 与桌面附件回归相同的最小合成载荷，不读剪贴板或系统图片。
    def block(kind, buf):
        return struct.pack(">I", len(buf)) + kind + buf + struct.pack(">I", zlib.crc32(kind + buf))
    return (b"\x89PNG\r\n\x1a\n" + block(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)) +
            block(b"IDAT", zlib.compress(bytes(5))) + block(b"IEND", b""))


def invalid_selections():
    h = "1"*64
    return [
        "--reference sample.txt " + h + " session first",
        "--reference ../bad " + h + " followup first req text",
        "--reference a " + h + " --reference a " + h + " followup first req text",
        "--reinclude 1 " + h + " start p m req text proj",
        "--reinclude 1 " + h + " --reinclude 2 " + h + " followup first req text",
        "--project-inbox --terminal-approval --ptc-only followup first req text ask",
        "--project-inbox start p m req text",
        "--chat-permissions start p m req text proj",
        "--terminal-approval session first",
        "--terminal-approval followup first req text none",
    ]


def run(cli, lib, log, seed):
    rows = log["rows"]
    help_bytes = subprocess.check_output([str(cli), "--help"])
    log["help_sha256"] = digest(help_bytes)

    def call(spec, code, data=b"", terminal_error=False, identity="local", deny=False):
        check(not (seed.root / "command-server.json").exists(), "禁止连接宿主")
        before = snapshot(seed.base)
        # 只连接错误流，标准输入始终为关闭的管道或单份正文，终端从未获得应答。
        pair = os.openpty() if terminal_error else None
        try:
            argv = [str(cli), "--json", "--desktop-data", str(seed.root), "--identity", identity, *spec.split()]
            shown = b""
            if deny:
                p, shown = deny_upload(argv, data, pair)
            else:
                p = subprocess.run(argv, input=data, timeout=6, stdout=subprocess.PIPE,
                                   stderr=pair[1] if pair else subprocess.PIPE)
            err = p.stderr
            if pair:
                os.set_blocking(pair[0], False)
                try:
                    err = os.read(pair[0], 8192)
                except BlockingIOError:
                    err = b""
        finally:
            if pair:
                for fd in pair:
                    os.close(fd)
        value = (p.stdout + shown + err).decode()
        check(str(seed.base) not in value and not any(k in value for k in FORBIDDEN + list(PRIVATE.values())),
              "意外的私有数据")
        row = dict(phase=phase, spec=spec, input_sha256=digest(data), tty_stderr=terminal_error, identity=identity,
                   exit_code=p.returncode, stdout_sha256=digest(p.stdout), stderr_sha256=digest(shown + err),
                   changed=diff(before, snapshot(seed.base)), expected_exit=code)
        rows.append(row)
        if deny:
            check(err.strip() in (b"", b"n"), "拒绝时终端额外输出")
            row["decision"] = "n"
            row["prompt"] = shown.decode()
            err = b""
        elif spec.startswith("attachment-preview ") and not p.returncode:
            check(b"sample.png" in err and digest(pixel()).encode() in err and b"1x1" in err, "缺少图片预览")
            row["preview"] = err.decode()
            err = b""
        check(p.returncode in code, spec + " 退出码不符")
        if not p.stdout and p.returncode == 64:
            check(err.rstrip() == help_bytes.rstrip(), "无效参数未返回完整用法")
            row["usage"] = True
            return {}
        check(not err and p.stdout.count(b"\n") == 1, spec + " 输出流异常")
        obj = json.loads(p.stdout)
        if p.returncode:
            check(obj.get("status") == "error" and obj.get("text"), "缺错误说明")
        row["reply"] = obj
        return obj

    phase = "held"
    with seed.writer():
        check(seed.config["providers"][0]["authentication"] == "none", "拒绝接触凭据")
        call(PLAIN, [69, 0])
        for spec, credential in (("web-search-show", "not_checked"), ("web-search-check", "disabled")):
            obj = call(spec, [0])
            fields_are(obj, dict(enabled=False, connection="not_tested", engine="exa",
                                 pending_cleanup=False, credential=credential))
            call(spec, [69], identity="other")
        check(not any(r["changed"] for r in rows), "持锁状态查询产生写入")
        phase = "new"
        for spec, fields in new_queries(log["schema"], log["system"]).items():
            body = ARCHIVE if spec.startswith("--stdin") else b""
            reply = call(spec, [0], body)
            fields_are(reply, dict(fields, identity="local"))
            if spec == "sessions 0 10":
                check_members(reply)
            if spec == "session-delete-batch preview":
                check_batch(reply)
            call(spec, [69], body, identity="other")
        call("--stdin transcript-preview", [1], b'{"title":"bad","messages":[{"role":"tool","content":"test"}]}')
        phase = "invalid"
        for spec in invalid_selections():
            call(spec, [64])
        check(not any(r["changed"] for r in rows), "非法参数写入")
        # 只有合成库，未启动 owner。选择验证通过后最多到达上传提示或本机服务缺失。
        phase = "image"
        png = pixel()
        seed.data(seed.lib.dc_attachment_stage(seed.db, b"todo", None, b"sample.png", b"clipboard",
                                               1, png, len(png)), "图片暂存")
        selection = call("attachment-list todo", [0])
        fields_are(selection, {"items.0.format": "png", "items.0.sha256": digest(png)})
        revision = selection["revision"]
        check(re.fullmatch("[a-f0-9]{64}", revision), "选择版本异常")
        wrong = ("0" if revision[0] != "0" else "1") + revision[1:]
        old = call("--stdin attachment-send todo req " + wrong, [1], b"caption", True)
        check("selection" in old["text"], "旧版本未阻断")
        empty = call("--stdin attachment-send todo req " + revision, [64], b"")
        check("caption" in empty["text"], "空标题未阻断")
        check(call("attachment-preview todo " + revision, [0], terminal_error=True) == selection, "预览版本不符")
        call("attachment-preview todo " + wrong, [1], terminal_error=True)
        call("--stdin attachment-send todo req " + revision, [1], b"caption")
        refused = call("--stdin attachment-send todo req " + revision, [1], b"caption", True, deny=True)
        check("terminal" in refused["text"] or "upload" in refused["text"], "非预期的投递拒绝")
        check(call("attachment-list todo", [0]) == selection, "拒绝后附件变化")
        check(not any(r["changed"] for r in rows), "无命令应修改持久文件")
    phase = "fresh"
    for spec in COLD:
        with isolated() as other:
            seed = Seed(other, lib)
            with seed.writer():
                check(seed.config["providers"][0]["authentication"] == "none", "拒绝接触凭据")
            first = call(spec, [0])
            fields_are(first, {"identity": "local", "credential": "not_required", "id": "p"} if spec == PLAIN
                       else {"identity": "local", "sources.0.id": "dunlin-common"} if spec == "plugin-community-list"
                       else {"identity": "local", "sources": []})
            check(call(spec, [0]) == first, "重复查询结果不一致")
            check(not rows[-1]["changed"], "重复查询持续写盘")


def main():
    arg = argparse.ArgumentParser(description=__doc__)
    arg.add_argument("cli", type=Path)
    arg.add_argument("lib", type=Path)
    arg.add_argument("tag")
    opt = arg.parse_args()
    check(re.fullmatch("[a-zA-Z0-9_-]+", opt.tag), "标签异常")
    files = [opt.cli.resolve(strict=True), opt.lib.resolve(strict=True)]
    files += [Path(__file__).with_name(f) for f in ("boundaries.py", "probe.py", "fixture.py", "cases.py", "references.py")]
    log = dict(schema=5, inputs=list(map(fingerprint, files)), observed_at=datetime.now(timezone.utc).isoformat(),
               system=platform.system(), machine=platform.machine(), python=platform.python_version(),
               rows=[], errors=[])
    folder = BASE / "reports/q21/parity/edges"
    check(folder.resolve() == folder, "证据目录不得是链接")
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    with (folder / (opt.tag + ".json")).open("x") as out:
        try:
            with isolated() as base:
                seed = Seed(base, files[1])
                run(*files[:2], log, seed)
            check(log["inputs"] == list(map(fingerprint, files)), "执行期间输入变化")
        except Exception as exc:
            log["errors"].append([type(exc).__name__, str(exc)])
        log["exit_code"] = 2 if log["errors"] else int(any(r["changed"] or r["spec"] == PLAIN and
            r["exit_code"] == 69
            for r in log["rows"]))
        json.dump(log, out, ensure_ascii=False, indent=2)
        out.write("\n")
    print(len(log["rows"]), log["errors"], log["exit_code"])
    return log["exit_code"]


if __name__ == "__main__":
    sys.exit(main())
