"""同一切换回执的独立查询、真实写者、失败恢复与一次回滚。"""
from contextlib import closing
import ctypes
import json
import os
from pathlib import Path
import sys
import tempfile

here=Path(__file__).resolve().parent
sys.path.insert(0,str(here.parent))
import cli_desktop_plugins as p

assert sys.platform=="darwin" and Path(os.environ["TMPDIR"])==here/".scratch/tmp"
p.sdk.dc_bind_identity.argtypes=[ctypes.c_void_p,ctypes.c_char_p]
p.sdk.dc_bind_identity.restype=ctypes.c_int


def history(root,ref):
    return p.run(root,"plugin-switches",*ref[:2])["switches"]


def status(row,state,host=None):
    print("STATUS",state,row)
    assert row["rollbackState"]==state
    assert row["rollbackAvailable"] is (state=="ready")
    assert row.get("rollbackHost")==host
    assert row["rollbackRequiresConfirmation"] is True
    assert "previousInstance" not in row and "previousConfigurationHash" not in row


def verify(root):
    path=p.package(root.parent,"rollback-worker","python")
    marker=root.parent/"activation"
    with (path/"main.py").open("a") as f:
        f.write("    with open("+repr(str(marker))+",'a') as log: log.write('activated\\n')\n")
    row,=p.confirm(root,"plugin-import",path,*p.python_host)["plugins"]
    exact=p.bound(row)
    p.package(root.parent,path.name,"python","2.0.0",bad=True)
    newer,=p.confirm(root,"plugin-import",path,*p.python_host)["plugins"]
    broken=p.bound(newer,"2.0.0")
    fields=dict(source=exact[0],package=exact[1])
    with p.owner(root) as db:
        p.call(db,"extensions.assets",path=str(p.python_assets))
        p.call(db,"python.configure",executable=str(p.python))
        p.call(db,"extensions.bind",**fields,version=exact[2],enabled=True,acceptHostPermissions=True)
        failure=p.extension(db,"extensions.bind",**fields,version=broken[2],enabled=True,acceptHostPermissions=True)
        assert not failure["ok"] and failure["error"]=="extension_activation_failed"
        live,=p.call(db,"extensions.switches",**fields)
        assert live["rollbackAvailable"]
        print("live writer",live["rollbackAvailable"],"history",live["outcome"])
        with closing(p.isolated_sqlite.connect(root/"conversations.sqlite")) as sql:
            version=sql.execute("PRAGMA data_version").fetchone()
            row,=history(root,exact)
            assert row["id"]==live["id"]
            status(row,"host_required","python")
            assert history(root,exact)==[row]
            assert sql.execute("PRAGMA data_version").fetchone()==version
            assert marker.read_text()=="activated\n"
    assert history(root,exact)==[row]
    p.run(root,"plugin-switches",*exact[:2],identity="other",code=69)
    p.run(root,"plugin-switches",*exact[:2],*p.python_host,code=64)
    p.run(root,"plugin-switches",*exact[:2],body=b"yes\n")
    undo=("plugin-rollback",*exact,row["id"],*p.python_host)
    p.run(root,*undo,answers=["no"],code=1)
    assert history(root,exact)==[row] and marker.read_text()=="activated\n"
    changed=p.save(root,exact[:3],p.sha(b"{}"),b'{"tag":"new"}')
    status(history(root,exact)[0],"unavailable")
    p.confirm(root,*undo,code=1)
    assert marker.read_text()=="activated\n"
    p.save(root,exact[:3],changed["hash"],b"{}")
    assert history(root,exact)==[row]
    assert p.confirm(root,*undo)["activationVerified"]
    current,=history(root,exact)
    status(current,"unavailable")
    assert current["rollback"]=="reported"
    p.confirm(root,*undo,code=1)
    assert marker.read_text()=="activated\n"*2
    print("PASS 真实失败、已就绪写者、只读冷查、身份、配置冲突、取消与单次恢复")


def seeded_states(root):
    # 实际导入两个停用包，只向私有库写入构造回执。此处仅测查询分类，不借回执启动插件。
    for host,code in (("native-theme",1),("node-dsh",3)):
        name="state-"+host
        path=p.package(root.parent,name,host)
        if host=="native-theme":
            result=p.run(root,"plugin-import",path)
        else:
            result=p.confirm(root,"plugin-import",path,host,os.environ["DUNLIN_TEST_DSH_ASSETS"],
                             os.environ["DUNLIN_TEST_NODE"])
        exact=p.bound(next(x for x in result["plugins"] if x["package"]==name))
        with p.owner(root), closing(p.isolated_sqlite.connect(root/"conversations.sqlite")) as sql:
            for i in (code,code+1):
                receipt=str(i)*32
                config=p.sha(b"{}")
                sql.execute("INSERT INTO extension_calls(id,source,package,version,method,args_hash,status)"
                            " VALUES(?,?,?,?,'lifecycle',?,'reported')",(receipt,*exact[:3],config))
                sql.execute("INSERT INTO extension_switches(call,source,package,previous_version,previous_digest,"
                            "previous_config,previous_instance,target_version,target_digest,target_config,"
                            "previous_dispose,target_activate,outcome)"
                            " VALUES(?,?,?,?,?,?,'owned','2.0.0',?,?,'reported','reported_failure','failed')",
                            (receipt,*exact,config,"a"*64,config))
                sql.commit()
                snapshot=sql.execute("PRAGMA data_version").fetchone()
                rows=history(root,exact)
                assert len(rows)==i-code+1 and rows[0]["id"]==receipt
                status(rows[0],"ready") if host=="native-theme" else status(rows[0],"host_required",host)
                if i>code:
                    assert rows[1]["id"]==str(code)*32
                    status(rows[1],"unavailable")
                assert snapshot==sql.execute("PRAGMA data_version").fetchone()
    print("PASS 构造回执只读查询，原生就绪、DSH 宿主条件、过期回执及数据库零写入")


if __name__=="__main__":
    os.umask(0o077)
    for f in [Path(p.cli),Path(sys.argv[2])]:
        print("SHA256",p.sha(f.read_bytes()),f)
    with tempfile.TemporaryDirectory(prefix="eligibility-") as name:
        base=Path(name).resolve()
        root=base/"state"
        root.mkdir(mode=0o700)
        for key in ("HOME","CFFIXED_USER_HOME","XDG_DATA_HOME","XDG_CONFIG_HOME","XDG_CACHE_HOME"):
            os.environ[key]=str(base)
        with p.owner(root) as db:
            assert p.sdk.dc_bind_identity(db,b"local")
        verify(root)
        seeded_states(root)
