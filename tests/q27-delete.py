"""macOS 单聊删除。使用 Xcode 构建的动态库。"""
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parent / "q23-identity"))
import offline as sdk


def exercise(root):
    with sdk.store(root) as h, sdk.sql(root) as db:
        key = "rateLimit"
        sdk.add(h, key)
        sdk.checkpoint(db, key, active=False, status=1, detail="model HTTP 429 (rate limited)",
                       _dunlin_run=key, messages=[dict(role="user", content="隔离输入")])
        db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status,finished) VALUES(?,?,'test','{}','failed',123)", (key,key))
        db.commit()
        view = sdk.preview(h,key)
        assert view["canDelete"] and not view.get("stoppedTurn")
        assert sdk.attempt(h,key,view["review"]) and sdk.snapshot(db,key)==[]
        for key in ("busy", "failed", "cancelled", "pending", "sealed", "pending_operation",
                    "pending_arguments", "parallel_reads", "unknown", "running", "unfinished",
                    "foreign", "effect", "stale", "busycode", "lateEffect", "timeout",
                    "schedule", "goal", "worker", "unknownRun", "returned"):
            sdk.add(h, key)
            fields = {}
            if key in ("pending", "sealed", "pending_operation", "pending_arguments", "parallel_reads"):
                fields[key] = None
            if key == "unknown":
                fields["status"] = 5
            if key == "busycode":
                fields["status"] = 6
            message = dict(role="user", content="隔离输入")
            if key in ("schedule", "goal"):
                message["_dunlin_schedule" if key == "schedule" else "_dunlin_goal_round"] = {}
            if key == "worker":
                fields["_dunlin_job_turn"] = True
            if key == "failed":
                fields["status"] = 1
            sdk.checkpoint(db, key, active=True, _dunlin_run=key, messages=[message], **fields)
            status = key if key in ("failed", "cancelled", "running", "timeout") else "busy"
            if key == "unknownRun":
                status = "unknown"
            db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status,finished) VALUES(?,?,'test','{}',?,?)",
                       ("other" if key == "foreign" else key, key, status, None if key == "unfinished" else 123))
            if key in ("effect", "returned"):
                db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage) "
                           "VALUES(?,?,0,'call','test','{}',?)", (key, key, "unknown" if key == "effect" else "returned"))
            db.commit()
            before = sdk.snapshot(db, key)
            view = sdk.preview(h, key)
            stamp = view["review"]
            eligible = key in ("busy", "failed", "cancelled", "stale", "busycode", "lateEffect", "timeout",
                               "pending", "sealed", "pending_operation", "pending_arguments", "parallel_reads",
                               "effect", "returned", "goal", "unfinished", "unknown", "unknownRun")
            assert not view["canDelete"] and not view["stoppedSchedule"] and not sdk.archive(h, key)
            assert bool(view.get("stoppedTurn")) == eligible, (key, view)
            assert not sdk.attempt(h, key, stamp) and not sdk.attempt(h, key, stamp, 1)
            assert not sdk.attempt(h, key, None, 2)
            if eligible:
                with sdk.claimed(h, key):
                    assert not sdk.attempt(h, key, stamp, 2)
            if key == "lateEffect":
                db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage) "
                           "VALUES(?,?,0,'call','test','{}','running')", (key, key))
                db.commit()
                eligible = True
            if key == "stale":
                db.execute("UPDATE run_records SET finished=NULL,status='running' WHERE id=?", (key,))
                db.commit()
                eligible = True
            assert bool(sdk.attempt(h, key, stamp, 2)) == eligible
            assert sdk.snapshot(db, key) == ([] if eligible else before)
        # 失败/停止回合残留的授权、租约、中断工具记录和待处理标记可删除并清理。
        for key in ("stoppedGrant", "stoppedIssued", "stoppedLease", "stoppedRevoking",
                    "stoppedInterrupted", "stoppedUnknown", "stoppedReturned", "stoppedMarkers",
                    "stoppedStatusUnknown", "stoppedStaleRunning", "stoppedPendingOperation"):
            sdk.add(h, key)
            extra = {}
            if key == "stoppedMarkers":
                extra = dict(pending=None, sealed=True, pending_operation="owned",
                             pending_arguments=None, parallel_reads=[])
            if key == "stoppedPendingOperation":
                extra.update(pending="call-pending", pending_operation="op-owned",
                             pending_arguments={"command": "owned"}, parallel_reads=[])
            sdk.checkpoint(db, key, active=True, status=1, _dunlin_run=key,
                           messages=[dict(role="user", content="隔离输入")], **extra)
            if key == "stoppedStatusUnknown":
                sdk.checkpoint(db, key, active=True, status=5, _dunlin_run=key,
                               messages=[dict(role="user", content="隔离输入")],
                               pending="call-pending", pending_operation="op-owned",
                               pending_arguments={"command": "owned"})
                db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status,finished) "
                           "VALUES(?,?,'test','{}','unknown',123)", (key, key))
                db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage) "
                           "VALUES(?,?,0,'call','shell','{}','unknown')", (key, key))
            elif key == "stoppedStaleRunning":
                db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status,finished) "
                           "VALUES(?,?,'test','{}','running',NULL)", (key, key))
            else:
                db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status,finished) "
                           "VALUES(?,?,'test','{}','failed',123)", (key, key))
            if key in ("stoppedGrant", "stoppedIssued"):
                db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,status) VALUES(?,'none','{}','test',?)",
                           (key, "awaiting" if key == "stoppedGrant" else "issued_once"))
            if key in ("stoppedLease", "stoppedRevoking"):
                db.execute("INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state) "
                           "VALUES(?,'local',?,'test','demo','test',1,99999999999,?)",
                           (key, key, "active" if key == "stoppedLease" else "revoking"))
            if key == "stoppedInterrupted":
                db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage) "
                           "VALUES(?,?,0,'call','shell','{}','interrupted')", (key, key))
            if key == "stoppedUnknown":
                db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage,outcome) "
                           "VALUES(?,?,0,'call','shell','{}','committed','unknown')", (key, key))
            if key == "stoppedReturned":
                db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,stage) "
                           "VALUES(?,?,0,'call','shell','{}','committed')", (key, key))
            db.commit()
            view = sdk.preview(h, key)
            assert view.get("stoppedTurn") and not view["canDelete"], (key, view)
            assert sdk.attempt(h, key, view["review"], 2), key
            assert not sdk.snapshot(db, key)
            assert not db.execute("SELECT 1 FROM grant_records WHERE chat=?", (key,)).fetchall(), key
            assert not db.execute("SELECT 1 FROM capability_leases WHERE chat=? AND state IN('active','revoking')", (key,)).fetchall(), key
            assert not db.execute("SELECT 1 FROM tool_records WHERE chat=?", (key,)).fetchall(), key


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__:
        raise SystemExit("仅在 macOS 使用启用断言的 Python")
    sdk.LIB = Path(sys.argv[1]).resolve(strict=True)
    with TemporaryDirectory(prefix="q27-delete-") as tmp:
        os.environ.update(HOME=tmp, TMPDIR=tmp, CFFIXED_USER_HOME=tmp, XDG_CONFIG_HOME=tmp)
        sdk.api()
        for case in (exercise, sdk.gates, sdk.schedules):
            directory = Path(tmp) / case.__name__
            directory.mkdir(mode=0o700)
            case(directory)
    print("PASS q27-delete")
