"""核实独立只读连接的前置条件，全程只用一个新建的空聊天。"""
import ctypes as C
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from original import ROOT, OUT, LIBS, INPUTS, candidate, environment, hashes, now, output, save


def observe(key, dest):
    assert Path.cwd().is_relative_to(OUT / ".work")
    sys.path.insert(0, str(ROOT / "tests"))
    from desktop_skill_draft_management import SDK, wire
    import desktop_fixture_sqlite as sql_fixture

    root = Path.cwd() / "state"
    root.mkdir(mode=0o700)
    sdk = SDK(LIBS[key])
    parent = os.fsencode(root)
    store = sdk.lib.dc_open(parent)
    assert store and sdk.lib.dc_add_chat(store, b"owned", b"Q23", os.fsencode(Path.cwd()))
    read = sdk.lib.dc_read_view
    read.argtypes, read.restype = [C.c_char_p, C.c_char_p], C.c_void_p
    payload = wire(dict(op="chat.outcomes", chat="owned"))
    database = root / "conversations.sqlite"
    log = []

    def snapshot(label):
        files = {p.name: p.stat().st_size for p in root.glob("conversations.sqlite*")}
        raw = read(parent, payload)
        response = sdk.take(raw) if raw else None
        log.append(dict(stage=label, files=files, ok=response and response.get("ok"),
                        rows=len(response["data"]) if response and response["ok"] else None))
        print(log[-1], flush=True)

    snapshot("owner")
    sdk.lib.dc_close(store)
    snapshot("owner-closed")
    # 非产品写者只在本进程新建并关闭的测试数据库里生成一个历史终态。
    with sql_fixture.connect(database) as db:
        body = wire(dict(active=False, status=7, detail="timeout", _dunlin_run="fixture",
                         messages=[dict(role="user", content="synthetic")])).decode()
        assert db.execute("UPDATE chats SET state=? WHERE id='owned'", (body,)).rowcount == 1
    snapshot("fixture-committed")
    db.close()
    snapshot("fixture-closed")
    # 用原夹具连接只读一次，不修改数据库内容，区分连接生命周期与消息格式。
    with sql_fixture.isolated_sqlite.connect(database) as observer:
        assert observer.execute("SELECT state FROM chats WHERE id='owned'").fetchone() == (body,)
        snapshot("fixture-reader")
    observer.close()
    snapshot("fixture-reader-closed")
    store = sdk.lib.dc_open(parent)
    assert store
    snapshot("reopened")
    sdk.lib.dc_close(store)
    snapshot("reopened-closed")
    save(dest / "stages.json", log)
    assert log[0]["ok"] and log[0]["rows"] == 0
    assert log[-2]["ok"] and log[-2]["rows"] == 1
    assert all(r["ok"] for r in log), [r["stage"] for r in log if not r["ok"]]


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__:
        raise SystemExit("必须使用 macOS 并启用断言。")
    if sys.argv[1] == "--child":
        observe(sys.argv[2], Path(sys.argv[3]))
    else:
        name, key = sys.argv[1:]
        files = [*candidate(key), *INPUTS, Path(__file__).resolve(), Path(__file__).with_name("original.py")]
        initial = hashes(files)
        dest = output(name)
        args = [sys.executable, "-B", str(Path(__file__).resolve()), "--child", key, str(dest)]
        with tempfile.TemporaryDirectory(dir=OUT / ".work") as work, (dest / "process.log").open("x") as file:
            code = subprocess.run(args, cwd=work, env=environment(Path(work)), stdout=file,
                                  stderr=subprocess.STDOUT, timeout=30).returncode
        stable = hashes(files) == initial
        save(dest / "manifest.json", dict(inputs=initial, cmd=args, at=now(), exit=code, stable=stable))
        sys.exit(int(not stable or code != 0))
