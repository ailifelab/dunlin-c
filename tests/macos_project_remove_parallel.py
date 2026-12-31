#!/usr/bin/env python3
"""其他项目任务运行时，仍允许移除非运行项目并保留运行中的项目与聊天。"""
import os
from pathlib import Path
import sys

from desktop_fixture_sqlite import connect
from desktop_skill_draft_management import SDK


def main():
    sdk = SDK(Path(sys.argv[1]))
    root = Path(sys.argv[2]).resolve()
    root.mkdir(parents=True, exist_ok=True)
    data = root / "data"
    data.mkdir(mode=0o700)
    store = sdk.lib.dc_open(os.fsencode(data))
    assert store
    try:
        for project, title in (("running", "Running Project"), ("idle", "Idle Project")):
            work = root / project
            work.mkdir()
            (work / "keep.txt").write_text(title, encoding="utf-8")
            sdk.get(store, "projects.create", id=project, name=title, path=str(work),
                    model="", policy="ask", instructions="", context=[])
            chat = project + "-chat"
            assert sdk.lib.dc_add_chat(store, chat.encode(), (title + " chat").encode(), os.fsencode(work))
            sdk.get(store, "chats.update", id=chat, field="project", value=project)
        database = data / "conversations.sqlite"
        with connect(database) as db:
            # 另一个项目保持真实运行记录；目标项目没有任何运行或未结算状态。
            db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) "
                       "VALUES('running-turn','running-chat','profile','{}','running')")
            # 两个项目都已有派生索引，移除目标时不得连带清空其他聊天。
            for chat in ("idle-chat", "running-chat"):
                db.execute("INSERT INTO compact_memory(chat,seq,digest,role,excerpt,read_record) "
                           "VALUES(?,0,'fixture','user','已压缩记录',0)", (chat,))
        idle = sdk.get(store, "projects.list")
        idle_project, = [row for row in idle if row["id"] == "idle"]
        removed = sdk.get(store, "projects.remove", id="idle", revision=idle_project["revision"],
                          mode="delete", confirmed=True)
        assert removed == {"deletedChats": ["idle-chat"]}, removed
        assert (root / "idle" / "keep.txt").read_text(encoding="utf-8") == "Idle Project"
        remaining = sdk.get(store, "projects.list")
        assert [row["id"] for row in remaining] == ["running"], remaining
        with connect(database) as db:
            assert db.execute("SELECT chat FROM compact_memory").fetchall() == [("running-chat",)]
            assert db.execute("SELECT chat,project FROM chat_properties ORDER BY chat").fetchall() == [
                ("running-chat", "running")]
            assert db.execute("SELECT id FROM run_records").fetchall() == [("running-turn",)]
        running_project, = remaining
        refused = sdk.request(store, "projects.remove", id="running", revision=running_project["revision"],
                              mode="delete", confirmed=True)
        assert not refused["ok"] and refused["error"] == "active_checkpoint", refused
        assert [row["id"] for row in sdk.get(store, "projects.list")] == ["running"]
        print("PASS idle project removal succeeds while another project has a running turn; "
              "running target remains refused")
    finally:
        sdk.lib.dc_close(store)


if __name__ == "__main__":
    main()
