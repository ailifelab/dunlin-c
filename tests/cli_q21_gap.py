"""macOS 和 Ubuntu 预算共存验收。参数为 Command 可执行文件和桌面测试 SDK 的路径。"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent / "q21-parity"))
import fixture

FIELDS = ("measure", "protectedInput", "fullInput", "minimumWindow", "maximumWindow",
          "selectedWindow", "outputReserve", "protocolReserve", "toolCount", "canFit", "requiresSummary")


def snapshot(seed):
    # 共享锁位会变动，仍核对主库、WAL、作业目录、授权文件、草稿与项目原件。
    return {str(p.relative_to(seed.base)): fixture.digest(p.read_bytes())
            for root in (seed.root, seed.project) for p in root.rglob("*")
            if p.is_file() and not p.name.endswith("-shm")}


def check(cli, sdk, base):
    seed = fixture.Seed(base, sdk)

    def command(chat, draft=None, rev=1, identity="local", code=0):
        args = ["profile-advice", "m", chat] if draft is None else ["--stdin", "history-budget", chat, "m"]
        proc = subprocess.run([cli, "--desktop-data", seed.root, "--json", "--identity", identity,
                               "--revision", str(rev), *args], input=draft or b"", capture_output=True, timeout=20)
        for private in (b"Q21_", b"harbour", os.fsencode(base), b"systemPrompt", b"credentialID"):
            assert private not in proc.stdout + proc.stderr
        assert proc.returncode == code, (args, proc.returncode, proc.stdout[:240], proc.stderr[:120])
        assert not proc.stderr and proc.stdout.count(b"\n") == 1
        reply = json.loads(proc.stdout)
        if code:
            assert reply["status"] == "error" and reply["text"]
        else:
            assert reply["identity"] == identity and reply["chat"] == chat and reply["revision"] == rev
        return reply

    def compare(chat, draft=None, saved=fixture.DRAFT):
        # 从完整 SDK 写者直接取得预览，特意不复用命令的读连接或工具数组。
        policy = dict(modelLimit=8192, deploymentLimit=0, selectedLimit=8192, outputLimit=65536,
                      requestedOutput=512, reserve=512, strategy="semantic", automatic=True,
                      threshold=0.8, retainTurns=2, summaryOutput=512)
        fields = dict(chat=chat, model="m", revision=1, context=policy)
        if draft is None:
            fields.update(input=saved, projectContext=[])
        else:
            fields.update(input=draft.decode())
        native = seed.call("context.preview", **fields)
        assert native["available"], native.get("reason")
        before = snapshot(seed)
        reply = command(chat, draft)
        assert snapshot(seed) == before, "读取期间持久状态改变"
        for key in FIELDS:
            assert reply[key] == native[key], (chat, key, reply[key], native[key])
        assert reply["minimumWindow"] == reply["protectedInput"] + reply["protocolReserve"] + reply["outputReserve"] + 1
        assert reply["toolCount"] > 0 and reply["fullInput"] >= reply["protectedInput"] > 0
        if draft is None:
            assert not reply["adviceAvailable"] and "advice" not in reply
        else:
            assert reply["available"] and reply["scope"] == "mandatory-current-draft-view"
        print("PASS writer vs CLI", chat, "saved" if draft is None else len(draft), json.dumps(reply))
        return reply

    with seed.writer():
        held = compare("first"), compare("first", b"harbour")
        before = snapshot(seed)
        for draft in (None, b"harbour"):
            command("first", draft, identity="foreign", code=69)
            command("first", draft, rev=0, code=69 if draft is None else 1)
        command("first", b"x"*65537, code=64)
        command("first", b" \n", code=64)
        command("buffer", code=1)
        blocked = command("buffer", b"harbour")
        assert not blocked["available"] and "toolCount" not in blocked and "minimumWindow" not in blocked
        assert before == snapshot(seed)
        print("PASS foreign identity, stale revision, blank, oversized and pending attachments, no persistent changes")
        compare("first", b'"\n'*32768)
        # 使用另一项目验证真正启用的持久 Shell 定义，没有启动命令或批准动作。
        project = base / "shell-project"
        project.mkdir()
        seed.call("projects.create", id="shellproj", name="Shell", path=str(project), model="m",
                  policy="ask", context=[], instructions="")
        assert seed.lib.dc_add_chat(seed.db, b"shell", b"Shell", bytes(project))
        seed.call("chats.update", id="shell", field="model", value="m")
        seed.call("chats.update", id="shell", field="draft", value=fixture.DRAFT)
        normal = compare("shell", b"harbour")
        enabled = seed.call("permissions.shell.set", chat="shell", enabled=True)
        assert enabled["supported"] and enabled["enabled"]
        persistent = compare("shell", b"harbour")
        assert persistent["toolCount"] > normal["toolCount"]
        compare("shell")
        seed.call("chats.update", id="shell", field="draft", value="Q21_NEW_DRAFT " * 128)
        changed = compare("shell", saved="Q21_NEW_DRAFT " * 128)
        assert changed["fullInput"] > persistent["fullInput"]
    cold = command("first"), command("first", b"harbour")
    assert held == cold
    assert command("shell", b"harbour") == persistent
    print("PASS exact held/released replies, draft changes and persistent shell schema retained")


if __name__ == "__main__":
    assert __debug__ and sys.platform in ("darwin", "linux") and len(sys.argv) == 3
    cli, sdk = (Path(p).resolve(strict=True) for p in sys.argv[1:])
    for path in (cli, sdk):
        print(fixture.digest(path.read_bytes()), path)
    with tempfile.TemporaryDirectory(prefix="q21-budget-") as temp:
        fixture.SCRATCH = Path(temp).resolve()
        with fixture.isolated() as base:
            check(cli, sdk, base)
