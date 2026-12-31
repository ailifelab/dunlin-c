"""用带消息、草稿与合成工具回执的同一聊天核对目录身份及读写范围。"""
from run import repo,out,cli,sdk,debug,bundle,sha,launch
from pathlib import Path
import os,sys,tempfile,subprocess,shlex,hashlib
assert __debug__ and sys.platform=='darwin'
sys.path.insert(0,str(repo/'tests'))
sys.argv=[__file__,str(cli),str(sdk)]
from cli_desktop_workspace_plus import workspace_ready,ws_invoke,ws_apply,read,ws_sql
work=out/'.work'
assert Path(os.environ['HOME'])==work/'home'
s=(out/'Host.generated.swift').read_text()
mark='    case "keep","archive":'
assert s.count(mark)==1
s=s.replace(mark,'''    case "history":
      selected="origin"; reload()
      let old=selectedChat!.workspace
      precondition(selectedChat!.project=="proj" && old != other)
      previewChatWorkspace(chat:"origin",path:other)
      await wait("预览"){ !workspacePlanning }
      let stale=workspaceReview!
      precondition(stale.messageCount==4 && stale.canApply && stale.currentPath==old)
      try! FileManager.default.moveItem(atPath:other,toPath:other+"-first")
      try! FileManager.default.createDirectory(atPath:other,withIntermediateDirectories:false)
      try! Data("replacement".utf8).write(to:URL(fileURLWithPath:other+"/note.txt"))
      applyChatWorkspace(stale)
      await wait("失效拒绝"){ !workspaceSaving }
      precondition(!workspaceReviewError.isEmpty && selectedChat?.workspace==old)
      print("PASS stale directory replacement",workspaceReviewError)
      previewChatWorkspace(chat:"origin",path:other)
      await wait("复核"){ !workspacePlanning }
      let fresh=workspaceReview!
      precondition(stale.id != fresh.id && fresh.historyHash==stale.historyHash)
      applyChatWorkspace(stale)
      precondition(!workspaceSaving && workspaceReview?.id==fresh.id)
      applyChatWorkspace(fresh)
      await wait("迁移"){ !workspaceSaving && selectedChat?.workspace==other }
      precondition(workspaceReview==nil && selectedChat?.project=="proj")
      applyChatWorkspace(fresh)
      precondition(!workspaceSaving)
      print("PASS fresh only, no duplicate, history",fresh.messageCount)
    case "missing-project":
      let p=project("proj")
      precondition(ProjectFilter(query:"项目",policy:"readOnly",model:"m0",available:false).matches(p))
      precondition(!ProjectFilter(available:true).matches(p))
      print("PASS unavailable directory in Swift")
'''+mark)
p=out/'History.generated.swift'
p.write_text(s)
exe=work/'History'
args=['swiftc','-swift-version','5','-parse-as-library','-I','dunlin-copilot/macos/Sources/CDesktop','-Xcc','-Iinclude',str(p),str(debug),'-Xlinker','-rpath','-Xlinker',str(bundle),'-o',str(exe)]
print(sha(p),shlex.join(args))
subprocess.run(args,check=True)
print(sha(exe))
with tempfile.TemporaryDirectory(dir=work) as tmp:
    base=Path(tmp)
    for k in ('HOME','CFFIXED_USER_HOME','XDG_CONFIG_HOME','TMPDIR','XDG_CACHE_HOME','XDG_DATA_HOME'):
        os.environ[k]=tmp
    root=workspace_ready(base,history=True)
    old,alt=base/'owned-work',base/'independent'
    alt.mkdir()
    (old/'note.txt').write_text('original')
    (alt/'note.txt').write_text('pre-review')
    with ws_sql(root) as db:
        db.execute("INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,result,stage,outcome) VALUES('origin','synthetic',1,'read-1','files.read','{}','old-receipt','committed','completed')")
        db.commit()
    def snapshot():
        with ws_sql(root) as db:
            receipt=db.execute("SELECT * FROM tool_records WHERE chat='origin'").fetchall()
        assert len(receipt)==1
        return (receipt,read(root,'chat.messages',chat='origin'),read(root,'chats.metadata',id='origin'))
    def note(expect,chat):
        args=('project-preview','proj','file','note.txt')+((chat,) if chat else ())
        assert ws_invoke(root,*args)['sha256']==hashlib.sha256(expect.encode()).hexdigest()
    before=snapshot()
    assert len(before[1])==4 and before[2]['draft']=='private-draft'
    note('original','origin')
    subprocess.run([exe,root,'history'],check=True,timeout=25)
    note('replacement','origin')
    note('original',None)
    assert snapshot()==before
    ws_apply(root,'session-bind','origin',str(old))
    note('original','origin')
    assert snapshot()==before
    print('PASS CLI scoped SHA original → replacement, project unchanged, CLI restored, 4 messages + draft + 1 synthetic committed tool receipt unchanged')
    old.rename(base/'moved')
    assert [p['id'] for p in ws_invoke(root,'project-search','项目','policy','readOnly','model','m0','available','false')['projects']]==['proj']
    subprocess.run([exe,root,'missing-project'],check=True,timeout=25)
    print('PASS CLI and Swift unavailable project AND search')
