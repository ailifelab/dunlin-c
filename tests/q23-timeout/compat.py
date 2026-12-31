"""仅对新建的私有合成库做旧进度投影检查。无模型、无工具执行、无回环监听。"""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from original import ROOT, OUT, LIBS, INPUTS, candidate, environment, hashes, now, output, save


def project(key, target):
    assert Path.cwd().is_relative_to(OUT / ".work")
    sys.path.insert(0, str(ROOT / "tests"))
    from desktop_skill_draft_management import SDK, wire
    import desktop_fixture_sqlite as sql_fixture

    sdk = SDK(LIBS[key])
    fn = sdk.lib.dc_read_view
    fn.argtypes, fn.restype = [C.c_char_p, C.c_char_p], C.c_void_p
    state = Path.cwd() / "state"
    state.mkdir(mode=0o700)
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store
    current = "a" * 64
    prior = "b" * 64
    sample = dict(stage="response", taskMs=1500, elapsedMs=2115, requestMs=47,
                  beginMaxMs=1901, commitMaxMs=6, callbackMaxMs=0)
    cases = {
        "missing": None,
        "old-model": dict(stage="model"),
        "old-summary": dict(stage="summary"),
        "old-receipt": dict(stage="receipt"),
        "old-tool": dict(stage="tool"),
        "unknown": dict(stage="UNTRUSTED"),
        "bad-values": dict(stage="model", taskMs=1500, requestMs=-18, elapsedMs="UNTRUSTED",
                           beginMaxMs=0, callbackMaxMs=1.5),
        "current": sample,
        "other-run": sample,
        "same-run": sample,
        "request": sample,
        "cancel": sample,
    }
    try:
        for chat in cases:
            assert sdk.lib.dc_add_chat(store, chat.encode(), b"Q23", os.fsencode(Path.cwd()))
    finally:
        sdk.lib.dc_close(store)
    database = state / "conversations.sqlite"
    # 在产品连接关闭后才写入模拟历史格式。每个聊天都带另一轮的干扰记录。
    with sql_fixture.connect(database) as db:
        for chat, progress in cases.items():
            detail = {"request": "model request timed out", "cancel": "cancelled"}.get(chat, "timeout")
            body = dict(status=2 if chat == "cancel" else 7, detail=detail, active=False, _dunlin_run=current,
                        messages=[dict(role="user", content="synthetic")])
            assert db.execute("UPDATE chats SET state=? WHERE id=?", (json.dumps(body), chat)).rowcount == 1
            events = [(current, progress)] if progress is not None else []
            events.append((prior, dict(stage="receipt", taskMs=99999, elapsedMs=123456)))
            for run, fields in events:
                db.execute("INSERT INTO conversation_events(chat,run,type,body) VALUES(?,?,'turn.timeout.progress',?)",
                           (chat, run, json.dumps(fields)))
            if chat in ("same-run", "other-run"):
                db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage) "
                           "VALUES(?,?,0,'test-ref','read_file','{}','not_executed')",
                           (chat, current if chat == "same-run" else prior))
    db.close()
    # 按桌面真实读取次序先打开主连接，冷启动恢复完成后才从只读连接投影。
    owner = sdk.lib.dc_open(os.fsencode(state))
    assert owner
    before = hashes([database])
    observations = {}
    for chat in cases:
        payload = wire(dict(op="chat.outcomes", chat=chat))
        response = sdk.take(fn(os.fsencode(state), payload))
        assert response["ok"] and response == sdk.take(fn(os.fsencode(state), payload))
        outcome, = response["data"]
        observations[chat] = outcome
    save(target / "observations.json", observations)
    assert hashes([database]) == before
    sdk.lib.dc_close(owner)
    again = sdk.lib.dc_open(os.fsencode(state))
    assert again
    try:
        for chat in cases:
            assert sdk.take(fn(os.fsencode(state), wire(dict(op="chat.outcomes", chat=chat))))["data"] == [observations[chat]]
    finally:
        sdk.lib.dc_close(again)
    for chat, outcome in observations.items():
        text = outcome["text"].splitlines()[0]
        assert "99999" not in text and "123456" not in text and "UNTRUSTED" not in text
        assert ("已保存但未执行的工具提案" in text) == (chat == "same-run")
        if chat == "request":
            assert outcome["timeoutReason"] == "model_request_timeout" and "2115" not in text
        elif chat == "cancel":
            assert "timeoutReason" not in outcome and "2115" not in text and "停止" in text
        else:
            assert outcome["timeoutReason"] == "turn_timeout" and outcome["detail"] == "timeout"
            if chat in ("current", "other-run", "same-run"):
                assert "已收到主模型响应" in text and "开启事务最长耗时 1901 ms" in text
            elif chat == "bad-values":
                assert text.count(" ms") == 1 and "1500 ms" in text
            else:
                assert " ms" not in text
        print(chat, text)
    for chat, wording in (("old-model", "向主模型发送请求"), ("old-summary", "请求压缩上下文"),
                          ("old-receipt", "收到工具结果"), ("old-tool", "启动工具")):
        assert wording in observations[chat]["text"]
    assert observations["missing"] == observations["unknown"]
    assert {k: v for k, v in observations["current"].items() if k != "text"} == {
        k: v for k, v in observations["old-model"].items() if k != "text"}
    print("PASS", len(cases), "cold projections")


def run():
    batch, key = sys.argv[1:]
    files = [*candidate(key), *INPUTS, Path(__file__).resolve(), Path(__file__).with_name("original.py")]
    dest = output(batch)
    initial = hashes(files)
    cmd = [sys.executable, "-B", str(Path(__file__).resolve()), "--child", key, str(dest)]
    with tempfile.TemporaryDirectory(dir=OUT / ".work") as work, (dest / "process.log").open("x") as stream:
        code = subprocess.run(cmd, cwd=work, env=environment(Path(work)), stdout=stream,
                              stderr=subprocess.STDOUT, timeout=30).returncode
    stable = hashes(files) == initial
    save(dest / "manifest.json", dict(inputs=initial, command=cmd, at=now(), exit=code, stable=stable))
    return int(not stable or code != 0)


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__:
        raise SystemExit("需要 macOS 并启用断言。")
    if sys.argv[1] == "--child":
        project(sys.argv[2], Path(sys.argv[3]))
    else:
        sys.exit(run())
