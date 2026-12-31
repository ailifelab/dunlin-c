"""验证恢复资格在原始提案、授权或执行证据不一致时失效。"""
from pathlib import Path
import tempfile
import sys

from recovery import h, waiting
from details import foreground


def verified(f, chat, run):
    return [item for item in f.call("history-outcomes", chat)["items"] if item.get("resumeRun") == run]


def prepare(f, mode, tool):
    with waiting(f, mode, tool) as (chat, run, record, peer):
        state = f.call("recovery-inspect", chat)
        previous = f.call("history-outcomes", chat, "through", 0)
        assert not verified(f, chat, run)
        args = ("recovery-prepare", chat, run)
        f.call(*args, body=b"prepare\n", code=64)
        f.call(*args, identity="other", code=64)
        f.terminal(*args, code=1, reply=b"\n")
        f.terminal("recovery-prepare", chat, "0"*64, prompt=False, code=1, reply=b"")
        assert f.call("recovery-inspect", chat) == state and not verified(f, chat, run)
        assert f.call("history-tool", chat, record)["stage"] == "awaiting"
        result = f.terminal(*args, reply=b"prepare\n")
        print("PROBE prepared", mode, tool, result.get("interruptionKind"), result.get("waitingReview"))
        assert result["waitingReview"] and result["interruptionKind"] == "tool_batch"
        assert result["resumeRun"] == state["run"] == run
        assert f.call("recovery-inspect", chat) == state
        assert f.call("history-outcomes", chat, "through", 0) == previous
        offer, = verified(f, chat, run)
        assert offer["waitingReview"] is True and offer["interruptionKind"] == "tool_batch"
        private, ordinary = foreground(f, "history-tool", chat, record, "review")
        assert ordinary == f.call("history-tool", chat, record)
        assert b"Submitted arguments" in private and b"Approved arguments" not in private
        assert b"private-argument" in private and b"No committed result" in private
        assert len(peer.requests) == 2 and verified(f, chat, run) == [offer]
        print("PASS G01 checks the actual interrupted grant without consuming its continuation")
        with f.writer():
            f.terminal(*args, reply=b"prepare\n", code=69)
        saved = h.frozen_record(f, chat, run)
        original = f.call("history-tools", chat)["items"]
        assert len(original) == (2 if tool == "batch" else 1)
        resume = ("--revision", 1, "recovery-resume", chat, run)
        f.terminal("--revision", 1, "recovery-retry", chat, run, reply=b"", prompt=False, code=1)
        f.terminal(*resume, reply=b"cancel\n", code=1, policy=(mode, True))
        denial = f.terminal(*resume, reply=b"resume\n", decline=h.refuse_write(f, chat, run), code=1,
                            policy=(mode, True))
        assert "denied" in denial["text"]
        after = f.call("history-tools", chat)["items"]
        assert after[0]["id"] == record and after[0]["stage"] == "denied" and after[1:] == original[1:]
        assert not verified(f, chat, run) and h.frozen_record(f, chat, run) == saved
        with f.writer(), f.sql() as db:
            assert db.execute("SELECT status,allowed FROM grant_records ORDER BY id").fetchall() == [
                ("interrupted", 0), ("denied", 0)]
        print("PASS CLI-only prepare, explicit continuation and separate denial, old receipts intact", mode, tool)


def prior_stage(f, phase):
    with waiting(f) as (chat, run, record, peer):
        with f.sql() as db:
            if phase == "issued":
                db.execute("UPDATE grant_records SET status='issued_once' WHERE allowed=0")
            elif phase == "closed":
                db.execute("UPDATE grant_records SET status='interrupted',ended=1 WHERE allowed=0")
            else:
                db.execute("UPDATE tool_records SET stage=? WHERE id=?", (phase, record))
        with f.writer():
            row = f.call("history-tool", chat, record)
            assert row["stage"] == row["grantStatus"] == "interrupted"
            ready = verified(f, chat, run)
            print("PROBE prior stage", phase, "resume_offered", bool(ready))
            assert not ready, phase
            cfg = f.request("config.model", id="m", revision=1)
            cfg.update(desktop_tools="ask", desktop_terminal_review=True)
            response = h.unpack(h.sdk.dc_run_message_with_secret(f.db, chat.encode(), h.enc(cfg), None,
                                None, b"", None, None))
            assert response["status"] == "busy"
        print("PASS original non-waiting evidence retained", phase)


def guards(f):
    # 每次只改变一个隔离样本中的事实。所有分支只可被拒绝，绝不设置 allowed 或执行提案。
    with waiting(f) as (chat, run, record, peer), f.writer(), f.sql() as db:
        cfg = f.request("config.model", id="m", revision=1)
        cfg.update(desktop_tools="ask", desktop_terminal_review=True)
        previous = f.call("recovery-inspect", chat)
        rows = f.call("history-tools", chat)["items"]
        assert len(verified(f, chat, run)) == 1
        proof = h.sdk.dc_recovery_unstarted
        proof.argtypes, proof.restype = [h.P, h.C.c_int64], h.I
        assert proof(f.db, record) == 2
        checks = [
            ("missing witness", "DELETE FROM macos_interrupted_reviews"),
            ("prior decision", "UPDATE grant_records SET decided=123"),
            ("issued", "UPDATE grant_records SET status='issued_once'"),
            ("interrupted wait", "UPDATE grant_records SET wait_ms=1"),
            ("foreign grant", "UPDATE grant_records SET chat='other'"),
            ("wrong tool", "UPDATE grant_records SET tool='read_file'"),
            ("changed arguments", "UPDATE grant_records SET args='{}'"),
            ("changed hash", "UPDATE grant_records SET args_hash='bad'"),
            ("attempted", "UPDATE tool_records SET started=100"),
            ("execution", "UPDATE tool_records SET execution_ms=0"),
            ("committed", "UPDATE tool_records SET committed_ms=1"),
            ("result", "UPDATE tool_records SET result='already returned'"),
            ("outcome", "UPDATE tool_records SET outcome='unknown'"),
            ("wait", "UPDATE tool_records SET wait_ms=0"),
            ("wrong sequence", "UPDATE tool_records SET proposal=5"),
            ("altered proposal", "UPDATE tool_records SET arguments='{}'"),
            ("imported", "UPDATE tool_records SET historical=1"),
            ("different phase", "UPDATE tool_records SET stage='returned'"),
            ("decision source", "INSERT INTO grant_decision_audit SELECT id,'manual',1,'test' FROM grant_records"),
            ("execution fact", "INSERT INTO tool_execution_facts SELECT id,'completed',NULL,0,NULL,'completed' FROM tool_records"),
            ("admission", "INSERT INTO macos_dispatch_admissions SELECT chat,run,proposal,call_id,1 FROM tool_records"),
            ("unknown", "INSERT INTO abandoned_effects SELECT run,call_id,chat,'test','unknown',1 FROM tool_records"),
            ("ptc", "INSERT INTO ptc_calls(chat,run,proposal,outer_call,sequence,id,name,arguments,status) "
                    "SELECT chat,run,proposal,call_id,1,'child','child','{}','unknown' FROM tool_records"),
            ("file", "INSERT INTO file_operations(id,chat,run,call_id,proposal,grant_id,project,root,device,inode,path,"
                     "operation,before_hash,after_hash,existed,after_exists,args_hash,state) "
                     "SELECT 'fixture',chat,run,call_id,proposal,grant_id,'','','','','','write','','',0,0,'','unknown' "
                     "FROM tool_records"),
            ("duplicate", "INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments) "
                          "SELECT chat,run,proposal+1,call_id,name,arguments FROM tool_records"),
            ("cold checkpoint", "UPDATE desktop_interrupted_tool_runs SET checkpoint='invalid'"),
        ]
        for reason, change in checks:
            # 只复原本测试临时库里被改变的一行，避免重建关联记录影响后续用例。
            table = change.split()[1 if change.startswith("UPDATE") else 2].split("(")[0]
            if change.startswith("UPDATE"):
                column = change.split()[3].split("=")[0]
                old, = db.execute(f"SELECT {column} FROM {table}").fetchall()
            if change.startswith("DELETE"):
                prior, = db.execute(f"SELECT * FROM {table}").fetchall()
            db.execute(change)
            inserted = db.execute("SELECT last_insert_rowid()").fetchone()
            db.commit()
            assert not verified(f, chat, run), reason
            response = h.unpack(h.sdk.dc_run_message_with_secret(f.db, chat.encode(), h.enc(cfg), None,
                                None, b"", None, None))
            assert response["status"] == "busy", (reason, response["status"])
            assert len(peer.requests) == 2 and not list(f.work.iterdir())
            assert f.call("recovery-inspect", chat)["stateHash"] == previous["stateHash"]
            print("PASS no continuation or direct SDK replay", reason)
            if change.startswith("UPDATE"):
                db.execute(f"UPDATE {table} SET {column}=?", old)
            elif change.startswith("INSERT"):
                db.execute(f"DELETE FROM {table} WHERE rowid=?", inserted)
            else:
                db.execute(f"INSERT INTO {table} VALUES(" + ",".join("?" * len(prior)) + ")", prior)
            db.commit()
            assert len(verified(f, chat, run)) == 1 and f.call("history-tools", chat)["items"] == rows, reason


if __name__ == "__main__":
    assert sys.platform == "darwin"
    for kind in sys.argv[3:] or ("prepare", "combined", "guards", "issued", "closed", "running", "validating", "returned"):
        with tempfile.TemporaryDirectory(prefix="q22-check-") as path:
            f = h.Fixture(Path(path))
            if kind == "guards":
                guards(f)
            elif kind in ("prepare", "combined"):
                prepare(f, "full-access" if kind == "combined" else "request",
                        "batch" if kind == "combined" else "write")
            else:
                prior_stage(f, kind)
