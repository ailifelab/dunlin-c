"""只在自有身份中构造故障初态。恢复、拒绝、重开和读回一律走产品。"""
from contextlib import closing
import exercise as e

p = e.p


def database(root):
    return closing(p.isolated_sqlite.connect(root/"conversations.sqlite"))


def isolated(root, name, unknown=False):
    path = p.package(root.parent, name)
    imported = p.run(root,"plugin-import",path)["plugins"]
    ref = p.bound(next(row for row in imported if row["package"]==name))
    with database(root) as db:
        if unknown:
            # 模拟关机时记录未结算。下一次真实打开需要保留未知效果且禁止重试。
            db.execute("INSERT INTO extension_calls(id,source,package,version,method,args_hash,status,platform,host)"
                       "VALUES(?,?,?,?,'lifecycle',?,'running','macos','native-theme')",
                       ("d"*32,*ref[:3],p.sha(b"{}")))
        else:
            db.execute("UPDATE extension_versions SET quarantined=1,error='extension_activation_failed'"
                       " WHERE source=? AND package=? AND version=?",ref[:3])
            db.execute("INSERT INTO extension_fault_holds(source,package,version) VALUES(?,?,?)",ref[:3])
            db.execute("INSERT INTO extension_faults(source,package,version,phase,error,platform,host,isolation_result)"
                       " VALUES(?,?,?,'activate','extension_activation_failed','macos','native-theme','unconfirmed')",
                       ref[:3])
        db.commit()
    snapshot = e.one(root,"list")["items"]
    item = next(row for row in snapshot if row["package"]==name)
    assert item["quarantined"]==[ref[2]] and not item["enabled"] and not item["active"],item
    fault = next(row for row in p.run(root,"plugin-faults")["faults"] if row["package"]==name)
    assert e.one(root,"fault",package=name)["fault"] == fault["id"]
    print("FIXTURE",ref,"FAULT",fault)
    return ref, fault["id"]


def snapshot(root,ref,ident,*,resolved):
    row = next(row for row in e.listed(root) if row["package"]==ref[1])
    assert not row["enabled"] and p.info(row)["quarantined"] is (not resolved)
    with database(root) as db:
        hold, = db.execute("SELECT count(*) FROM extension_fault_holds WHERE source=? AND package=? AND version=?",
                           ref[:3]).fetchone()
        history, = db.execute("SELECT isolation_resolved FROM extension_faults WHERE id=?",(ident,)).fetchone()
        assert history == int(resolved) and hold == int(not resolved)
        assert db.execute("SELECT count(*) FROM extension_calls WHERE package=?", (ref[1],)).fetchone()[0]==0
    print("READBACK",ref[1],"hold",hold,"resolved",history,"enabled",row["enabled"])


def native_recovery(root):
    ref, ident = isolated(root,"owned-restore-swift")
    args = ("plugin-recover",*ref)
    p.run(root,*args,answers=["no"],code=1)
    snapshot(root,ref,ident,resolved=False)
    # 只在此身份里让事务尾部失败，前面移除隔离和清理保留记录的写入必须一并撤销。
    with database(root) as db:
        db.execute("CREATE TRIGGER q23_stop BEFORE UPDATE OF isolation_resolved ON extension_faults"
                   " BEGIN SELECT RAISE(ABORT,'q23 stop'); END")
        db.commit()
    p.confirm(root,*args,code=1)
    snapshot(root,ref,ident,resolved=False)
    refused=e.one(root,"fault",package=ref[1],operation="recover")
    assert not refused["checked"] and not refused["active"] and refused["error"],refused
    snapshot(root,ref,ident,resolved=False)
    with database(root) as db:
        db.execute("DROP TRIGGER q23_stop")
        db.commit()
    restored=e.one(root,"fault",package=ref[1],operation="recover")
    assert restored["fault"]==ident and restored["checked"] and not restored["active"]
    assert not restored["isolated"] and not restored["error"]
    snapshot(root,ref,ident,resolved=True)
    print("PASS 原生主题故障的取消、事务失败双端回滚、Swift 恢复成功，Command 读回保持停用")
    other, seq = isolated(root,"owned-restore-command")
    reply = p.confirm(root,"plugin-recover",*other)
    assert not reply["plugin"]["enabled"]
    snapshot(root,other,seq,resolved=True)
    after = next(row for row in e.one(root,"list")["items"] if row["package"]==other[1])
    assert not after["quarantined"] and not after["active"] and not after["enabled"]
    assert e.one(root,"fault",package=other[1])["fault"]==seq
    print("PASS Command 恢复成功，Swift 重开仍停用、历史保留，未自动启用或执行")
    unknown, log_id = isolated(root,"owned-unknown-effect",unknown=True)
    p.confirm(root,"plugin-recover",*unknown,code=1)
    blocked=e.one(root,"fault",package=unknown[1],operation="recover")
    assert blocked["error"] and not blocked["checked"] and not blocked["active"]
    assert blocked["fault"]==log_id
    with database(root) as db:
        assert db.execute("SELECT status FROM extension_calls WHERE package=?", (unknown[1],)).fetchall()==[("unknown",)]
        assert db.execute("SELECT count(*) FROM extension_faults WHERE package=?", (unknown[1],)).fetchone()[0]==1
    assert p.info(next(row for row in e.listed(root) if row["package"]==unknown[1]))["quarantined"]
    print("PASS 关机中断按 unknown 结算，双端拒绝恢复，单条故障保留且未重放")
