"""Xcode 随包命令和离屏 Swift 宿主交替访问同一临时身份。"""
from contextlib import contextmanager
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

folder=Path(__file__).resolve().parent
sys.path[:0]=[str(folder.parent),str(folder.parent/"q22-plugins")]
import cli_desktop_plugins as p
import workbench as wb
from desktop_catalog_bundle_fixture import create_archive, encode, sha, signed, signer

exe=folder/".scratch/workbench"
assets=Path(os.environ["DUNLIN_TEST_DSH_ASSETS"])
node=Path(os.environ["DUNLIN_TEST_NODE"]).resolve()
assert sys.platform=="darwin" and Path(p.cli).as_posix().endswith(".app/Contents/MacOS/dunlin")
assert Path(os.environ["TMPDIR"]).resolve()==folder/".scratch/tmp"
assert (assets/"assets.json").is_file()
assert os.environ["https_proxy"].startswith("http://127.0.0.1:")
run,confirm=p.run,p.confirm
serial=0


def step(action, **kwargs):
    return dict(action=action,**kwargs)


@contextmanager
def identity():
    with tempfile.TemporaryDirectory(prefix="private-swift-") as name:
        home=Path(name).resolve()
        root=home/"state"
        root.mkdir(mode=0o700)
        for k in ("HOME","XDG_DATA_HOME","XDG_CONFIG_HOME","XDG_CACHE_HOME","CFFIXED_USER_HOME"):
            os.environ[k]=str(home)
        with p.owner(root) as db:
            assert p.sdk.dc_bind_identity(db,b"local")
        yield root


def gui(root,*steps):
    global serial
    serial+=1
    path=root.parent/("reply-%d.json"%serial)
    payload=encode(steps)
    print("INPUT",serial,sha(payload),[s["action"] for s in steps])
    command=[str(exe),str(root),str(path)]
    status=subprocess.run(command,input=payload,cwd=root.parent,timeout=115)
    assert status.returncode==0,status.returncode
    raw=path.read_bytes()
    print("RESULT",serial,sha(raw),len(raw))
    rows=json.loads(raw)
    assert len(steps)==len(rows)
    for req,row in zip(steps,rows):
        assert req["action"]==row["action"]
    return rows


def smoke(root):
    result,=gui(root,step("list"))
    assert result["count"]==0,result
    print("PASS 离屏 SwiftUI 挂载，真实队列读取空清单")


def one(root,action,**params):
    result,=gui(root,step(action,**params))
    return result


def listed(root):
    return run(root,"plugin-list")["plugins"]


def inventory(root):
    base=root.parent
    first=p.package(base,"owned-q23","python")
    second=base/"other"
    second.mkdir()
    other=p.package(second,first.name,"python")
    _,py,ui=gui(root,step("assets"),step("python",path=str(p.python)),step("import",file=str(first)))
    print("Python status",py["python"],"inventory",ui)
    assert py["python"] and not ui["error"]
    row,=listed(root)
    ref=p.reference(row)
    item,=ui["items"]
    assert item["source"]==ref[0] and not item["enabled"]
    assert "resources.read" in item["capabilities"] and "当前系统用户" in item["notice"]
    details=p.info(run(root,"plugin-permissions",*ref)["plugin"])
    assert details["capabilities"]==["trusted-full-host","resources.read"] and details["otherCapabilities"]==1
    confirm(root,"plugin-import",other,*p.python_host)
    rows=listed(root)
    assert len(rows)==2 and len({row["source"] for row in rows})==2
    assert one(root,"list")["count"]==2
    where=dict(source=ref[0])
    before=run(root,"plugin-config",*ref)["hash"]
    assert before==sha(b"{}")
    value={"tag":"UI-配置"}
    body=encode(value)
    bad,large,ok=gui(root,step("config",text="[]",**where),step("config",text="x"*32769,**where),
                     step("config",text=body.decode(),**where))
    assert bad["error"] and large["error"] and bad["hash"]==large["hash"]==before
    assert all("config.save" not in e for r in [bad,large] for e in r["trace"])
    assert not ok["error"] and json.loads(ok["text"])==value
    after=run(root,"plugin-config",*ref)["hash"]
    assert ok["before"]==before and after==ok["hash"]!=before
    p.save(root,ref,before,b"{}",code=1)
    reverse={"tag":"Command-配置"}
    ok2=p.save(root,ref,after,encode(reverse))
    stale=one(root,"config",text='{"tag":"overwritten"}',stale=after,**where)
    assert stale["error"] and stale["hash"]==ok2["hash"] and json.loads(stale["text"])==reverse,stale
    row2,=[item for item in rows if item["source"]!=ref[0]]
    assert run(root,"plugin-config",*p.reference(row2))["hash"]==before
    p.package(base,first.name,"python","2.0.0")
    confirm(root,"plugin-import",first,*p.python_host)
    assert run(root,"plugin-config",*ref[:2],"2.0.0")["hash"]==before
    absent=one(root,"bind",version="9.9.9",enable=False,**where)
    assert absent["error"]
    assert run(root,"plugin-config",*ref)["hash"]==ok2["hash"]
    print("PASS H01/H02 同名来源和版本隔离，GUI 拒绝非对象和过长配置，两端交替保存、旧摘要拒绝，未更改其他绑定")


def lifecycle(root):
    path=p.package(root.parent,"local-theme")
    first,=run(root,"plugin-import",path)["plugins"]
    p.package(root.parent,path.name,version="2.0.0")
    added=one(root,"import",file=str(path))
    assert not added["error"] and sorted(added["items"][0]["versions"])==["1.0.0","2.0.0"]
    selected=one(root,"bind",version="2.0.0",enable=False)
    assert selected["items"][0]["version"]=="2.0.0" and not selected["items"][0]["enabled"]
    row,=listed(root)
    exact=p.bound(row)
    assert exact[2]=="2.0.0" and confirm(root,"plugin-enable",*exact)["activationVerified"]
    _,state,disabled=gui(root,step("restore"),step("list"),step("bind",enable=False))
    assert state["items"][0]["active"] and not disabled["items"][0]["enabled"],(state,disabled)
    assert not listed(root)[0]["enabled"]
    assert confirm(root,"plugin-select",*p.bound(first))["plugin"]["version"]=="1.0.0"
    enabled=one(root,"bind",enable=True)
    assert enabled["items"][0]["active"] and listed(root)[0]["enabled"]
    confirm(root,"plugin-update",*exact,p.bad_hash,code=1)
    assert listed(root)[0]["version"]=="1.0.0"
    current=confirm(root,"plugin-update",*exact,p.bound(first)[3])
    assert current["plugin"]["version"]=="2.0.0"
    _,current,failed,declined=gui(root,step("restore"),step("list"),
                                  step("bind",version="missing",enable=True),step("remove"))
    assert current["items"][0]["active"] and failed["error"] and declined["count"]==1
    assert listed(root)[0]["version"]=="2.0.0"
    removed=one(root,"remove",confirmFixture=True)
    assert removed["count"]==0 and listed(root)==[] and (path/"dunlin.json").is_file()
    print("PASS H02 双向导入、选择、启停、更新与卸载，错误版本、旧摘要及拒绝保持旧绑定，原包仍在")


def policy(root):
    changed=one(root,"policy",network=True,rate=False)
    assert changed["before"]==1 and changed["revision"]==2 and changed["saved"],changed
    actual=run(root,"plugin-policy")
    assert actual["revision"]==2 and actual["isolateNetworkFailure"] and not actual["isolateRateLimit"]
    confirm(root,"--revision","1","plugin-policy-set","false","false",code=1)
    assert confirm(root,"--revision","2","plugin-policy-set","true","true")["revision"]==3
    stale=one(root,"policy",network=False,rate=True,stale=2)
    assert not stale["saved"] and stale["error"]=="extension_fault_policy_changed",stale
    assert stale["revision"]==3 and stale["network"] and stale["rate"]
    print("PASS H03 策略 1→2→3，GUI 与 CLI 均拒绝旧修订，重开核对保持 3 与双选")


def faults(root):
    path=p.package(root.parent,"owned-worker","python")
    confirm(root,"plugin-python-enable",assets,p.python)
    first,=confirm(root,"plugin-import",path,*p.python_host)["plugins"]
    old=p.bound(first)
    _,py,review,live,stopped=gui(root,step("assets"),step("python",path=str(p.python)),
                                 step("bind",enable=True),step("bind",enable=True,trusted=True),step("quiesce"))
    assert review["requested"] and not review["items"][0]["enabled"]
    assert live["items"][0]["active"] and py["python"] and stopped["ok"]
    assert listed(root)[0]["enabled"]
    assert not confirm(root,"plugin-disable",*old[:3])["plugin"]["enabled"]
    p.package(root.parent,path.name,"python","2.0.0",bad=True)
    newer,=confirm(root,"plugin-import",path,*p.python_host)["plugins"]
    failed=p.bound(newer,"2.0.0")
    _,_,active,err,seen=gui(root,step("assets"),step("python",path=str(p.python)),
                            step("bind",enable=True,trusted=True),
                            step("bind",enable=True,trusted=True,version="2.0.0"),step("switches"))
    print("FAILURE CASE",err["error"],seen["records"])
    assert active["items"][0]["active"] and err["error"]
    switch,=run(root,"plugin-switches",*old[:2])["switches"]
    ident=switch["id"]
    assert switch["outcome"]=="failed" and switch["targetDigest"]==failed[3]
    assert seen["records"][0]["id"]==ident and seen["records"][0]["available"]
    log=run(root,"plugin-faults")["faults"]
    assert log[0]["isolationResult"]=="quarantined"
    current=listed(root)[0]
    print("binding",current["version"],current["enabled"],"quarantined",p.info(current,"2.0.0")["quarantined"])
    assert current["version"]==old[2] and not current["enabled"]
    assert p.info(current,"2.0.0")["quarantined"]
    confirm(root,"plugin-recover",*failed,*p.python_host,code=1)
    run(root,"plugin-rollback",*old,ident,*p.python_host,answers=["no"],code=1)
    post=run(root,"plugin-switches",*old[:2])["switches"][0]
    print("Command switch fields",sorted(post))
    assert post==switch and post["rollback"]=="none"
    assert not one(root,"switches")["records"][0]["available"]
    _,_,checked=gui(root,step("assets"),step("python",path=str(p.python)),step("switches"))
    assert checked["records"][0]["available"] and checked["records"][0]["id"]==ident
    _,_,rolled,again,live,closed=gui(root,step("assets"),step("python",path=str(p.python)),
                                    step("switches",rollback=ident),step("switches",rollback=ident),
                                    step("list"),step("quiesce"))
    print("rollback",rolled,again)
    assert not rolled["error"] and rolled["records"][0]["rollback"]=="reported"
    assert again["error"] and live["items"][0]["active"] and closed["ok"]
    assert listed(root)[0]["version"]==old[2]
    confirm(root,"plugin-rollback",*old,ident,*p.python_host,code=1)
    _,_,restored,current,quiesced=gui(root,step("assets"),step("python",path=str(p.python)),step("restore"),step("list"),step("quiesce"))
    assert restored["ok"] and current["items"][0]["active"] and quiesced["ok"]
    assert not confirm(root,"plugin-disable",*old[:3])["plugin"]["enabled"]
    assert not confirm(root,"plugin-python-disable")["configured"]
    assert not one(root,"list")["python"]
    print("PASS H02/H03/H06 Python 信任提示、真实激活、故障隔离、取消、仅一次回滚、重开恢复与停用")


def recover(root):
    path=p.package(root.parent,"owned-broken","python",bad=True)
    row,=confirm(root,"plugin-import",path,*p.python_host)["plugins"]
    current=p.bound(row)
    _,_,failed,detail=gui(root,step("assets"),step("python",path=str(p.python)),
                          step("bind",enable=True,trusted=True),step("fault"))
    logs=run(root,"plugin-faults")["faults"]
    assert failed["error"] and detail["fault"]==logs[0]["id"]
    _,_,retry=gui(root,step("assets"),step("python",path=str(p.python)),step("fault",operation="recover"))
    print("failed recovery",retry)
    assert not retry["active"] and not retry["checked"] and retry["error"]
    confirm(root,"plugin-recover",*current,*p.python_host,code=1)
    assert p.info(listed(root)[0])["quarantined"]
    assert confirm(root,"plugin-remove",*current[:2])["removed"]
    assert logs[0]["id"] in {item["id"] for item in run(root,"plugin-faults")["faults"]}
    print("PASS H03 Swift 故障详情与 CLI 同 ID，双方试恢复失败仍隔离，移除后历史仍在")


def engine(root):
    from desktop_compatibility_engine import engine_copy
    original=engine_copy(node,root.parent/"original")
    candidate=engine_copy(node,root.parent/"target")
    empty=root.parent/"empty"
    empty.mkdir()
    passthrough=lambda method,**kw:step("engine",method=method,**kw)
    missing,probed=gui(root,step("assets",path=str(empty)),passthrough("detect",path=str(original)))
    assert not json.loads(missing["value"])["healthy"] and not probed["healthy"] and probed["error"],probed
    assert not run(root,"plugin-compat-status")["enabled"]
    _,detect,enabled=gui(root,step("assets"),passthrough("detect",path=str(original)),
                         passthrough("enable",path=str(original)))
    print("engine enabled",enabled)
    assert detect["detected"]=="reuse" and enabled["healthy"] and enabled["node"]==str(original)
    saved=run(root,"plugin-compat-status")
    assert saved["enabled"] and saved["generation"]==enabled["generation"]
    confirm(root,"plugin-compat-enable",assets,candidate,code=1)
    _,_,plan,moved=gui(root,step("assets"),passthrough("enable",path=str(original)),
                       passthrough("plan",path=str(candidate)),passthrough("switch",path=str(candidate)))
    print("engine moved",moved)
    assert plan["review"] and not plan["history"] and moved["healthy"] and moved["node"]==str(candidate)
    assert plan["generation"]==saved["generation"]+1 and moved["generation"]==plan["generation"]+1
    assert run(root,"plugin-compat-status")["generation"]==moved["generation"]
    recorded,=run(root,"plugin-compat-history")["transitions"]
    assert recorded["state"]=="published" and recorded["id"]==moved["history"][0]["id"]
    _,reopened=gui(root,step("assets"),passthrough("enable",path=str(candidate)))
    assert reopened["healthy"] and reopened["node"]==str(candidate)
    undo=("plugin-compat-switch",assets,candidate,"rollback",recorded["id"])
    run(root,*undo,code=1,answers=["yes","no"])
    assert len(run(root,"plugin-compat-history")["transitions"])==1
    rolled=run(root,*undo,answers=["yes","yes"])
    _,back,disabled=gui(root,step("assets"),passthrough("enable",path=str(original)),passthrough("disable"))
    print("engine re-opened after CLI rollback",back)
    assert back["healthy"] and back["node"]==str(original) and len(back["history"])==2
    assert rolled["id"]==back["history"][0]["id"] and not disabled["enabled"]
    assert not run(root,"plugin-compat-status")["enabled"]
    print("PASS H06 GUI 切换 Node，Command 确认取消后回滚，重开验证真实运行版本、代次与历史")


def grants(root):
    p.grants(root)
    former=run(root,"plugin-grants","a","owned","history")["grants"]
    current=run(root,"plugin-grants","a","owned","active")["grants"]
    old,new=gui(root,*[step("grants",source=" a ",package="owned ",history=h) for h in (True,False)])
    print("Swift grants",old,new)
    for command,screen in ((former,old),(current,new)):
        assert len(command)==len(screen["records"])==1 and not screen["error"]
        entry=screen["records"][0]
        assert entry["kind"]=="extension" and not entry["allowed"]
        assert all(entry[k]==command[0][k] for k in ("id","status","allowed","version"))
    assert old["records"][0]["execution"]=="denied"
    assert run(root,"plugin-grants","a","owned","active")["grants"]==current
    print("PASS H01 Swift 授权设置与 CLI 按来源和包过滤一致，排除 MCP 和同名来源，待决定记录未批准")


def dsh(root,*steps):
    start=[step("assets"),step("engine",method="enable",path=str(node)),step("bind",enable=True,trusted=True)]
    assets_result,engine_result,live,*result,closed=gui(root,*start,*steps,step("quiesce"))
    assert assets_result["ok"] and engine_result["healthy"] and live["items"][0]["active"],(engine_result,live)
    assert closed["ok"] and json.loads(closed["value"])["closed"]==1
    return result


def commands(root):
    ref=wb.fixture(root)
    expected,_=wb.terminal(root,("plugin-commands",*ref,*wb.host),["load"])
    send=lambda name,**args:step("run",name=name,**args)
    menu,missing,bad,invalid,stale,first,more,tool,slash,refused=dsh(root,step("menu"),
        send("private"),send("hello",json="[]"),send("tool:note",json='{"text":1}'),
        send("hello",stale=True),send("hello"),send("more"),send("tool:note",json='{"text":"ok"}',chat=True),
        send("slash:owned",line="/owned ok"),send("slash:refuse"))
    print("MENU",menu,"Command names",[i["command"] for i in expected["commands"]])
    assert menu["commands"]==[r["command"] for r in expected["commands"]]
    assert missing["unlisted"] and bad["error"] and invalid["error"] and stale["error"]
    assert not any("workbenchCommand=" in t for row in [missing,bad,stale] for t in row["trace"])
    assert "extensions.workbenchCommand=invalid_workbench_arguments" in invalid["trace"]
    assert all(not item["error"] and not item["busy"] for item in (first,more,tool,slash))
    assert "隐藏" in more["result"] and slash["result"]=="ok" and refused["error"]
    assert b"PRIVATE_" not in encode([first,more,tool,slash,refused])
    marker=root.parent/"effects"
    print("GUI actions",marker.read_text().splitlines(),"pressed",sum(r["pressed"] for r in (first,more,tool,slash,refused)))
    assert marker.read_text().splitlines()==["hello","more","tool","slash","refuse"]
    wb.terminal(root,("plugin-run",*ref,"hello",*wb.host),["load","no"],code=1)
    assert len(marker.read_text().splitlines())==5
    wb.terminal(root,("plugin-run",*ref,"hello",*wb.host),["load","run"])
    assert marker.read_text().splitlines()==["hello","more","tool","slash","refuse","hello"]
    assert not confirm(root,"plugin-disable",*ref[:3])["plugin"]["enabled"]
    assert one(root,"menu")["unavailable"]
    print("PASS H04 双端公开声明一致，GUI 拒绝过期、未声明和错参。动作结果脱敏、业务拒绝、取消和真实副作用均已核对")


def client(command,**arguments):
    return step("client",command=command,arguments=arguments)


def page(root):
    ref=wb.fixture(root,wb.mixed)
    path=root.parent/"private-project"
    path.mkdir()
    make=client("native.workspace.create",name="new project",cwd="/must-not-be-used")
    snap,missing,denied,new,rename,draft,opened,unknown,remote,plugin=dsh(root,
        client("native.snapshot"),client("native.session.create",workspaceId="missing"),
        make,dict(make,file=str(path)),client("native.session.rename",id="first",title="工作台标题"),
        client("native.draft.set",id="first",text="工作台草稿"),
        client("native.session.open",id="first"),client("native.session.open",id="missing"),
        client("native.remoteSession",method="list"),client("native.plugin.open",name=ref[1]))
    print("页面错误与项目结果",[r["error"] for r in (snap,missing,denied,new,rename,draft,opened,unknown,remote,plugin)],
          new["data"]["value"] if new["data"] else None)
    assert snap["data"]["sessions"]["ids"]==["first"] and missing["error"] and denied["error"]
    assert new["data"]["value"]["path"]==str(path) and new["data"]["value"]["revision"]==1
    assert opened["route"]=="chat" and unknown["error"] and remote["data"]["value"]["ids"]==["first"]
    assert plugin["route"]=="plugin" and not rename["error"] and not draft["error"]
    pid=new["data"]["value"]["workspaceId"]
    native=run(root,"plugin-workbench",*ref,"first")
    assert len(native["sessions"])==1 and any(r["workspaceId"]==pid for r in native["workspaces"])
    assert run(root,"plugin-session",*ref,"read","first")["messages"]==0
    wb.invoke(root,ref,"plugin-project","rename",pid,"1",body={"name":"Command project"})
    wb.invoke(root,ref,"plugin-session","rename","first",body={"title":"Command 标题"})
    wb.invoke(root,ref,"plugin-session","draft","first",body={"text":"Command 草稿"})
    snapshot,stale,fresh,created,fork,seen=dsh(root,
        client("native.snapshot"),client("native.workspace.update",workspaceId=pid,name="old",revision=1),
        client("native.workspace.update",workspaceId=pid,name="current",revision=2),
        client("native.session.create",workspaceId=pid),client("native.session.fork",id="first"),
        client("native.session.read",id="first"))
    assert snapshot["data"]["sessions"]["byId"]["first"]["title"]=="Command 标题"
    assert stale["error"] and fresh["data"]["value"]["revision"]==3
    assert not seen["error"] and seen["data"]["value"]==[]
    child=created["data"]["value"]["id"]
    assert fork["data"]["value"]["id"]!=child
    archive,=dsh(root,client("native.session.archive",id=child))
    assert not archive["error"]
    assert any(row["id"]==child and row["archived"] for row in run(root,"plugin-workbench",*ref)["sessions"])
    wb.invoke(root,ref,"plugin-session","unarchive",child)
    refresh,=dsh(root,client("native.snapshot"))
    assert not refresh["data"]["sessions"]["byId"][child]["archived"]
    with p.owner(root) as db:
        assert wb.workspace(db,"chats.metadata",id="first")["draft"]=="Command 草稿"
        assert next(r for r in wb.workspace(db,"projects.list") if r["id"]==pid)["name"]=="current"
    print("PASS H05 Swift 页面校验归属、文件选择取消与覆盖、会话/草稿/项目/分支/归档跨端重开，未发送消息")


def storage(root):
    ref=wb.fixture(root,wb.mixed)
    first={"color":"blue","spacing":"small"}
    before,write,read,denied,invalid,setting=dsh(root,step("menu"),client("storage.write",value=first),
          client("storage.read"),client("theme.presentation",value={"glow":True}),
          client("config.set",field="__proto__",value="denied"),client("config.set",field="spacing",value=10))
    print("托管读写与展示",[r["error"] for r in (write,read,denied,invalid,setting)])
    assert before["storage"]==sha(b"{}") and not before["published"] and read["data"]==first
    assert denied["error"] and invalid["error"] and not setting["error"]
    current=run(root,"plugin-storage",*ref)["storage"]
    assert current["managedStorage"] and current["browserStorage"] and current["items"]==2
    value,tty=wb.invoke(root,ref,"plugin-storage-get","color")
    assert value["shown"] and b"blue" in tty
    wb.invoke(root,ref,"plugin-storage-set",current["hash"],body={"spacing":None,"color":"green"})
    h=run(root,"plugin-config",*ref[:3])["hash"]
    wb.invoke(root,ref,"plugin-settings-set",h,body={"accent":"blue"})
    menu,shown,updated=dsh(root,step("menu"),client("storage.read"),client("config.set",field="padding",value=12))
    assert menu["storage"]==run(root,"plugin-storage",*ref)["storage"]["hash"]
    assert shown["data"]=={"color":"green"} and updated["data"]=={"accent":"blue","spacing":10,"padding":12}
    assert run(root,"plugin-presentation",*ref)["presentation"]=={"published":False}
    print("PASS H05 双向托管键值、删除、设置合并、原型字段拒绝，未受信主题写入无展示记录")


def jobs(root):
    from contextlib import closing
    ref=wb.fixture(root)
    with p.owner(root) as db,closing(p.isolated_sqlite.connect(root/"conversations.sqlite")) as con:
        assert p.sdk.dc_add_chat(db,b"second",b"OTHER",os.fsencode(root.parent/"work"))
        for ident,chat in (("mine","first"),("other","second")):
            con.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state) "
                        "VALUES(?,'local',?,'','local','owned',0,0,'PRIVATE_TASK','queued')",(ident,chat))
            assert con.execute("UPDATE agent_job_views SET registered=42,output='PRIVATE_OUTPUT',gap=1 WHERE job=?",(ident,)).rowcount==1
        con.commit()
    assert run(root,"plugin-job",*ref,"first","mine")["streaming"]
    def job(method,**kw):
        return client("native.jobs."+method,sessionId="first",**kw)
    listing,detail,foreign,stopped,duplicate=dsh(root,job("list"),job("observe",id="mine"),
                    job("kill",id="other"),job("kill",id="mine"),job("kill",id="mine"))
    print("任务拒绝和回执",[r["error"] for r in (listing,detail,foreign,stopped,duplicate)])
    assert [row["id"] for row in listing["data"]["value"]["rows"]]==["mine"]
    assert detail["data"]["value"]["text"]=="PRIVATE_OUTPUT"
    assert foreign["error"]=="job_scope_invalid" and stopped["data"]["value"] is True and duplicate["error"]
    assert not run(root,"plugin-job",*ref,"first","mine")["streaming"]
    assert run(root,"plugin-job",*ref,"second","other")["streaming"]
    with p.owner(root),closing(p.isolated_sqlite.connect(root/"conversations.sqlite")) as con:
        assert con.execute("SELECT status FROM extension_calls WHERE method='jobs.kill'").fetchall()==[("reported",)]
    print("PASS H05 Swift 页面任务列表、非消费观察、跨聊天拒绝、实际取消和重复拒绝，CLI 重开确认仅一条回执")


def local_file(root,name,body):
    path=root.parent/name
    path.write_bytes(body)
    print("FILE",name,len(body),sha(body))
    return str(path)


def catalog(root):
    with p.private_catalog(root) as (url,served,paths):
        kind=lambda method,**kwargs:step("catalog",method=method,**kwargs)
        theme=p.manifest("local-bundle")
        entry,blob=create_archive(url,theme,{"dunlin.json":encode(theme)})
        envelope=signed(1,[entry]).encode().ljust(4*1024*1024)
        added,=gui(root,kind("add",url=url+"/source",title="owned",key=signer.public))
        assert not added["error"] and len(added["items"])==1,added
        source=added["items"][0]["id"]
        package=dict(package=theme["packageId"],version=theme["version"])
        ref=(source,*package.values())
        confirm(root,"plugin-source-rename",source,"Command")
        broken=local_file(root,"wrong.json",encode(dict(json.loads(envelope),signature="00"*64)))
        large=local_file(root,"overflow.json",envelope+b" ")
        path=local_file(root,"signed.json",envelope)
        seen,err,too_big,verified,planned=gui(root,kind("list"),kind("verify",file=broken),
           kind("verify",file=large),kind("verify",file=path),kind("plan",**package))
        assert seen["items"][0]["title"]=="Command"
        assert err["error"] and too_big["error"] and "catalog.verify=ok" not in too_big["trace"]
        assert not verified["error"] and verified["items"][0]["revision"]==1 and not paths,(verified,paths)
        plan=run(root,"plugin-plan",*ref)
        assert plan["planDigest"]==planned["digest"] and planned["items"]==[theme["packageId"]],planned
        first=one(root,"catalog",method="rename",title="Swift")
        assert first["items"][0]["title"]=="Swift"
        served["/source"]=signed(2,[entry]).encode()
        confirm(root,"plugin-source-refresh",source)
        assert paths==["/source"]
        confirm(root,"plugin-install",*ref,plan["planDigest"],code=1)
        served["/source"]=signed(3,[entry]).encode()
        obsolete,fresh,rejected=gui(root,kind("plan",**package),kind("refresh"),kind("accept"))
        assert fresh["items"][0]["revision"]==3 and not rejected["installed"],(fresh,rejected)
        assert paths==["/source"]*2 and not listed(root)
        served["/source"]=b"malformed"
        bad,read=gui(root,kind("refresh"),kind("list"))
        assert bad["error"] and read["items"][0]["revision"]==3 and paths==["/source"]*3
        confirm(root,"plugin-source-remove",source)
        run(root,"plugin-plan",*ref,code=1)
        restored,=gui(root,kind("restore"))
        assert restored["items"][0]["enabled"] and run(root,"plugin-catalog")["sources"][0]["enabled"]
        wrong=local_file(root,"bad-package.json",b"{}")
        good=local_file(root,"package.json",blob)
        failed,=gui(root,kind("offline",file=wrong,**package))
        assert failed["error"] and not listed(root)
        installed,=gui(root,kind("offline",file=good,**package))
        row,=listed(root)
        assert not installed["error"] and not row["enabled"] and row["source"]=="catalog:"+source
        reuse=run(root,"plugin-plan",*ref)
        assert confirm(root,"plugin-install",*ref,reuse["planDigest"])["items"][0]["reused"]
        removed,=gui(root,kind("remove"))
        assert not removed["items"][0]["enabled"]
        confirm(root,"plugin-source-restore",source)
        print("PASS H07 双向增改、4 MiB 目录、坏签名和上限、缓存保留、换修订拒绝、计划、离线坏包/好包与复用、撤销恢复",paths)


def downloads(root):
    with p.private_catalog(root) as (url,served,paths):
        p.signed_source(root,"owned",url+"/source")
        dep=p.manifest("ui-base")
        plugin=p.manifest("ui-main","python")
        plugin["dependencies"]=[dict(packageId=dep["packageId"],version=dep["version"])]
        item,served["/ui-base"]=create_archive(url,dep,{"dunlin.json":encode(dep)})
        target,archive=create_archive(url,plugin,{"dunlin.json":encode(plugin),"main.py":b"def activate(api,config):\n    pass\n"})
        served["/source"]=signed(1,[item,target]).encode()
        confirm(root,"plugin-source-refresh","owned")
        cli_plan=confirm(root,"plugin-plan","owned","ui-main","1.0.0",*p.python_host)
        inputs=[step("assets"),step("python",path=str(p.python)),step("catalog",method="plan",package="ui-main",version="1.0.0"),
                step("catalog",method="accept")]
        served["/ui-main"]=archive+b"!"
        _,_,plan,failed=gui(root,*inputs)
        assert plan["digest"]==cli_plan["planDigest"] and plan["items"]==["ui-base","ui-main"],plan
        assert not failed["installed"] and not listed(root)
        served["/ui-main"]=archive
        _,_,plan,done=gui(root,*inputs)
        assert done["installed"] and len(listed(root))==2 and not any(item["enabled"] for item in listed(root)),done
        print("PASS H07 Swift 依赖计划与 CLI 摘要一致，摘要错误零部分安装，成功后两包均停用",paths)


def community(root):
    ident=""
    req=lambda method,**kw:step("community",method=method,source=ident,**kw)
    with p.private_catalog(root) as (url,served,paths):
        add,=gui(root,req("add",title="自有索引",url=url+"/index"))
        assert not add["message"],add
        ident,=[row["id"] for row in add["sources"] if row["title"]=="自有索引"]
        own=lambda batch:next(row for row in batch["sources"] if row["id"]==ident)
        cli=run(root,"plugin-community-list")
        assert own(cli)["id"]==ident and not paths
        def index(name):
            return encode(dict(format=1,plugins=[dict(name=name,repository=dict(url=url+"/repo"),
                          description="owned",install="PRIVATE_NOT_AN_ACTION")]))
        local=local_file(root,"index.json",index("owned-local").ljust(1<<20))
        too_big=local_file(root,"big.json",index("too-big").ljust((1<<20)+1))
        wrong=local_file(root,"bad.json",b'{"format":1,"plugins":[{}]}')
        cancelled,oversized,accepted,failed=gui(root,req("import",file=local),req("import",file=too_big,confirmFixture=True),
                      req("import",file=local,confirmFixture=True),req("import",file=wrong,confirmFixture=True))
        assert not own(cancelled)["entries"] and oversized["message"]
        assert own(accepted)["entries"]==["owned-local"] and not accepted["message"],accepted
        assert failed["message"] and not paths and not listed(root),failed
        assert own(run(root,"plugin-community-list"))["entries"]==["owned-local"]
        body=index("owned-command")
        run(root,"--stdin","plugin-community-import",ident,sha(body),"confirm-index",body=body)
        served["/index"]=b"not an index"
        bad,retained=gui(root,req("sync"),req("list"))
        assert bad["message"] and own(retained)["entries"]==["owned-command"]
        confirm(root,"plugin-community-sync",ident,code=1)
        served["/index"]=index("owned-sync")
        live,=gui(root,req("sync"))
        print("SYNC",paths,live,"owned endpoint",url)
        assert own(live)["urls"]==[url+"/repo"] and paths==["/index"]*3
        assert own(run(root,"plugin-community-list"))["entries"]==["owned-sync"]
        assert not listed(root)
        removed,=gui(root,req("remove"))
        assert all(r["id"]!=ident for r in removed["sources"]+run(root,"plugin-community-list")["sources"])
        print("PASS H08 1 MiB 离线索引、超限、取消、双端同步失败保留上次缓存、恢复同步和移除，索引未执行安装",paths)


def versions(root):
    import base64, hashlib, io, tarfile
    from contextlib import closing
    name="dunlin-q23-owned"
    repo="https://example.invalid/owned"
    tag="1.0.2"
    body=encode(dict(format=1,plugins=[dict(name=name,repository=dict(url=repo))]))
    confirm(root,"plugin-community-add","owned","Fixture",repo+"/index")
    run(root,"--stdin","plugin-community-import","owned",sha(body),"confirm-index",body=body)
    files={"package.json":encode(dict(name=name,version=tag,main="index.js")),
           "index.js":b"exports.apply = function () {};\n"}
    content=io.BytesIO()
    with tarfile.open(fileobj=content,mode="w:gz",format=tarfile.USTAR_FORMAT) as archive:
        for leaf,data in files.items():
            f=tarfile.TarInfo("package/"+leaf)
            f.size=len(data)
            archive.addfile(f,io.BytesIO(data))
    blob=content.getvalue()
    integrity="sha512-"+base64.b64encode(hashlib.sha512(blob).digest()).decode()
    url="/"+name
    version=url+"/"+tag
    binary=url+"/-/bundle.tgz"
    controls=[step("assets"),step("engine",method="enable",path=str(node))]
    request=lambda method:step("community",method=method,source="owned",package=name,version=tag)
    # 生产代码的固定仓库地址仅在本进程的静态回环夹具内匹配，绝不转发请求。
    with p.private_catalog(root,registry=True) as (_,served,paths):
        assert os.environ["https_proxy"].startswith("http://127.0.0.1:")
        meta={"name":name,"repository":repo+"-wrong","dist-tags":{"latest":tag},"versions":{tag:{},"1.0.0":{}}}
        served[url]=encode(meta)
        bad,=gui(root,request("versions"))
        assert bad["versionError"] and not bad["versions"] and paths==[url],bad
        meta["repository"]={"url":"git+"+repo+".git"}
        served[url]=encode(meta)
        choices=confirm(root,"plugin-community-versions","owned",name)["versions"]
        cancelled,=gui(root,request("cancel"))
        assert cancelled["versions"]==choices==[tag,"1.0.0"] and paths==[url]*3
        assert not listed(root)
        item=dict(name=name,version="9.8.7",repository=repo,
                  dist=dict(integrity=integrity,tarball="https://registry.npmjs.org"+binary))
        served[version]=encode(item)
        _,_,mismatch=gui(root,*controls,request("install"))
        assert "未完成" in mismatch["message"] and not listed(root) and binary not in paths,mismatch
        item["version"]=tag
        served[version]=encode(item)
        served[binary]=blob+b"!"
        _,_,bad=gui(root,*controls,request("install"))
        assert "未完成" in bad["message"] and not listed(root) and paths[-1]==binary,bad
        served[binary]=blob
        _,_,installed=gui(root,*controls,request("install"))
        row,=listed(root)
        assert "默认停用" in installed["message"] and not row["enabled"]
        assert p.reference(row)==("npm:"+name,name,tag+"+dunlin.3")
        with p.owner(root),closing(p.isolated_sqlite.connect(root/"conversations.sqlite")) as db:
            assert db.execute("SELECT count(*) FROM extension_calls").fetchone()==(0,)
        print("PASS H08 Swift 与 Command 的版本列表一致，取消、错仓库、错版本和坏摘要均无绑定，自有回环静态包导入后默认停用",paths)


def hostcontrols(root):
    bad=root.parent/"absent-runtime"
    _,missing=gui(root,step("assets"),step("python",path=str(bad)))
    assert missing["error"] and not missing["python"],missing
    assert confirm(root,"plugin-python-enable",assets,p.python)["configured"]
    prior,configured,disabled=gui(root,step("assets"),step("python",path=str(p.python)),step("python-disable"))
    assert prior["ok"] and configured["python"] and not disabled["python"] and not disabled["error"],disabled
    assert not one(root,"list")["python"]
    print("PASS H06 解释器不存在时拒绝，Command 配置，Swift 启动和停用后重开仍关闭")


def asset_bundle(root):
    archive=root.parent/"existing-assets.bin"
    packer=folder.parents[1]/"scripts/package-dsh-engine-assets.sh"
    packed=json.loads(subprocess.check_output(["sh",str(packer),str(assets),str(archive)]))
    assert archive.stat().st_size>12*1024*1024
    print("Bundled DSH",packed)
    with p.private_catalog(root) as (url,served,paths):
        p.signed_source(root,"engine",url+"/manifest")
        version=dict(version="1.0.0",digest=packed["digest"],manifestDigest=packed["manifestDigest"],
                     artifactSource=dict(type="https_immutable_archive",format=packed["format"],url=url+"/owned"),
                     platforms=["macos"],architectures=["arm64"],dependencies=[],capabilities=[],
                     engines=dict(dunlin="desktop@1",host="node-dsh",dsh="0.2.1-rc.3"))
        entry=dict(packageId="q23-engine",kind="engine-assets",displayName="Owned",publisher="Fixture",
                   license="MIT",versions=[version])
        served["/manifest"]=signed(1,[entry]).encode()
        served["/owned"]=archive
        ref=("engine","q23-engine","1.0.0")
        command=("plugin-assets-install",*ref,packed["digest"])
        confirm(root,"plugin-source-refresh","engine")
        run(root,*command,answers=["no"],code=1)
        assert paths==["/manifest"]
        download=step("catalog",method="download",package=entry["packageId"],version="1.0.0")
        _,downloaded,read=gui(root,step("assets"),download,step("catalog",method="list"))
        print("ASSET RECORD",downloaded,read,paths)
        assert paths==["/manifest","/owned"] and not downloaded["error"]
        assert packed["manifestDigest"] in read["items"][0]["assets"]
        assert not run(root,"plugin-compat-status")["enabled"]
        _,before,review,changed=gui(root,step("assets"),step("engine",method="enable",path=str(node)),
                         step("engine",method="plan",asset=packed["manifestDigest"]),
                         step("engine",method="switch",asset=packed["manifestDigest"]))
        print("GUI engine asset switch",review,changed)
        assert review["review"] and changed["healthy"] and changed["generation"]==before["generation"]+1
        item,=run(root,"plugin-compat-history")["transitions"]
        assert item["id"]==changed["history"][0]["id"] and item["state"]=="published"
        assert not confirm(root,"plugin-compat-disable")["enabled"]
        withdraw=dict(packageId=entry["packageId"],version="1.0.0",reason="owned")
        p.verify(root,"engine",signed(2,[entry],[withdraw]))
        confirm(root,*command,code=1)
        assert paths==["/manifest","/owned"]
        print("PASS H06/H07 同包本地 DSH 资产、离线封装、私有 HTTPS 签名来源，获取不启用，另审后切换及撤回拒绝")


def button(root):
    path=p.package(root.parent,"q23-button")
    row,=run(root,"plugin-import",path)["plugins"]
    saved=one(root,"config",text='{"tag":"from-form"}')
    assert not saved["error"] and json.loads(saved["text"])=={"tag":"from-form"}
    assert run(root,"plugin-config",*p.reference(row))["hash"]==saved["hash"]
    print("PASS 配置表单经 SwiftUI 生产操作保存，实际按压方式见 FORM 行")


def web(root):
    name="q23-owned-web"
    path=p.package(root.parent,name,"node-dsh")
    desc=json.loads((path/"dunlin.json").read_bytes())
    desc["client"]=dict(format="dsh-lazy-cjs@1",entry="client.js",slots=list(wb.mixed))
    desc["clientDataSchema"]="q23.storage"
    (path/"dunlin.json").write_bytes(encode(desc))
    (path/"client.js").write_text("""
globalThis.__ModuleLoader__.load({id:'q23-owned-web',factory(require){
  const React=require('react');
  return {inject:['slots'],apply(ctx){
    function Control(){
      const [text,setText]=React.useState(localStorage.getItem('q23')||'empty');
      return React.createElement('button',{id:'test-owned',onClick:()=>{
        localStorage.setItem('q23','pressed-on-page'); setText('pressed-on-page')
      }},text)
    }
    ctx.slots.register({name:'settings.general.item',id:'q23'},Control)
  }}
}})
""")
    with p.owner(root) as db:
        assert p.sdk.dc_add_chat(db,b"first",b"owned",os.fsencode(root.parent))
    row,=confirm(root,"plugin-import",path,*wb.host)["plugins"]
    ref=p.bound(row)
    assert confirm(root,"plugin-enable",*ref,*wb.host)["activationVerified"]
    runtime=sha((assets/"web/runtime.js").read_bytes())
    pin=json.loads((assets/"assets.json").read_bytes())
    assert any(item["path"]=="web/runtime.js" and item["sha256"]==runtime for item in pin["files"])
    print("WebKit assets",runtime,"self-owned JS",sha((path/"client.js").read_bytes()))
    mount=lambda expected,click=False:step("web",digest=runtime,expected=expected,click=click)
    first,=dsh(root,mount("pressed-on-page",True))
    assert first["clicked"] and first["button"]=="pressed-on-page" and not first["error"],first
    assert first["calls"]==["storage.read","storage.write"]
    record=run(root,"plugin-storage",*ref)["storage"]
    assert record["hash"]==sha(encode({"q23":"pressed-on-page"})) and record["items"]==1
    wb.invoke(root,ref,"plugin-storage-set",record["hash"],body={"q23":"saved-in-command"})
    reopened,=dsh(root,mount("saved-in-command"))
    assert reopened["button"]=="saved-in-command" and not reopened["clicked"] and not reopened["error"],reopened
    assert reopened["calls"]==["storage.read"]
    print("PASS H05 生产 WKWebView 协调器和应用包内真实 DSH React，离屏 DOM 按钮点击→正式 C 托管存储→Command 读回，反向修改后全新页面读取")


def main():
    os.umask(0o077)
    for f in (Path(p.cli),Path(sys.argv[2]),exe,assets/"assets.json"):
        print("SHA256",sha256(f.read_bytes()).hexdigest(),f.name)
    selected=sys.argv[3:] or ["smoke"]
    for name in selected:
        print("START",name)
        with identity() as root:
            globals()[name](root)
        print("DONE",name)
    print("PASS groups",len(selected))


if __name__=="__main__":
    main()
