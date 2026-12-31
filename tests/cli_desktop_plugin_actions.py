"""CLI SDK 两个位置参数。只运行自有离线命令，复核公开声明、手工选择与真实回执。"""
from contextlib import closing, contextmanager
import errno
import json
import os
from pathlib import Path
import pty
import select
import signal
import subprocess
import sys
import tempfile
import termios
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_plugins import (bound, call, cli, command, confirm, data, encode, isolated_sqlite,
                                 owner, package, python_host, run, sdk, sha)

# 控制终端独立于可重定向的参数输入，子进程只启动传入的测试 CLI。
launcher = """import os,sys,fcntl,termios
os.setsid()
fcntl.ioctl(2,termios.TIOCSCTTY,0)
os.execv(sys.argv[1],sys.argv[1:])"""
forbidden = (b"PRIVATE_", b"apiKey", b"credentialID", b"Authorization:", b"Sanitizer",
             b"runtime error:", b"\x1b", "\u202e".encode())


def clean(raw):
    assert not any(key in raw for key in forbidden), "私有值、终端转义或检测错误进入输出"


def read_tty(master):
    try:
        return os.read(master, 16384)
    except OSError as error:
        if error.errno == errno.EIO:
            return b""
        raise


@contextmanager
def arguments(body, slave):
    if body is None:
        yield slave
    elif len(body) <= 4096:
        # 小输入走真实管道，大样本用独立临时文件，避免在子进程启动前塞满管道。
        reader, writer = os.pipe()
        with os.fdopen(reader, "rb") as source:
            with os.fdopen(writer, "wb") as sender:
                sender.write(body)
            yield source
    else:
        with tempfile.TemporaryFile() as source:
            source.write(body)
            source.seek(0)
            yield source


def terminal(root, args, choices, code=0, body=None, review=None):
    """只应答自有夹具的指定加载和命令提示。插件的附加问题只测试拒绝。"""
    argv = command(root, "local", (("--stdin",) if body is not None else ()) + tuple(args))
    master, slave = pty.openpty()
    previous = termios.tcgetattr(slave)
    try:
        with arguments(body, slave) as source:
            with subprocess.Popen([sys.executable, "-IBc", launcher, *argv], cwd=str(root.parent),
                                  stdin=source, stdout=subprocess.PIPE, stderr=slave) as p:
                seen = b""
                try:
                    for step, choice in enumerate(choices):
                        word = ("load", "run", "allow")[step]
                        target = ("输入 " + word + " 确认，其他输入取消 > ").encode()
                        until = time.monotonic() + 60
                        while target not in seen:
                            assert time.monotonic() < until, (args[0], word, "timeout")
                            chunk = read_tty(master) if select.select([master], [], [], .1)[0] else None
                            if chunk:
                                seen += chunk
                            elif chunk == b"" or p.poll() is not None:
                                p.wait(timeout=5)
                                raw = p.stdout.read()
                                clean(seen + raw)
                                raise AssertionError((args[0], word, p.returncode, raw[:260], seen[-200:]))
                        clean(seen)
                        assert args[1].encode() in seen and args[2].encode() in seen and args[4].encode() in seen
                        assert "身份 local".encode() in seen and "联网".encode() in seen
                        if step:
                            assert args[5].encode() in seen and "参数 SHA-256".encode() in seen
                        if step == 2:
                            assert choice == "no" and b"owned question" in seen
                        if review:
                            review(step, seen, p)
                        if choice is not None:
                            os.write(master, choice.encode() + b"\n")
                    # macOS 关闭控制终端会等待读取显示缓冲区，挂断后可一直就绪且返回零字节。
                    out = b""
                    refused = False
                    until = time.monotonic() + 60
                    while p.poll() is None or select.select([master], [], [], 0)[0]:
                        assert time.monotonic() < until, (args[0], "completion timeout")
                        ready = select.select([master, p.stdout], [], [], .1)[0]
                        if p.stdout in ready:
                            out += os.read(p.stdout.fileno(), 65536)
                        if master in ready:
                            chunk = read_tty(master)
                            if not chunk:
                                break
                            seen += chunk
                            if not refused and seen.count("确认，其他输入取消 > ".encode()) > len(choices):
                                refused = True
                                os.write(master, b"no\n")
                    out += p.communicate(timeout=5)[0]
                finally:
                    if p.poll() is None:
                        p.kill()
                        p.wait()
                clean(out + seen)
                assert seen.count("确认，其他输入取消 > ".encode()) == len(choices), args[0]
                assert p.returncode == code, (args[0], p.returncode, code, out[:320], seen[-200:])
                assert termios.tcgetattr(master) == previous and len(out.splitlines()) == 1
                reply = json.loads(out)
                if code:
                    assert reply["status"] == "error" and reply.get("text")
                else:
                    assert reply["identity"] == "local" and len(reply["runtimeID"]) == 64
                    assert tuple(reply[k] for k in ("source", "package", "version", "digest")) == args[1:5]
                return reply, seen
    finally:
        os.close(master)
        os.close(slave)


def receipts(root):
    # 保留写连接，避免辅助进程最后关闭 SQLite 时清掉只读读者所需的 WAL。
    with owner(root), closing(isolated_sqlite.connect(root / "conversations.sqlite")) as db:
        return db.execute("SELECT method,args_hash,status FROM extension_calls ORDER BY rowid").fetchall()


def install(root, name="owned-actions", host=python_host, source=None):
    path = package(root.parent, name, host[0])
    if source is None:
        source = r'''from pathlib import Path
import json, os
def activate(api, config):
    def record(args):
        with Path(EFFECT).open("a") as f:
            f.write(json.dumps(args) + "\n")
        return {"text":"recorded"}
    schema = {"type":"object", "properties":{"note":{"type":"string","description":"PRIVATE_SCHEMA"},
        "count":{"type":"integer"}}, "required":["note"]}
    api.register_command("record", record)
    api.contribute("action", {"kind":"command", "title":"PRIVATE_TITLE", "plugin":"other",
        "command":"record", "inputSchema":schema})
    api.register_command("hidden", record)
    for kind in ("settings", "sidebar"):
        api.register_command(kind, record)
        api.contribute(kind, {"kind":kind, "actions":[{"id":"a","title":"PRIVATE_TITLE","command":kind}]})
    for command in ("http","http.pending","ws:test","ui.prompt","route:a","rpc","native.snapshot",
                    "storage.write","config.set","download.begin","compress_context","other:record","tool:fake"):
        api.register_command(command, record)
        api.contribute(command, {"kind":"command","command":command})
    def fail(args):
        record(args)
        raise ValueError("PRIVATE_DIAGNOSTIC")
    def crash(args):
        record(args)
        os._exit(71)
    for command, handler in (("fail",fail),("crash",crash),("sensitive",lambda _:{"apiKey":"PRIVATE_RESULT"}),
                             ("echo",lambda _:{"text":config.get("apiKey","PRIVATE_RESULT")}),
                             ("escaped",lambda _:{"text":"safe\u001b\u202e"})):
        api.register_command(command,handler)
        api.contribute(command, {"kind":"command","command":command})
'''
        source = source.replace("EFFECT", repr(str(root.parent / "effects")))
    (path / ("main.py" if host[0] == "python" else "index.ts")).write_text(source)
    row, = confirm(root, "plugin-import", path, *host)["plugins"]
    ref = bound(row)
    terminal(root, ("plugin-commands", *ref, *host), [], code=1)
    assert confirm(root, "plugin-enable", *ref, *host)["activationVerified"]
    return ref


def effects(root):
    path = root.parent / "effects"
    return [json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []


def basic(root):
    ref = install(root)
    listing = ("plugin-commands", *ref, *python_host)
    record = ("plugin-run", *ref, "record", "show", *python_host)
    result, _ = terminal(root, listing, ["load"])
    public = {v["command"]: v for v in result["commands"]}
    assert set(public) == {"record", "settings", "sidebar", "fail", "crash", "sensitive", "echo", "escaped"}
    assert public["record"]["parameters"] == [
        {"name": "note", "required": True, "type": "string"},
        {"name": "count", "required": False, "type": "integer"}]
    assert not effects(root)
    args = {"note": "本次记录", "count": 2}
    body = encode(args)
    reply, seen = terminal(root, record, ["load", "run"], body=body)
    assert body in seen and b"recorded" in seen and reply["shown"]
    assert reply["effectState"] == "reported" and reply["resultSha256"] == sha(encode({"text": "recorded"}))
    assert reply["argumentsSha256"] == sha(body) and effects(root) == [args]
    audit = receipts(root)
    assert [row for row in audit if row[0] == "record"] == [("record", sha(body), "reported")]
    print("PASS Python 公开命令、侧栏和设置按钮，名称过滤、中文参数、实际写入与 C 回执", audit[-3:])


def controls(root):
    help_text = subprocess.check_output([cli, "help"], cwd=str(root.parent))
    for fragment in ("plugin-run", "plugin-commands", "前台终端", "128 KiB", "16 KiB", "非机密"):
        assert fragment.encode() in help_text
    ref = install(root)
    listing = ("plugin-commands", *ref, *python_host)
    base = ("plugin-run", *ref)
    record = (*base, "record", *python_host)
    note = encode({"note":"owned"})
    initial = receipts(root)
    run(root, *listing, identity=None, code=64)
    run(root, *listing, identity="other", code=69)
    for args in [listing, record, ("--stdin", *record), ("--stdin", *listing),
                 ("--revision","1",*record), ("--permissions","agent",*record),
                 ("--approval-default","yes",*record), ("--config","ignored",*listing),
                 ("plugin-run", *ref), (*record, "extra"), (*base, "record", "{}", *python_host),
                 (*base, "record", "chat", "../", *python_host), (*base, "record","python","relative","/bin/sh"),
                 (*base, "slash:probe", *python_host)]:
        run(root, *args, code=64, body=b"load\nrun\nallow\n")
    for name in ("http", "http.pending", "http.upload.commit", "ws:a", "route:a", "rpc", "ui.prompt",
                 "ui.settings.apply", "storage.read", "native.snapshot", "download.begin", "compress_context",
                 "other:record", "0"*64+":record", "slash:", "tool:", "x\n", "x"*129):
        terminal(root, (*base, name, *python_host), [], code=64)
    for body in (b"", b"[]", b"null", b"{}{}", b'{"note":1,"note":2}', b'{"note":"\\u0000"}',
                 b'{"note":"\xff"}', b'{"a":null}\0', b'{"note":"owned"}\nrun\n',
                 b'{"note":"Bearer PRIVATE_TOKEN"}', b'{"x":[{"api_Key":"PRIVATE_TEST"}]}',
                 b'{"note":"https://example.invalid/?access_token=PRIVATE_VALUE"}',
                 b'{"note":"api_key=PRIVATE_TEST"}', b'{"note":"Cookie: PRIVATE_TEST"}',
                 b'{"x":{"Access.Token":"PRIVATE_TEST"}}', b'{"op":"extensions.restore"}',
                 b'{"x":{"nativeCall":"fake"}}', b'{"headers":{"Authorization":"PRIVATE_TEST"}}',
                 b'{"_surface":"id"}', b'{"workspace":"/"}', b'{"chat":"first"}',
                 b'{"note":"ok","__proto__":{}}', b"{" + b" " * 131071 + b"}"):
        terminal(root, record, [], code=64, body=body)
    terminal(root, ("plugin-commands", *ref[:3], "0"*64, *python_host), [], code=1)
    terminal(root, ("plugin-commands", *ref, "sandboxed"), [], code=1 if sys.platform == "darwin" else 64)
    terminal(root, listing, ["no"], code=1)
    assert initial == receipts(root)
    with owner(root) as db:
        call(db, "extensions.assets", path=python_host[1])
        assert call(db, "extensions.restore")["restored"] == 1
        active, = call(db, "extensions.list")
        assert active["active"]
        for args in (listing, record):
            terminal(root, args, ["load"], code=69)
        assert run(root, "plugin-list")["plugins"][0]["enabled"]
        assert run(root, "plugin-config", *ref[:3])["hash"] == sha(b"{}")
        assert call(db, "extensions.list")[0]["active"]
        assert call(db, "extensions.quiesce")["closed"] == 1
    print("PASS 入口、摘要、管道、保留名称及敏感字段拒绝，已有活动写者不受影响，仍能只读")
    for body in (b"{}", b'{"note":1}', b'{"note":"ok","count":true}', b'{"note":"ok","other":true}'):
        terminal(root, record, ["load"], code=64, body=body)
    terminal(root, (*base, "sidebar", *python_host), ["load"], code=64, body=note)
    terminal(root, (*base, "hidden", *python_host), ["load"], code=1)
    terminal(root, record, ["load\nrun", "no"], code=1, body=note)
    terminal(root, record, ["load", "yes"], code=1, body=note)
    assert not effects(root)
    assert all(method in ("plugins.bind", "plugins.quiesce") and state == "reported"
               for method, _, state in receipts(root))
    for name in ("sidebar", "settings"):
        result, _ = terminal(root, (*base, name, *python_host), ["load", "run"])
        assert result["shown"] is False
    assert effects(root) == [{}, {}]
    with owner(root), closing(isolated_sqlite.connect(root / "conversations.sqlite")) as db:
        assert db.execute("SELECT enabled,runtime_instance FROM extension_bindings").fetchall() == [(1, "")]
        assert not db.execute("SELECT 1 FROM extension_questions").fetchall()
    print("PASS 未声明、未注册为公开贡献、参数类型错误、粘贴的第二行与拒绝均无派发，按钮按次执行并关闭")


def limits(root):
    ref = install(root)
    base = ("plugin-run", *ref)
    record = (*base, "record", *python_host)
    exact = encode({"note":"x"*(131072-len(encode({"note":""})))})
    assert len(exact) == 131072
    terminal(root, record, [], code=64, body=exact + b"\n")
    terminal(root, record, [], code=64, body=encode({"note":"/"*65536}))
    terminal(root, record, ["load", "run"], body=exact)
    assert effects(root) == [json.loads(exact)]
    # 斜杠上限按去掉当前命令前缀后的 UTF-8 字节数计算。
    source = '''def activate(api, cfg):
    name=api.register_command("slash:q",lambda args: {"size":len(args["input"].encode())})
    api.contribute("slash",{"kind":"command","command":name})
'''
    with owner(root) as db:
        work = root.parent / "work"
        work.mkdir()
        assert sdk.dc_add_chat(db, b"first", b"private", os.fsencode(work))
        assert sdk.dc_add_chat(db, b"show", b"private", os.fsencode(work))
    second = install(root, "owned-slash", source=source)
    slash = ("plugin-run", *second, "slash:q", "chat", "first", "show", *python_host)
    text = "好"*5461+"a"
    assert len(text.encode()) == 16384
    for invalid in ({"input":"/q "+text+"!"}, {"input":"abc","extra":1}, {"other":""}, {"input":0}):
        terminal(root, slash, [], code=64, body=encode(invalid))
    for raw, expected in (("/q "+text, text), ("/q", ""), ("/qq other", "/qq other")):
        r, screen = terminal(root, slash, ["load","run"], body=encode({"input":raw}))
        assert r["argumentsSha256"] == sha(encode({"input":expected}).replace(b"/", b"\\/"))
        assert encode({"size":len(expected.encode())}) in screen
    terminal(root, ("plugin-run", *second, "record", *python_host), ["load"], code=1)
    assert len(effects(root)) == 1
    assert [r[0] for r in receipts(root) if r[0] not in ("plugins.bind", "plugins.quiesce")] == [
        "record", "slash:q", "slash:q", "slash:q"]
    print("PASS 128 KiB 对象和 16 KiB 中文斜杠参数边界，精确剥离当前前缀，不借用另一包的声明")
    # 合法聊天 ID 不能被当作展示结果的开关。
    result, screen = terminal(root, ("plugin-run", *second, "slash:q", "chat", "show", *python_host),
                              ["load","run"])
    assert result["chat"] == "show" and not result["shown"] and b'"size"' not in screen
    assert result["argumentsSha256"] == sha(b'{"input":""}')
    print("PASS show 作为聊天 ID 不触发结果展示，未输入时使用空斜杠参数")


def privacy(root):
    ref = install(root)
    base = ("plugin-run", *ref)
    for name in ("sensitive", "echo"):
        result, _ = terminal(root, (*base,name,*python_host), ["load","run"])
        assert result["shown"] is False
    result, _ = terminal(root, (*base,"sensitive","show",*python_host), ["load","run"])
    assert result["shown"] is False
    result, seen = terminal(root, (*base,"escaped","show",*python_host), ["load","run"])
    assert result["shown"] and b"\\u001b" in seen and b"\\u202e" in seen
    with owner(root) as db:
        target = dict(zip(("source","package","version"),ref))
        saved = call(db, "extensions.config.save", **target, expectedHash=sha(b"{}"),
                     config={"apiKey":"PRIVATE_CONFIG"})
    result, _ = terminal(root, (*base,"echo","show",*python_host), ["load","run"])
    assert result["shown"] is False and result["configHash"] == saved["hash"]
    assert run(root,"plugin-config",*ref[:3])["hash"] == saved["hash"]
    print("PASS 结果默认仅摘要，明确显示仍拦截结构化密钥及私有配置，终端控制符转义")


def failure(root, name="fail"):
    ref = install(root)
    command_args = ("plugin-run", *ref, name, *python_host)
    reply, _ = terminal(root, command_args, ["load","run"], code=1)
    assert effects(root) == [{}]
    if name == "crash":
        assert "未知" in reply["text"]
    status = "unknown" if name == "crash" else "reported_failure"
    row, = run(root, "plugin-list")["plugins"]
    assert not row["enabled"] and row["versions"][0]["quarantined"]
    faults = run(root, "plugin-faults")["faults"]
    assert faults and faults[0]["package"] == ref[1]
    terminal(root, command_args, [], code=1)
    audit = receipts(root)
    assert [r for r in audit if r[0] == name] == [(name, sha(b"{}"), status)]
    assert effects(root) == [{}]
    print("PASS 异常后停用并隔离，写入一次，冷启动不重放", name, status, len(faults))


def crash(root):
    failure(root, "crash")


def schema_guards(root):
    source = r'''from pathlib import Path
import json, threading, time
def activate(api, config):
    folder=Path(FOLDER)
    def record(args):
        with (folder/"effects").open("a") as f:
            f.write(json.dumps(args)+"\n")
        return {"text":"saved"}
    leaf={"type":"object","properties":{"n":{"type":"integer"}},"required":["n"]}
    schema={"type":"object","properties":{"items":{"type":"array","items":{"oneOf":[leaf,
        {"type":"string","enum":["allowed"]}]}}},"required":["items"]}
    api.register_command("batch",record)
    api.contribute("batch",{"kind":"command","command":"batch","schema":schema})
    for name, spec in [
        ("ambiguous",schema), ("invalid",{"type":"number"}), ("absent",None),
        ("sensitive",{"type":"object","properties":{"apiKey":{"type":"string"}},"required":["apiKey"]})]:
        api.register_command(name,record)
        api.contribute(name,{"kind":"command","command":name,"inputSchema":spec})
        api.contribute(name+"-button",{"kind":"sidebar","actions":[{"id":"a","title":"test","command":name}]})
    api.register_command("optional",record)
    api.contribute("optional",{"kind":"command","command":"optional","parameters":{
        "type":"object","properties":{"apiKey":{"type":"string"},"note":{"type":"string"}}}})
    def revise():
        while not (folder/"revise").exists():
            time.sleep(.02)
        leaf["required"]=[]
        (folder/"changed").touch()
    threading.Thread(target=revise,daemon=True).start()
'''.replace("FOLDER", repr(str(root.parent)))
    ref = install(root, "owned-schema", source=source)
    batch = ("plugin-run", *ref, "batch", *python_host)
    menu, _ = terminal(root, ("plugin-commands", *ref, *python_host), ["load"])
    public = {row["command"]:row for row in menu["commands"]}
    assert set(public) == {"batch","optional"}
    assert public["optional"]["parameters"] == [{"name":"note","type":"string","required":False}]
    for name in ("ambiguous","invalid","absent","sensitive"):
        terminal(root, ("plugin-run", *ref, name, *python_host), ["load"], code=1)
    print("PASS 冲突、空声明、敏感参数与无参数按钮不能覆盖合法菜单或绕过限制")
    for value in ({"n":1,"extra":True}, {"n":False}, {}, "bad"):
        terminal(root, batch, ["load"], code=64, body=encode({"items":[value]}))
    assert not effects(root)
    valid = {"items":[{"n":2}, "allowed"]}
    terminal(root, batch, ["load", "run"], body=encode(valid))

    def change(step, seen, p):
        if step == 1:
            (root.parent / "revise").touch()
            until = time.monotonic() + 5
            while not (root.parent / "changed").exists():
                assert time.monotonic() < until
                time.sleep(.02)

    reply, _ = terminal(root, batch, ["load", "run"], code=1, body=encode(valid), review=change)
    assert "声明已变化" in reply["text"]
    assert effects(root) == [valid] and [r[0] for r in receipts(root) if r[0] == "batch"] == ["batch"]
    print("PASS 嵌套对象、数组、枚举与 oneOf，确认期间动态修改声明不派发")


def during_command(root):
    source = r'''from pathlib import Path
import time
def activate(api, config):
    def wait(args):
        with Path(EFFECT).open("a") as f:
            f.write("{}\n")
        time.sleep(5)
        return {"text":"finished"}
    api.register_command("wait", wait)
    api.contribute("wait", {"kind":"command","command":"wait"})
'''.replace("EFFECT", repr(str(root.parent / "effects")))
    ref = install(root, "owned-wait", source=source)
    watchers = []

    def interrupt(step, seen, p):
        def watch():
            until = time.monotonic() + 8
            while p.poll() is None and time.monotonic() < until:
                if (root.parent / "effects").exists() and (root.parent / "effects").stat().st_size:
                    p.send_signal(signal.SIGINT)
                    return
                time.sleep(.02)
        if step == 1:
            watchers.append(threading.Thread(target=watch))
            watchers[-1].start()

    reply, _ = terminal(root, ("plugin-run", *ref, "wait", *python_host), ["load","run"],
                        code=130, review=interrupt)
    watchers[0].join()
    audit = [r for r in receipts(root) if r[0] == "wait"]
    assert "未知" in reply["text"] and audit == [("wait", sha(b"{}"), "unknown")], (reply, audit)
    assert effects(root) == [{}]
    print("PASS 执行中中断保留未知回执，只有一次写入")


def state_guards(root):
    ref = install(root)
    record = ("plugin-run", *ref, "record", *python_host)
    body = encode({"note":"task-name"})
    start = receipts(root)

    def switch_identity(step, seen, p):
        assert step == 0
        cat = sdk.dc_identity_open(os.fsencode(root))
        assert cat
        try:
            entries = data(sdk.dc_identity_request(cat, encode(dict(op="create", id="other", name="Other",
                                                                     kind="person", members=[]))))
            for target in ("other", "local"):
                row = next(x for x in entries if x["id"] == target)
                entries = data(sdk.dc_identity_request(cat, encode(dict(op="select", id=target, epoch=row["epoch"]))))
        finally:
            sdk.dc_identity_close(cat)

    terminal(root, record, ["load"], code=69, body=body, review=switch_identity)

    assets = root.parent / "assets"
    assets.symlink_to(python_host[1], target_is_directory=True)

    def switch_assets(step, seen, p):
        assert step == 0 and os.fsencode(python_host[1]) in seen
        replacement = root.parent / "empty"
        replacement.mkdir()
        assets.unlink()
        assets.symlink_to(replacement, target_is_directory=True)

    changed, _ = terminal(root, ("plugin-commands", *ref, "python", assets, python_host[2]),
                          ["load"], code=1, review=switch_assets)
    assert "宿主路径" in changed["text"]

    def edit_config(step, seen, p):
        assert step == 0 and sha(b"{}").encode() in seen
        with owner(root) as db:
            saved = call(db,"extensions.config.save",**dict(zip(("source","package","version"),ref)),
                         expectedHash=sha(b"{}"),config={"tag":"PRIVATE_REVISED"})
            assert saved["hash"] != sha(b"{}")

    terminal(root, record, ["load"], code=1, body=body, review=edit_config)
    assert start == receipts(root)

    def cancel(step, seen, p):
        if step == 1:
            p.send_signal(signal.SIGINT)

    terminal(root, record, ["load",None], code=130, body=body, review=cancel)
    assert not effects(root)
    assert [r[0] for r in receipts(root)[len(start):]] == ["plugins.bind","plugins.quiesce"]
    assert run(root,"plugin-list")["plugins"][0]["enabled"]
    print("PASS 确认期间换身份再切回、替换宿主链接、改配置、执行前中断，未派发且保留已启用绑定")


def workspace_guards(root):
    ref = install(root)
    work = root.parent / "ask"
    with owner(root) as db:
        def workspace(op, **fields):
            return data(sdk.dc_workspace_request(db, encode(dict(op=op, **fields))))

        for mode in ("ask", "readOnly", "noTools"):
            path = root.parent / mode
            path.mkdir()
            workspace("projects.create", id=mode, name=mode, policy=mode, path=str(path),
                      model="", instructions="", context=[])
            assert sdk.dc_add_chat(db, mode.encode(), b"owned", os.fsencode(path))
        for chat in ("archived", "plan"):
            assert sdk.dc_add_chat(db, chat.encode(), b"owned", os.fsencode(work))
        workspace("chats.update", id="archived", field="archived", value=True)
        assert workspace("plan.set", chat="plan", revision=0, enabled=True)["active"]
    base = ("plugin-run", *ref, "sidebar", "chat")
    initial = receipts(root)
    for chat in ("missing", "archived", "readOnly", "noTools", "plan"):
        terminal(root, (*base, chat, *python_host), [], code=1)
    assert initial == receipts(root)
    allowed = (*base, "ask", *python_host)
    terminal(root, allowed, ["load", "run"])
    assert effects(root) == [{}]

    def replace(step, seen, p):
        if step == 1:
            assert os.fsencode(work) in seen
            work.rename(root.parent / "previous")
            work.mkdir()

    terminal(root, allowed, ["load","run"], code=1, review=replace)
    assert effects(root) == [{}] and len([r for r in receipts(root) if r[0] == "sidebar"]) == 1
    print("PASS 只读、禁工具、计划中、归档和未知聊天拒绝。显式选择可用项目，临时替换目录拒绝")


def shutdown(root):
    source = '''from pathlib import Path
def activate(api, config):
    def touch(args):
        with Path(EFFECT).open("a") as f:
            f.write("{}\\n")
        return {"ok":True}
    api.register_command("touch",touch)
    api.contribute("touch",{"kind":"command","command":"touch"})
def dispose():
    if Path(EFFECT).exists():
        raise RuntimeError("PRIVATE_DISPOSE")
'''.replace("EFFECT", repr(str(root.parent / "effects")))
    ref = install(root, "owned-stop", source=source)
    reply, _ = terminal(root, ("plugin-run", *ref, "touch", *python_host), ["load","run"], code=1)
    assert "shutdown" in reply["text"] or "关闭" in reply["text"]
    assert effects(root) == [{}]
    audit = receipts(root)
    assert audit[-2][0] == "touch" and audit[-2][2] == "reported"
    assert audit[-1][0] == "plugins.quiesce" and audit[-1][2] == "unknown", audit
    assert effects(root) == [{}]
    print("PASS 已完成命令后关闭失败，CLI 拒报成功，冷启动关闭回执未知，不重复写入")


def dsh(root):
    host = ("node-dsh", Path(os.environ["DUNLIN_TEST_DSH_ASSETS"]).resolve(strict=True),
            Path(os.environ["DUNLIN_TEST_NODE"]).resolve(strict=True))
    workspace = root.parent / "work"
    workspace.mkdir()
    with owner(root) as db:
        assert sdk.dc_add_chat(db, b"first", b"owned chat", os.fsencode(workspace))
    # 直接在固定版 DSH 注册，脚本不创建推理任务。额外问题只选择拒绝。
    source = r'''
import {appendFileSync} from "node:fs"
import {defineTool} from "@deepseek-ai/dsh-tools"
export const inject=["dunlin","commands","tools","userQuestions"]
export function apply(ctx){
    const record = value => appendFileSync(EFFECT,JSON.stringify(value)+"\n")
    ctx.commands.register({name:"probe",description:"PRIVATE_DESC",handler:({agent,rawInput})=>{
        record({chat:agent.session.id,input:rawInput})
        return {kind:"success",text:"slash ok"}
    }})
    ctx.commands.register({name:"refuse",description:"PRIVATE_DESC",handler:()=>{
        return {kind:"error",text:"PRIVATE_ERROR"}
    }})
    ctx.tools.register(defineTool({name:"owned_note",description:"PRIVATE_DESC",
        parameters:{text:{type:"string",required:true}},
        output:{schema:{type:"string"},render:(_args,value)=>[{type:"text",text:value}]},
        async execute(args){record(args);return "saved"}}))
    ctx.dunlin.registerCommand(ctx,"ask",async ()=>{
        const result=await ctx.userQuestions.ask({questions:[{id:"q",question:"owned question",
            detail:"review\u001b\u202e",options:[{label:"proceed"},{label:"stop"}]}]})
        record(result.answers[0].selected)
        return {text:"answered"}
    })
    ctx.dunlin.contribute(ctx,"ask",{kind:"command",command:"ask"})
}'''.replace("EFFECT", json.dumps(str(root.parent / "effects")))
    ref = install(root, "owned-dsh", host, source)
    listing, _ = terminal(root, ("plugin-commands", *ref, *host), ["load"])
    print("DSH", listing["commands"], flush=True)
    public = {row["command"]: row for row in listing["commands"]}
    assert set(public) == {"ask", "slash:probe", "slash:refuse", "tool:owned_note"}
    assert public["tool:owned_note"]["parameters"] == [{"name":"text", "type":"string", "required":True}]
    base = ("plugin-run", *ref)
    slash = (*base, "slash:probe", "chat", "first", "show", *host)
    reply, seen = terminal(root, slash, ["load", "run"], body=encode({"input":"/probe 中文"}))
    assert b"slash ok" in seen and reply["chat"] == "first"
    assert effects(root) == [{"chat":"first", "input":" 中文"}], effects(root)
    tool = (*base, "tool:owned_note", "chat", "first", *host)
    terminal(root, tool, ["load"], body=b'{"text":7}', code=64)
    assert len(effects(root)) == 1
    terminal(root, tool, ["load", "run"], body=b'{"text":"owned"}')
    assert effects(root)[1:] == [{"text":"owned"}]
    reply, seen = terminal(root, (*base, "ask", *host), ["load", "run", "no"], code=1)
    assert "拒绝" in reply["text"] and b"\\u202e" in seen
    assert effects(root)[2:] == [["stop"]]
    with owner(root), closing(isolated_sqlite.connect(root / "conversations.sqlite")) as db:
        assert db.execute("SELECT decision FROM extension_questions").fetchall() == [("denied",)]
        audit = db.execute("SELECT method,chat,status FROM extension_calls c JOIN extension_native_scopes s "
                           "ON c.id=s.call ORDER BY c.rowid").fetchall()
        assert audit == [("slash:probe","first","reported"), ("tool:owned_note","first","reported"),
                         ("ask","","reported")], audit
    print("PASS DSH 斜杠前缀、显式聊天、真实工具声明和手工调用，拒绝附加请求，C 记录", audit)
    terminal(root, (*base, "slash:refuse", "chat", "first", *host), ["load", "run"], code=1)
    assert len(effects(root)) == 3
    print("PASS DSH 命令返回业务错误时 CLI 不报成功")


if __name__ == "__main__":
    os.umask(0o077)
    tests = [basic, controls, limits, privacy, failure, crash, schema_guards, during_command,
             state_guards, workspace_guards, shutdown]
    if os.environ.get("DUNLIN_TEST_DSH_ASSETS") and os.environ.get("DUNLIN_TEST_NODE"):
        tests.append(dsh)
    else:
        print("UNVERIFIED DSH 需设置 DUNLIN_TEST_DSH_ASSETS 和 DUNLIN_TEST_NODE")
    if sys.argv[3:]:
        tests = [test for test in tests if test.__name__ in sys.argv[3:]]
        assert len(tests) == len(sys.argv[3:])
    print("CLI", sha(Path(cli).read_bytes()), "SDK", sha(Path(sys.argv[2]).read_bytes()), flush=True)
    for test in tests:
        with tempfile.TemporaryDirectory(prefix="plugin-actions-") as tmp:
            home = Path(tmp).resolve()
            for key in ("HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "CFFIXED_USER_HOME"):
                os.environ[key] = str(home)
            root = home / "state"
            root.mkdir(mode=0o700)
            with owner(root):
                pass
            print("START", test.__name__, flush=True)
            test(root)
    print("PASS", len(tests), "plugin action groups")
