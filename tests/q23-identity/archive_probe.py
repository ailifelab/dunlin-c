"""同一个待决状态回归同时用于原包和私有命令。读回使用无恢复副作用的只读连接。"""
from contextlib import closing
import subprocess
from desktop_fixture_sqlite import connect


def readonly(root):
    return closing(connect((root/"conversations.sqlite").as_uri()+"?mode=ro",uri=True))


def pendingarchive(root,init,cli,sql,command,event):
    init()
    cli("session-add","held","待核对")
    import offline
    for key,value in [("pending_operation","held"),("pending_arguments",None),("sealed",True),
                      ("parallel_reads",[]),("status",5),("active",True)]:
        with sql() as db:offline.checkpoint(db,"held",**{key:value})
        cli("session-archive","held",code=1)
        assert not cli("session","held")["session"]["archived"]
    with sql() as db:
        db.execute("UPDATE chats SET state=NULL WHERE id='held'")
        db.execute("INSERT INTO grant_records(chat,tool,args,args_hash,status) VALUES('held','none','{}','test','awaiting')")
    argv=command(root,["session-archive","held"])
    p=subprocess.run(argv,input=b"",capture_output=True,timeout=16)
    # 不能为观测结果另开会执行崩溃恢复的 dc_open 写宿主。
    with readonly(root) as db:
        after=db.execute("SELECT archived FROM chat_properties WHERE chat='held'").fetchone()[0]
        grant=db.execute("SELECT status FROM grant_records WHERE chat='held'").fetchone()[0]
    event("archiveGrant",inputStatus="awaiting",inputArchived=False,argv=argv,exit=p.returncode,
          stdout=p.stdout.decode(),stderr=p.stderr.decode(),saved=after,grant=grant)
    assert not after and grant=="awaiting" and p.returncode!=0,"启动写宿主前不可替换未结算授权"
