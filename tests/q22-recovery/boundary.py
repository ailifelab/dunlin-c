"""未结算工具即使在检查点序号范围外，也不能被同一运行的模型续接忽略。"""
from pathlib import Path
import tempfile
import sys
from recovery import h, waiting


def outside(f):
    chat = "lost"
    with h.loopback(f, chat) as peer:
        run = h.failed_turn(f, peer, chat, "interrupt")
        peer.mode = "ok"
        before = f.call("recovery-inspect", chat)
        with f.writer():
            cfg = f.request("config.model", id="m", revision=1)
            cfg.update(desktop_tools="noTools", stream=True)
            with f.sql() as db:
                db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,started) "
                           "VALUES(?,?,1,'missing-proposal','read_file','{}','returned',1)", (chat, run))
            offer, = f.call("history-outcomes", chat)["items"]
            assert f.call("recovery-inspect", chat) == before
            answer = h.unpack(h.sdk.dc_run_message_with_secret(f.db, chat.encode(), h.enc(cfg), None, None,
                                                               b"", None, None))
            print("PROBE orphan receipt, resume_offered", "resumeRun" in offer,
                  "SDK status", answer["status"], "model requests", len(peer.requests))
            assert "resumeRun" not in offer and offer.get("retryBlocked") == "tool_receipts"
            assert answer["status"] == "busy" and len(peer.requests) == 1
            assert f.call("recovery-inspect", chat) == before
        print("PASS direct SDK and CLI block an unmatched tool from this same run outside the message range")


def changed(f):
    with waiting(f) as (chat, run, record, peer):
        with f.writer():
            pass
        state = f.call("recovery-inspect", chat)
        args = ("--revision", 1, "recovery-resume", chat, run)

        def interrupt_evidence():
            with f.writer(), f.sql() as db:
                assert db.execute("UPDATE grant_records SET wait_ms=1 WHERE status='interrupted'").rowcount == 1

        f.terminal(*args, reply=b"resume\n", during=interrupt_evidence, code=69)
        f.terminal(*args, reply=b"", prompt=False, code=1)
        assert state == f.call("recovery-inspect", chat)
        with f.writer(), f.sql() as db:
            assert db.execute("SELECT count(*) FROM grant_records").fetchone() == (1,)
            assert db.execute("SELECT started FROM tool_records").fetchone() == (None,)
        print("PASS loss of eligibility during confirmation, same state hash, no second grant or action")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    for check in (changed, outside):
        with tempfile.TemporaryDirectory(prefix="q22-boundary-") as path:
            check(h.Fixture(Path(path)))
