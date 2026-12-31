"""用真实客户端故障触发隔离，分别核对独立宿主和签名包的恢复能力。"""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import sys

sys.path.insert(0,str(Path(__file__).resolve().parent))
import mac2
mac2.check()
sys.argv=[__file__,str(mac2.cmd),str(mac2.debug)]
import exercise as e
p=e.p
e.exe=mac2.target


def review(root):
    # 只读核对恢复审查记录。故障、恢复与激活全部经正式服务。
    with closing(sqlite3.connect((root/"conversations.sqlite").as_uri()+"?mode=ro",uri=True)) as db:
        db.execute("PRAGMA query_only=1")
        rows=db.execute("SELECT source,package,version,digest,configuration,engine"
                        " FROM extension_dsh_recovery_reviews").fetchall()
        assert db.total_changes==0
        print("REVIEW",rows)
        return rows


def verify(root):
    path=p.package(root.parent,"owned-node-recovery","node-dsh")
    manifest=json.loads((path/"dunlin.json").read_bytes())
    manifest["client"]=dict(format="dsh-lazy-cjs@1",entry="client.js",slots=["conversation.composer.dock"])
    (path/"dunlin.json").write_bytes(e.encode(manifest))
    (path/"client.js").write_text("globalThis.__ModuleLoader__.load({id:'owned-node-recovery',factory:()=>({apply(){}})})")
    row,=p.confirm(root,"plugin-import",path,*e.wb.host)["plugins"]
    ref=p.bound(row)
    print("REF",ref)
    with p.owner(root) as db:
        p.call(db,"extensions.assets",path=str(e.assets))
        assert p.call(db,"compat.enable",node=str(e.node))["healthy"]
        who=e.wb.identity(ref)
        p.call(db,"extensions.bind",**who,enabled=True,acceptHostPermissions=True)
        client,=p.call(db,"extensions.clients")
        assert client["digest"]==ref[3] and client["instance"]
        bad=p.extension(db,"extensions.clientFault",**who,instance="stale")
        assert bad["error"]=="stale_client_fault" and len(p.call(db,"extensions.clients"))==1
        p.call(db,"extensions.clientFault",**who,instance=client["instance"])
        assert not p.call(db,"extensions.clients") and not p.call(db,"extensions.contributions")
        raw,=p.call(db,"extensions.faults")
        assert raw["phase"]=="client" and raw["error"]=="client_surface_failed"
        print("C 原因",raw["phase"],raw["error"],raw["id"])
        p.call(db,"extensions.quiesce")
    initial,=e.listed(root)
    assert p.info(initial)["quarantined"] and not initial["enabled"]
    fault,=p.run(root,"plugin-faults")["faults"]
    print("FAULT",fault)
    # CLI 只给公开的原因枚举，C 记录保留精确原因，两者必须对应同一故障。
    assert fault["id"]==raw["id"] and fault["phase"]=="client" and fault["error"]=="other"
    assert fault["isolationResult"]=="quarantined"
    assert not review(root)
    args=("plugin-recover",*ref,*e.wb.host)
    p.run(root,*args,answers=["no"],code=1)
    assert p.info(e.listed(root)[0])["quarantined"] and not review(root)
    print("PASS 真实 Node 客户端故障隔离，过期实例拒绝，Command 取消未执行")
    controls=[e.step("assets"),e.step("engine",method="enable",path=str(e.node))]
    _,engine,detail=e.gui(root,*controls,e.step("fault",operation="recover"))
    print("OFFSCREEN TRIAL",detail)
    assert engine["healthy"] and detail["fault"]==fault["id"] and not detail["active"]
    if detail["checked"]:
        assert detail["isolated"] and not detail["error"] and review(root)
    else:
        assert "extensions.recover=extension_recovery_trial_unavailable" in detail["trace"]
        assert detail["error"] and p.info(e.listed(root)[0])["quarantined"] and not review(root)
    print("TRIAL signed command",mac2.cmd,flush=True)
    try:
        recovered=p.confirm(root,*args)["plugin"]
    finally:
        after,=e.listed(root)
        print("AFTER",after["enabled"],p.info(after)["quarantined"])
        records=review(root)
    assert not recovered["enabled"] and not after["enabled"] and not p.info(after)["quarantined"]
    record,=records
    assert record[:4]==ref and record[4]==p.sha(b"{}") and len(record[5])==64
    observed=e.one(root,"list")["items"][0]
    assert not observed["active"] and not observed["enabled"] and not observed["quarantined"]
    print("PASS 签名包隔离试启动通过，校验包、配置和引擎摘要，重开未自动启用")
    old=p.sha(b"{}")
    changed=p.save(root,ref[:3],old,b'{"tag":"after-check"}')
    p.confirm(root,"plugin-enable",*ref,*e.wb.host,code=1)
    assert not e.listed(root)[0]["enabled"] and review(root)==records
    p.save(root,ref[:3],changed["hash"],b"{}")
    _,_,active,closed=e.gui(root,*controls,e.step("bind",enable=True,trusted=True),e.step("quiesce"))
    assert active["items"][0]["active"] and active["items"][0]["enabled"] and closed["ok"],active
    assert not review(root)
    assert p.run(root,"plugin-faults")["faults"]==[fault]
    assert not p.confirm(root,"plugin-disable",*ref[:3])["plugin"]["enabled"]
    print("PASS 复查后配置变化拒绝激活，恢复原配置后 Swift 独立启用，审查消耗一次，历史不重放")


with e.identity() as root:
    print("HOST",mac2.digest(e.exe))
    verify(root)
