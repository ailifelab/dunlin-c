"""macOS 工作台自有包联调。参数为 CLI、SDK 和可选的测试组名。"""
from contextlib import closing, contextmanager
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_desktop_plugins import (bound, call, cli, confirm, data, encode, extension, isolated_sqlite,
                                 owner, package, run, sdk, sha)
from cli_desktop_plugin_actions import terminal

host = ("node-dsh", str(Path(os.environ["DUNLIN_TEST_DSH_ASSETS"]).resolve(strict=True)),
        str(Path(os.environ["DUNLIN_TEST_NODE"]).resolve(strict=True)))
sdk.dc_bind_identity.argtypes, sdk.dc_bind_identity.restype = [C.c_void_p,C.c_char_p],C.c_int


def workspace(db, op, **fields):
    return data(sdk.dc_workspace_request(db, encode(dict(op=op, **fields))))


def install(root, name="owned-board", slots=("dunlin.workbench",), schema="owned.v1"):
    folder = package(root.parent, name, "node-dsh")
    manifest = json.loads((folder / "dunlin.json").read_bytes())
    if slots:
        manifest["client"] = dict(format="dsh-lazy-cjs@1", entry="client.js", slots=list(slots))
        if schema:
            manifest["clientDataSchema"] = schema
        (folder / "client.js").write_text(
            "globalThis.__ModuleLoader__.load({id:'PRIVATE_CODE',factory:()=>({apply(){}})})")
    (folder / "dunlin.json").write_bytes(encode(manifest))
    (folder / "index.ts").write_text('''
import {appendFileSync} from "node:fs"
import {defineTool} from "@deepseek-ai/dsh-tools"
export const name="owned"
export const inject=["dunlin","commands","tools"]
export function apply(ctx){
    appendFileSync(MARKER,"activated\\n")
    const record=name=>appendFileSync(EFFECT,name+"\\n")
    ctx.dunlin.registerCommand(ctx,"hello",()=>{record("hello");return {text:"owned"}})
    ctx.dunlin.contribute(ctx,"hello",{kind:"command",command:"hello"})
    ctx.dunlin.registerCommand(ctx,"unlisted",()=>{record("unlisted");return {}})
    ctx.dunlin.registerCommand(ctx,"more",()=>{record("more");return {apiKey:"PRIVATE_KEY"}})
    ctx.dunlin.contribute(ctx,"board",{kind:"sidebar",title:"Board",
        actions:[{id:"more",title:"More",command:"more"}]})
    ctx.commands.register({name:"owned",description:"PRIVATE_DESC",handler:()=>{
        record("slash");return {kind:"success",text:"ok"}}})
    ctx.commands.register({name:"refuse",description:"PRIVATE_DESC",handler:()=>{
        record("refuse");return {kind:"error",text:"PRIVATE_ERROR"}}})
    ctx.tools.register(defineTool({name:"note",description:"PRIVATE_DESC",
        parameters:{text:{type:"string",required:true}},
        output:{schema:{type:"string"},render:(_args,value)=>[{type:"text",text:value}]},
        async execute(args){record("tool");return "ok"}}))
}'''.replace("MARKER", json.dumps(str(root.parent / "starts")))
        .replace("EFFECT", json.dumps(str(root.parent / "effects"))))
    row, = confirm(root,"plugin-import",folder,*host)["plugins"]
    ref = bound(row)
    assert confirm(root,"plugin-enable",*ref,*host)["activationVerified"]
    return ref


def identity(ref):
    return dict(zip(("source","package","version"),ref))


@contextmanager
def loaded(root, ref):
    with owner(root) as db:
        call(db,"extensions.assets",path=host[1])
        assert call(db,"compat.enable",node=host[2])["healthy"]
        call(db,"extensions.bind",**identity(ref),enabled=True,acceptHostPermissions=True)
        client, = call(db,"extensions.clients")
        assert client["digest"] == ref[3] and client["instance"]
        try:
            yield db, dict(identity(ref),instance=client["instance"])
        finally:
            assert call(db,"extensions.quiesce")["closed"] == 1


def fixture(root,slots=("dunlin.workbench",),principal=b"local"):
    work = root.parent / "work"
    work.mkdir()
    read_only = root.parent / "readonly"
    read_only.mkdir()
    (read_only / "note.md").write_text("owned")
    with owner(root) as db:
        if principal:
            assert sdk.dc_bind_identity(db,principal)
        assert sdk.dc_add_chat(db,b"first",b"PRIVATE_TITLE",os.fsencode(work))
        project = workspace(db,"projects.create",id="p",name="owned project",path=str(read_only),
                            policy="readOnly",instructions="PRIVATE_GUIDANCE",context=["note.md"],model="local")
        assert project["revision"] == 1
    return install(root,slots=slots)


def before(root):
    ref = fixture(root,principal=None)
    with loaded(root,ref) as (db, who):
        assert call(db,"extensions.clientStorage.write",**who,value={"owned":"PRIVATE_VALUE"})
        assert call(db,"extensions.clientStorage.read",**who) == {"owned":"PRIVATE_VALUE"}
        print("SDK verified client instance, slots, storage read/write")
        for op in ("plugin-client","plugin-storage","plugin-presentation","plugin-workbench"):
            args = (op,*ref,*host) if op=="plugin-workbench" else (op,*ref)
            run(root,*args,code=64)
            assert op.encode() not in subprocess.check_output([cli,"help"],cwd=root.parent)
            print(op,"absent in baseline, exit 64")
        path = root.parent / "new"
        path.mkdir()
        for method, args in (("workspace.create",dict(name="new",cwd=str(path))),
                             ("workspace.update",dict(workspaceId="p",name="rename",revision=1,
                                                      cwd=str(root.parent/"readonly")))):
            reply = extension(db,"extensions.clientAction",**who,chat="first",method=method,arguments=args)
            print(method,reply.get("ok"),reply.get("error"))
            assert not reply["ok"] and reply["error"]=="invalid_project"
        reply=extension(db,"extensions.clientAction",**who,chat="first",method="session.create",
                        arguments={"workspaceId":"unknown-owned"})
        print("missing workspace silently created chat",reply["ok"],reply.get("error"))
        assert reply["ok"] and reply["data"]["value"]["id"] != "first"
    print("REPRODUCED missing Command surface, project errors and wrong workspace fallback")


def service(root):
    ref=fixture(root)
    with loaded(root,ref) as (db, who):
        def action(method, **args):
            return extension(db,"extensions.clientAction",**who,chat="first",method=method,arguments=args)
        def summary():
            return call(db,"extensions.clientSummary",**identity(ref),digest=ref[3])
        assert summary()["storage"]["hash"]==sha(b"{}")
        original=workspace(db,"projects.list")[0]
        path=root.parent/"new"
        path.mkdir()
        result=action("workspace.create",name="new",cwd=str(path))
        assert result["ok"],result.get("error")
        new=result["data"]["value"]
        assert new["revision"]==1 and new["path"]==str(path)
        assert new["workspaceId"]==new["id"]
        changed=action("workspace.update",workspaceId="p",revision=1,name="renamed",cwd=original["path"])
        assert changed["ok"],changed.get("error")
        assert "PRIVATE_" not in json.dumps(changed["data"]["value"])
        assert not action("workspace.update",workspaceId="p",revision=1,name="stale")["ok"]
        assert not action("workspace.update",workspaceId="p",revision=2,name="move",cwd=str(path))["ok"]
        saved=next(p for p in workspace(db,"projects.list") if p["id"]=="p")
        assert saved["name"]=="renamed" and saved["revision"]==2
        assert all(saved[k]==original[k] for k in ("policy","context","model","instructions","path","device","inode"))
        print("PASS C 创建和更新项目，保护原策略、引用、模型和指令，拒绝陈旧修订与换目录")
        assert not action("session.create",workspaceId="unknown-owned")["ok"]
        assert not action("session.create",workspaceId=42)["ok"]
        assert not action("session.create",workspaceId="native-path:"+"0"*64)["ok"]
        snapshot=call(db,"extensions.clientContext",**who,chat="first")
        assert snapshot["sessions"]["ids"]==["first"]
        entry=next(i for i in snapshot["workspaces"]["items"] if "first" in i["sessionIds"])
        child=action("session.create",workspaceId=entry["workspaceId"])
        assert child["ok"],child.get("error")
        child_id=child["data"]["value"]["id"]
        assert child["data"]["snapshot"]["sessions"]["byId"][child_id]["cwd"]==str(root.parent/"work")
        print("PASS 错误工作区不产生聊天，当前目录的精确投影建立会话")
        old=sha(b"{}")
        fields={"color":"PRIVATE_VALUE"}
        call(db,"extensions.clientStorage.write",**who,value=fields,expectedHash=old)
        newer=summary()
        assert newer["storage"]["hash"]==sha(encode(fields))
        assert "PRIVATE_" not in json.dumps(newer) and "color" not in json.dumps(newer)
        assert not extension(db,"extensions.clientStorage.write",**who,value={},expectedHash=old)["ok"]
        assert not extension(db,"extensions.clientStorage.write",**dict(who,instance="stale"),value={})["ok"]
        assert not extension(db,"extensions.presentation.write",**who,value={})["ok"]
        assert not extension(db,"extensions.clientAction",**dict(who,instance="stale"),
                             method="session.archive",arguments={"id":"first"})["ok"]
        assert call(db,"extensions.clientStorage.read",**who)==fields
        print("PASS 存储摘要、旧哈希和旧实例拒绝，不向未授权客户端开放展示发布")


mixed=("dunlin.workbench","settings.general.item")


def invoke(root,ref,op,*args,body=None,code=0,choices=("load","run"),review=None):
    print("CHECK",op,args[0] if args else "-",code)
    reply,seen=terminal(root,(op,*ref,*args,*host),choices,code,
                        encode(body) if body is not None else None,review)
    if not code:
        assert reply["action"]==op and len(reply["argumentsSha256"])==64
    return reply,seen


def summary(root):
    ref=fixture(root,mixed)
    help_text=subprocess.check_output([cli,"help"],cwd=root.parent)
    for suffix in ("client","storage","presentation","workbench","storage-get","storage-set",
                   "settings-set","presentation-set","session","project","jobs","job","job-cancel"):
        assert ("plugin-"+suffix).encode() in help_text
    with loaded(root,ref) as (db,who):
        fields={"owned":"PRIVATE_VALUE","unseen":"PRIVATE_FIELD"}
        call(db,"extensions.clientStorage.write",**who,value=fields)
        marker=root.parent/"starts"
        prior=marker.read_bytes()
        read=run(root,"plugin-client",*ref)
        assert read["slots"]==list(mixed)
        storage=read["storage"]
        assert storage["managedStorage"] and storage["browserStorage"] and storage["scope"]=="schema"
        assert storage["items"]==2 and storage["bytes"]==len(encode(fields))
        assert storage["hash"]==sha(encode(fields))
        assert read["presentation"]=={"published":False}
        assert run(root,"plugin-storage",*ref)["storage"]==storage
        assert run(root,"plugin-presentation",*ref)["presentation"]==read["presentation"]
        cold=run(root,"plugin-workbench",*ref,"first")
        assert cold["projection"]=="native" and cold["sessions"]==[dict(id="first",running=False,archived=False)]
        assert any(w["workspaceId"]=="p" for w in cold["workspaces"])
        assert run(root,"plugin-workbench",*ref)["sessions"]==cold["sessions"]
        assert run(root,"plugin-session",*ref,"read","first")["messages"]==0
        assert run(root,"plugin-jobs",*ref,"first")["jobs"]==[]
        run(root,"plugin-workbench",*ref,"unknown",code=1)
        run(root,"plugin-session",*ref,"read","unknown",code=1)
        run(root,"plugin-job",*ref,"first","nojob",code=1)
        assert "unseen" not in json.dumps(read)
        run(root,"plugin-client",*ref[:3],"0"*64,code=1)
        run(root,"plugin-client",*ref[:2],"8.8.8",ref[3],code=1)
        assert marker.read_bytes()==prior
    assert run(root,"plugin-client",*ref)["storage"]==storage
    print("PASS 工作台摘要，无写者和已有写者均可读，无代码激活，错误版本与摘要拒绝")


def jobs(root):
    ref=fixture(root)
    path=root/"conversations.sqlite"
    marker=root.parent/"starts"
    prior=marker.read_bytes()
    with owner(root) as db,closing(isolated_sqlite.connect(path)) as con:
        assert sdk.dc_add_chat(db,b"second",b"PRIVATE_OTHER",os.fsencode(root.parent/"work"))
        for task,chat,status in (("old","first","succeeded"),("mine","first","queued"),("other","second","queued")):
            con.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state) "
                        "VALUES(?,'local',?,'','local','owned',0,0,'PRIVATE_TASK',?)",(task,chat,status))
            assert con.execute("UPDATE agent_job_views SET registered=42,output='PRIVATE_OUTPUT',gap=1 "
                               "WHERE job=?",(task,)).rowcount==1
        con.commit()
        rows=run(root,"plugin-jobs",*ref,"first")["jobs"]
        assert rows==[dict(id="mine",status="running",startedAt=42000),dict(id="old",status="completed",startedAt=42000)]
        assert run(root,"plugin-jobs",*ref,"first","2")["jobs"]==rows[1:]
        seen=run(root,"plugin-job",*ref,"first","mine")
        assert seen["gapBefore"] and seen["streaming"] and not seen["failed"]
        assert seen["outputHash"]==sha(b"PRIVATE_OUTPUT")
        run(root,"plugin-job",*ref,"first","other",code=1)
        run(root,"plugin-job-cancel",*ref,"first","mine",code=64)
        assert marker.read_bytes()==prior
    print("PASS 只读任务按聊天隔离，不消费输出，不启动宿主或任务")
    assert invoke(root,ref,"plugin-jobs","first")[0]["jobs"]==rows
    assert invoke(root,ref,"plugin-job","first","mine")[0]["outputHash"]==seen["outputHash"]
    invoke(root,ref,"plugin-job-cancel","first","other",code=1)
    invoke(root,ref,"plugin-job-cancel","first","mine",choices=("load","no"),code=1)
    assert run(root,"plugin-job",*ref,"first","mine")["streaming"]
    assert invoke(root,ref,"plugin-job-cancel","first","mine")[0]["cancelRequested"]
    assert not run(root,"plugin-job",*ref,"first","mine")["streaming"]
    invoke(root,ref,"plugin-job-cancel","first","mine",code=1)
    invoke(root,ref,"plugin-job-cancel","first","old",code=1)
    with owner(root),closing(isolated_sqlite.connect(path)) as con:
        assert con.execute("SELECT id,state FROM agent_jobs ORDER BY seq").fetchall()==[
            ("old","succeeded"),("mine","cancelled"),("other","queued")]
        assert con.execute("SELECT status FROM extension_calls WHERE method='jobs.kill'").fetchall()==[("reported",)]
    print("PASS 取消拒绝与跨聊天拒绝均无派发，自有排队夹具仅一条取消回执")


def receipt(root):
    ref=fixture(root)
    path=root/"conversations.sqlite"
    with owner(root),closing(isolated_sqlite.connect(path)) as con:
        con.execute("INSERT INTO agent_jobs(id,project,chat,parent,model,resource,write_access,depth,task,state) "
                    "VALUES('mine','local','first','','local','owned',0,0,'PRIVATE_TASK','queued')")
        con.execute("CREATE TRIGGER stop_ack BEFORE UPDATE ON extension_calls "
                    "WHEN OLD.method='jobs.kill' AND NEW.status='reported' BEGIN SELECT RAISE(IGNORE);END")
        con.commit()
    denied,_=invoke(root,ref,"plugin-job-cancel","first","mine",code=1)
    assert "未确认" in denied["text"]
    with closing(isolated_sqlite.connect(path)) as con:
        assert con.execute("SELECT id,state FROM agent_jobs").fetchall()==[("mine","cancelled")]
        rows=con.execute("SELECT status FROM extension_calls WHERE method='jobs.kill'").fetchall()
        assert len(rows)==1 and rows[0][0]!="reported"
    print("PASS 任务已取消但回执写入被忽略，命令报告未确认，不重试")


def unbound(root):
    ref=fixture(root,principal=None)
    marker=root.parent/"starts"
    prior=marker.read_bytes()
    run(root,"plugin-client",*ref,code=69)
    run(root,"plugin-workbench",*ref,code=69)
    invoke(root,ref,"plugin-workbench","first",code=69,choices=())
    with owner(root) as db:
        assert sdk.dc_bind_identity(db,b"other")
        run(root,"plugin-storage",*ref,code=69)
        run(root,"plugin-workbench",*ref,code=69)
    assert marker.read_bytes()==prior
    print("PASS 未绑定或归属不一致的身份拒绝读取和加载")


def guards(root):
    ref=fixture(root,mixed)
    marker=root.parent/"starts"
    prior=marker.read_bytes()
    old=sha(b"{}")
    for name,args,body in (
        ("plugin-storage-set",(old,),{"key":"no"}),
        ("plugin-storage-set",(old,),{"color":{"invalid":"type"}}),
        ("plugin-storage-set",(old,),{"color":json.dumps({"apiKey":"PRIVATE_KEY"})}),
        ("plugin-storage-set",(old,),{"long":"界"*2731}),
        ("plugin-storage-get",("apiKey",),None),
        ("plugin-settings-set",(old,),{"headers":{"private":"PRIVATE_VALUE"}}),
        ("plugin-settings-set",(old,),{"nested":[{"client_secret":"PRIVATE_VALUE"}]}),
        ("plugin-settings-set",(old,),{"allowed":"x"*32768}),
        ("plugin-presentation-set",(old,),{"globalCSS":"PRIVATE_STYLE"}),
        ("plugin-presentation-set",(old,),{"glow":"true"}),
        ("plugin-presentation-set",(old,),{"glass":{"blur":41}}),
        ("plugin-presentation-set",(old,),{"glass":{"mode":"other"}}),
        ("plugin-presentation-set",(old,),{"glass":{"frost":-1}}),
        ("plugin-presentation-set",(old,),{"glass":{"enabled":None}}),
        ("plugin-project",("create","new"),{"name":"new","cwd":str(root)}),
        ("plugin-project",("create","new"),{"name":"new","cwd":str(root.parent/"work"),"policy":"allow"}),
        ("plugin-project",("rename","p","1"),{"name":"new","cwd":str(root.parent/"work")}),
        ("plugin-session",("draft","first"),{"text":"hello","id":"other"}),
        ("plugin-session",("prompt","first"),{"text":"no"}),
        ("plugin-session",("terminal.open","first"),{}),
        ("plugin-session",("read","first"),{"workspace":"no"}),
        ("plugin-jobs",("first","0"),None),
        ("plugin-job",("first","bad/id"),None)):
        invoke(root,ref,name,*args,body=body,choices=(),code=64)
    run(root,"plugin-workbench",*ref,*host,code=64)
    run(root,"plugin-client",*ref,code=69,identity="other")
    run(root,"plugin-client",*ref,code=64,identity=None)
    invoke(root,ref,"plugin-presentation-set",old,body={"glow":True},choices=(),code=1)
    invoke(root,ref,"plugin-session","unarchive","first",choices=(),code=1)
    with owner(root) as db:
        assert sdk.dc_add_chat(db,b"readonly",b"PRIVATE_RO",os.fsencode(root.parent/"readonly"))
        assert run(root,"plugin-session",*ref,"read","readonly")["messages"]==0
        invoke(root,ref,"plugin-session","rename","readonly",body={"title":"no"},choices=(),code=1)
        invoke(root,ref,"plugin-workbench","first",choices=("load",),code=69)
    assert marker.read_bytes()==prior
    assert run(root,"plugin-client",*ref)["storage"]["items"]==0
    print("PASS 管道、身份、参数、敏感值、只读项目、已有写者与 WebKit 边界均未加载")
    path=root.parent/"new"
    path.mkdir()
    def replace(step,seen,proc):
        if step==1:
            path.rename(root.parent/"moved")
            path.mkdir()
    invoke(root,ref,"plugin-project","create","guarded",body={"name":"new","cwd":str(path)},code=1,review=replace)
    with owner(root) as db:
        assert not any(row["id"]=="guarded" for row in workspace(db,"projects.list"))
    print("PASS 确认期间项目目录被替换，拒绝写入")


def scoped(root):
    ref=fixture(root,("settings.general.item",))
    view=run(root,"plugin-client",*ref)
    assert view["storage"]["managedStorage"] and not view["storage"]["browserStorage"]
    run(root,"plugin-workbench",*ref,code=1)
    invoke(root,ref,"plugin-workbench","first",choices=(),code=1)
    with loaded(root,ref) as (db,who):
        assert not extension(db,"extensions.clientAction",**who,method="workspace.update",
                             arguments=dict(workspaceId="p",name="no",revision=1))["ok"]
        assert not extension(db,"extensions.workbenchCommands",**who,digest=ref[3])["ok"]
        assert not extension(db,"extensions.clientSummary",**dict(who,instance="expired"),digest=ref[3])["ok"]
        call(db,"extensions.clientStorage.write",**who,value={"payload":json.dumps({"apiKey":"PRIVATE_KEY"})})
    invoke(root,ref,"plugin-storage-get","payload",code=1)
    confirm(root,"plugin-disable",*ref[:3])
    run(root,"plugin-client",*ref,code=1)
    invoke(root,ref,"plugin-storage-get","payload",choices=(),code=1)
    print("PASS 非工作台槽位、过期实例、含密钥的存储值、停用版本均拒绝")


def rollback(root):
    ref=fixture(root,mixed)
    path=root/"conversations.sqlite"
    original={"kept":"original"}
    with loaded(root,ref) as (db,who):
        call(db,"extensions.clientStorage.write",**who,value=original)
    h=run(root,"plugin-storage",*ref)["storage"]["hash"]
    with owner(root),closing(isolated_sqlite.connect(path)) as con:
        con.execute("CREATE TRIGGER stop_write BEFORE UPDATE ON extension_client_storage "
                    "BEGIN SELECT RAISE(ABORT,'owned storage failure');END")
        con.execute("CREATE TRIGGER stop_rename BEFORE UPDATE ON projects "
                    "BEGIN SELECT RAISE(ABORT,'owned project failure');END")
        con.commit()
    invoke(root,ref,"plugin-storage-set",h,body={"kept":"failed"},code=1)
    invoke(root,ref,"plugin-project","rename","p","1",body={"name":"failed"},code=1)
    assert run(root,"plugin-storage",*ref)["storage"]["hash"]==h
    with loaded(root,ref) as (db,who):
        assert call(db,"extensions.clientStorage.read",**who)==original
        p,=workspace(db,"projects.list")
        assert p["revision"]==1 and p["name"]=="owned project" and p["policy"]=="readOnly"
    with owner(root),closing(isolated_sqlite.connect(path)) as con:
        con.execute("DROP TRIGGER stop_write")
        con.execute("UPDATE extension_client_storage SET value='{}'")
        con.commit()
    run(root,"plugin-storage",*ref,code=1)
    invoke(root,ref,"plugin-storage-set",sha(b"{}"),body={"color":"no"},choices=(),code=1)
    print("PASS 注入写失败保留原项目与存储，空对象不能跳过旧摘要检查")


def presentation(root):
    ref=fixture(root,mixed)
    path=root/"conversations.sqlite"
    # 只构造磁盘记录以验证展示投影。自有插件不是发布者，不能通过写入门槛。
    style=dict(glow=True,glass=dict(enabled=True,mode="mica",blur=12,frost=10,brightness=80),
               selectedCSS=".PRIVATE_SELECTED{}",globalCSS=".PRIVATE_GLOBAL{}")
    with owner(root),closing(isolated_sqlite.connect(path)) as con:
        con.execute("INSERT INTO extension_presentations(source,package,version,digest,value) VALUES(?,?,?,?,?)",
                    (*ref,encode(style).decode()))
        con.commit()
    view=run(root,"plugin-presentation",*ref)["presentation"]
    assert view==dict(published=True,glow=True,glass=style["glass"],hash=sha(encode(style)),
                      selectedBytes=len(style["selectedCSS"]),globalBytes=len(style["globalCSS"]))
    invoke(root,ref,"plugin-presentation-set","0"*64,body={"glow":False},choices=(),code=1)
    invoke(root,ref,"plugin-presentation-set",view["hash"],body={"glow":False},choices=("load",),code=1)
    with loaded(root,ref) as (db,who):
        assert not extension(db,"extensions.presentation.write",**who,expectedHash=view["hash"],
                             value=dict(style,glow=False))["ok"]
    with owner(root),closing(isolated_sqlite.connect(path)) as con:
        assert con.execute("SELECT value FROM extension_presentations").fetchone()==(encode(style).decode(),)
        con.execute("UPDATE extension_presentations SET value=?",
                    (encode(dict(style,globalCSS="@import blocked;")).decode(),))
        con.commit()
    run(root,"plugin-presentation",*ref,code=1)
    print("PASS 展示元数据不泄漏 CSS，陈旧摘要、未经授权发布者及非法样式均拒绝")


def writes(root):
    ref=fixture(root,mixed)
    old=sha(b"{}")
    first={"color":"sky","other":"kept"}
    saved,_=invoke(root,ref,"plugin-storage-set",old,body=first)
    h=saved["storage"]["hash"]
    assert h==sha(encode(first))
    row,seen=invoke(root,ref,"plugin-storage-get","color")
    assert row["shown"] and b"sky" in seen and "sky" not in json.dumps(row) and b"kept" not in seen
    invoke(root,ref,"plugin-storage-set",old,body={"other":None},code=1,choices=())
    invoke(root,ref,"plugin-storage-set",h,body={"other":None},code=1,choices=("load","no"))
    assert run(root,"plugin-storage",*ref)["storage"]["hash"]==h
    saved,_=invoke(root,ref,"plugin-storage-set",h,body={"color":"blue"})
    h=saved["storage"]["hash"]
    with loaded(root,ref) as (db,who):
        assert call(db,"extensions.clientStorage.read",**who)=={"color":"blue","other":"kept"}
    saved,_=invoke(root,ref,"plugin-storage-set",h,body={"other":None})
    assert saved["storage"]["hash"]==sha(encode({"color":"blue"}))
    prior=run(root,"plugin-config",*ref[:3])["hash"]
    changed,_=invoke(root,ref,"plugin-settings-set",prior,body={"accent":"blue"})
    assert changed["configHash"]==run(root,"plugin-config",*ref[:3])["hash"]!=prior
    invoke(root,ref,"plugin-settings-set",prior,body={"spacing":10},code=1,choices=())
    invoke(root,ref,"plugin-settings-set",changed["configHash"],body={"spacing":10})
    with loaded(root,ref) as (db,who):
        assert call(db,"extensions.clientStorage.read",**who)=={"color":"blue"}
        config=call(db,"extensions.config.get",**identity(ref))["config"]
        assert config["accent"]=="blue" and config["spacing"]==10
    print("PASS 保存、终端单键查看、拒绝过期、取消、删除、冷读、独立配置合并")


def actions(root):
    ref=fixture(root)
    storage=run(root,"plugin-storage",*ref)["storage"]
    assert storage["browserStorage"] and not storage["managedStorage"]
    invoke(root,ref,"plugin-storage-set",storage["hash"],body={"owned":"no"},choices=(),code=1)
    def session(action,chat="first",**kw):
        return invoke(root,ref,"plugin-session",action,chat,**kw)[0]
    snap,_=invoke(root,ref,"plugin-workbench","first")
    assert snap["sessions"]==[dict(id="first",archived=False,running=False)]
    assert any(i["workspaceId"]=="p" for i in snap["workspaces"])
    assert session("read")["messages"]==0
    session("rename",body={"title":"my board"})
    session("draft",body={"text":"a draft"})
    assert session("read")["messages"]==0
    created=session("create")["created"]
    fork=session("fork")["created"]
    assert created!=fork and session("archive",created)["archived"]
    with owner(root),closing(isolated_sqlite.connect(root/"conversations.sqlite")) as con:
        con.execute("INSERT INTO chat_plan_modes(chat,wanted) VALUES(?,1) "
                    "ON CONFLICT(chat) DO UPDATE SET wanted=1",(created,))
        con.commit()
    session("unarchive",created,code=1,choices=())
    with owner(root),closing(isolated_sqlite.connect(root/"conversations.sqlite")) as con:
        assert con.execute("SELECT archived FROM chat_properties WHERE chat=?",(created,)).fetchone()==(1,)
        con.execute("UPDATE chat_plan_modes SET wanted=0 WHERE chat=?",(created,))
        con.commit()
    assert not session("unarchive",created)["archived"]
    path=root.parent/"new"
    path.mkdir()
    project,_=invoke(root,ref,"plugin-project","create","test1",body={"name":"new","cwd":str(path)})
    assert project["project"]=="test1" and project["revision"]==1
    renamed,_=invoke(root,ref,"plugin-project","rename","test1","1",body={"name":"changed"})
    assert renamed["revision"]==2
    invoke(root,ref,"plugin-project","rename","test1","1",body={"name":"stale"},code=1)
    for identifier,revision in (("test1","1"),("p","1"),("unknown","1")):
        invoke(root,ref,"plugin-session","create","first","project",identifier,revision,code=1,choices=())
    child,_=invoke(root,ref,"plugin-session","create","first","project","test1","2")
    assert child["project"]=="test1" and child["created"]!=created
    with owner(root),closing(isolated_sqlite.connect(root/"conversations.sqlite")) as con:
        assert con.execute("SELECT project,mode FROM chat_properties p JOIN chat_permission_modes m USING(chat) "
                           "WHERE chat=?",(child["created"],)).fetchone()==("test1","request")
    with owner(root) as db:
        rows=workspace(db,"projects.list")
        row=next(r for r in rows if r["id"]=="test1")
        assert row["name"]=="changed" and row["path"]==str(path) and row["revision"]==2
    print("PASS 工作台会话、草稿不发送、分支与归档、项目修订")


def menu(root):
    ref=fixture(root)
    expected,_=terminal(root,("plugin-commands",*ref,*host),["load"])
    with loaded(root,ref) as (db,who):
        assert sdk.dc_add_chat(db,b"readonly",b"PRIVATE_OTHER",os.fsencode(root.parent/"readonly"))
        who=dict(who,digest=ref[3])
        menu=call(db,"extensions.workbenchCommands",**who)
        assert "PRIVATE_" not in json.dumps(menu)
        public={row["command"]:row for row in menu["commands"]}
        print("MENU",list(public))
        assert set(public)=={"hello","more","slash:owned","slash:refuse","tool:note"}
        assert [{k:v for k,v in row.items() if k!="declarationHash"} for row in menu["commands"]]==expected["commands"]
        def submit(name,payload,**fields):
            request=dict(who,command=name,arguments=payload,configurationHash=menu["configurationHash"],
                         declarationHash=public.get(name,public["hello"])["declarationHash"])
            request.update(fields)
            r=extension(db,"extensions.workbenchCommand",**request)
            assert "PRIVATE_" not in json.dumps(r)
            print("GUI",name,r["ok"],r.get("error"))
            return r
        for args in (dict(declarationHash="0"*64),dict(configurationHash="1"*64),
                     dict(instance="expired"),dict(version="2.0.0"),dict(digest="0"*64),
                     dict(chat="missing"),dict(chat="readonly")):
            assert not submit("hello",{},**args)["ok"]
        for name,payload in (("unlisted",{}),("native.snapshot",{}),("ui.prompt",{}),("hello",{"a":1}),
                             ("tool:note",{"text":"hello","extra":1}),("slash:owned",{"input":"no chat"})):
            assert not submit(name,payload)["ok"]
        assert not (root.parent/"effects").exists()
        assert submit("hello",{})["ok"]
        assert submit("more",{})["data"]["hidden"]
        assert submit("tool:note",{"text":"ok"},chat="first")["ok"]
        assert submit("slash:owned",{"input":"ok"},chat="first")["ok"]
        assert not submit("slash:refuse",{"input":""},chat="first")["ok"]
        assert (root.parent/"effects").read_text().splitlines()==["hello","more","tool","slash","refuse"]
        print("PASS GUI 请求与 Command 同清单，声明、版本、实例、参数、返回隐藏和业务拒绝")


def main():
    os.umask(0o077)
    cases=[service,summary,writes,actions,menu,jobs,receipt,unbound,guards,scoped,rollback,presentation]
    if sys.argv[3:]==["before"]:
        cases=[before]
    elif sys.argv[3:]:
        cases=[case for case in cases if case.__name__ in sys.argv[3:]]
        assert len(cases)==len(sys.argv[3:])
    assert cases and sys.platform=="darwin"
    print("CLI",sha(Path(cli).read_bytes()),"SDK",sha(Path(sys.argv[2]).read_bytes()))
    for case in cases:
        with tempfile.TemporaryDirectory(prefix="owned-workbench-") as path:
            root=Path(path).resolve()/"state"
            root.mkdir(mode=0o700)
            for key in ("HOME","CFFIXED_USER_HOME","XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_CACHE_HOME"):
                os.environ[key]=str(root.parent)
            print("START",case.__name__)
            case(root)
    print("DONE",len(cases))


if __name__=="__main__":
    main()
